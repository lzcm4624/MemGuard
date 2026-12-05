#!/bin/bash
# 构建 MemGuard 的 WebView 壳 APK（手机端 aapt2 + javac + d8 + uber-apk-signer）
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
T=$(cd "$ROOT/../tools" && pwd)
AJAR=$T/plat/android-37.0/android.jar
AAPT2=$T/sdk/build-tools/aapt2
ZIPALIGN=$T/sdk/build-tools/zipalign
SIGNER=$T/uber-apk-signer.jar
D8JAR=$T/r8.jar

OUT=$ROOT/app/out
KS=$ROOT/self.jks
VER=$(sed -n 's/.*android:versionName="\([^"]*\)".*/\1/p' "$ROOT/app/AndroidManifest.xml")

for f in "$AJAR" "$AAPT2" "$ZIPALIGN" "$SIGNER" "$D8JAR"; do
    [ -f "$f" ] || { echo "缺少工具: $f"; exit 1; }
done

rm -rf "$OUT"
mkdir -p "$OUT/classes" "$OUT/dex" "$OUT/gen"

echo "[1/6] 生成图标"
python3 "$ROOT/scripts/gen_icon.py"

echo "[2/6] aapt2 compile"
"$AAPT2" compile --dir "$ROOT/app/res" -o "$OUT/res.zip"

echo "[3/6] aapt2 link"
"$AAPT2" link -o "$OUT/base.apk" \
    --manifest "$ROOT/app/AndroidManifest.xml" \
    -I "$AJAR" \
    --java "$OUT/gen" \
    --min-sdk-version 26 --target-sdk-version 36 \
    --auto-add-overlay "$OUT/res.zip"

echo "[4/6] javac"
find "$ROOT/app/src" "$OUT/gen" -name '*.java' > "$OUT/sources.txt"
javac -nowarn -source 8 -target 8 -encoding UTF-8 \
    -bootclasspath "$AJAR" -cp "$AJAR" \
    -d "$OUT/classes" @"$OUT/sources.txt"

echo "[5/6] d8 + 打包"
find "$OUT/classes" -name '*.class' > "$OUT/classes.txt"
java -cp "$D8JAR" com.android.tools.r8.D8 --min-api 26 --lib "$AJAR" \
    --output "$OUT/dex" @"$OUT/classes.txt"
(cd "$OUT/dex" && zip -q -j "$OUT/base.apk" classes.dex)
"$ZIPALIGN" -f -p 4 "$OUT/base.apk" "$OUT/aligned.apk"

echo "[6/6] 签名"
if [ ! -f "$KS" ]; then
    keytool -genkeypair -keystore "$KS" -alias memguard -keyalg RSA -keysize 2048 \
        -validity 10000 -storepass memguard -keypass memguard \
        -dname "CN=MemGuard, OU=Local, O=MemGuard, L=Local, ST=Local, C=CN" >/dev/null 2>&1
fi
java -jar "$SIGNER" -a "$OUT/aligned.apk" -o "$OUT/signed" --allowResign \
    --skipZipAlign --ks "$KS" --ksAlias memguard \
    --ksPass memguard --ksKeyPass memguard >/dev/null

APK=$(find "$OUT/signed" -name '*.apk' | head -1)
cp "$APK" "$OUT/MemGuard-$VER.apk"
ls -lh "$OUT/MemGuard-$VER.apk"
