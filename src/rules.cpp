#include "rules.h"

#include <cstdlib>
#include <mutex>

#include "common.h"
#include "proc.h"
#include "tomb.h"

namespace mg {
namespace {

std::string rules_path() { return path_join(g_home, "rules.tsv"); }

// 逐条执行，遇到失败就记下来但不中断，尽量让用户拿到部分效果
void step(std::vector<std::string>* errs, const std::string& label, const std::string& cmd) {
    std::string out;
    int rc = run_cmd(cmd, &out, 25);
    if (rc != 0) {
        std::string t = trim(out);
        if (t.size() > 160) t = t.substr(0, 160);
        errs->push_back(label + " rc=" + std::to_string(rc) + (t.empty() ? "" : (" " + t)));
    }
}

}  // namespace

void Rules::load() {
    std::lock_guard<std::mutex> lk(mu_);
    items_.clear();
    for (auto& raw : split_lines(read_file(rules_path()))) {
        std::string line = trim(raw);
        if (line.empty() || line[0] == '#') continue;
        auto f = split(line, '\t');
        if (f.size() < 2) continue;
        Rule r;
        r.pkg = f[0];
        r.tier = std::atoi(f[1].c_str());
        r.updated = f.size() > 2 ? std::atoll(f[2].c_str()) : 0;
        if (!valid_pkg(r.pkg)) continue;
        if (r.tier < 0 || r.tier > kTierMax) continue;
        items_[r.pkg] = r;
    }
}

bool Rules::save() const {
    std::lock_guard<std::mutex> lk(mu_);
    std::string out = "# pkg\ttier\tupdated\n";
    for (auto& kv : items_) {
        out += kv.second.pkg + "\t" + std::to_string(kv.second.tier) + "\t" +
               std::to_string(static_cast<long long>(kv.second.updated)) + "\n";
    }
    return write_file_atomic(rules_path(), out, 0600);
}

int Rules::get(const std::string& pkg) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = items_.find(pkg);
    return it == items_.end() ? 0 : it->second.tier;
}

void Rules::set(const std::string& pkg, int tier) {
    std::lock_guard<std::mutex> lk(mu_);
    if (tier <= 0) {
        items_.erase(pkg);
        return;
    }
    Rule& r = items_[pkg];
    r.pkg = pkg;
    r.tier = tier;
    r.updated = now_sec();
}

std::vector<Rule> Rules::all() const {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<Rule> out;
    out.reserve(items_.size());
    for (auto& kv : items_) out.push_back(kv.second);
    return out;
}

size_t Rules::count() const {
    std::lock_guard<std::mutex> lk(mu_);
    return items_.size();
}

ApplyResult apply_tier(const std::string& pkg, int tier) {
    ApplyResult r;
    if (!valid_pkg(pkg)) {
        r.ok = false;
        r.msg = "包名非法";
        return r;
    }
    if (is_protected_pkg(pkg)) {
        r.ok = false;
        r.msg = "该应用在保护名单里，不做处理";
        return r;
    }
    std::vector<std::string> errs;

    if (tier == kTierCompress && !tomb::compress_available()) {
        r.ok = false;
        r.msg = "这台设备不支持定向压缩（需要内核 process_madvise + CAP_SYS_ADMIN，"
                "或 cgroup memory.reclaim）。可以改用「冻结」，它只依赖 SIGSTOP，一定能用。";
        return r;
    }

    if (tier >= kTierCompress) {
        // 运行时策略：先把静态限制撤干净，之后交给看护线程
        step(&errs, "pm enable", "pm enable --user 0 " + pkg);
        step(&errs, "pm unsuspend", "pm unsuspend --user 0 " + pkg);
        step(&errs, "appops RUN_IN_BACKGROUND",
             "cmd appops set --user 0 " + pkg + " RUN_IN_BACKGROUND default");
        step(&errs, "appops RUN_ANY_IN_BACKGROUND",
             "cmd appops set --user 0 " + pkg + " RUN_ANY_IN_BACKGROUND default");
        step(&errs, "standby bucket", "am set-standby-bucket --user 0 " + pkg + " active");
        tomb::set_tier(pkg, tier);
        static const char* names[] = {"关闭", "限制后台", "已暂停", "已禁用",
                                      "压缩", "冻结", "冻结+超时回收"};
        int idx = tier > kTierMax ? kTierMax : tier;
        r.msg = names[idx];
        r.msg += "：退到后台静置 10 秒后开始";
        r.ok = true;
        return r;
    }

    // 0~3 走静态限制，先清掉运行时状态（如果之前在冻结/压缩）
    tomb::set_tier(pkg, 0);

    if (tier == kTierOff) {
        step(&errs, "pm enable", "pm enable --user 0 " + pkg);
        step(&errs, "pm unsuspend", "pm unsuspend --user 0 " + pkg);
        step(&errs, "appops RUN_IN_BACKGROUND",
             "cmd appops set --user 0 " + pkg + " RUN_IN_BACKGROUND default");
        step(&errs, "appops RUN_ANY_IN_BACKGROUND",
             "cmd appops set --user 0 " + pkg + " RUN_ANY_IN_BACKGROUND default");
        step(&errs, "standby bucket", "am set-standby-bucket --user 0 " + pkg + " active");
        r.msg = "已恢复默认（应用可自由运行）";
        r.ok = true;
        if (!errs.empty()) r.msg += "；部分命令未生效：" + std::to_string(errs.size()) + " 条";
        return r;
    }

    step(&errs, "force-stop", "am force-stop --user 0 " + pkg);
    step(&errs, "appops RUN_IN_BACKGROUND",
         "cmd appops set --user 0 " + pkg + " RUN_IN_BACKGROUND ignore");
    step(&errs, "appops RUN_ANY_IN_BACKGROUND",
         "cmd appops set --user 0 " + pkg + " RUN_ANY_IN_BACKGROUND ignore");
    step(&errs, "standby bucket", "am set-standby-bucket --user 0 " + pkg + " restricted");

    if (tier == kTierSuspend || tier == kTierDisable) {
        step(&errs, "pm suspend", "pm suspend --user 0 " + pkg);
    }
    if (tier == kTierDisable) {
        step(&errs, "pm disable-user", "pm disable-user --user 0 " + pkg);
    }

    static const char* names[] = {"关闭", "限制后台", "已暂停", "已禁用"};
    r.msg = names[tier < 0 ? 0 : (tier > 3 ? 3 : tier)];
    bool fatal = false;
    for (auto& e : errs) {
        if (starts_with(e, "force-stop") || starts_with(e, "pm suspend") ||
            starts_with(e, "pm disable-user")) {
            fatal = true;
        }
    }
    r.ok = !fatal;
    if (fatal) {
        std::string detail;
        for (auto& e : errs)
            if (starts_with(e, "force-stop") || starts_with(e, "pm suspend") ||
                starts_with(e, "pm disable-user"))
                detail += e + "; ";
        if (detail.size() > 220) detail = detail.substr(0, 220);
        r.msg += " 但有关键命令失败：" + detail;
    }
    return r;
}

int enforce_all(const Rules& rules) {
    // 开机线程和 system_server 看门狗线程都可能触发，串行化避免命令交错
    static std::mutex mu;
    std::lock_guard<std::mutex> lk(mu);
    int okn = 0;
    for (const auto& r : rules.all()) {
        if (r.tier <= 0) continue;
        ApplyResult ar = apply_tier(r.pkg, r.tier);
        if (ar.ok) okn++;
        log_line(std::string("[enforce] ") + r.pkg + " tier=" + std::to_string(r.tier) + " -> " +
                 (ar.ok ? "ok" : "fail") + " " + ar.msg);
    }
    return okn;
}

}  // namespace mg
