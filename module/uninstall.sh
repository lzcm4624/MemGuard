#!/system/bin/sh
# 卸载时停掉守护进程，保留 /data/adb/memguard 里的规则与日志
MODDIR="${MODPATH:-${0%/*}}"
if [ -x "$MODDIR/bin/memguard" ]; then
    "$MODDIR/bin/memguard" --stop >/dev/null 2>&1
fi
exit 0
