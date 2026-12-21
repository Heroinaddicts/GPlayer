#!/bin/bash
set -euo pipefail

fail() { printf '%s\n' "$*" >&2; exit 1; }
sdl_source=
application_id=org.gamesprout.player
build_tools=
ninja=
keystore=
key_alias=
store_password_file=
key_password_file=
while [[ $# -gt 0 && "$1" == --* ]]; do
    [[ $# -ge 2 ]] || fail "Missing option value for $1"
    case "$1" in
        --sdl-source) sdl_source=$2 ;;
        --application-id) application_id=$2 ;;
        --build-tools) build_tools=$2 ;;
        --ninja) ninja=$2 ;;
        --keystore) keystore=$2 ;;
        --key-alias) key_alias=$2 ;;
        --store-password-file) store_password_file=$2 ;;
        --key-password-file) key_password_file=$2 ;;
        *) fail "Unknown export option $1" ;;
    esac
    shift 2
done
if [[ "${1:-}" == build ]]; then
    [[ "$sdl_source" == /* && -f "$sdl_source/CMakeLists.txt" ]] ||
        fail "Set SDLSource in UserSettings/PlayerExport.json or pass --sdl-source /absolute/path/to/SDL."
fi

platform_dir=$(cd -- "$(dirname -- "$0")" && pwd -P)
sdk=${ANDROID_SDK_ROOT:-${ANDROID_HOME:-"$HOME/Library/Android/sdk"}}
min_sdk=24
sdk_level=35
if [[ -z "$build_tools" ]]; then build_tools="$sdk/build-tools/35.0.0"; fi

[[ "$application_id" =~ ^[a-z][a-z0-9_]*(\.[a-z][a-z0-9_]*)+$ ]] ||
    fail "无效的 Android 应用标识 $application_id"

case "${1:-}" in
run)
    [[ $# -eq 2 && -f "$2" ]] || fail "缺少要运行的 APK"
    adb_tool="$sdk/platform-tools/adb"
    if [[ ! -x "$adb_tool" ]]; then
        adb_tool=$(command -v adb || true)
    fi
    [[ -n "$adb_tool" ]] || fail "缺少 Android SDK Platform Tools 的 adb"
    "$adb_tool" get-state | grep -qx device || fail "连接并授权一台 Android 设备，或启动 Android 模拟器"
    "$adb_tool" install -r "$2"
    launch=$("$adb_tool" shell am start -W -n "$application_id/org.libsdl.app.SDLActivity")
    printf '%s\n' "$launch"
    printf '%s\n' "$launch" | tr -d '\r' | grep -qx 'Status: ok' ||
        fail "Android 未能启动 GameSprout Player"
    exit
    ;;
build)
    [[ $# -eq 6 ]] || fail "Android 导出参数不完整"
    ;;
*)
    fail "Android 导出仅支持 build 和 run"
    ;;
esac

payload=$2
logic=$3
output=$4
work=$5
cmake=$6
ndk=${ANDROID_NDK_HOME:-"$sdk/ndk/28.2.13676358"}
java_home=${JAVA_HOME:-}
if [[ -z "$java_home" && -x /usr/libexec/java_home ]]; then
    java_home=$(/usr/libexec/java_home -v 17 2>/dev/null || true)
fi
[[ -x "$java_home/bin/javac" && -x "$java_home/bin/keytool" ]] ||
    fail "请配置 JDK 17 的 JAVA_HOME，Android 打包需要 javac 和 keytool"
export JAVA_HOME="$java_home"
export PATH="$JAVA_HOME/bin:$PATH"

[[ -x "$cmake" ]] || fail "缺少可执行的 CMake: $cmake"
[[ -f "$ndk/build/cmake/android.toolchain.cmake" ]] ||
    fail "缺少 Android NDK r28c，请安装它或配置 ANDROID_NDK_HOME"
android_jar="$sdk/platforms/android-$sdk_level/android.jar"
[[ -f "$android_jar" ]] || fail "缺少 Android SDK Platform $sdk_level: $android_jar"
for tool in aapt2 d8 zipalign apksigner; do
    [[ -x "$build_tools/$tool" ]] || fail "缺少 Android SDK Build Tools 35.0.0: $build_tools/$tool"
done
java_source="$sdl_source/android-project/app/src/main/java"
[[ -f "$java_source/org/libsdl/app/SDLActivity.java" ]] ||
    fail "缺少与 SDL 本地库同版本的 SDLActivity: $java_source"

cmake_options=(
    -DCMAKE_BUILD_TYPE=Release
    "-DCMAKE_TOOLCHAIN_FILE=$ndk/build/cmake/android.toolchain.cmake"
    -DANDROID_ABI=arm64-v8a
    "-DANDROID_PLATFORM=android-$min_sdk"
    -DANDROID_STL=c++_shared
    "-DGAMESPROUT_SDL_SOURCE=$sdl_source"
    "-DGAMESPROUT_GAMELOGIC_SOURCE=$logic"
    "-DGAMESPROUT_MOBILE_NATIVE_OUTPUT=$work/Native/Libraries"
)
if [[ -n "$ninja" ]]; then
    cmake_options+=("-DCMAKE_MAKE_PROGRAM=$ninja")
fi
mkdir -p "$work"
staging=$(mktemp -d "$work/apk.XXXXXX")
trap 'rm -rf -- "$staging"' EXIT
mkdir -p "$staging/assets" "$staging/classes" "$staging/lib/arm64-v8a"

"$cmake" -S "$platform_dir" -B "$work/Native" -G Ninja "${cmake_options[@]}"
targets=(GPlayer)
if [[ -n "$logic" ]]; then targets+=(GameLogic); fi
"$cmake" --build "$work/Native" --target "${targets[@]}"

native="$work/Native/Libraries"
cp "$native/libSDL3.so" "$native/libmain.so" "$staging/lib/arm64-v8a/"
if [[ -n "$logic" ]]; then cp "$native/libGameLogic.so" "$staging/lib/arm64-v8a/"; fi
clang_runtime=$(find "$ndk/toolchains/llvm/prebuilt" -path '*/sysroot/usr/lib/aarch64-linux-android/libc++_shared.so' -print -quit)
[[ -n "$clang_runtime" ]] || fail "Android NDK 没有 arm64-v8a libc++_shared.so"
cp "$clang_runtime" "$staging/lib/arm64-v8a/"

python3 "$platform_dir/../PackMobilePayload.py" "$payload" "$staging/assets/Game.gspack"
"$JAVA_HOME/bin/javac" --release 8 -classpath "$android_jar" -d "$staging/classes" "$java_source"/org/libsdl/app/*.java
"$JAVA_HOME/bin/jar" cf "$staging/classes.jar" -C "$staging/classes" .
"$build_tools/d8" --lib "$android_jar" --min-api "$min_sdk" --output "$staging" "$staging/classes.jar"
"$build_tools/aapt2" link -I "$android_jar" --manifest "$platform_dir/AndroidManifest.xml" \
    --rename-manifest-package "$application_id" --min-sdk-version "$min_sdk" --target-sdk-version "$sdk_level" \
    --version-code 1 --version-name 1.0 --no-compress -A "$staging/assets" -o "$staging/unsigned.apk"
( cd -- "$staging" && zip -q -0 -r unsigned.apk classes.dex lib )
"$build_tools/zipalign" -P 16 -f 4 "$staging/unsigned.apk" "$staging/aligned.apk"

if [[ -z "$keystore" ]]; then
    [[ -z "$store_password_file" && -z "$key_password_file" && -z "$key_alias" ]] ||
        fail "Android 自定义签名要求指定 --keystore"
    keystore="$HOME/.android/debug.keystore"
    key_alias=androiddebugkey
    mkdir -p "$(dirname -- "$keystore")"
    # The well-known Android debug key uses the standard debug password.
    store_password_file="$staging/debug-store-password"
    key_password_file="$staging/debug-key-password"
    (umask 077; printf '%s\n' android > "$store_password_file"; printf '%s\n' android > "$key_password_file")
    if [[ ! -f "$keystore" ]]; then
        "$JAVA_HOME/bin/keytool" -genkeypair -keystore "$keystore" -storepass:file "$store_password_file" \
            -keypass:file "$key_password_file" -alias "$key_alias" -keyalg RSA -keysize 2048 -validity 10000 \
            -dname 'CN=Android Debug,O=Android,C=US'
    fi
else
    [[ -f "$keystore" && -n "$key_alias" ]] || fail "请提供有效的 Android keystore 和密钥别名"
    for file in "$store_password_file" "$key_password_file"; do
        [[ "$file" == /* && -f "$file" && -r "$file" && -s "$file" ]] ||
            fail "Android 自定义签名要求两份可读的非空密码文件，请指定绝对路径"
    done
fi
"$build_tools/apksigner" sign --v4-signing-enabled false --ks "$keystore" --ks-key-alias "$key_alias" \
    --ks-pass "file:$store_password_file" --key-pass "file:$key_password_file" --out "$output" "$staging/aligned.apk"
"$build_tools/apksigner" verify "$output"
