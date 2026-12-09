#!/usr/bin/env bash
# Offline verification of the built Rpmh V1 service binary.
# Checks: ELF/PIE, LL-NDK-only deps, VINTF stability import, interface
# descriptor/hash/instance strings, backend node strings, forbidden legacy
# strings, BpRpmh ABI parity vs the donor V1-ndk.so, manifest shape.
#
# BpRpmh symbols are compared 1:1 against the donor V1-ndk.so exports.
#
set -uo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
BIN="${1:-$HERE/dist/vendor/bin/hw/vendor.oplus.hardware.rpmh-V1-service}"
GEN_OBJ_DIR="$HERE/build/obj"
DONOR_SO="$ROOT/../../Decompilation/oplus-rpmh/oplus-rpmh_V1/bin/vendor.oplus.hardware.rpmh-V1-ndk.so"
MANIFEST="$HERE/dist/vendor/etc/vintf/manifest/manifest_rpmh_aidl.xml"
OBJDUMP=""
for c in /home/spize/dev/Android/Sdk/ndk/27.0.12077973/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-nm \
         /home/spize/dev/Android/Sdk/ndk/28.2.13676358/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-nm; do
    [ -x "$c" ] && { OBJDUMP="$c"; break; }
done
[ -z "$OBJDUMP" ] && OBJDUMP="$(command -v llvm-nm || true)"

fail=0
check() { # check <description> <condition...>
    local desc="$1"; shift
    if "$@"; then echo "PASS  $desc"; else echo "FAIL  $desc"; fail=1; fi
}

echo "== artifact =="
ls -l "$BIN"
file "$BIN"
check "ELF64 AArch64 PIE" bash -c "file '$BIN' | grep -q 'ELF 64-bit LSB pie executable, ARM aarch64'"
check "Android linker64" bash -c "file '$BIN' | grep -q '/system/bin/linker64'"

echo "== dynamic dependencies (strict LL-NDK) =="
READELF="$(dirname "$OBJDUMP")/llvm-readelf"
[ -x "$READELF" ] || READELF="$(command -v llvm-readelf || true)"
NEEDED=""
if [ -n "$READELF" ] && [ -x "$READELF" ]; then
    NEEDED="$("$READELF" -d "$BIN" 2>/dev/null | awk '/NEEDED/ {gsub(/[\[\]]/,"",$NF); print $NF}')"
fi
echo "$NEEDED"
ALLOWED=" libc.so libdl.so libm.so liblog.so libbinder_ndk.so "
for lib in $NEEDED; do
    case "$ALLOWED" in
        *" $lib "*) check "$lib is LL-NDK / bionic core" true ;;
        *) check "$lib is LL-NDK / bionic core" false ;;
    esac
done
check "no libc++/.so surprises" bash -c "[ -n '$NEEDED' ] && ! echo '$NEEDED' | grep -qE 'libc\+\+|libguard|libbase'"

echo "== VINTF stability import =="
if [ -n "$OBJDUMP" ]; then
    check "AIBinder_markVintfStability imported" \
        bash -c "'$OBJDUMP' -D -u '$BIN' 2>/dev/null | grep -qE '^ *U AIBinder_markVintfStability(@.*)?\$'"
else
    echo "SKIP  llvm-nm not found"
fi

echo "== interface identity (ColorOS 17 V1) =="
check "AIDL descriptor matches IRpmh" \
    bash -c "strings '$BIN' | grep -qx 'vendor.oplus.hardware.rpmh.IRpmh'"
check "ColorOS 17 V1 interface hash present" \
    bash -c "strings '$BIN' | grep -qx 'acf5f9a3960fb9a2f76f86947dff5ca9e0c86e05'"
check "service instance IRpmh/default present" \
    bash -c "strings '$BIN' | grep -qx 'vendor.oplus.hardware.rpmh.IRpmh/default'"

echo "== service backend strings =="
for s in \
    "/sys/power/rpmh_stats/master_stats" \
    "vendor.oplus.rpmh.support" \
    "/proc/sysrq-trigger" \
    "not support rpm service"; do
    check "present: $s" bash -c "strings '$BIN' | grep -qF '$s'"
done

echo "== forbidden legacy / proprietary backend strings =="
for s in \
    "/sys/module/qcom_stats" \
    "/sys/power/soc_sleep/stats" \
    "/sys/power/system_sleep/stats" \
    "oplus_rpmh_master_stats" \
    "CONNINFRA" \
    "/sys/class/oplus_chg" \
    "/proc/charger"; do
    check "absent: $s" bash -c "! strings '$BIN' | grep -qF '$s'"
done

echo "== BpRpmh ABI parity vs donor V1-ndk.so =="
if [ -n "$OBJDUMP" ] && [ -f "$DONOR_SO" ] && [ -d "$GEN_OBJ_DIR" ]; then
    WORK="$(mktemp -d)"
    # Donor: defined dynamic symbols of BpRpmh.
    "$OBJDUMP" -D --defined-only "$DONOR_SO" 2>/dev/null \
        | awk '$3 ~ /^_ZN4aidl.*BpRpmh[0-9]/ {print $3}' \
        | sed -e 's/St6__ndk1\|St3__1/STD/g' \
        | sort -u > "$WORK/donor_bp.txt"
    # Ours: symbols from all generated objects (Bp TU is one of them).
    : > "$WORK/gen_bp.txt"
    for o in "$GEN_OBJ_DIR"/*.o; do
        [ -f "$o" ] || continue
        "$OBJDUMP" "$o" 2>/dev/null \
            | awk '$3 ~ /^_ZN4aidl.*BpRpmh[0-9]/ {print $3}' \
            >> "$WORK/gen_bp.txt"
    done
    sed -i -e 's/St6__ndk1\|St3__1/STD/g' "$WORK/gen_bp.txt"
    sort -u -o "$WORK/gen_bp.txt" "$WORK/gen_bp.txt"
    CNT="$(wc -l < "$WORK/donor_bp.txt")"
    if [ "$CNT" -gt 0 ]; then
        if diff -u "$WORK/donor_bp.txt" "$WORK/gen_bp.txt" > "$WORK/bp_diff.txt"; then
            echo "PASS  BpRpmh method signatures identical to donor V1-ndk.so ($CNT/$CNT)"
        else
            echo "FAIL  BpRpmh symbol mismatch vs donor V1-ndk.so:"
            cat "$WORK/bp_diff.txt"
            fail=1
        fi
    else
        echo "SKIP  donor V1-ndk.so exports no BpRpmh symbols"
    fi
    rm -rf "$WORK"
else
    echo "SKIP  donor .so or generated objects unavailable"
fi

echo "== vintf manifest (donor shape: no <version> element) =="
check "manifest declares rpmh AIDL hal" \
    bash -c "grep -q '<name>vendor.oplus.hardware.rpmh</name>' '$MANIFEST' && grep -q '<fqname>IRpmh/default</fqname>' '$MANIFEST'"
check "manifest has no <version> element (donor-exact)" \
    bash -c "! grep -q '<version>1</version>' '$MANIFEST'"

echo
if [ "$fail" -eq 0 ]; then
    echo "ALL CHECKS PASSED"
else
    echo "SOME CHECKS FAILED"
fi
exit "$fail"
