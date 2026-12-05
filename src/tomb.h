#pragma once

#include <string>

namespace mg {
namespace tomb {

// 后台处置（运行时）—— 区别于 1/2/3 那种一次性的静态限制
// 4 = 压缩（MADV_PAGEOUT，活着的应用内存被换出）
// 5 = 冻结（SIGSTOP / cgroup freezer）
// 6 = 冻结 + 超时回收（冻满 5 分钟还不动就 force-stop）
constexpr int kTierCompress = 4;
constexpr int kTierFreeze = 5;
constexpr int kTierFreezeRecycle = 6;

void init();                                  // 探测内核能力
void start_watcher();                         // 起看护线程（只启一次）
void set_tier(const std::string& pkg, int tier);
void reset(const std::string& pkg);           // 解冻并清空运行时状态
std::string status_json();                    // 每个包的运行时状态
std::string caps_json();                      // 能力探测结果
bool compress_available();                    // 这台设备能不能做定向压缩

}  // namespace tomb
}  // namespace mg
