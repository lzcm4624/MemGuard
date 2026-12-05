#pragma once

#include <map>
#include <string>
#include <vector>

namespace mg {

struct ProcInfo {
    int pid = 0;
    int ppid = 0;
    int uid = 0;
    char state = '?';
    int oom_adj = 0;
    long pss_kb = 0;
    long rss_kb = 0;
    int threads = 0;
    std::string name;     // /proc/pid/status Name
    std::string cmdline;  // /proc/pid/cmdline，空格连接
    std::string pkg;      // 由 uid 反查的包名，系统进程为空
    bool is_app = false;  // uid >= 10000
    bool protected_ = false;
};

struct MemInfo {
    long total_kb = 0;
    long avail_kb = 0;
    long free_kb = 0;
    long cached_kb = 0;
    long swap_total_kb = 0;
    long swap_free_kb = 0;
};

struct AppAgg {
    std::string pkg;
    int uid = 0;
    long pss_kb = 0;
    long rss_kb = 0;
    int nproc = 0;
    std::vector<int> pids;
    bool protected_ = false;
};

// uid -> 主包名（来自 /data/system/packages.list）
std::map<int, std::string> load_uid_pkg_map();

// 扫描 /proc 全部进程
std::vector<ProcInfo> scan_procs(const std::map<int, std::string>& uidmap);

MemInfo read_meminfo();

// 按包名聚合（只统计 app uid）
std::vector<AppAgg> aggregate_apps(const std::vector<ProcInfo>& procs);

// 受保护名单
void load_protect_list();
bool is_protected_pkg(const std::string& pkg);

}  // namespace mg
