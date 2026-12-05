#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace mg {

// 运行时根目录，默认 /data/adb/memguard，可用 MEMGUARD_HOME 覆盖
extern std::string g_home;

// ---------- 时间 ----------
int64_t now_ms();
int64_t now_sec();

// ---------- 字符串 ----------
std::string trim(const std::string& s);
std::string lower(std::string s);
std::vector<std::string> split(const std::string& s, char sep);
std::vector<std::string> split_lines(const std::string& s);
bool starts_with(const std::string& s, const std::string& p);
bool ends_with(const std::string& s, const std::string& p);
std::string json_escape(const std::string& s);
std::string shell_quote(const std::string& s);

// 只允许 [A-Za-z0-9._-]，用来阻断命令注入
bool valid_pkg(const std::string& s);

// ---------- 文件 ----------
bool file_exists(const std::string& p);
bool dir_exists(const std::string& p);
bool mkdir_p(const std::string& p, int mode = 0755);
std::string read_file(const std::string& p, size_t max = 8u << 20);
bool write_file(const std::string& p, const std::string& data, int mode = 0644);
bool write_file_atomic(const std::string& p, const std::string& data, int mode = 0644);
std::vector<std::string> list_dir(const std::string& p);
std::string path_join(const std::string& a, const std::string& b);

// ---------- 执行 ----------
// 返回退出码，-1 表示启动失败 / 超时
int run_cmd(const std::string& cmd, std::string* out = nullptr, int timeout_s = 20);

// ---------- 日志 ----------
std::string log_path();
void log_line(const std::string& s);
std::string log_dump(size_t n);

// ---------- 杂项 ----------
std::string random_hex(size_t bytes);

}  // namespace mg
