#!/usr/bin/env bash
# Offline verification of the ColorOS 17 V2 OPlus touch HAL for the A52s.
# Never touches the device or target/.
set -uo pipefail

HERE_VERIFY="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_VERIFY="$(cd "$HERE_VERIFY/.." && pwd)"
WORK="$HERE_VERIFY/build/verify_work"
mkdir -p "$WORK"
trap 'rm -rf "$WORK"' EXIT

BIN="${1:-$HERE_VERIFY/dist/vendor/bin/hw/vendor.oplus.hardware.touch-V2-service}"
[ -f "$BIN" ] || { echo "FAIL: $BIN does not exist"; exit 1; }

fail=0
check() {
    local name="$1"; shift
    if "$@" >/dev/null 2>&1; then
        echo "PASS  $name"
    else
        echo "FAIL  $name"
        fail=1
    fi
}

echo "== artifact =="
file "$BIN"

check "ELF64 AArch64 PIE" bash -c "file '$BIN' | grep -q 'ELF 64-bit LSB pie executable, ARM aarch64'"
check "Android linker64" bash -c "file '$BIN' | grep -q '/system/bin/linker64'"

echo
echo "== dynamic dependencies (strict LL-NDK) =="
NEEDED="$(llvm-readelf -d "$BIN" 2>/dev/null | grep NEEDED | sed 's/.*\[\(.*\)\]/\1/')"
echo "$NEEDED" | sed 's/^/  /'
for lib in $NEEDED; do
    case "$lib" in
        libc.so|libdl.so|libm.so|liblog.so|libbinder_ndk.so)
            echo "PASS  $lib is LL-NDK / bionic core" ;;
        *)
            echo "FAIL  $lib is NOT allowed in a vendor LL-NDK binary"
            fail=1 ;;
    esac
done

echo
echo "== VINTF stability import =="
llvm-nm -D --undefined-only "$BIN" > "$WORK/undef.txt" 2>/dev/null
if grep -q 'AIBinder_markVintfStability' "$WORK/undef.txt"; then
    echo "PASS  AIBinder_markVintfStability imported"
else
    echo "FAIL  AIBinder_markVintfStability NOT imported"
    fail=1
fi

echo
echo "== interface identity (ColorOS 17 V2) =="
llvm-strings -n 6 "$BIN" > "$WORK/strings.txt"
if grep -qx 'vendor.oplus.hardware.touch.IOplusTouch' "$WORK/strings.txt"; then
    echo "PASS  AIDL descriptor matches IOplusTouch"
else
    echo "FAIL  IOplusTouch descriptor missing"
    fail=1
fi
if grep -qx 'ef41c5fab372bb5ad6a417f606845c87cf0e9b17' "$WORK/strings.txt"; then
    echo "PASS  ColorOS 17 V2 interface hash present"
else
    echo "FAIL  ColorOS 17 V2 interface hash missing"
    fail=1
fi
if grep -qx 'vendor.oplus.hardware.touch.IOplusTouch/default' "$WORK/strings.txt"; then
    echo "PASS  service instance IOplusTouch/default present"
else
    echo "FAIL  service instance missing"
    fail=1
fi

echo
echo "== Samsung backend strings =="
for expected in \
    '/sys/class/sec/tsp/cmd' \
    'set_fod_rect,421,2018,659,2256' \
    'aot_enable,' \
    'fod_enable,'; do
    if grep -qF "$expected" "$WORK/strings.txt"; then
        echo "PASS  present: $expected"
    else
        echo "FAIL  missing: $expected"
        fail=1
    fi
done

echo
echo "== forbidden legacy / proprietary backend strings =="
for bad in \
    /proc/gesture_function \
    /proc/gesture_state \
    /proc/touchpanel \
    /dev/hbp_core \
    /dev/hbp0 \
    /dev/hbp1 \
    /dev/input/event \
    /sys/power/wake_lock \
    libolc_vnd \
    libunwindstack \
    libtinyxml2; do
    if grep -qF "$bad" "$WORK/strings.txt"; then
        echo "FAIL  forbidden string still present: $bad"
        fail=1
    else
        echo "PASS  absent: $bad"
    fi
done

echo
echo "== ABI parity vs donor V2-ndk.so (if present) =="
DONOR_NDK="$ROOT_VERIFY/../../Decompilation/oplus-touch/oplus-touch_V1/bin/vendor.oplus.hardware.touch-V2-ndk.so"
GEN_OBJ="$(find "$HERE_VERIFY/build/obj" -name '*IOplusTouch.cpp.o' 2>/dev/null | head -n 1 || true)"

normalize_std() {
    sed -e 's/St6__ndk1/STD/g' -e 's/St3__1/STD/g'
}

if [ -f "$DONOR_NDK" ] && [ -n "$GEN_OBJ" ] && [ -f "$GEN_OBJ" ]; then
    llvm-nm -D --defined-only "$DONOR_NDK" |
        awk '$3 ~ /^_ZN4aidl.*12BpOplusTouch[0-9]/ {print $3}' |
        normalize_std | sort -u > "$WORK/donor_bp.txt"
    llvm-nm --defined-only "$GEN_OBJ" |
        awk '$3 ~ /^_ZN4aidl.*12BpOplusTouch[0-9]/ {print $3}' |
        normalize_std | sort -u > "$WORK/gen_bp.txt"
    CNT="$(wc -l < "$WORK/donor_bp.txt")"
    if [ "$CNT" -gt 0 ]; then
        if diff -u "$WORK/donor_bp.txt" "$WORK/gen_bp.txt" > "$WORK/bp_diff.txt"; then
            echo "PASS  BpOplusTouch method signatures identical to donor V2-ndk.so ($CNT/$CNT)"
        else
            echo "FAIL  BpOplusTouch symbol mismatch vs donor V2-ndk.so:"
            cat "$WORK/bp_diff.txt"
            fail=1
        fi
    else
        echo "SKIP  donor V2-ndk.so exports no BpOplusTouch symbols"
    fi
else
    echo "SKIP  donor V2-ndk.so or generated IOplusTouch.cpp.o not found"
fi

echo
echo "== VINTF manifest =="
MANIFEST="$HERE_VERIFY/dist/vendor/etc/vintf/manifest/manifest_oplus_touch_aidl.xml"
if grep -q '<version>2</version>' "$MANIFEST" 2>/dev/null &&
        grep -q '<fqname>IOplusTouch/default</fqname>' "$MANIFEST" 2>/dev/null; then
    echo "PASS  manifest declares IOplusTouch V2 default"
else
    echo "FAIL  manifest is missing IOplusTouch V2 default"
    fail=1
fi

echo
if [ "$fail" -eq 0 ]; then
    echo "ALL CHECKS PASSED"
else
    echo "SOME CHECKS FAILED"
fi
exit "$fail"
