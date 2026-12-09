#!/usr/bin/env bash
# Standalone build of the ColorOS 17 V2 OPlus touch HAL (IOplusTouch) for the
# Samsung Galaxy A52s 5G (SM7325 / aarch64-linux-android), using NDK 27 and the
# SDK build-tools 34 aidl compiler.
#
# The output is a single LL-NDK vendor daemon that talks to the Samsung
# /sys/class/sec/tsp command interface.  This script only writes under
# standalone/build and standalone/dist; it never modifies target/ or the device.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
ROM_TREE="${ROM_TREE:-$ROOT/../../../target}"
BUILD="$ROOT/standalone/build"
DIST="$ROOT/standalone/dist"
API="${API:-30}"

V2_VERSION="2"
V2_HASH="ef41c5fab372bb5ad6a417f606845c87cf0e9b17"

find_ndk() {
    local candidates=()
    [ -n "${NDK:-}" ] && candidates+=("$NDK")
    [ -n "${ANDROID_NDK_ROOT:-}" ] && candidates+=("$ANDROID_NDK_ROOT")
    [ -n "${ANDROID_NDK_HOME:-}" ] && candidates+=("$ANDROID_NDK_HOME")
    candidates+=(
        /home/spize/dev/Android/Sdk/ndk/27.0.12077973
        /home/spize/dev/Android/Sdk/ndk/28.2.13676358
        /opt/android-sdk/ndk/27.3.13750724
    )
    for c in "${candidates[@]}"; do
        [ -d "$c" ] || continue
        if [ -x "$c/toolchains/llvm/prebuilt/linux-x86_64/bin/clang++" ]; then
            echo "$c/toolchains/llvm/prebuilt/linux-x86_64"
            return 0
        fi
        if [ -x "$c/bin/clang++" ]; then
            echo "$c"
            return 0
        fi
    done
    return 1
}

find_aidl() {
    local candidates=()
    [ -n "${AIDL:-}" ] && candidates+=("$AIDL")
    candidates+=(
        /home/spize/dev/Android/Sdk/build-tools/34.0.0/aidl
        /home/spize/dev/Android/Sdk/build-tools/35.0.0/aidl
        /opt/android-sdk/build-tools/34.0.0/aidl
    )
    for c in "${candidates[@]}"; do
        [ -x "$c" ] && { echo "$c"; return 0; }
    done
    return 1
}

find_libbinder_ndk() {
    local candidates=()
    [ -n "${LIBBINDER_NDK:-}" ] && candidates+=("$LIBBINDER_NDK")
    [ -n "${BINDER_LIB:-}" ] && candidates+=("$BINDER_LIB")
    candidates+=(
        "$ROM_TREE/system/system/lib64/libbinder_ndk.so"
        "$ROM_TREE/vendor/lib64/libbinder_ndk.so"
    )
    for c in "${candidates[@]}"; do
        if [ -f "$c" ]; then
            if llvm-nm -D --defined-only "$c" 2>/dev/null |
                    grep -q 'AServiceManager_addService'; then
                echo "$c"
                return 0
            fi
        fi
    done
    return 1
}

TOOLCHAIN="$(find_ndk)" || { echo "ERROR: no NDK found (set NDK=/path/to/ndk)"; exit 1; }
AIDL_BIN="$(find_aidl)" || { echo "ERROR: no SDK aidl found (set AIDL=/path/to/aidl)"; exit 1; }
BINDER_LIB="$(find_libbinder_ndk)" || {
    echo "ERROR: no usable LL-NDK libbinder_ndk.so found (set LIBBINDER_NDK)"; exit 1; }
CXX="$TOOLCHAIN/bin/aarch64-linux-android${API}-clang++"
LLVM_STRIP="$TOOLCHAIN/bin/llvm-strip"
[ -x "$CXX" ] || { echo "ERROR: $CXX is missing"; exit 1; }
[ -x "$LLVM_STRIP" ] || { echo "ERROR: $LLVM_STRIP is missing"; exit 1; }
SYSROOT="$TOOLCHAIN/sysroot"

echo "toolchain : $TOOLCHAIN"
echo "aidl      : $AIDL_BIN"
echo "binder lib: $BINDER_LIB"
echo "api       : $API"
echo "interface : V${V2_VERSION} (${V2_HASH})"

rm -rf "$BUILD"
mkdir -p "$BUILD/obj" "$DIST/vendor/bin/hw" "$DIST/vendor/etc/init" "$DIST/vendor/etc/vintf/manifest"

echo "== generating AIDL V${V2_VERSION} stubs =="
GEN="$BUILD/aidl_gen"
mkdir -p "$GEN"
"$AIDL_BIN" \
    --lang=ndk \
    --structured \
    --stability=vintf \
    --version="$V2_VERSION" \
    --hash="$V2_HASH" \
    -I "$ROOT/aidl" \
    --header_out="$GEN" \
    -o "$GEN" \
    "$ROOT/aidl/vendor/oplus/hardware/touch/IOplusTouch.aidl" \
    "$ROOT/aidl/vendor/oplus/hardware/touch/IOplusTouchEventCallback.aidl" \
    "$ROOT/aidl/vendor/oplus/hardware/touch/OplusTouchInfo.aidl" \
    "$ROOT/aidl/vendor/oplus/hardware/touch/OplusTouchStatus.aidl"

echo "== compiling =="
COMMON_FLAGS=(
    --target=aarch64-linux-android${API}
    -std=c++20
    -fno-exceptions
    -fno-rtti
    -fPIC
    -fvisibility=hidden
    -ffunction-sections
    -fdata-sections
    -DBINDER_STABILITY_SUPPORT
    -O2
    -I"$ROOT/include"
    -I"$ROOT/src"
    -I"$ROOT/src/compat_include"
    -I"$GEN"
    --sysroot="$SYSROOT"
)
STRICT_FLAGS=(-Wall -Wextra -Werror -Wno-unused-parameter -Wno-deprecated-declarations)

OWN_SOURCES=(
    "$ROOT/src/TouchNodeBackend.cpp"
    "$ROOT/src/OplusTouchService.cpp"
)
GEN_SOURCES=()
while IFS= read -r gen; do
    GEN_SOURCES+=("$gen")
done < <(find "$GEN/vendor" -name '*.cpp' | sort)

OBJECTS=()
for src in "${OWN_SOURCES[@]}"; do
    obj="$BUILD/obj/$(echo "${src#$ROOT/}" | tr '/' '_').o"
    "$CXX" "${COMMON_FLAGS[@]}" "${STRICT_FLAGS[@]}" -c "$src" -o "$obj"
    OBJECTS+=("$obj")
done
for src in "${GEN_SOURCES[@]}"; do
    obj="$BUILD/obj/$(echo "${src#$ROOT/}" | tr '/' '_').o"
    "$CXX" "${COMMON_FLAGS[@]}" -Wno-deprecated-declarations -c "$src" -o "$obj"
    OBJECTS+=("$obj")
done

echo "== linking =="
SYSROOT_LIB="$SYSROOT/usr/lib/aarch64-linux-android"
[ -f "$SYSROOT_LIB/libc++_static.a" ] || { echo "ERROR: libc++_static.a missing"; exit 1; }

OUT="$DIST/vendor/bin/hw/vendor.oplus.hardware.touch-V2-service"
BINDER_DIR="$(dirname "$BINDER_LIB")"
"$CXX" \
    --target=aarch64-linux-android${API} \
    -fno-exceptions \
    -fno-rtti \
    -fPIC -pie \
    --sysroot="$SYSROOT" \
    -Wl,-z,relro,-z,now \
    -Wl,--gc-sections \
    -Wl,--as-needed \
    -Wl,--no-undefined \
    "${OBJECTS[@]}" \
    "$SYSROOT_LIB/libc++_static.a" \
    "$SYSROOT_LIB/libc++abi.a" \
    -L"$BINDER_DIR" -Wl,--no-as-needed -lbinder_ndk -llog -Wl,--as-needed -ldl \
    -o "$OUT"

"$LLVM_STRIP" --strip-unneeded "$OUT"

cat > "$DIST/vendor/etc/init/vendor.oplus.hardware.touch-V2-service.rc" <<'EOF'
service vendor.touch-aidl-1 /vendor/bin/hw/vendor.oplus.hardware.touch-V2-service
    class hal
    user system
    group system radio
    interface aidl vendor.oplus.hardware.touch.IOplusTouch/default
EOF

cat > "$DIST/vendor/etc/vintf/manifest/manifest_oplus_touch_aidl.xml" <<'EOF'
<manifest version="1.0" type="device">
    <hal format="aidl">
        <name>vendor.oplus.hardware.touch</name>
        <version>2</version>
        <fqname>IOplusTouch/default</fqname>
    </hal>
</manifest>
EOF

echo "== host unit tests (mock sysfs only) =="
HOST_CXX="${HOST_CXX:-clang++}"
if ! command -v "$HOST_CXX" >/dev/null 2>&1; then
    HOST_CXX="g++"
fi
"$HOST_CXX" -std=c++20 -Wall -Wextra -Werror -pthread -O2 \
    -I"$ROOT/src" \
    "$ROOT/src/TouchNodeBackend.cpp" \
    "$ROOT/standalone/tests/backend_test.cpp" \
    -o "$BUILD/backend_test_host"
"$BUILD/backend_test_host"

echo "== built =="
ls -lh "$OUT"

"$HERE/verify.sh" "$OUT"
