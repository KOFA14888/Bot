#!/system/bin/sh
PKG=com.axlebolt.standoff2
echo "== dumpsys"
dumpsys package $PKG | grep -E "versionName|versionCode|codePath|resourcePath|legacyNativeLibraryDir|primaryCpuAbi|pkgFlags|extractNativeLibs" | head -12
P=$(pm path $PKG | sed 's/package://' | tr -d '\r')
echo "== path: $P"
DIR=$(dirname "$P")
echo "== ls $DIR"
ls -laZ "$DIR" | head -20
echo "== ls lib/arm64"
ls -laZ "$DIR/lib/arm64" 2>/dev/null | head -30
echo "== process"
ps -A | grep -i standoff
