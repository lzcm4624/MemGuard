#include <algorithm>
#include <chrono>
#include <cerrno>
#include <csignal>
#include <thread>
#include <sys/wait.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

#include "common.h"
#include "http.h"
#include "proc.h"
#include "rules.h"
#include "tomb.h"

namespace mg {
namespace {

constexpr const char* kVersion = "1.1.1";
constexpr int kDefaultPort = 8786;

Rules g_rules;
int64_t g_start_sec = 0;
std::string g_token;
std::string g_webroot;
std::mutex g_scan_mu;

// ---- 扫描缓存：安卓上 /proc 全扫一遍约 0.3~1.5 秒，缓存 1.2 秒足够 UI 刷新 ----
struct ScanCache {
    int64_t ts = 0;
    MemInfo mem;
    std::vector<ProcInfo> procs;
    std::vector<AppAgg> apps;
    bool valid = false;
};
ScanCache g_cache;

// 返回快照副本：调用方拿到的数据不会被别的线程改写
ScanCache snapshot_scan(bool force) {
    std::lock_guard<std::mutex> lk(g_scan_mu);
    int64_t t = now_ms();
    if (force || !g_cache.valid || t - g_cache.ts >= 1200) {
        auto uidmap = load_uid_pkg_map();
        g_cache.procs = scan_procs(uidmap);
        g_cache.apps = aggregate_apps(g_cache.procs);
        g_cache.mem = read_meminfo();
        g_cache.ts = t;
        g_cache.valid = true;
    }
    return g_cache;
}

void invalidate_scan() {
    std::lock_guard<std::mutex> lk(g_scan_mu);
    g_cache.valid = false;
}

// 软重启（zygote 重启）不会重新跑模块的 service.sh，但 system_server 的 pid 会变。
// 盯着这个 pid 就能知道"系统刚重启过"，把规则重新落一遍。
int find_system_server() {
    for (const auto& n : list_dir("/proc")) {
        bool numeric = !n.empty();
        for (char c : n) {
            if (c < '0' || c > '9') {
                numeric = false;
                break;
            }
        }
        if (!numeric) continue;
        if (trim(read_file("/proc/" + n + "/comm", 64)) == "system_server") {
            return std::atoi(n.c_str());
        }
    }
    return 0;
}

std::string json_mem(const MemInfo& mi) {
    long used = mi.total_kb - mi.avail_kb;
    char buf[512];
    snprintf(buf, sizeof(buf),
             "{\"total_kb\":%ld,\"avail_kb\":%ld,\"free_kb\":%ld,\"used_kb\":%ld,"
             "\"swap_total_kb\":%ld,\"swap_free_kb\":%ld}",
             mi.total_kb, mi.avail_kb, mi.free_kb, used, mi.swap_total_kb, mi.swap_free_kb);
    return buf;
}

bool check_token(const HttpRequest& req) {
    if (g_token.empty()) return true;
    std::string t = req.header("x-mg-token");
    if (t.empty()) t = req.param("t");
    return t == g_token;
}

std::string json_err(const std::string& msg, int st) {
    return "{\"ok\":false,\"error\":\"" + json_escape(msg) + "\"}";
}

// ---------------------------------------------------------------- 业务

HttpResponse handle_state(const HttpRequest&) {
    ScanCache sc = snapshot_scan(false);
    std::string s = "{\"ok\":true,\"version\":\"" + std::string(kVersion) + "\",\"pid\":" +
                    std::to_string(::getpid()) + ",\"uptime_s\":" +
                    std::to_string(static_cast<long long>(now_sec() - g_start_sec)) +
                    ",\"rules\":" + std::to_string(g_rules.count()) + ",\"mem\":" +
                    json_mem(sc.mem) + ",\"caps\":" + tomb::caps_json() +
                    ",\"tomb\":" + tomb::status_json() + "}";
    return HttpResponse::json(s);
}

HttpResponse handle_procs(const HttpRequest& req) {
    ScanCache sc = snapshot_scan(req.param("fresh") == "1");
    std::string sort = req.param("sort", "pss");
    int limit = std::atoi(req.param("limit", "0").c_str());
    bool apps_only = req.param("apps") == "1";

    std::vector<ProcInfo> list = sc.procs;
    if (apps_only) {
        std::vector<ProcInfo> f;
        for (auto& p : list)
            if (p.is_app) f.push_back(p);
        list.swap(f);
    }
    if (sort == "rss") {
        std::sort(list.begin(), list.end(),
                  [](const ProcInfo& a, const ProcInfo& b) { return a.rss_kb > b.rss_kb; });
    } else if (sort == "name") {
        std::sort(list.begin(), list.end(),
                  [](const ProcInfo& a, const ProcInfo& b) { return a.name < b.name; });
    } else if (sort == "pid") {
        std::sort(list.begin(), list.end(),
                  [](const ProcInfo& a, const ProcInfo& b) { return a.pid < b.pid; });
    }

    std::string out = "{\"ok\":true,\"ts\":" + std::to_string(sc.ts) + ",\"mem\":" +
                      json_mem(sc.mem) + ",\"procs\":[";
    size_t n = list.size();
    if (limit > 0 && static_cast<size_t>(limit) < n) n = static_cast<size_t>(limit);
    for (size_t i = 0; i < n; i++) {
        const ProcInfo& p = list[i];
        if (i) out += ',';
        out += "{\"pid\":" + std::to_string(p.pid) + ",\"ppid\":" + std::to_string(p.ppid) +
               ",\"uid\":" + std::to_string(p.uid) + ",\"name\":\"" + json_escape(p.name) +
               "\",\"cmd\":\"" + json_escape(p.cmdline.substr(0, 300)) + "\",\"pkg\":\"" +
               json_escape(p.pkg) + "\",\"pss_kb\":" + std::to_string(p.pss_kb) +
               ",\"rss_kb\":" + std::to_string(p.rss_kb) + ",\"oom\":" + std::to_string(p.oom_adj) +
               ",\"threads\":" + std::to_string(p.threads) + ",\"state\":\"" +
               std::string(1, p.state) + "\",\"app\":" + (p.is_app ? "true" : "false") +
               ",\"prot\":" + (p.protected_ ? "true" : "false") +
               ",\"tier\":" + std::to_string(g_rules.get(p.pkg)) + "}";
    }
    out += "]}";
    return HttpResponse::json(out);
}

HttpResponse handle_apps(const HttpRequest& req) {
    ScanCache sc = snapshot_scan(req.param("fresh") == "1");
    std::string out = "{\"ok\":true,\"ts\":" + std::to_string(sc.ts) + ",\"apps\":[";
    bool first = true;
    for (const auto& a : sc.apps) {
        if (!first) out += ',';
        first = false;
        out += "{\"pkg\":\"" + json_escape(a.pkg) + "\",\"uid\":" + std::to_string(a.uid) +
               ",\"pss_kb\":" + std::to_string(a.pss_kb) + ",\"rss_kb\":" + std::to_string(a.rss_kb) +
               ",\"nproc\":" + std::to_string(a.nproc) + ",\"prot\":" +
               (a.protected_ ? "true" : "false") + ",\"tier\":" + std::to_string(g_rules.get(a.pkg)) +
               ",\"pids\":[";
        for (size_t i = 0; i < a.pids.size(); i++) {
            if (i) out += ',';
            out += std::to_string(a.pids[i]);
        }
        out += "]}";
    }
    out += "]}";
    return HttpResponse::json(out);
}

HttpResponse handle_tomb(const HttpRequest&) {
    std::string out = "{\"ok\":true,\"caps\":" + tomb::caps_json() + ",\"apps\":" +
                      tomb::status_json() + "}";
    return HttpResponse::json(out);
}

HttpResponse handle_rules(const HttpRequest&) {
    std::string out = "{\"ok\":true,\"rules\":[";
    auto rl = g_rules.all();
    for (size_t i = 0; i < rl.size(); i++) {
        if (i) out += ',';
        out += "{\"pkg\":\"" + json_escape(rl[i].pkg) + "\",\"tier\":" + std::to_string(rl[i].tier) +
               ",\"updated\":" + std::to_string(static_cast<long long>(rl[i].updated)) + "}";
    }
    out += "]}";
    return HttpResponse::json(out);
}

HttpResponse handle_log(const HttpRequest& req) {
    size_t n = 200;
    if (req.param("n") != "") n = static_cast<size_t>(std::atoi(req.param("n").c_str()));
    if (n > 400) n = 400;
    std::string out = "{\"ok\":true,\"log\":\"" + json_escape(log_dump(n)) + "\"}";
    return HttpResponse::json(out);
}

HttpResponse handle_kill(const HttpRequest& req) {
    auto split_list = [](const std::string& s) {
        std::vector<std::string> v;
        for (auto& x : split(s, ',')) {
            std::string t = trim(x);
            if (!t.empty()) v.push_back(t);
        }
        return v;
    };
    std::vector<std::string> pkgs = split_list(req.param("pkgs"));
    std::vector<std::string> pids = split_list(req.param("pids"));
    if (pkgs.empty() && pids.empty())
        return HttpResponse::json(json_err("缺少 pkgs 或 pids", 400), 400);

    int done = 0, fail = 0;
    std::string detail;
    for (const auto& pkg : pkgs) {
        if (!valid_pkg(pkg)) { fail++; continue; }
        if (is_protected_pkg(pkg)) {
            fail++;
            detail += pkg + ":保护名单; ";
            continue;
        }
        std::string out;
        int rc = run_cmd("am force-stop --user 0 " + pkg, &out, 25);
        if (rc == 0) done++;
        else {
            fail++;
            detail += pkg + ":rc" + std::to_string(rc) + "; ";
        }
        log_line("[kill] " + pkg + " rc=" + std::to_string(rc));
    }
    for (const auto& ps : pids) {
        int pid = std::atoi(ps.c_str());
        if (pid <= 1 || pid == ::getpid()) { fail++; continue; }
        // 只允许动 app uid 的进程
        std::string status = read_file("/proc/" + std::to_string(pid) + "/status", 32 * 1024);
        int uid = -1;
        for (auto& line : split_lines(status)) {
            if (starts_with(line, "Uid:")) {
                uid = std::atoi(trim(line.substr(4)).c_str());
                break;
            }
        }
        if (uid < 10000) {
            fail++;
            detail += "pid" + ps + ":系统进程; ";
            continue;
        }
        if (::kill(pid, SIGTERM) != 0) {
            fail++;
            detail += "pid" + ps + ":kill失败; ";
        } else {
            done++;
        }
        log_line("[kill] pid " + ps);
    }
    std::string out = "{\"ok\":" + std::string(fail == 0 ? "true" : (done > 0 ? "true" : "false")) +
                      ",\"done\":" + std::to_string(done) + ",\"fail\":" + std::to_string(fail) +
                      ",\"detail\":\"" + json_escape(detail) + "\"}";
    return HttpResponse::json(out);
}

HttpResponse handle_rule(const HttpRequest& req) {
    std::string pkg = req.param("pkg");
    int tier = std::atoi(req.param("tier", "0").c_str());
    if (!valid_pkg(pkg)) return HttpResponse::json(json_err("包名非法", 400), 400);
    if (tier < 0 || tier > kTierMax)
        return HttpResponse::json(json_err("tier 只能是 0~6", 400), 400);

    ApplyResult ar = apply_tier(pkg, tier);
    // 关键动作失败就不落盘，避免界面显示"已保护"但其实没生效
    if (ar.ok || tier == kTierOff) {
        g_rules.set(pkg, tier);
        g_rules.save();
    }
    invalidate_scan();
    log_line("[rule] " + pkg + " tier=" + std::to_string(tier) + " " + (ar.ok ? "ok" : "fail") + " " +
             ar.msg);

    std::string out = "{\"ok\":" + std::string(ar.ok ? "true" : "false") + ",\"pkg\":\"" +
                      json_escape(pkg) + "\",\"tier\":" + std::to_string(tier) + ",\"msg\":\"" +
                      json_escape(ar.msg) + "\"}";
    return HttpResponse::json(out);
}

HttpResponse handle_enforce(const HttpRequest&) {
    int okn = enforce_all(g_rules);
    invalidate_scan();
    return HttpResponse::json("{\"ok\":true,\"applied\":" + std::to_string(okn) + "}");
}

HttpResponse handle_clean(const HttpRequest& req) {
    std::string level = req.param("level", "safe");
    int threshold = 200;
    if (level == "normal") threshold = 100;
    else if (level == "deep") threshold = -1000;

    ScanCache sc = snapshot_scan(true);
    std::vector<std::string> targets;
    long est_kb = 0;
    for (const auto& p : sc.procs) {
        if (!p.is_app || p.pkg.empty() || p.protected_) continue;
        if (p.oom_adj < threshold) continue;
        int tier = g_rules.get(p.pkg);
        if (tier >= kTierSuspend) continue;  // 已暂停/禁用，没必要再动
        if (std::find(targets.begin(), targets.end(), p.pkg) != targets.end()) continue;
        targets.push_back(p.pkg);
        est_kb += p.pss_kb;
    }
    int done = 0;
    for (const auto& pkg : targets) {
        std::string out;
        if (run_cmd("am force-stop --user 0 " + pkg, &out, 20) == 0) done++;
    }
    log_line("[clean] level=" + level + " targets=" + std::to_string(targets.size()) +
             " done=" + std::to_string(done));
    invalidate_scan();
    return HttpResponse::json("{\"ok\":true,\"targets\":" + std::to_string(targets.size()) +
                              ",\"done\":" + std::to_string(done) + ",\"est_kb\":" +
                              std::to_string(est_kb) + "}");
}

HttpResponse serve_index(const HttpRequest&) {
    std::string html = read_file(path_join(g_webroot, "index.html"), 4u << 20);
    if (html.empty()) {
        return HttpResponse::text("webroot/index.html 缺失", "text/plain; charset=utf-8", 500);
    }
    // 把运行期令牌注入页面，页面用它调用写接口
    size_t pos;
    while ((pos = html.find("__MG_TOKEN__")) != std::string::npos) {
        html.replace(pos, strlen("__MG_TOKEN__"), g_token);
    }
    return HttpResponse::text(html, "text/html; charset=utf-8");
}

// ---------------------------------------------------------------- 进程控制

std::string pidfile() { return path_join(g_home, "memguard.pid"); }

bool read_pid(int* out) {
    std::string s = trim(read_file(pidfile()));
    if (s.empty()) return false;
    *out = std::atoi(s.c_str());
    return *out > 1;
}

bool pid_alive(int pid) { return pid > 1 && ::kill(pid, 0) == 0; }

void do_stop() {
    int pid = 0;
    if (!read_pid(&pid)) {
        printf("未运行\n");
        return;
    }
    if (!pid_alive(pid)) {
        ::unlink(pidfile().c_str());
        printf("未运行\n");
        return;
    }
    ::kill(pid, SIGTERM);
    for (int i = 0; i < 50; i++) {
        if (!pid_alive(pid)) break;
        ::usleep(100 * 1000);
    }
    if (pid_alive(pid)) ::kill(pid, SIGKILL);
    ::unlink(pidfile().c_str());
    printf("已停止\n");
}

void on_signal(int) {
    ::unlink(pidfile().c_str());
    _exit(0);
}

std::string exe_dir() {
    std::string p = "/proc/self/exe";
    char buf[4096];
    ssize_t n = ::readlink(p.c_str(), buf, sizeof(buf) - 1);
    if (n <= 0) return ".";
    buf[n] = '\0';
    std::string s = buf;
    auto pos = s.rfind('/');
    return pos == std::string::npos ? "." : s.substr(0, pos);
}

int do_install() {
    mkdir_p(g_home);
    mkdir_p(path_join(g_home, "log"));
    if (!file_exists(path_join(g_home, "token"))) {
        write_file(path_join(g_home, "token"), random_hex(16), 0600);
    }
    if (!file_exists(path_join(g_home, "rules.tsv"))) {
        write_file(path_join(g_home, "rules.tsv"), "# pkg\ttier\tupdated\n", 0600);
    }
    if (!file_exists(path_join(g_home, "protect.txt"))) {
        write_file(path_join(g_home, "protect.txt"),
                   "# 每行一个包名，或以 * 结尾表示前缀；命中的包不会被结束\n"
                   "# 例：com.tencent.mm\n"
                   "# 例：com.vivo.*\n"
                   "com.android.systemui\n"
                   "com.android.phone\n"
                   "com.vivo.*\n"
                   "com.android.*\n",
                   0644);
    }
    printf("installed: %s\n", g_home.c_str());
    return 0;
}

int do_start(int port) {
    int old = 0;
    if (read_pid(&old) && pid_alive(old)) {
        printf("已在运行 pid=%d\n", old);
        return 0;
    }
    // 守护化
    pid_t pid = ::fork();
    if (pid < 0) return 1;
    if (pid > 0) {
        // 父进程等子进程写完 pidfile
        for (int i = 0; i < 30; i++) {
            ::usleep(50 * 1000);
            int p2 = 0;
            if (read_pid(&p2) && pid_alive(p2)) {
                printf("已启动 pid=%d port=%d\n", p2, port);
                return 0;
            }
        }
        printf("启动失败，请查看 %s\n", log_path().c_str());
        return 1;
    }
    ::setsid();
    ::signal(SIGTERM, on_signal);
    ::signal(SIGINT, on_signal);
    ::signal(SIGHUP, SIG_IGN);
    ::signal(SIGPIPE, SIG_IGN);

    // 清空标准流
    int nul = ::open("/dev/null", O_RDWR);
    if (nul >= 0) {
        ::dup2(nul, 0);
        ::dup2(nul, 1);
        ::dup2(nul, 2);
        if (nul > 2) ::close(nul);
    }

    g_start_sec = now_sec();
    int fdpid = ::open(pidfile().c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fdpid >= 0) {
        std::string s = std::to_string(::getpid()) + "\n";
        (void)!::write(fdpid, s.data(), s.size());
        ::close(fdpid);
    }

    g_rules.load();
    load_protect_list();
    tomb::init();
    for (const auto& rl : g_rules.all()) {
        if (rl.tier >= kTierCompress) tomb::set_tier(rl.pkg, rl.tier);
    }
    tomb::start_watcher();
    g_token = trim(read_file(path_join(g_home, "token")));
    if (g_token.empty()) {
        g_token = random_hex(16);
        write_file(path_join(g_home, "token"), g_token, 0600);
    }

    std::string wr = getenv("MEMGUARD_WEBROOT") ? getenv("MEMGUARD_WEBROOT") : "";
    if (wr.empty()) wr = path_join(exe_dir(), "../webroot");
    g_webroot = wr;

    log_line(std::string("daemon start v") + kVersion + " pid=" + std::to_string(::getpid()) +
             " port=" + std::to_string(port) + " webroot=" + g_webroot);

    HttpServer srv;
    srv.route("GET", "/health", [](const HttpRequest&) {
        return HttpResponse::json("{\"ok\":true,\"v\":\"" + std::string(kVersion) + "\"}");
    });
    srv.route("GET", "/api/state", [](const HttpRequest& r) {
        return check_token(r) ? handle_state(r)
                              : HttpResponse::json(json_err("令牌无效", 401), 401);
    });
    srv.route("GET", "/api/procs", [](const HttpRequest& r) {
        return check_token(r) ? handle_procs(r)
                              : HttpResponse::json(json_err("令牌无效", 401), 401);
    });
    srv.route("GET", "/api/apps", [](const HttpRequest& r) {
        return check_token(r) ? handle_apps(r)
                              : HttpResponse::json(json_err("令牌无效", 401), 401);
    });
    srv.route("GET", "/api/tomb", [](const HttpRequest& r) {
        return check_token(r) ? handle_tomb(r)
                              : HttpResponse::json(json_err("令牌无效", 401), 401);
    });
    srv.route("GET", "/api/rules", [](const HttpRequest& r) {
        return check_token(r) ? handle_rules(r)
                              : HttpResponse::json(json_err("令牌无效", 401), 401);
    });
    srv.route("GET", "/api/log", [](const HttpRequest& r) {
        return check_token(r) ? handle_log(r)
                              : HttpResponse::json(json_err("令牌无效", 401), 401);
    });
    srv.route("GET", "/api/clean", [](const HttpRequest& r) {
        return check_token(r) ? handle_clean(r)
                              : HttpResponse::json(json_err("令牌无效", 401), 401);
    });
    srv.route("GET", "/api/kill", [](const HttpRequest& r) {
        return check_token(r) ? handle_kill(r)
                              : HttpResponse::json(json_err("令牌无效", 401), 401);
    });
    srv.route("GET", "/api/rule", [](const HttpRequest& r) {
        return check_token(r) ? handle_rule(r)
                              : HttpResponse::json(json_err("令牌无效", 401), 401);
    });
    srv.route("GET", "/api/enforce", [](const HttpRequest& r) {
        return check_token(r) ? handle_enforce(r)
                              : HttpResponse::json(json_err("令牌无效", 401), 401);
    });
    srv.route("POST", "/api/kill", [](const HttpRequest& r) {
        return check_token(r) ? handle_kill(r)
                              : HttpResponse::json(json_err("令牌无效", 401), 401);
    });
    srv.route("POST", "/api/rule", [](const HttpRequest& r) {
        return check_token(r) ? handle_rule(r)
                              : HttpResponse::json(json_err("令牌无效", 401), 401);
    });
    srv.route("POST", "/api/clean", [](const HttpRequest& r) {
        return check_token(r) ? handle_clean(r)
                              : HttpResponse::json(json_err("令牌无效", 401), 401);
    });
    srv.route("POST", "/api/enforce", [](const HttpRequest& r) {
        return check_token(r) ? handle_enforce(r)
                              : HttpResponse::json(json_err("令牌无效", 401), 401);
    });
    srv.route("GET", "/", serve_index);
    srv.route("GET", "/index.html", serve_index);

    if (!srv.open("127.0.0.1", port)) {
        if (errno == EADDRINUSE) {
            log_line("端口 " + std::to_string(port) +
                     " 被占用：可能已经有另一个 MemGuard 实例在跑，先执行 --stop 再试");
        } else {
            log_line("bind 127.0.0.1:" + std::to_string(port) + " 失败 errno=" +
                     std::to_string(errno));
        }
        ::unlink(pidfile().c_str());
        return 1;
    }

    // 规则重放放到后台线程：am/pm 一条要一两百毫秒，几十条规则会拖慢界面首次加载
    std::thread([]() {
        snapshot_scan(true);
        int applied = enforce_all(g_rules);
        if (applied > 0) log_line("[enforce] boot applied " + std::to_string(applied));
    }).detach();

    // 盯 system_server：软重启后 pm suspend 这类状态会丢，需要重新落一遍
    std::thread([]() {
        std::this_thread::sleep_for(std::chrono::seconds(8));
        int last = find_system_server();
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(15));
            int cur = find_system_server();
            if (cur <= 0) continue;
            if (last > 0 && cur != last) {
                log_line("[watch] system_server 重启 " + std::to_string(last) + " -> " +
                         std::to_string(cur) + "，重新应用规则");
                int n = enforce_all(g_rules);
                log_line("[watch] re-applied " + std::to_string(n));
                invalidate_scan();
            }
            last = cur;
        }
    }).detach();

    srv.run();
    ::unlink(pidfile().c_str());
    return 0;
}

// 真机自检：验证 SIGSTOP/SIGCONT 与压缩能力是否真的可用
int do_selftest() {
    tomb::init();
    printf("能力: %s\n", tomb::caps_json().c_str());

    auto state_of = [](int pid) -> char {
        std::string st = read_file("/proc/" + std::to_string(pid) + "/stat", 4096);
        size_t rp = st.rfind(')');
        if (rp == std::string::npos || rp + 2 >= st.size()) return '?';
        return st[rp + 2];
    };

    pid_t pid = ::fork();
    if (pid == 0) {
        for (;;) ::pause();
        _exit(0);
    }
    if (pid < 0) {
        printf("fork 失败\n");
        return 1;
    }
    ::usleep(200 * 1000);
    char before = state_of(pid);
    ::kill(pid, SIGSTOP);
    ::usleep(150 * 1000);
    char stopped = state_of(pid);
    ::kill(pid, SIGCONT);
    ::usleep(150 * 1000);
    char after = state_of(pid);
    ::kill(pid, SIGKILL);
    int ws = 0;
    ::waitpid(pid, &ws, 0);

    printf("SIGSTOP 前: %c  冻结中: %c  恢复后: %c\n", before, stopped, after);
    bool ok = (stopped == 'T' || stopped == 't') && (after == 'S' || after == 'R');
    printf("冻结/恢复: %s\n", ok ? "可用" : "异常");

    if (!tomb::compress_available()) {
        printf("压缩: 不可用（内核没有 process_madvise 支持，或缺少 CAP_SYS_ADMIN，"
               "也没有 cgroup memory.reclaim）\n");
    } else {
        printf("压缩: 可用\n");
    }

    char path[256];
    int found = 0;
    for (int uid : {0, 1000, 10100}) {
        snprintf(path, sizeof(path), "/sys/fs/cgroup/uid_%d/cgroup.freeze", uid);
        if (file_exists(path)) {
            printf("cgroup freezer: %s\n", path);
            found = 1;
            break;
        }
        snprintf(path, sizeof(path), "/sys/fs/cgroup/freezer/uid_%d/freezer.state", uid);
        if (file_exists(path)) {
            printf("cgroup freezer(v1): %s\n", path);
            found = 1;
            break;
        }
    }
    if (!found) printf("cgroup freezer: 没找到，冻结会走 SIGSTOP（也能用）\n");
    return ok ? 0 : 1;
}

void usage() {
    printf("MemGuard %s\n", kVersion);
    printf("用法: memguard [--start [--port N]] | --stop | --status | --enforce | --install | --selftest\n");
}

}  // namespace
}  // namespace mg

int main(int argc, char** argv) {
    using namespace mg;
    if (const char* h = getenv("MEMGUARD_HOME")) g_home = h;

    std::string cmd = "start";
    int port = kDefaultPort;
    if (const char* ep = getenv("MEMGUARD_PORT")) {
        int p = std::atoi(ep);
        if (p > 1023 && p < 65536) port = p;
    }
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--start") cmd = "start";
        else if (a == "--stop") cmd = "stop";
        else if (a == "--status") cmd = "status";
        else if (a == "--enforce") cmd = "enforce";
        else if (a == "--install") cmd = "install";
        else if (a == "--selftest") cmd = "selftest";
        else if (a == "--version" || a == "-v") cmd = "version";
        else if (a == "--help" || a == "-h") cmd = "help";
        else if (a == "--port" && i + 1 < argc) port = std::atoi(argv[++i]);
        else if (starts_with(a, "--port=")) port = std::atoi(a.c_str() + 7);
        else {
            usage();
            return 2;
        }
    }

    if (cmd == "help") { usage(); return 0; }
    if (cmd == "version") { printf("%s\n", kVersion); return 0; }
    if (cmd == "install") return do_install();
    if (cmd == "selftest") return do_selftest();

    mkdir_p(g_home);
    mkdir_p(path_join(g_home, "log"));
    if (cmd == "stop") { do_stop(); return 0; }
    if (cmd == "status") {
        int pid = 0;
        if (read_pid(&pid) && pid_alive(pid)) {
            printf("running pid=%d\n", pid);
            return 0;
        }
        printf("stopped\n");
        return 1;
    }
    if (cmd == "enforce") {
        g_rules.load();
        load_protect_list();
        int n = enforce_all(g_rules);
        printf("applied %d\n", n);
        return 0;
    }
    return do_start(port);
}
