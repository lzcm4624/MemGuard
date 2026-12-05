# 真机验证清单

本机（aarch64 proot Ubuntu）能验证的部分已经在本机跑过，下面标了「宿主机已验证」。
标「真机」的必须刷到手机上才能确认，因为依赖 `pm` / `am` / 真实 uid 分布。

## 0. 环境

```sh
getprop ro.build.version.release    # Android 版本，需 ≥ 8.0
su -c id                            # 确认拿到 uid=0
ls /data/adb/modules                # 确认 Magisk / KernelSU / APatch 存在
```

## 1. 守护进程能不能起来

```sh
su -c '/data/adb/modules/memguard/bin/memguard --install'
su -c '/data/adb/modules/memguard/bin/memguard --start'
su -c '/data/adb/modules/memguard/bin/memguard --status'
```

预期：`running pid=xxxx`。

失败排查顺序：

| 现象 | 原因 |
|---|---|
| `--start` 后仍是 `stopped` | 看 `/data/adb/memguard/log/daemon.log`；多半是 8786 端口被占 |
| 日志里 `bind 127.0.0.1:8786 失败` | 端口冲突，`--port 8787` 换一个 |
| 二进制执行报 `not executable` | 模块没刷好，`chmod 755` 看是否有用 |

## 2. 接口

```sh
su -c 'TOKEN=$(cat /data/adb/memguard/token); \
  printf "GET /health HTTP/1.0\r\n\r\n" | nc 127.0.0.1 8786'
```

更省事：手机浏览器直接打开 `http://127.0.0.1:8786/`，页面自己带令牌。

预期：

- `/health` 返回 `{"ok":true,"v":"1.1.1"}`
- `/api/apps` 里的应用数量与「设置 → 应用」里正在运行的应用数量量级一致
- 列表里出现 `com.android.systemui` 一类的包时标「保护」

**宿主机已验证**：`/health`、`/api/state`、`/api/procs`、`/api/apps`、`/api/rules`、
`/api/log`、`/api/clean`、`/api/kill`、`/api/rule` 的返回结构与令牌鉴权（401）均正常。

## 3. 内存数字对不对

打开任意一个占用较大的应用，对比：

```sh
su -c 'dumpsys meminfo <包名> | head -20'
```

预期：MemGuard 应用列表里该包的 PSS 与 `dumpsys meminfo` 的 **TOTAL PSS** 在同一个量级
（差异主要来自采样时刻不同）。如果差得很远，说明 `smaps_rollup` 读不到，走了 RSS 回退。

## 4. 结束进程（真机）

- 在「应用」里点一个不重要的应用 → 「只结束这一次」
- 预期：Toast 提示「已结束」，列表里该应用消失
- 再点一个有「保护」标签的系统应用 → 预期：按钮是灰的，点不动

```sh
su -c 'am force-stop --user 0 <包名>'   # 手动对照
```

## 4b. 自检（真机，先跑这个）

```sh
su -c '/data/adb/modules/memguard/bin/memguard --selftest'
```

预期输出形如：

```
能力: {"compress":"pageout","compress_ok":true,"freeze":"cgroup"}
SIGSTOP 前: S  冻结中: T  恢复后: S
冻结/恢复: 可用
压缩: 可用
cgroup freezer: /sys/fs/cgroup/uid_0/cgroup.freeze
```

判定：

| 输出 | 含义 |
|---|---|
| `冻结/恢复: 可用` | SIGSTOP/SIGCONT 正常，冻结这一档能用 |
| `压缩: 不可用` | 内核没有 process_madvise，或缺 CAP_SYS_ADMIN，也没有 memory.reclaim；界面上「压缩」会是灰的 |
| `cgroup freezer: 没找到` | 冻结会退回逐线程 SIGSTOP，依然能用，但新线程要靠 3 秒补刀 |

把这段输出发我，就能确定你这台机器能开到哪一档。

## 5. 三个防启动等级（真机）

对同一个测试应用依次验证：

| 等级 | 验证动作 | 预期 |
|---|---|---|
| 限制后台 | 打开它，退到后台，等 2 分钟看「应用」页 | 不再出现在运行列表里（或内存极小） |
| 暂停 | 回桌面点它的图标 | 图标变灰 / 点击无反应，提示应用已暂停 |
| 禁用 | 回桌面 | 图标消失或变灰；`pm list packages -d` 里能看到 |
| 恢复 | 点「恢复」 | 图标恢复正常，能正常打开，`pm list packages -d` 里消失 |

```sh
su -c 'pm list packages -d | grep <包名>'    # 被 disable 的
su -c 'pm list packages -s | grep <包名>'    # 被 suspend 的
```

> 部分国产 ROM 的省电策略会覆盖 `appops`，表现为「限制后台」后应用仍被拉起。
> 这是 ROM 行为，不是模块 bug，改用「暂停」或「禁用」。

## 6. 重启后规则还在吗（真机）

1. 设 2~3 条规则（不同等级各一条）
2. 重启手机，**不要打开 App**
3. 直接看：

```sh
su -c 'cat /data/adb/memguard/rules.tsv'
su -c 'pm list packages -d'
su -c '/data/adb/modules/memguard/bin/memguard --status'
```

预期：三条都在，`--status` 是 running，被 disable 的包还在 disable 列表里。
另外 `/data/adb/memguard/log/daemon.log` 里应该有一行 `[enforce] boot applied N`。

## 6b. 软重启后自动恢复（真机）

这是临时 root 场景的关键一条。

1. 设一条「暂停」规则（这条在软重启后会丢，正好用来验证）
2. 执行软重启：

```sh
su -c 'setprop ctl.restart zygote'
```

3. 等 30 秒，然后**不要打开 App**，直接看：

```sh
su -c '/data/adb/modules/memguard/bin/memguard --status'
su -c 'tail -5 /data/adb/memguard/log/daemon.log'
su -c 'pm list packages -s | grep <包名>'
```

预期：

- `--status` 仍是 `running`（守护进程没被 zygote 重启带走）
- 日志里有 `[watch] system_server 重启 <旧pid> -> <新pid>，重新应用规则` 和 `[watch] re-applied N`
- 被暂停的包重新出现在 `pm list packages -s` 里

如果软重启前先把守护进程杀掉（`--stop`），再软重启，则应该由 App 的 `BootReceiver`
自动拉起 —— 验证方法：软重启后等 1 分钟，`--status` 变成 `running`。
这一条要求 App 已被系统允许自启（vivo/iQOO 需要在「自启动」里放行 MemGuard）。

## 6c. 后台处置三档（真机）

对同一个应用依次试：

**压缩**（需要自检里显示可用）

1. 设「压缩」，打开该应用用一下，退到后台
2. 等 15 秒，看 App 里应用行是否出现「已压缩」
3. 记下压缩前的 PSS，再刷新看压缩后的 PSS

预期：PSS 明显下降（降多少取决于它有多少冷页）；重新切回应用，几乎立刻就能操作。
`/data/adb/memguard/log/daemon.log` 里会有 `[tomb] 压缩 <包名> 换出 xxxx KB`。

**冻结**

1. 设「冻结」，退到后台，等 15 秒
2. 应用行出现「冻结中」，`ps -A -o stat,name | grep <包名>` 里进程状态是 `T`
3. 从桌面点它的图标

预期：能打开，但会有几十到几百毫秒的延迟（解冻 + 恢复）。日志里有 `[tomb] 冻结 <包名>`。

**冻结+回收**

1. 设「冻结+回收」，退到后台等 15 秒确认已冻结
2. 再等 5 分钟，不要碰它
3. `ps -A | grep <包名>` 应该没有进程了

预期：日志里有 `[tomb] 冻结超时回收 <包名> rc=0`。

> 如果冻结后点开是黑屏超过 3 秒，说明解冻检测太慢。把
> `/data/adb/memguard/log/daemon.log` 里那几行发我，我调轮询周期。

## 7. 关掉自启开关

```sh
su -c 'touch /data/adb/memguard/disable'
su -c 'reboot'
su -c '/data/adb/modules/memguard/bin/memguard --status'
```

预期：重启后是 `stopped`。`rm /data/adb/memguard/disable` 后恢复正常。

## 8. App 壳（真机）

| 场景 | 预期 |
|---|---|
| 守护进程在跑时打开 App | 直接进主界面，顶部有内存条，应用列表带图标和中文名 |
| 杀掉守护进程后打开 App | 显示「连不上守护进程」离线页 |
| 离线页点「重试连接」 | 守护进程起来后能进去 |
| 离线页点「用 root 启动守护进程」 | 弹 root 授权，授权后 1~2 秒自动进主界面 |
| 按返回键 | 不直接退出（先退 WebView 历史） |

如果打开 App 白屏，多半是系统 WebView 版本太老或缺失。

## 9. 安全边界

- 守护进程只监听 `127.0.0.1`，不对外网开放。手机上任何 App 连不上你的局域网访问它。
- 写接口需要 `/data/adb/memguard/token`（权限 600，只有 root 能读）。
- 系统进程（uid < 10000）在接口层就被拒绝结束，不只是界面上灰掉。
