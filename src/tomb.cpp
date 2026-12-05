#include "tomb.h"

#include <algorithm>
#include <chrono>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <map>
#include <mutex>
#include <set>
#include <signal.h>
#include <string>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "common.h"
#include "proc.h"

#ifndef SYS_pidfd_open
#define SYS_pidfd_open 434
#endif
#ifndef SYS_process_madvise
#define SYS_process_madvise 440
#endif
#ifndef MADV_PAGEOUT
#define MADV_PAGEOUT 21
#endif

namespace mg {
namespace tomb {
namespace {

// ---- 时间参数 ----
constexpr int64_t kFastTickMs = 250;          // 前台检测周期
constexpr int64_t kScanEveryMs = 3000;        // 重新发现进程的周期
constexpr int64_t kIdleBeforeActMs = 10000;   // 退到后台多久才动手
constexpr int64_t kRecompressEveryMs = 60000;// 压缩过的应用再压一次的间隔
constexpr int64_t kRecycleAfterFrozenMs = 5 * 60 * 1000;
constexpr int kOomForeground = 200;           // 低于这个值算"在被使用"

enum class State { kIdle, kForeground, kCompressed, kFrozen };

struct Entry {
    std::string pkg;
    int tier = 0;
    int uid = -1;
    std::vector<int> pids;
    int64_t idle_since = 0;
    int64_t frozen_since = 0;
    int64_t last_compress = 0;
    State state = State::kIdle;
    bool frozen_by_cgroup = false;
};

std::mutex g_mu;
std::map<std::string, Entry> g_entries;
bool g_started = false;

// 能力
enum class CompressMode { kNone, kPageout, kReclaim };
CompressMode g_compress = CompressMode::kNone;
bool g_freeze_cgroup = false;
bool g_probed = false;

// ---------------------------------------------------------------- 工具

bool read_oom_adj(int pid, int* out) {
    std::string s = trim(read_file("/proc/" + std::to_string(pid) + "/oom_score_adj", 64));
    if (s.empty()) return false;
    *out = std::atoi(s.c_str());
    return true;
}

std::string freezer_file(int uid, std::string* content) {
    char buf[256];
    // cgroup v2
    snprintf(buf, sizeof(buf), "/sys/fs/cgroup/uid_%d/cgroup.freeze", uid);
    if (file_exists(buf)) {
        *content = "1";
        return buf;
    }
    // cgroup v1
    snprintf(buf, sizeof(buf), "/sys/fs/cgroup/freezer/uid_%d/freezer.state", uid);
    if (file_exists(buf)) {
        *content = "FROZEN";
        return buf;
    }
    return "";
}

std::string thaw_file(int uid, std::string* content) {
    char buf[256];
    snprintf(buf, sizeof(buf), "/sys/fs/cgroup/uid_%d/cgroup.freeze", uid);
    if (file_exists(buf)) {
        *content = "0";
        return buf;
    }
    snprintf(buf, sizeof(buf), "/sys/fs/cgroup/freezer/uid_%d/freezer.state", uid);
    if (file_exists(buf)) {
        *content = "THAWED";
        return buf;
    }
    return "";
}

int pidfd(int pid) { return static_cast<int>(::syscall(SYS_pidfd_open, pid, 0)); }

bool pageout_pid(int pid, long* bytes) {
    int pfd = pidfd(pid);
    if (pfd < 0) return false;
    std::string maps = read_file("/proc/" + std::to_string(pid) + "/maps", 8u << 20);
    std::vector<struct iovec> vec;
    for (auto& line : split_lines(maps)) {
        unsigned long s = 0, e = 0;
        char perms[8] = {0};
        if (std::sscanf(line.c_str(), "%lx-%lx %7s", &s, &e, perms) != 3) continue;
        if (perms[0] != 'r') continue;
        if (e <= s) continue;
        struct iovec v {};
        v.iov_base = reinterpret_cast<void*>(s);
        v.iov_len = static_cast<size_t>(e - s);
        vec.push_back(v);
    }
    bool ok = true;
    for (size_t i = 0; i < vec.size(); i += 1024) {
        size_t n = std::min<size_t>(1024, vec.size() - i);
        long r = ::syscall(SYS_process_madvise, pfd, vec.data() + i, n,
                           static_cast<int>(MADV_PAGEOUT), 0u);
        if (r < 0) {
            ok = false;
            break;
        }
        if (bytes) *bytes += r;
    }
    ::close(pfd);
    return ok;
}

bool reclaim_uid(int uid) {
    char path[256];
    snprintf(path, sizeof(path), "/sys/fs/cgroup/uid_%d/memory.reclaim", uid);
    if (!file_exists(path)) return false;
    return write_file(path, "4294967296", 0644);
}

void stop_all_threads(int pid) {
    std::string base = "/proc/" + std::to_string(pid) + "/task";
    for (const auto& t : list_dir(base)) {
        bool numeric = !t.empty();
        for (char c : t) {
            if (c < '0' || c > '9') {
                numeric = false;
                break;
            }
        }
        if (!numeric) continue;
        ::kill(std::atoi(t.c_str()), SIGSTOP);
    }
}

void cont_all_threads(int pid) {
    std::string base = "/proc/" + std::to_string(pid) + "/task";
    for (const auto& t : list_dir(base)) {
        bool numeric = !t.empty();
        for (char c : t) {
            if (c < '0' || c > '9') {
                numeric = false;
                break;
            }
        }
        if (!numeric) continue;
        ::kill(std::atoi(t.c_str()), SIGCONT);
    }
}

// 一次 /proc 遍历，用 stat 目录属主拿 uid（比读 status 便宜得多）
void refresh_pids(Entry* e, const std::set<int>& wanted_uids,
                  std::map<int, std::vector<int>>* by_uid) {
    if (by_uid->empty()) {
        DIR* d = ::opendir("/proc");
        if (!d) return;
        while (struct dirent* de = ::readdir(d)) {
            const char* nm = de->d_name;
            bool numeric = *nm != '\0';
            for (const char* p = nm; *p; p++) {
                if (*p < '0' || *p > '9') {
                    numeric = false;
                    break;
                }
            }
            if (!numeric) continue;
            std::string path = std::string("/proc/") + nm;
            struct stat st {};
            if (::stat(path.c_str(), &st) != 0) continue;
            if (!wanted_uids.count(static_cast<int>(st.st_uid))) continue;
            (*by_uid)[static_cast<int>(st.st_uid)].push_back(std::atoi(nm));
        }
        ::closedir(d);
    }
    auto it = by_uid->find(e->uid);
    e->pids = (it == by_uid->end()) ? std::vector<int>() : it->second;
    std::sort(e->pids.begin(), e->pids.end());
}

void do_freeze(Entry* e) {
    std::string content, path = freezer_file(e->uid, &content);
    if (!path.empty() && write_file(path, content, 0644)) {
        e->frozen_by_cgroup = true;
        g_freeze_cgroup = true;
    } else {
        for (int pid : e->pids) stop_all_threads(pid);
        e->frozen_by_cgroup = false;
    }
    e->state = State::kFrozen;
    e->frozen_since = now_ms();
    log_line("[tomb] 冻结 " + e->pkg + " (" + std::to_string(e->pids.size()) + " 进程, " +
             (e->frozen_by_cgroup ? "cgroup" : "SIGSTOP") + ")");
}

void do_thaw(Entry* e) {
    std::string content, path = thaw_file(e->uid, &content);
    if (!path.empty() && e->frozen_by_cgroup) write_file(path, content, 0644);
    for (int pid : e->pids) cont_all_threads(pid);
    e->frozen_by_cgroup = false;
    e->frozen_since = 0;
    if (e->state == State::kFrozen) e->state = State::kIdle;
}

void do_compress(Entry* e) {
    long bytes = 0;
    if (g_compress == CompressMode::kPageout) {
        for (int pid : e->pids) pageout_pid(pid, &bytes);
    } else if (g_compress == CompressMode::kReclaim) {
        reclaim_uid(e->uid);
        bytes = 1;
    }
    e->last_compress = now_ms();
    if (e->state != State::kFrozen) e->state = State::kCompressed;
    if (bytes > 0) {
        log_line("[tomb] 压缩 " + e->pkg + " 换出 " + std::to_string(bytes / 1024) + " KB");
    }
}

void recycle(Entry* e) {
    std::string out;
    int rc = run_cmd("am force-stop --user 0 " + e->pkg, &out, 25);
    log_line("[tomb] 冻结超时回收 " + e->pkg + " rc=" + std::to_string(rc));
    e->state = State::kIdle;
    e->idle_since = 0;
    e->frozen_since = 0;
    e->pids.clear();
}

// 只对自己的一个页做一次 MADV_PAGEOUT，验证内核与权限，不碰别的进程
bool probe_pageout() {
    int pfd = pidfd(::getpid());
    if (pfd < 0) return false;
    std::string maps = read_file("/proc/self/maps", 4u << 20);
    bool ok = false;
    int tried = 0;
    for (auto& line : split_lines(maps)) {
        unsigned long s = 0, e = 0;
        char perms[8] = {0};
        if (std::sscanf(line.c_str(), "%lx-%lx %7s", &s, &e, perms) != 3) continue;
        if (perms[0] != 'r' || e <= s || (e - s) < 4096) continue;
        // 跳过 vvar / vdso 这类特殊映射，它们不支持 PAGEOUT
        if (line.find("[v") != std::string::npos) continue;
        struct iovec v {};
        v.iov_base = reinterpret_cast<void*>(s);
        v.iov_len = 4096;
        long r = ::syscall(SYS_process_madvise, pfd, &v, 1, static_cast<int>(MADV_PAGEOUT), 0u);
        if (r >= 0) {
            ok = true;
            break;
        }
        if (++tried == 1) {
            log_line(std::string("[tomb] process_madvise 探测失败 errno=") + std::to_string(errno));
        }
        if (tried >= 12) break;
    }
    ::close(pfd);
    return ok;
}

void probe() {
    g_probed = true;
    // 压缩：先验证 process_madvise 能用，再退回 cgroup memory.reclaim
    if (probe_pageout()) {
        g_compress = CompressMode::kPageout;
    } else if (file_exists("/sys/fs/cgroup/memory.reclaim")) {
        g_compress = CompressMode::kReclaim;
    }
    std::string dummy2;
    g_freeze_cgroup = !freezer_file(0, &dummy2).empty();
    log_line(std::string("[tomb] 能力探测: 压缩=") +
             (g_compress == CompressMode::kPageout ? "MADV_PAGEOUT"
              : g_compress == CompressMode::kReclaim ? "memory.reclaim"
                                                     : "不可用") +
             " 冻结=" + (g_freeze_cgroup ? "cgroup" : "SIGSTOP"));
}

void watcher() {
    int64_t next_scan = 0;
    for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(kFastTickMs));
        int64_t now = now_ms();
        std::lock_guard<std::mutex> lk(g_mu);

        std::set<int> wanted;
        for (auto& kv : g_entries)
            if (kv.second.tier >= kTierCompress && kv.second.uid >= 0) wanted.insert(kv.second.uid);
        if (wanted.empty()) {
            next_scan = 0;
            continue;
        }

        bool scan = now >= next_scan;
        if (scan) next_scan = now + kScanEveryMs;
        std::map<int, std::vector<int>> by_uid;

        for (auto& kv : g_entries) {
            Entry& e = kv.second;
            if (e.tier < kTierCompress || e.uid < 0) continue;
            if (scan) refresh_pids(&e, wanted, &by_uid);

            // 冻结过程中可能漏掉刚创建的线程，重扫时补一刀
            if (e.state == State::kFrozen && !e.frozen_by_cgroup) {
                for (int pid : e.pids) stop_all_threads(pid);
            }

            // 清掉已退出的 pid
            std::vector<int> alive;
            int min_adj = 1000;
            bool any = false;
            for (int pid : e.pids) {
                int adj = 0;
                if (!read_oom_adj(pid, &adj)) continue;
                alive.push_back(pid);
                any = true;
                if (adj < min_adj) min_adj = adj;
            }
            e.pids = alive;

            if (!any) {
                // 应用没在跑，清状态
                if (e.state == State::kFrozen) e.state = State::kIdle;
                e.idle_since = 0;
                e.frozen_since = 0;
                continue;
            }

            bool foreground = min_adj < kOomForeground;
            if (foreground) {
                if (e.state == State::kFrozen) do_thaw(&e);
                e.state = State::kForeground;
                e.idle_since = 0;
                e.frozen_since = 0;
                continue;
            }

            if (e.state == State::kForeground || e.idle_since == 0) {
                e.idle_since = now;
                if (e.state != State::kFrozen) e.state = State::kIdle;
                continue;
            }
            if (e.state == State::kFrozen) {
                if (e.tier == kTierFreezeRecycle && e.frozen_since > 0 &&
                    now - e.frozen_since >= kRecycleAfterFrozenMs) {
                    do_thaw(&e);
                    recycle(&e);
                }
                continue;
            }
            if (now - e.idle_since < kIdleBeforeActMs) continue;

            if (e.tier == kTierCompress) {
                if (e.last_compress == 0 || now - e.last_compress >= kRecompressEveryMs) {
                    do_compress(&e);
                }
            } else {
                do_freeze(&e);
            }
        }
    }
}

}  // namespace

void init() {
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_probed) return;
    probe();
}

void start_watcher() {
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (g_started) return;
        g_started = true;
    }
    std::thread(watcher).detach();
}

void set_tier(const std::string& pkg, int tier) {
    std::lock_guard<std::mutex> lk(g_mu);
    if (tier < kTierCompress) {
        auto it = g_entries.find(pkg);
        if (it != g_entries.end()) {
            if (it->second.state == State::kFrozen) do_thaw(&it->second);
            g_entries.erase(it);
        }
        return;
    }
    Entry& e = g_entries[pkg];
    if (e.pkg != pkg) {
        e = Entry();
        e.pkg = pkg;
        // uid 由包名反查
        auto uidmap = load_uid_pkg_map();
        e.uid = -1;
        for (auto& kv : uidmap) {
            if (kv.second == pkg) {
                e.uid = kv.first;
                break;
            }
        }
    }
    e.tier = tier;
    e.idle_since = 0;
    e.frozen_since = 0;
    if (e.state == State::kFrozen) do_thaw(&e);
    e.state = State::kIdle;
}

void reset(const std::string& pkg) { set_tier(pkg, 0); }

std::string status_json() {
    std::lock_guard<std::mutex> lk(g_mu);
    std::string out = "{";
    bool first = true;
    for (auto& kv : g_entries) {
        if (kv.second.tier < kTierCompress) continue;
        if (!first) out += ',';
        first = false;
        const char* st = "idle";
        if (kv.second.state == State::kForeground) st = "foreground";
        else if (kv.second.state == State::kCompressed) st = "compressed";
        else if (kv.second.state == State::kFrozen) st = "frozen";
        out += "\"" + json_escape(kv.first) + "\":{\"state\":\"" + st + "\",\"pids\":" +
               std::to_string(kv.second.pids.size()) + ",\"since\":" +
               std::to_string(static_cast<long long>(
                   kv.second.state == State::kFrozen ? kv.second.frozen_since
                                                     : kv.second.last_compress)) +
               "}";
    }
    out += "}";
    return out;
}

bool compress_available() {
    std::lock_guard<std::mutex> lk(g_mu);
    return g_compress != CompressMode::kNone;
}

std::string caps_json() {
    std::lock_guard<std::mutex> lk(g_mu);
    const char* cm = g_compress == CompressMode::kPageout  ? "pageout"
                     : g_compress == CompressMode::kReclaim ? "reclaim"
                                                            : "none";
    return std::string("{\"compress\":\"") + cm + "\",\"compress_ok\":" +
           (g_compress != CompressMode::kNone ? "true" : "false") + ",\"freeze\":\"" +
           (g_freeze_cgroup ? "cgroup" : "sigstop") + "\"}";
}

}  // namespace tomb
}  // namespace mg
