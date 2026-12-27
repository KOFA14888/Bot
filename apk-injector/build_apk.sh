#!/usr/bin/env bash
# Builds apk-injector/dist/loader.apk without Gradle: aapt2 + javac + d8 + apksigner.
#
# Requirements: JDK 11+ (javac, keytool), Android SDK build-tools (aapt2, d8, apksigner) and a platform android.jar.
#   ANDROID_HOME / ANDROID_SDK_ROOT must point at the SDK; ANDROID_JAR can override the platform jar.
#
# The payload (native/build/libstandoff.so) is copied into assets/payload.so; without it the app refuses to deploy,
# so the script fails early instead of shipping a useless APK.
set -euo pipefail
cd "$(dirname "$0")"
ROOT="$(cd .. && pwd)"
SDK="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-}}"
[ -n "$SDK" ] || { echo "ANDROID_HOME/ANDROID_SDK_ROOT не задан"; exit 2; }

BT="$(ls -d "$SDK"/build-tools/* 2>/dev/null | sort -V | tail -n 1)"
[ -n "$BT" ] || { echo "не найден build-tools в $SDK"; exit 2; }
AAPT2="$BT/aapt2"; D8="$BT/d8"; APKSIGNER="$BT/apksigner"
ANDROID_JAR="${ANDROID_JAR:-$(ls "$SDK"/platforms/*/android.jar 2>/dev/null | sort -V | tail -n 1)}"
[ -f "$ANDROID_JAR" ] || { echo "не найден android.jar (поставь platform в SDK)"; exit 2; }
for t in "$AAPT2" "$D8" "$APKSIGNER"; do [ -x "$t" ] || { echo "нет инструмента: $t"; exit 2; }; done

PAYLOAD="${PAYLOAD:-$ROOT/native/build/libstandoff.so}"
[ -f "$PAYLOAD" ] || { echo "нет payload: $PAYLOAD (сначала собери native/build.py)"; exit 2; }

rm -rf build && mkdir -p build/assets build/classes build/dex dist
cp -f "$PAYLOAD" build/assets/payload.so
echo "payload: $(stat -c %s build/assets/payload.so) байт"

echo "== aapt2 link"
"$AAPT2" link -o build/base.apk -I "$ANDROID_JAR" --manifest AndroidManifest.xml \
    -A build/assets --min-sdk-version 26 --target-sdk-version 34 --version-code 1 --version-name 1.0

echo "== javac"
mkdir -p build/gen
find src -name '*.java' > build/sources.txt
javac --release 11 -classpath "$ANDROID_JAR" -d build/classes @build/sources.txt

echo "== d8"
find build/classes -name '*.class' > build/classes.txt
"$D8" --lib "$ANDROID_JAR" --min-api 26 --output build/dex @build/classes.txt
cp -f build/dex/classes.dex build/classes.dex
(cd build && zip -q base.apk classes.dex)

KS="dist/debug.keystore"
if [ ! -f "$KS" ]; then
  keytool -genkeypair -keystore "$KS" -storepass android -keypass android -alias androiddbg \
      -keyalg RSA -keysize 2048 -validity 10000 -dname "CN=Android Debug,O=Android,C=US" >/dev/null
fi
echo "== apksigner"
"$APKSIGNER" sign --ks "$KS" --ks-pass pass:android --key-pass pass:android --out dist/loader.apk build/base.apk
"$APKSIGNER" verify --print-certs dist/loader.apk | head -4
echo "OK: $(pwd)/dist/loader.apk ($(stat -c %s dist/loader.apk) байт)"
