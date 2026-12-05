#!/system/bin/sh
# MemGuard 安装脚本

MODDIR="${MODPATH:-${0%/*}}"
DATA_DIR="${MEMGUARD_HOME:-/data/adb/memguard}"
LIVE="${MEMGUARD_MOD_LIVE:-/data/adb/modules/memguard}"
VER=$(sed -n 's/^version=//p' "$MODDIR/module.prop" 2>/dev/null)

if ! command -v ui_print >/dev/null 2>&1; then
    ui_print() { echo "$1"; }
fi

ui_print "******************************"
ui_print "        MemGuard ${VER:-安装}"
ui_print "******************************"

if [ ! -f "$MODDIR/bin/memguard" ]; then
    ui_print "缺少 bin/memguard，安装包不完整"
    exit 1
fi
chmod 755 "$MODDIR/bin/memguard"

mkdir -p "$DATA_DIR/log"
chmod 700 "$DATA_DIR" 2>/dev/null

# 初始化运行时目录（首次安装会生成令牌与默认保护名单，升级不会覆盖规则）
"$MODDIR/bin/memguard" --install
RC=$?
if [ "$RC" -ne 0 ]; then
    ui_print "初始化失败，退出码: $RC"
    exit "$RC"
fi

if [ -f "$DATA_DIR/rules.tsv" ]; then
    ui_print "已保留现有规则"
fi

# ---------------------------------------------------------------- 热更新
# 升级时把新文件提前落到 /data/adb/modules/memguard 并重启守护进程，
# 这样刷完模块就能用，不必等下次开机。
# 注意：正在执行的二进制不能直接覆盖（ETXTBSY），必须先写临时名再 rename；
# rename 只换目录项，正在跑的老 inode 不受影响，进程退出后自动回收。
if [ -x "$LIVE/bin/memguard" ] && [ "$LIVE" != "$MODDIR" ]; then
    ui_print "检测到已安装版本，执行热更新…"
    mkdir -p "$LIVE/bin" "$LIVE/webroot"

    cp -f "$MODDIR/bin/memguard" "$LIVE/bin/memguard.new" 2>/dev/null &&
        mv -f "$LIVE/bin/memguard.new" "$LIVE/bin/memguard" &&
        chmod 755 "$LIVE/bin/memguard"

    if [ -f "$MODDIR/webroot/index.html" ]; then
        cp -f "$MODDIR/webroot/index.html" "$LIVE/webroot/index.html.new" 2>/dev/null &&
            mv -f "$LIVE/webroot/index.html.new" "$LIVE/webroot/index.html" &&
            chmod 644 "$LIVE/webroot/index.html"
    fi

    "$LIVE/bin/memguard" --stop >/dev/null 2>&1
    sleep 1
    if "$LIVE/bin/memguard" --start >/dev/null 2>&1; then
        ui_print "热更新完成，守护进程已用新版本重启，无需重启手机。"
        ui_print "（规则与令牌都保留了）"
    else
        ui_print "守护进程启动失败，重启手机后会自动生效。"
        ui_print "也可以手动执行：su -c '$LIVE/bin/memguard --start'"
    fi
else
    ui_print "安装完成，重启手机后自动生效。"
fi

ui_print "WebUI 地址： http://127.0.0.1:8786"
exit 0
