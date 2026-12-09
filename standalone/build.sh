#!/usr/bin/env bash
# Standalone build for the OPlus Rpmh V1 HAL (A52s adaptation).
#
# Produces an arm64 vendor binary:
#   vendor.oplus.hardware.rpmh-V1-service
# plus its init .rc and VINTF manifest (donor-exact: no <version> element,
# matching ace-6 manifest_rpmh_aidl.xml).
#
# Toolchain: Android NDK 27 + SDK build-tools 34 aidl (the pair the ROM uses).
# Links only against LL-NDK libraries (libbinder_ndk.so from the vendor image,
# liblog/libdl/libc) with a static libc++.
#
# No ScopedFileDescriptor or fd-bearing types in this interface.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
ROM_TREE="$(cd "$ROOT/../../../target" && pwd)"
BUILD="$HERE/build"
DIST="$HERE/dist"
API=30
V1_VERSION=1
V1_HASH=acf5f9a3960fb9a2f76f86947dff5ca9e0c86e05

find_ndk() {
    local c
    for c in "${NDK:-}" "${ANDROID_NDK_ROOT:-}" "${ANDROID_NDK_HOME:-}" \
             /home/spize/dev/Android/Sdk/ndk/27.0.12077973 \
             /home/spize/dev/Android/Sdk/ndk/28.2.13676358 \
             /opt/android-sdk/ndk/27.3.13750724; do
        [ -n "$c" ] || continue
        if [ -x "$c/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android${API}-clang++" ]; then
            echo "$c/toolchains/llvm/prebuilt/linux-x86_64"; return 0
        fi
        if [ -x "$c/bin/aarch64-linux-android${API}-clang++" ]; then
            echo "$c"; return 0
        fi
    done
    return 1
}

find_aidl() {
    local c
    for c in "${AIDL:-}" \
             /home/spize/dev/Android/Sdk/build-tools/34.0.0/aidl \
             /home/spize/dev/Android/Sdk/build-tools/35.0.0/aidl \
             /opt/android-sdk/build-tools/34.0.0/aidl; do
        [ -n "$c" ] || continue
        [ -x "$c" ] && { echo "$c"; return 0; }
    done
    return 1
}

find_libbinder_ndk() {
    local c
    for c in "${LIBBINDER_NDK:-}" "${BINDER_LIB:-}" \
             "$ROM_TREE/system/system/lib64/libbinder_ndk.so" \
             "$ROM_TREE/vendor/lib64/libbinder_ndk.so"; do
        [ -n "$c" ] || continue
        [ -f "$c" ] || continue
        if "$TOOLCHAIN/bin/llvm-nm" -D --defined-only "$c" 2>/dev/null | grep -q AServiceManager_addService; then
            echo "$c"; return 0
        fi
    done
    return 1
}

TOOLCHAIN="$(find_ndk)" || { echo "ERROR: NDK 27 toolchain not found (set NDK=...)"; exit 1; }
AIDL_BIN="$(find_aidl)" || { echo "ERROR: SDK aidl 34 not found (set AIDL=...)"; exit 1; }
LIBBINDER_NDK_PATH="$(find_libbinder_ndk)" || { echo "ERROR: LL-NDK libbinder_ndk.so not found"; exit 1; }

CXX="$TOOLCHAIN/bin/aarch64-linux-android${API}-clang++"
LLVM_STRIP="$TOOLCHAIN/bin/llvm-strip"
SYSROOT="$TOOLCHAIN/sysroot"
GEN="$BUILD/aidl_gen"
OBJ="$BUILD/obj"
OUTDIR="$DIST/vendor/bin/hw"
BINARY="vendor.oplus.hardware.rpmh-V1-service"

echo "toolchain : $TOOLCHAIN"
echo "aidl      : $AIDL_BIN"
echo "binder lib: $LIBBINDER_NDK_PATH"
echo "api       : $API"
echo "interface : V1 ($V1_HASH)"

rm -rf "$BUILD" "$DIST"
mkdir -p "$GEN" "$OBJ" "$OUTDIR" "$DIST/vendor/etc/init" "$DIST/vendor/etc/vintf/manifest"

echo "== generating AIDL V1 stubs =="
"$AIDL_BIN" --lang=ndk --structured --stability=vintf \
    --version="$V1_VERSION" --hash="$V1_HASH" \
    -I "$ROOT/aidl" \
    --header_out="$GEN" \
    -o "$GEN" \
    "$ROOT/aidl/vendor/oplus/hardware/rpmh/IRpmh.aidl" \
    "$ROOT/aidl/vendor/oplus/hardware/rpmh/PowerStateSubsystemSleepState.aidl" \
    "$ROOT/aidl/vendor/oplus/hardware/rpmh/Result.aidl"

COMMON_FLAGS=(
    --target=aarch64-linux-android${API}
    -std=c++20 -fno-exceptions -fno-rtti -fPIC -fvisibility=hidden
    -ffunction-sections -fdata-sections -DBINDER_STABILITY_SUPPORT -O2
    -I"$ROOT/include" -I"$ROOT/src" -I"$ROOT/src/compat_include" -I"$GEN"
    --sysroot="$SYSROOT"
)
STRICT_FLAGS=(-Wall -Wextra -Werror -Wno-unused-parameter -Wno-deprecated-declarations)

echo "== compiling =="
OWN_SOURCES=(
    "$ROOT/src/RpmhBackend.cpp"
    "$ROOT/src/RpmhService.cpp"
)
i=0
OBJS=()
for src in "${OWN_SOURCES[@]}"; do
    obj="$OBJ/own_$i.o"; i=$((i+1))
    "$CXX" "${COMMON_FLAGS[@]}" "${STRICT_FLAGS[@]}" -c "$src" -o "$obj"
    OBJS+=("$obj")
done

i=0
while IFS= read -r src; do
    obj="$OBJ/gen_$i.o"; i=$((i+1))
    "$CXX" "${COMMON_FLAGS[@]}" -Wno-deprecated-declarations -c "$src" -o "$obj"
    OBJS+=("$obj")
done < <(find "$GEN" -name '*.cpp' | sort)

echo "== linking =="
BINDER_DIR="$(dirname "$LIBBINDER_NDK_PATH")"
"$CXX" "${COMMON_FLAGS[@]}" -fPIC -pie \
    -Wl,-z,relro,-z,now -Wl,--gc-sections -Wl,--as-needed -Wl,--no-undefined \
    "${OBJS[@]}" \
    "$SYSROOT/usr/lib/aarch64-linux-android/libc++_static.a" \
    "$SYSROOT/usr/lib/aarch64-linux-android/libc++abi.a" \
    -L"$BINDER_DIR" -Wl,--no-as-needed -lbinder_ndk -llog -Wl,--as-needed -ldl \
    -o "$OUTDIR/$BINARY"
"$LLVM_STRIP" --strip-unneeded "$OUTDIR/$BINARY"

echo "== emitting init rc + vintf manifest =="
cat > "$DIST/vendor/etc/init/vendor.oplus.hardware.rpmh-V1-service.rc" <<'EOF'
service vendor.rpmh-aidl-1 /vendor/bin/hw/vendor.oplus.hardware.rpmh-V1-service
    class hal
    user system
    group system root
    interface aidl vendor.oplus.hardware.rpmh.IRpmh/default
EOF
# Donor-exact manifest (ace-6 manifest_rpmh_aidl.xml): no <version> element.
cat > "$DIST/vendor/etc/vintf/manifest/manifest_rpmh_aidl.xml" <<'EOF'
<manifest version="1.0" type="device"><hal format="aidl"><name>vendor.oplus.hardware.rpmh</name><fqname>IRpmh/default</fqname></hal></manifest>
EOF

echo "== host unit tests (mock nodes only) =="
# NOTE: bare NDK clang++ (no --target) falls back to host libstdc++ headers,
# which is broken with gcc16 libstdc++ (__normal_iterator incomplete). Prefer
# a self-consistent host g++/clang++, and give the NDK clang++ an explicit
# x86_64 target + libc++ so it never touches host headers.
HOST_CC=""
HOST_FLAGS=""
if command -v g++ >/dev/null 2>&1; then
    HOST_CC="$(command -v g++)"
elif command -v clang++ >/dev/null 2>&1; then
    HOST_CC="$(command -v clang++)"
elif [ -x "$TOOLCHAIN/bin/clang++" ]; then
    HOST_CC="$TOOLCHAIN/bin/clang++"
    HOST_FLAGS="--target=x86_64-linux-gnu -stdlib=libc++ --sysroot=$SYSROOT"
fi
HOST_BIN="$BUILD/rpmh_test_host"
if [ -n "$HOST_CC" ]; then
    # shellcheck disable=SC2086
    "$HOST_CC" $HOST_FLAGS -std=c++20 -Wall -Wextra -Werror -pthread -O2 \
            -I"$ROOT/src" \
            "$ROOT/src/RpmhBackend.cpp" \
            "$ROOT/standalone/tests/rpmh_test.cpp" \
            -o "$HOST_BIN"
    "$HOST_BIN"
else
    echo "SKIP  no host compiler found"
fi

echo "== verifying artifact =="
"$HERE/verify.sh" "$OUTDIR/$BINARY"

echo "OK: $OUTDIR/$BINARY"
