#pragma once

#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace mg {

// 处置等级（每个应用一个值，两段式）
//
// 静态限制（一次落到系统，重启后依然生效）
//   1 = 限制后台：force-stop + appops 禁后台 + 待机分区 restricted
//   2 = 暂停：在 1 的基础上 pm suspend（图标变灰，点开不了）
//   3 = 禁用：pm disable-user（等于停用，要用得先在这里改回来）
//
// 运行时处置（由看护线程动态执行，应用可以正常打开）
//   4 = 压缩：后台静置后 MADV_PAGEOUT，把冷页换到 zram
//   5 = 冻结：后台静置后 SIGSTOP / cgroup freezer
//   6 = 冻结 + 超时回收：冻满 5 分钟没被唤醒就 force-stop
enum Tier {
    kTierOff = 0,
    kTierRestrict = 1,
    kTierSuspend = 2,
    kTierDisable = 3,
    kTierCompress = 4,
    kTierFreeze = 5,
    kTierFreezeRecycle = 6,
    kTierMax = 6
};

struct Rule {
    std::string pkg;
    int tier = 0;
    int64_t updated = 0;
};

struct ApplyResult {
    bool ok = true;
    std::string msg;
};

class Rules {
  public:
    void load();
    bool save() const;

    int get(const std::string& pkg) const;
    void set(const std::string& pkg, int tier);
    std::vector<Rule> all() const;
    size_t count() const;

  private:
    mutable std::mutex mu_;
    std::map<std::string, Rule> items_;
};

// 把某个包的防启动等级落到系统上（幂等，可重复执行）
ApplyResult apply_tier(const std::string& pkg, int tier);

// 重新应用全部规则，返回成功条数
int enforce_all(const Rules& rules);

}  // namespace mg
