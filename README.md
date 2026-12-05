# MemGuard 运存卫士

看清是谁在占你的运存，一键结束，并且按等级阻止它再次自己跑起来。

由三部分组成：

| 组成 | 作用 |
|---|---|
| `bin/memguard` 守护进程 | 静态编译的原生程序，root 身份读 `/proc`，统计每个进程 / 每个应用真正占了多少内存，提供本地 HTTP 接口 |
| Magisk 模块 | 开机自动启动守护进程，并把你设过的防启动规则重新应用一遍 |
| MemGuard App | WebView 壳，把界面变成一个有图标的普通应用 |

> 目标不是"把内存清空"，那没有意义 —— 安卓空着的内存就是浪费。
> 真正的收益是：找出**常驻后台、反复自启**的那些应用，把它们按住。

---

## 一、它到底怎么算内存

- 每个进程读 `/proc/<pid>/smaps_rollup` 的 **PSS**，不是 `ps` 的 RSS。
  RSS 会把共享库、共享页重复计算，几个应用同时用同一个 so，每个都算一遍，数字虚高。
  PSS 按比例摊分共享页，加起来才不会超过物理内存。
- 应用维度按 **uid 聚合**：一个应用的所有子进程（`:push`、`:remote`、渲染进程等）加总。
- 系统总览来自 `/proc/meminfo` 的 `MemTotal` 与 `MemAvailable`。

## 二、结束进程用的是 `am force-stop`

对普通应用一律走 `am force-stop <包名>`，不是 `kill -9`：

- `force-stop` 会结束该应用**所有**进程，并把它标记为 stopped，系统不会因为某个广播立刻把它拉回来；
- `kill -9` 只杀一个进程，系统马上会重启它，还可能让应用的持久化状态变脏。

只有点「进程」页面里的单个进程时才会用 `SIGTERM`，而且**只允许 app uid（≥10000）**，
系统进程（uid < 10000）一律不提供结束入口。

## 三、处置等级：两组、六档

每个应用设一个值（存在 `rules.tsv`），分成两段，语义完全不同。

### A. 后台处置（应用能正常打开，只是后台被管住）

由守护进程里的看护线程动态执行。判定依据是 `/proc/<pid>/oom_score_adj`：

- 低于 200 → 认为"正在被使用"，立刻恢复
- 高于 200 且持续 10 秒 → 动手

| 档 | 做什么 | 内存 | 耗电 | 重新打开 | 代价 |
|---|---|---|---|---|---|
| **压缩** | `process_madvise(MADV_PAGEOUT)` 把冷页换到 zram | 驻留大降 | 略增 | 毫秒级，状态还在 | 要把内存压回来，短暂吃 CPU |
| **冻结** | `cgroup.freeze`，没有就逐线程 `SIGSTOP` | 不降 | 大降 | 快，但要先解冻 | 收不到推送，闹钟不走 |
| **冻结+回收** | 冻结满 5 分钟没被唤醒 → `force-stop` | 归零 | 大降 | 冷启动 | 同上 + 状态丢失 |

**压缩不释放内存页，它把页换出去。** 想要"内存真的空出来"，得靠「冻结+回收」或者「限制后台」。
压缩换到 zram 里的页仍然是 RAM，只是被压缩了（一般 2~4 倍），所以省的是"驻留量"，不是"总需求"。

压缩需要内核 `process_madvise` + `CAP_SYS_ADMIN`，或者 `cgroup v2 memory.reclaim`。
启动时会探测，**不支持就在界面上直接禁用这一档并说明原因**，不会让你点了没反应。

### B. 防启动（一次性落到系统，重启后依然生效）

| 档 | 做了什么 | 效果 | 代价 |
|---|---|---|---|
| **限制后台** | `force-stop` + `appops RUN_IN_BACKGROUND / RUN_ANY_IN_BACKGROUND = ignore` + 待机分区 `restricted` | 能正常打开，退到后台基本不干活 | 收不到推送 |
| **暂停** | 在上面基础上 `pm suspend` | 图标变灰，点也点不开 | 要用得先回来解除 |
| **禁用** | 再加 `pm disable-user` | 等于停用 | 同暂停 |

选「恢复默认」会把两段全部撤回：`pm enable` + `pm unsuspend` + appops 还原 + 待机分区 `active`，
正在冻结的会先解冻。从 A 段切到 B 段、或反过来，也会自动把另一段的残留清干净。

### 验证这台设备到不到

```sh
su -c '/data/adb/modules/memguard/bin/memguard --selftest'
```

它会 fork 一个子进程，真的 `SIGSTOP` 再 `SIGCONT`，打印状态码变化，并报告压缩能力。
输出示例：

```
能力: {"compress":"pageout","compress_ok":true,"freeze":"cgroup"}
SIGSTOP 前: S  冻结中: T  恢复后: S
冻结/恢复: 可用
压缩: 可用
cgroup freezer: /sys/fs/cgroup/uid_0/cgroup.freeze
```

### 别对哪些应用用冻结

音乐、导航、正在下载的、要收推送的。这些东西被冻住就是真的停了。
压缩对它们相对安全（只是换出内存），但仍会有一点延迟。

## 四、重启之后会发生什么

模块的 `service.sh` 跑在 init 的 `late_start` 阶段，只有**真启动**才会触发。
软重启（`setprop ctl.restart zygote`，只重启 zygote / system_server）不会重新跑它，
而且 `pm suspend` 这类状态存在 system_server 内存里，软重启会丢。

所以补了两层兜底：

1. **App 的 `BootReceiver`**：`BOOT_COMPLETED` 在软重启后会重新广播，收到后先 ping
   `/health`，守护进程没起来就用 `su` 拉起来。
2. **守护进程里的 system_server 看门狗**：每 15 秒读一次 `system_server` 的 pid，
   变了就说明系统刚重启过，把 `rules.tsv` 里的规则重新落一遍。这一层不依赖 App 被打开。

```sh
su -c 'setprop ctl.restart zygote'   # 软重启
```

之后 `/data/adb/memguard/log/daemon.log` 里应该出现：

```
[watch] system_server 重启 1234 -> 5678，重新应用规则
[watch] re-applied 3
```

硬重启后如果连 root 都没了，那就得先重新拿到 root，剩下的同上。

## 五、安装

### 需要什么

- 一台已经 root 的手机（Magisk / KernelSU / APatch 任一）
- 临时 root 也能用：软重启后就补上（见下面「重启之后」一节）
- Android 8.0 以上（minSdk 26）

### 步骤

1. 刷入模块 `MemGuard-v1.1.1.zip`（Magisk App 里「从本地安装」）
2. 安装 `MemGuard-1.1.1.apk`
3. 重启手机（或者刷完模块后直接在 App 里点「用 root 启动守护进程」）
4. 打开 MemGuard App

命令行方式：

```sh
su -c '/data/adb/modules/memguard/bin/memguard --start'
su -c '/data/adb/modules/memguard/bin/memguard --status'
su -c '/data/adb/modules/memguard/bin/memguard --stop'
su -c '/data/adb/modules/memguard/bin/memguard --enforce'   # 重新应用全部规则
```

临时关掉开机自启：

```sh
su -c 'touch /data/adb/memguard/disable'
```

删掉这个文件就恢复。

### 热更新：刷完模块不用重启手机

刷入新版本的 zip 时，`customize.sh` 会做三件事，然后直接返回：

1. 把新二进制提前落到 `/data/adb/modules/memguard/bin/memguard`
2. 同步新的 `webroot/index.html`
3. `--stop` 旧进程、`--start` 新进程

于是新版本**立刻生效**，不用等下次开机。Magisk 提示的"重启生效"可以忽略。

这里有个内核层面的细节：正在执行的二进制不能直接覆盖（会 `ETXTBSY`）。所以脚本先写
`memguard.new` 再 `rename` 覆盖——`rename` 只换目录项，正在跑的老 inode 不受影响，
等它退出后自动回收。

三层热更新的边界：

| 改了什么 | 怎么生效 | 要重启吗 |
|---|---|---|
| `webroot/index.html`（界面） | 刷新页面即可，守护进程每次请求都重新读文件 | 不用，连进程都不用重启 |
| `bin/memguard`（守护进程） | 刷模块时自动 stop/start | 不用重启手机 |
| App 壳的 Java/资源 | 重新安装 APK | 不用重启手机 |
| `service.sh` / 模块结构 | 下次开机才走新路径 | 建议重启一次确认 |

规则存在 `/data/adb/memguard/rules.tsv`，令牌在同目录，热更新不会动它们，
所以升级后所有规则原样保留。

## 六、界面

- **应用**：按占用量排序，带图标和中文名。点一行弹出面板，选等级或「只结束这一次」。
- **进程**：具体到 pid 的视角，能看到 PSS / RSS / oom_score_adj / 线程数 / 状态。
- **规则**：所有已设规则一览，开机自动生效。
- **日志**：守护进程最近 250 条动作记录。
- 顶部「结束后台」：批量结束 oom 等级 ≥ 200 的可回收应用（正在用的不会被动）。

## 七、文件位置

| 路径 | 内容 |
|---|---|
| `/data/adb/modules/memguard/` | 模块本体（`bin/memguard`、`service.sh`、`webroot/index.html`） |
| `/data/adb/memguard/rules.tsv` | 防启动规则 |
| `/data/adb/memguard/protect.txt` | 保护名单，每行一个包名，`*` 结尾表示前缀 |
| `/data/adb/memguard/token` | WebUI 令牌（只监听 127.0.0.1） |
| `/data/adb/memguard/log/daemon.log` | 运行日志，超过 512KB 自动轮转 |

保护名单默认包含 `com.android.systemui`、`com.android.phone`、`com.vivo.*`、`com.android.*`，
这些包不会出现在可结束列表里。想保护别的应用，往 `protect.txt` 里追加一行即可。

## 八、常见问题

**Q：显示"连不上守护进程"？**
守护进程没起来。装完模块要重启，或者用 App 上的「用 root 启动守护进程」按钮。
也可以看 `/data/adb/memguard/log/daemon.log`。

**Q：压缩选了没反应？**
先跑 `--selftest`。压缩依赖内核的 `process_madvise` + `CAP_SYS_ADMIN`；如果探测结果是
`compress: none`，说明这台设备的内核或权限给不了，那就用「冻结」——它只依赖 `SIGSTOP`，
root 下一定能用。

**Q：压缩完内存怎么看起来没降？**
`/proc/meminfo` 的 `MemAvailable` 不会因为换出而暴涨，要看单个应用的 PSS。换出的是页，
zram 里仍然占着压缩后的空间。想看到"归零"，用「冻结+回收」。

**Q：软重启后规则还在吗？**
在，守护进程会重新应用一遍。日志里能看到 `[watch] system_server 重启 ...`。
被 `pm disable-user` 禁用的包本身是持久化的，不受影响；`pm suspend` 是临时的，靠这一层补回来。

**Q：设了"限制后台"，应用还是被拉起来了？**
`appops` 在部分国产 ROM 上会被厂商自己的省电策略覆盖。这种情况下用「暂停」或「禁用」。

**Q：能替代 Greenify / 冰箱吗？**
原理接近，但更透明：你能看到每个数字是怎么算出来的，也能在日志里看到每条命令的执行结果。

**Q：会不会更耗电？**
不会持续轮询。规则是落成系统状态（appops / pm），系统自己执行，守护进程平时是闲着的。

## 九、自己编译

```sh
cmake -S . -B build
cmake --build build -j4
./scripts/package.sh          # 模块 zip → out/
./app/build.sh                # 壳 APK   → out/
```

宿主机上调试（不需要 root，`pm`/`am` 不存在时会优雅失败）：

```sh
export MEMGUARD_HOME=/tmp/mgtest
./build/memguard --install
./build/memguard --start --port 18786
```

## 十、接口

本地接口，默认 `127.0.0.1:8786`，写操作需要 `X-MG-Token` 头（令牌在 App 内置页面里已注入）。

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/api/state` | 版本、内存总览、规则条数 |
| GET | `/api/apps` | 按包聚合的应用列表 |
| GET | `/api/procs` | 进程列表（`sort=pss\|rss\|name\|pid`、`limit`、`apps=1`） |
| GET | `/api/rules` | 规则列表 |
| GET | `/api/tomb` | 后台处置的实时状态与能力探测 |
| GET | `/api/log` | 日志（`n` 最大 400） |
| POST | `/api/kill` | `pkgs=a,b` 或 `pids=1,2` |
| POST | `/api/rule` | `pkg=x&tier=0..6` |
| POST | `/api/clean` | `level=safe\|normal\|deep` |
| POST | `/api/enforce` | 重新应用全部规则 |
| GET | `/health` | 存活检查，不需要令牌 |

POST 一律用 `application/x-www-form-urlencoded`。
