#!/bin/sh
# 打包 Magisk / KernelSU / APatch 模块 zip
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
VER=$(sed -n 's/^version=//p' "$ROOT/module/module.prop")
OUT="$ROOT/out"
STAGE="$OUT/stage"

if [ ! -f "$ROOT/build/memguard" ]; then
    echo "先编译：cmake -S . -B build && cmake --build build -j4" >&2
    exit 1
fi

rm -rf "$STAGE"
mkdir -p "$STAGE/bin" "$STAGE/webroot" "$STAGE/META-INF/com/google/android"

cp "$ROOT/build/memguard" "$STAGE/bin/memguard"
chmod 755 "$STAGE/bin/memguard"

cp "$ROOT/module/module.prop" "$STAGE/"
chmod 644 "$STAGE/module.prop"

cp "$ROOT/module/customize.sh" "$STAGE/"
cp "$ROOT/module/service.sh" "$STAGE/"
cp "$ROOT/module/uninstall.sh" "$STAGE/"
chmod 755 "$STAGE/customize.sh" "$STAGE/service.sh" "$STAGE/uninstall.sh"

cp "$ROOT/webroot/index.html" "$STAGE/webroot/index.html"
chmod 644 "$STAGE/webroot/index.html"

cp "$ROOT/README.md" "$STAGE/README.md" 2>/dev/null || true
cp "$ROOT/CHANGELOG.md" "$STAGE/CHANGELOG.md" 2>/dev/null || true
cp "$ROOT/TESTING.md" "$STAGE/TESTING.md" 2>/dev/null || true
chmod 644 "$STAGE"/*.md 2>/dev/null || true

printf '#MAGISK\n' > "$STAGE/META-INF/com/google/android/updater-script"
cp "$ROOT/module/update-binary" "$STAGE/META-INF/com/google/android/update-binary"
chmod 755 "$STAGE/META-INF/com/google/android/update-binary"

cd "$STAGE"
rm -f "$OUT/MemGuard-$VER.zip"
zip -qr9 "$OUT/MemGuard-$VER.zip" .
echo "$OUT/MemGuard-$VER.zip"
ls -lh "$OUT/MemGuard-$VER.zip"
