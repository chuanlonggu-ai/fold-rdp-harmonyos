#!/bin/bash
# =============================================================================
# build_opus_ohos.sh — libopus 1.5.2 OHOS 交叉编译 (上游 CMake + 鸿蒙 NDK)
#
# 用法:
#   export DEVECO_SDK_HOME="/Applications/DevEco-Studio.app/Contents/sdk"
#   ./scripts/build_opus_ohos.sh [arm64|x86_64|all]
#
# 输出:
#   libs/opus-ohos/arm64-v8a/libopus.a
#   libs/opus-ohos/x86_64/libopus.a
# =============================================================================

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PROJECT_DIR="$(dirname "$SCRIPT_DIR")"
. "$SCRIPT_DIR/resolve_ohos_sdk.sh"
OPUS_VER="1.5.2"
OPUS_SRC="$PROJECT_DIR/build/opus-src/opus-${OPUS_VER}"
BUILD_DIR="$PROJECT_DIR/build/opus-ohos"
INSTALL_DIR="$PROJECT_DIR/libs/opus-ohos"
OPUS_TARBALL="opus-${OPUS_VER}.tar.gz"
OPUS_ARCHIVE="$(dirname "$OPUS_SRC")/$OPUS_TARBALL"
OPUS_SHA256="65c1d2f78b9f2fb20082c38cbe47c951ad5839345876e46941612ee87f9a7ce1"

# OHOS SDK
OHOS_SDK="$(resolve_ohos_sdk)"
OHOS_NATIVE="$(ohos_native_root "$OHOS_SDK")"
OHOS_LLVM="$OHOS_NATIVE/llvm/bin"

if ! find_ohos_tool "$OHOS_LLVM" clang >/dev/null 2>&1; then
    echo "ERROR: OHOS LLVM not found at $OHOS_LLVM"
    echo "Set DEVECO_SDK_HOME to your DevEco Studio SDK path."
    exit 1
fi

# ---- 下载 libopus ----
if [ ! -d "$OPUS_SRC" ]; then
    mkdir -p "$(dirname "$OPUS_SRC")"
    if [ ! -f "$OPUS_ARCHIVE" ]; then
        echo "=== Downloading libopus ${OPUS_VER} ==="
        OPUS_URL="https://downloads.xiph.org/releases/opus/${OPUS_TARBALL}"
        curl --fail --location --output "$OPUS_ARCHIVE" "$OPUS_URL"
    fi
    ACTUAL_SHA256="$(sha256_file "$OPUS_ARCHIVE")"
    if [ "$ACTUAL_SHA256" != "$OPUS_SHA256" ]; then
        echo "ERROR: unexpected libopus archive checksum: $ACTUAL_SHA256"
        echo "Expected: $OPUS_SHA256"
        exit 1
    fi
    tar xzf "$OPUS_ARCHIVE" -C "$(dirname "$OPUS_SRC")"
    echo "=== libopus source ready ==="
fi

# Build the upstream source lists with the OHOS compiler, sysroot and CPU flags.
build_opus() {
    local abi="$1"
    local workdir="$BUILD_DIR/cmake/$abi"
    local output="$INSTALL_DIR/$abi"
    local tools_dir="$OHOS_NATIVE/build-tools/cmake/bin"
    local cmake ninja
    cmake="$(find_ohos_tool "$tools_dir" cmake)"
    ninja="$(find_ohos_tool "$tools_dir" ninja)"
    # Opus 1.5.2 fixed-point CMake selects a 32-bit ARM assembly routine on
    # AArch64. Use its portable fixed-point implementation for this ABI.
    local disable_intrinsics=OFF
    if [ "$abi" = arm64-v8a ]; then disable_intrinsics=ON; fi
    "$cmake" -S "$OPUS_SRC" -B "$workdir" -G Ninja \
        "-DCMAKE_TOOLCHAIN_FILE=$OHOS_NATIVE/build/cmake/ohos.toolchain.cmake" \
        "-DCMAKE_MAKE_PROGRAM=$ninja" "-DOHOS_ARCH=$abi" \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
        -DOPUS_FIXED_POINT=ON "-DOPUS_DISABLE_INTRINSICS=$disable_intrinsics" -DOPUS_BUILD_SHARED_LIBRARY=OFF \
        -DOPUS_BUILD_PROGRAMS=OFF -DOPUS_BUILD_TESTING=OFF
    "$cmake" --build "$workdir" --target opus
    mkdir -p "$output"
    cp "$workdir/libopus.a" "$output/libopus.a.new"
    mv "$output/libopus.a.new" "$output/libopus.a"
}

case "${1:-all}" in
    arm64|arm64-v8a) build_opus arm64-v8a ;;
    x86_64) build_opus x86_64 ;;
    all)
        build_opus arm64-v8a
        build_opus x86_64
        ;;
    *) echo "Usage: $0 [arm64-v8a|x86_64|all]" >&2; exit 1 ;;
esac
