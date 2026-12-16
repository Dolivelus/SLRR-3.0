#!/bin/bash
# Build a signed APK, without Gradle.
#
# javac + d8 + aapt2 + apksigner, which is all Gradle would have called
# anyway. The Java side is a launcher of a few hundred lines with its UI
# built in code, so there are no resources to compile and nothing else for a
# build system to do.
#
#   ANDROID_NDK=... ANDROID_SDK_BUILD_TOOLS=... ANDROID_JAR=... ./build-apk.sh
#
# The game itself is not packaged - see README.md in this directory.
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
OUT="${OUT:-$ROOT/build-android}"
# ABIS: the native libraries to build and pack, e.g. "arm64-v8a x86_64" (x86_64: PC emulators)
ABIS="${ABIS:-${ABI:-arm64-v8a}}"
MINSDK="${MINSDK:-26}"   # 26: AAudio (the sound)
TARGETSDK="${TARGETSDK:-34}"

: "${ANDROID_NDK:?set ANDROID_NDK to your NDK directory}"
: "${ANDROID_SDK_BUILD_TOOLS:?set ANDROID_SDK_BUILD_TOOLS to a build-tools directory}"
: "${ANDROID_JAR:?set ANDROID_JAR to a platform android.jar}"

AAPT2="$ANDROID_SDK_BUILD_TOOLS/aapt2"
# The dexer. Normally the one in build-tools; set R8_JAR to override with a
# standalone r8.jar from Google's Maven. Needed when build-tools ships an R8
# that cannot dex anonymous inner classes on a modern JDK - r34's crashes
# with a NullPointerException on the null simple-name of every anonymous
# class, which is most of a UI written in listeners.
if [ -n "${R8_JAR:-}" ]; then
    D8=(java -cp "$R8_JAR" com.android.tools.r8.D8)
else
    D8=("$ANDROID_SDK_BUILD_TOOLS/d8")
fi
ZIPALIGN="$ANDROID_SDK_BUILD_TOOLS/zipalign"
APKSIGNER="$ANDROID_SDK_BUILD_TOOLS/apksigner"

for ABI in $ABIS; do
echo "== 1/5  compiling the native library for $ABI"
cmake -B "$OUT/cmake-$ABI" -S "$ROOT" \
      -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK/build/cmake/android.toolchain.cmake" \
      -DANDROID_ABI="$ABI" -DANDROID_PLATFORM="android-$MINSDK" \
      -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build "$OUT/cmake-$ABI" -j"$(nproc)"
done

echo "== 2/5  compiling the launcher"
rm -rf "$OUT/classes" "$OUT/dex"
mkdir -p "$OUT/classes" "$OUT/dex"
javac -nowarn -source 8 -target 8 -bootclasspath "$ANDROID_JAR" \
      -classpath "$ANDROID_JAR" -d "$OUT/classes" \
      $(find "$HERE/java" -name '*.java')
"${D8[@]}" --release --min-api "$MINSDK" \
      --lib "$ANDROID_JAR" --output "$OUT/dex" \
      $(find "$OUT/classes" -name '*.class')

echo "== 3/5  staging"
rm -rf "$OUT/stage"
for ABI in $ABIS; do
mkdir -p "$OUT/stage/lib/$ABI"
cp "$OUT/cmake-$ABI/libslrr_vm.so" "$OUT/stage/lib/$ABI/"
"$ANDROID_NDK"/toolchains/llvm/prebuilt/*/bin/llvm-strip "$OUT/stage/lib/$ABI/libslrr_vm.so"
done

echo "== 4/5  packaging"
# the launcher icon (android/res/mipmap-*/ic_launcher.png, tools/make_icons.py), when there is one
RES_ARGS=()
if [ -d "$HERE/res" ]; then
    rm -rf "$OUT/res.flat" && mkdir -p "$OUT/res.flat"
    "$AAPT2" compile --dir "$HERE/res" -o "$OUT/res.flat/res.zip"
    RES_ARGS=(-R "$OUT/res.flat/res.zip" --auto-add-overlay)
fi
"$AAPT2" link -o "$OUT/unsigned.apk" \
    --manifest "$HERE/AndroidManifest.xml" \
    -I "$ANDROID_JAR" "${RES_ARGS[@]}" \
    --min-sdk-version "$MINSDK" --target-sdk-version "$TARGETSDK"
# -0 so the library is STORED, not deflated: with extractNativeLibs="false"
# Android maps it straight out of the APK, which needs it uncompressed and
# page-aligned. Compressing it would save 1 MB of download and cost 3 MB of
# RAM on a device that does not have it to spare.
cp "$OUT/dex/classes.dex" "$OUT/stage/"
# The library is STORED, not deflated: with extractNativeLibs="false" Android
# maps it straight out of the APK, which needs it uncompressed and page
# aligned. The dex is compressed as usual.
( cd "$OUT/stage" && zip -q -r -X -0 "$OUT/unsigned.apk" lib \
                  && zip -q -X "$OUT/unsigned.apk" classes.dex )
"$ZIPALIGN" -p -f 4 "$OUT/unsigned.apk" "$OUT/aligned.apk"

echo "== 5/5  signing"
KS="${KEYSTORE:-$OUT/debug.keystore}"
if [ ! -f "$KS" ]; then
    keytool -genkeypair -keystore "$KS" -storepass android -keypass android \
            -alias androiddebugkey -keyalg RSA -keysize 2048 -validity 10000 \
            -dname "CN=SLRR Debug, O=slrr-vm, C=US" >/dev/null 2>&1
fi
# A release key: KEYSTORE=the .jks, KEYSTORE_PASS_FILE=a file holding its password (kept out of the
# repository, beside the key), KEY_ALIAS=its alias. Without them, the debug key made above.
KS_PASS=android; KS_ALIAS="${KEY_ALIAS:-}"
[ -n "${KEYSTORE_PASS_FILE:-}" ] && KS_PASS="$(tr -d '\r\n' < "$KEYSTORE_PASS_FILE")"
ALIAS_ARGS=(); [ -n "$KS_ALIAS" ] && ALIAS_ARGS=(--ks-key-alias "$KS_ALIAS")
"$APKSIGNER" sign --ks "$KS" --ks-pass "pass:$KS_PASS" --key-pass "pass:$KS_PASS" "${ALIAS_ARGS[@]}" \
             --out "$OUT/slrr.apk" "$OUT/aligned.apk"
rm -f "$OUT/unsigned.apk" "$OUT/aligned.apk"
"$APKSIGNER" verify --print-certs "$OUT/slrr.apk" | head -2

echo
echo "built $OUT/slrr.apk"
echo "  adb install -r $OUT/slrr.apk"
echo "  then open SLRR and point it at your game folder"
echo "  (or adb push it to /sdcard/Android/data/org.slrr.vm/files/slrr)"
