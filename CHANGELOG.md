# 更新日志

## v1.1.1

- **刷模块即生效，不用重启手机**：`customize.sh` 检测到已安装版本后，把新二进制和
  webroot 提前落到 `/data/adb/modules/memguard/`，然后 stop/start 守护进程。
  覆盖正在执行的二进制用「写临时名 + rename」，避开 `ETXTBSY`
- 端口被占用时日志会明确写"可能已有另一个实例在跑"，而不是只报 bind 失败
- 启动失败时提示改为「启动失败」并指向日志，不再说"超时"
- 支持 `MEMGUARD_PORT` 环境变量覆盖默认端口（App 仍固定连 8786）


## v1.1.0

后台处置三档，加上原有的防启动三档，一个应用共六档可选。

- **压缩**：后台静置 10 秒后 `process_madvise(MADV_PAGEOUT)`，把冷页换到 zram；
  进程和状态都在，回来是热的。换出量记进日志
- **冻结**：优先 `cgroup.freeze`（v2 / v1 都支持），没有就逐线程 `SIGSTOP`；
  冻结期间每 3 秒补一次 `SIGSTOP`，防止漏掉新线程
- **冻结+回收**：冻结满 5 分钟仍未被唤醒则 `force-stop`
- 看护线程 250ms 轮询 `oom_score_adj`，被提到前台立刻解冻；全量重扫进程每 3 秒一次，
  用 `stat("/proc/<pid>")` 的目录属主取 uid，不读 status
- 能力探测：启动时用自己的一页试 `process_madvise`，失败再试 `cgroup memory.reclaim`；
  都不支持就在界面上禁用「压缩」并给出原因
- 新增 `--selftest`：真机验证 SIGSTOP/SIGCONT 与压缩能力
- 新增 `GET /api/tomb`；`/api/state` 带上 `caps` 与每个应用的实时状态
- 界面：面板改成两组六档，应用行与规则行显示「冻结中 / 已压缩」


## v1.0.0

首个版本。

- 进程视角：PSS（`smaps_rollup`）、RSS、oom_score_adj、线程数、状态
- 应用视角：按 uid 聚合全部子进程，显示图标与中文名
- 一键结束：`am force-stop`，系统进程与保护名单直接拒绝
- 防启动三级：限制后台 / 暂停（`pm suspend`）/ 禁用（`pm disable-user`），可一键恢复
- 规则持久化到 `/data/adb/memguard/rules.tsv`，开机由模块重新应用
- 内置 WebUI：应用 / 进程 / 规则 / 日志四页，搜索、排序、底部动作面板
- MemGuard App：WebView 壳 + JS 桥（补应用名与图标）+ 离线页（可用 root 手动拉起守护进程）
- 保护名单 `protect.txt`，支持 `*` 前缀
- 软重启兜底：App 的 `BootReceiver`（`BOOT_COMPLETED` 重新广播后自动拉起守护进程）
- 软重启兜底：守护进程每 15 秒盯 `system_server` 的 pid，一变就重新应用规则
- App 首次连不上守护进程时自动尝试用 `su` 启动一次
- 日志轮转（512KB）
