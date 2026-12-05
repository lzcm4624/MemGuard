#include "common.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <dirent.h>
#include <spawn.h>
#include <sys/wait.h>
#include <vector>
#include <fcntl.h>
#include <mutex>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace mg {

std::string g_home = "/data/adb/memguard";

// ---------------------------------------------------------------- 时间

int64_t now_ms() {
    struct timeval tv{};
    gettimeofday(&tv, nullptr);
    return static_cast<int64_t>(tv.tv_sec) * 1000 + tv.tv_usec / 1000;
}

int64_t now_sec() { return now_ms() / 1000; }

// ---------------------------------------------------------------- 字符串

std::string trim(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) b++;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) e--;
    return s.substr(b, e - b);
}

std::string lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == sep) {
            out.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    out.push_back(cur);
    return out;
}

std::vector<std::string> split_lines(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == '\n') {
            if (!cur.empty()) out.push_back(cur);
            cur.clear();
        } else if (c != '\r') {
            cur.push_back(c);
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

bool starts_with(const std::string& s, const std::string& p) {
    return s.size() >= p.size() && s.compare(0, p.size(), p) == 0;
}

bool ends_with(const std::string& s, const std::string& p) {
    return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0;
}

std::string json_escape(const std::string& s) {
    std::string o;
    o.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\r': o += "\\r"; break;
            case '\t': o += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    snprintf(buf, sizeof(buf), "\\u%04x", c);
                    o += buf;
                } else {
                    o.push_back(static_cast<char>(c));
                }
        }
    }
    return o;
}

std::string shell_quote(const std::string& s) {
    std::string o = "'";
    for (char c : s) {
        if (c == '\'') o += "'\\''";
        else o.push_back(c);
    }
    o += "'";
    return o;
}

bool valid_pkg(const std::string& s) {
    if (s.empty() || s.size() > 200) return false;
    for (unsigned char c : s) {
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                  c == '.' || c == '_' || c == '-' || c == ':';
        if (!ok) return false;
    }
    return true;
}

// ---------------------------------------------------------------- 文件

bool file_exists(const std::string& p) {
    struct stat st{};
    return ::stat(p.c_str(), &st) == 0;
}

bool dir_exists(const std::string& p) {
    struct stat st{};
    return ::stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool mkdir_p(const std::string& p, int mode) {
    if (p.empty() || dir_exists(p)) return true;
    std::string cur;
    for (size_t i = 0; i < p.size(); i++) {
        cur.push_back(p[i]);
        if (p[i] == '/' || i + 1 == p.size()) {
            if (cur == "/" || cur.empty()) continue;
            if (!dir_exists(cur)) {
                if (::mkdir(cur.c_str(), mode) != 0 && errno != EEXIST) return false;
            }
        }
    }
    return dir_exists(p);
}

std::string read_file(const std::string& p, size_t max) {
    int fd = ::open(p.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return {};
    std::string out;
    char buf[16384];
    for (;;) {
        ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n <= 0) break;
        out.append(buf, static_cast<size_t>(n));
        if (out.size() >= max) break;
    }
    ::close(fd);
    return out;
}

bool write_file(const std::string& p, const std::string& data, int mode) {
    int fd = ::open(p.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    if (fd < 0) return false;
    size_t off = 0;
    while (off < data.size()) {
        ssize_t n = ::write(fd, data.data() + off, data.size() - off);
        if (n <= 0) {
            ::close(fd);
            return false;
        }
        off += static_cast<size_t>(n);
    }
    ::close(fd);
    ::chmod(p.c_str(), mode);
    return true;
}

bool write_file_atomic(const std::string& p, const std::string& data, int mode) {
    std::string tmp = p + ".tmp";
    if (!write_file(tmp, data, mode)) return false;
    if (::rename(tmp.c_str(), p.c_str()) != 0) {
        ::unlink(tmp.c_str());
        return false;
    }
    return true;
}

std::vector<std::string> list_dir(const std::string& p) {
    std::vector<std::string> out;
    DIR* d = ::opendir(p.c_str());
    if (!d) return out;
    while (struct dirent* e = ::readdir(d)) {
        std::string n = e->d_name;
        if (n == "." || n == "..") continue;
        out.push_back(n);
    }
    ::closedir(d);
    std::sort(out.begin(), out.end());
    return out;
}

std::string path_join(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    if (!a.empty() && a.back() == '/') return a + b;
    return a + "/" + b;
}

// ---------------------------------------------------------------- 执行

int run_cmd(const std::string& cmd, std::string* out, int timeout_s) {
    // 用 posix_spawn 而不是 popen：守护进程是多线程的，避免 fork 带来的一致性风险
    std::string shell = file_exists("/system/bin/sh") ? "/system/bin/sh" : "/bin/sh";
    std::string tmo = file_exists("/system/bin/timeout") ? "/system/bin/timeout" : "timeout";
    std::string secs = std::to_string(timeout_s);

    int pfd[2];
    if (::pipe(pfd) != 0) return -1;

    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, pfd[1], 1);
    posix_spawn_file_actions_adddup2(&fa, pfd[1], 2);
    posix_spawn_file_actions_addclose(&fa, pfd[0]);
    posix_spawn_file_actions_addclose(&fa, pfd[1]);

    std::vector<char*> argv;
    argv.push_back(const_cast<char*>(tmo.c_str()));
    argv.push_back(const_cast<char*>(secs.c_str()));
    argv.push_back(const_cast<char*>(shell.c_str()));
    argv.push_back(const_cast<char*>("-c"));
    argv.push_back(const_cast<char*>(cmd.c_str()));
    argv.push_back(nullptr);

    pid_t pid = -1;
    int rc = ::posix_spawn(&pid, tmo.c_str(), &fa, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    ::close(pfd[1]);
    if (rc != 0) {
        ::close(pfd[0]);
        return -1;
    }

    std::string buf;
    char tmp[4096];
    for (;;) {
        ssize_t n = ::read(pfd[0], tmp, sizeof(tmp));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        if (buf.size() < 1024 * 1024) buf.append(tmp, static_cast<size_t>(n));
    }
    ::close(pfd[0]);

    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    if (out) *out = buf;
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return -1;
}

// ---------------------------------------------------------------- 日志

namespace {
std::mutex g_log_mu;
std::deque<std::string> g_log_ring;
constexpr size_t kLogRing = 400;
}  // namespace

std::string log_path() { return path_join(g_home, "log/daemon.log"); }

void log_line(const std::string& s) {
    std::lock_guard<std::mutex> lk(g_log_mu);
    char ts[32];
    time_t t = static_cast<time_t>(now_sec());
    struct tm tmv{};
    localtime_r(&t, &tmv);
    strftime(ts, sizeof(ts), "%m-%d %H:%M:%S", &tmv);
    std::string line = std::string(ts) + "  " + s;
    g_log_ring.push_back(line);
    while (g_log_ring.size() > kLogRing) g_log_ring.pop_front();

    // 文件日志，超过 512KB 截断
    std::string p = log_path();
    if (file_exists(p)) {
        struct stat st{};
        if (::stat(p.c_str(), &st) == 0 && st.st_size > 512 * 1024) {
            ::rename(p.c_str(), (p + ".1").c_str());
        }
    }
    FILE* f = ::fopen(p.c_str(), "a");
    if (f) {
        fprintf(f, "%s\n", line.c_str());
        fclose(f);
    }
}

std::string log_dump(size_t n) {
    std::lock_guard<std::mutex> lk(g_log_mu);
    std::string out;
    size_t start = g_log_ring.size() > n ? g_log_ring.size() - n : 0;
    for (size_t i = start; i < g_log_ring.size(); i++) {
        out += g_log_ring[i];
        out += '\n';
    }
    return out;
}

// ---------------------------------------------------------------- 杂项

std::string random_hex(size_t bytes) {
    std::string out;
    out.reserve(bytes * 2);
    static const char* hex = "0123456789abcdef";
    unsigned char buf[64];
    size_t got = 0;
    int fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        got = ::read(fd, buf, std::min(bytes, sizeof(buf)));
        ::close(fd);
    }
    if (got < bytes) {
        // 退化路径：用时间与 pid 混合
        for (size_t i = got; i < bytes; i++) {
            buf[i] = static_cast<unsigned char>((now_ms() ^ (::getpid() << 7) ^ (i * 131)) & 0xff);
        }
    }
    for (size_t i = 0; i < bytes; i++) {
        out.push_back(hex[buf[i] >> 4]);
        out.push_back(hex[buf[i] & 0x0f]);
    }
    return out;
}

}  // namespace mg
