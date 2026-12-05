#include "proc.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <set>
#include <string>
#include <unistd.h>

#include "common.h"

namespace mg {
namespace {

// 写死的最小保护集：杀了会直接影响系统可用性
const std::set<std::string>& hard_protect() {
    static const std::set<std::string> s = {
        "android",
        "com.android.systemui",
        "com.android.phone",
        "com.android.providers.telephony",
        "com.android.providers.settings",
        "com.android.providers.contacts",
        "com.android.server.telecom",
        "com.android.bluetooth",
        "com.android.inputmethod.latin",
        "com.google.android.inputmethod.latin",
        "com.sohu.inputmethod.sogou",
        "com.iflytek.inputmethod",
        "com.baidu.input",
        "com.tencent.qqpinyin",
    };
    return s;
}

std::set<std::string> g_user_protect;
std::set<std::string> g_user_protect_prefix;

long parse_long_field(const std::string& line, const char* key) {
    // 形如 "Pss:             781 kB"
    std::string k = key;
    if (line.compare(0, k.size(), k) != 0) return -1;
    const char* p = line.c_str() + k.size();
    while (*p && (*p == ':' || *p == ' ' || *p == '\t')) p++;
    return std::strtol(p, nullptr, 10);
}

std::string read_file_str(const std::string& p) { return read_file(p, 512 * 1024); }

}  // namespace

void load_protect_list() {
    g_user_protect.clear();
    g_user_protect_prefix.clear();
    std::string txt = read_file(path_join(g_home, "protect.txt"));
    for (auto& raw : split_lines(txt)) {
        std::string line = trim(raw);
        if (line.empty() || line[0] == '#') continue;
        if (line.back() == '*') {
            line.pop_back();
            if (!line.empty()) g_user_protect_prefix.insert(line);
        } else {
            g_user_protect.insert(line);
        }
    }
}

bool is_protected_pkg(const std::string& pkg) {
    if (pkg.empty()) return true;
    if (hard_protect().count(pkg)) return true;
    if (g_user_protect.count(pkg)) return true;
    for (const auto& p : g_user_protect_prefix) {
        if (starts_with(pkg, p)) return true;
    }
    return false;
}

std::map<int, std::string> load_uid_pkg_map() {
    std::map<int, std::string> m;
    std::string txt = read_file("/data/system/packages.list");
    if (txt.empty()) {
        // 回退：pm list packages -U
        std::string out;
        if (run_cmd("pm list packages -U", &out, 20) == 0) {
            for (auto& raw : split_lines(out)) {
                std::string line = trim(raw);
                if (!starts_with(line, "package:")) continue;
                line = line.substr(8);
                auto pos = line.find(" uid:");
                if (pos == std::string::npos) continue;
                std::string pkg = line.substr(0, pos);
                int uid = std::atoi(line.c_str() + pos + 5);
                if (uid > 0 && !m.count(uid)) m[uid] = pkg;
            }
        }
        return m;
    }
    for (auto& raw : split_lines(txt)) {
        auto f = split(raw, ' ');
        if (f.size() < 2) continue;
        int uid = std::atoi(f[1].c_str());
        if (uid <= 0) continue;
        // 同 uid 多包时保留第一个
        if (!m.count(uid)) m[uid] = f[0];
    }
    return m;
}

MemInfo read_meminfo() {
    MemInfo mi;
    std::string txt = read_file("/proc/meminfo");
    for (auto& line : split_lines(txt)) {
        if (long v = parse_long_field(line, "MemTotal"); v >= 0) { mi.total_kb = v; continue; }
        if (long v = parse_long_field(line, "MemAvailable"); v >= 0) { mi.avail_kb = v; continue; }
        if (long v = parse_long_field(line, "MemFree"); v >= 0) { mi.free_kb = v; continue; }
        if (long v = parse_long_field(line, "Cached"); v >= 0) { mi.cached_kb = v; continue; }
        if (long v = parse_long_field(line, "SwapTotal"); v >= 0) { mi.swap_total_kb = v; continue; }
        if (long v = parse_long_field(line, "SwapFree"); v >= 0) { mi.swap_free_kb = v; continue; }
    }
    return mi;
}

std::vector<ProcInfo> scan_procs(const std::map<int, std::string>& uidmap) {
    std::vector<ProcInfo> out;
    DIR* d = ::opendir("/proc");
    if (!d) return out;

    while (struct dirent* e = ::readdir(d)) {
        const char* nm = e->d_name;
        bool numeric = *nm != '\0';
        for (const char* p = nm; *p; p++) {
            if (*p < '0' || *p > '9') { numeric = false; break; }
        }
        if (!numeric) continue;

        ProcInfo pi;
        pi.pid = std::atoi(nm);
        if (pi.pid <= 1) continue;

        std::string base = std::string("/proc/") + nm;

        // status：Name / Uid / VmRSS / Threads
        std::string status = read_file_str(base + "/status");
        if (status.empty()) continue;  // 进程已退出
        bool have_rss = false;
        for (auto& line : split_lines(status)) {
            if (starts_with(line, "Name:")) {
                pi.name = trim(line.substr(5));
            } else if (starts_with(line, "Uid:")) {
                std::string t = trim(line.substr(4));
                pi.uid = std::atoi(t.c_str());
            } else if (starts_with(line, "VmRSS:")) {
                pi.rss_kb = std::strtol(line.c_str() + 6, nullptr, 10);
                have_rss = true;
            } else if (starts_with(line, "Threads:")) {
                pi.threads = std::atoi(line.c_str() + 8);
            }
        }

        // cmdline
        std::string cmd = read_file_str(base + "/cmdline");
        for (char& c : cmd)
            if (c == '\0') c = ' ';
        pi.cmdline = trim(cmd);

        // stat：state / ppid
        std::string stat = read_file_str(base + "/stat");
        if (!stat.empty()) {
            size_t rp = stat.rfind(')');
            if (rp != std::string::npos && rp + 2 < stat.size()) {
                std::string rest = stat.substr(rp + 2);
                auto f = split(rest, ' ');
                if (f.size() > 1) {
                    pi.state = f[0].empty() ? '?' : f[0][0];
                    pi.ppid = std::atoi(f[1].c_str());
                }
            }
        }

        // oom_score_adj
        std::string oom = trim(read_file_str(base + "/oom_score_adj"));
        if (!oom.empty()) pi.oom_adj = std::atoi(oom.c_str());

        // PSS：优先 smaps_rollup，回退 VmRSS
        std::string roll = read_file_str(base + "/smaps_rollup");
        long pss = -1;
        if (!roll.empty()) {
            for (auto& line : split_lines(roll)) {
                long v = parse_long_field(line, "Pss:");
                if (v >= 0) { pss = v; break; }
            }
        }
        if (pss < 0 && have_rss) pss = pi.rss_kb;
        if (pss < 0) pss = 0;
        pi.pss_kb = pss;

        pi.is_app = pi.uid >= 10000;
        if (pi.is_app) {
            auto it = uidmap.find(pi.uid);
            if (it != uidmap.end()) pi.pkg = it->second;
            if (pi.pkg.empty() && uidmap.empty()) {
                // 包列表完全读不到时的兜底：安卓会把进程名设成 "包名:子进程"
                std::string first = pi.cmdline.substr(0, pi.cmdline.find(' '));
                if (!first.empty() && first[0] != '/' && first.find('.') != std::string::npos) {
                    size_t colon = first.find(':');
                    std::string guess = colon == std::string::npos ? first : first.substr(0, colon);
                    if (valid_pkg(guess)) pi.pkg = guess;
                }
            }
            pi.protected_ = is_protected_pkg(pi.pkg);
        } else {
            pi.protected_ = true;  // 系统进程默认不提供杀掉入口
        }

        out.push_back(std::move(pi));
    }
    ::closedir(d);

    std::sort(out.begin(), out.end(),
              [](const ProcInfo& a, const ProcInfo& b) { return a.pss_kb > b.pss_kb; });
    return out;
}

std::vector<AppAgg> aggregate_apps(const std::vector<ProcInfo>& procs) {
    std::map<std::string, AppAgg> m;
    for (const auto& p : procs) {
        if (!p.is_app || p.pkg.empty()) continue;
        AppAgg& a = m[p.pkg];
        a.pkg = p.pkg;
        a.uid = p.uid;
        a.pss_kb += p.pss_kb;
        a.rss_kb += p.rss_kb;
        a.nproc++;
        a.pids.push_back(p.pid);
        a.protected_ = a.protected_ || p.protected_;
    }
    std::vector<AppAgg> out;
    out.reserve(m.size());
    for (auto& kv : m) out.push_back(kv.second);
    std::sort(out.begin(), out.end(), [](const AppAgg& a, const AppAgg& b) { return a.pss_kb > b.pss_kb; });
    return out;
}

}  // namespace mg
