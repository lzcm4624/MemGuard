#!/system/bin/sh
# MemGuard 开机启动

MODDIR=${0%/*}

# 安全开关：存在 /data/adb/memguard/disable 时不开机自启
[ -f /data/adb/memguard/disable ] && exit 0

# 等系统框架起来，pm/am 才可用
until [ "$(getprop sys.boot_completed)" = "1" ]; do
    sleep 2
done
sleep 3

"$MODDIR/bin/memguard" --stop >/dev/null 2>&1
"$MODDIR/bin/memguard" --install >/dev/null 2>&1
"$MODDIR/bin/memguard" --start >/dev/null 2>&1
