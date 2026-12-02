#!/bin/bash
# =============================================================================
# build_openssl_ohos.sh — OpenSSL 3.5.9 OHOS 静态库交叉编译脚本
#
# 在 macOS 或 Linux 上运行，需要 OHOS SDK (DevEco Studio) 与 perl/make。
#
# 输出完整公开头文件、双架构静态库、命令行程序与开发元数据。
#   libs/openssl/install/<abi>/lib/libcrypto.a
#   libs/openssl/install/<abi>/lib/libssl.a
#   libs/openssl/install/<abi>/include/openssl/*.h
#
# 用法:
#   ./scripts/build_openssl_ohos.sh [arm64-v8a|x86_64|all]
#
# The static build retains DES for FreeRDP compatibility with legacy servers.
# Define OPENSSL_SOURCE_ARCHIVE to use an existing verified release archive.
# Define OPENSSL_INSTALL_ROOT to stage output outside the checkout.
# =============================================================================

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PROJECT_DIR="$(dirname "$SCRIPT_DIR")"
OPENSSL_VERSION="3.5.9"
OPENSSL_SHA256="603f5602e2eef00d77fbd429d34dcd5822bb301757a1bc9cdb24c670f1eb859a"
OPENSSL_URL="https://github.com/openssl/openssl/releases/download/openssl-${OPENSSL_VERSION}/openssl-${OPENSSL_VERSION}.tar.gz"
# OpenSSL 3.5.9 的发布日，让 "built on" 字符串可复现。
SOURCE_DATE_EPOCH=1790640000
INSTALL_ROOT="${OPENSSL_INSTALL_ROOT:-$PROJECT_DIR/libs/openssl/install}"
OPTIONS=(
    no-shared no-asm no-tests
    no-aria no-bf no-blake2 no-camellia no-cast no-chacha no-cmac
    no-dh no-dsa no-dso no-ec2m no-engine no-idea no-md4 no-mdc2 no-ocb
    no-rc2 no-rc4 no-rmd160 no-scrypt no-seed no-siphash no-siv
    no-sm2 no-sm3 no-sm4 no-whirlpool no-argon2
)

. "$SCRIPT_DIR/resolve_ohos_sdk.sh"
OHOS_NATIVE_HOME="$(ohos_native_root "$(resolve_ohos_sdk)")"
export OHOS_NATIVE_HOME
for tool in clang llvm-ar llvm-ranlib llvm-strings llvm-strip; do
    if [ ! -x "$OHOS_NATIVE_HOME/llvm/bin/$tool" ]; then
        echo "ERROR: missing $OHOS_NATIVE_HOME/llvm/bin/$tool"
        exit 1
    fi
done

WORK_DIR="$(mktemp -d "${TMPDIR:-/tmp}/remotedesk-openssl-ohos.XXXXXX")"
echo "OpenSSL build directory: $WORK_DIR"

# The archive embeds the compiler command; wrappers keep the SDK path out of it.
mkdir -p "$WORK_DIR/bin"
for pair in "ohos-clang:aarch64-linux-ohos" "ohos-clang-x86_64:x86_64-linux-ohos"; do
    name="${pair%%:*}"; triple="${pair#*:}"
    cat > "$WORK_DIR/bin/$name" <<EOF
#!/bin/sh
exec "\$OHOS_NATIVE_HOME/llvm/bin/clang" --target=$triple --sysroot="\$OHOS_NATIVE_HOME/sysroot" "\$@"
EOF
    chmod +x "$WORK_DIR/bin/$name"
done

ARCHIVE="$WORK_DIR/openssl-${OPENSSL_VERSION}.tar.gz"
echo "Verifying OpenSSL ${OPENSSL_VERSION}"
if [ -n "${OPENSSL_SOURCE_ARCHIVE:-}" ]; then
    ARCHIVE="$OPENSSL_SOURCE_ARCHIVE"
else
    curl --retry 3 -fsSL -o "$ARCHIVE" "$OPENSSL_URL"
fi
ACTUAL_SHA256="$(shasum -a 256 "$ARCHIVE" | awk '{print $1}')"
if [ "$ACTUAL_SHA256" != "$OPENSSL_SHA256" ]; then
    echo "ERROR: OpenSSL archive hash mismatch: $ACTUAL_SHA256"
    exit 1
fi
tar -xzf "$ARCHIVE" -C "$WORK_DIR"
SRC="$WORK_DIR/openssl-${OPENSSL_VERSION}"

build_abi() {
    local abi="$1" target cc build stage prefix
    case "$abi" in
        arm64-v8a) target=linux-aarch64; cc=ohos-clang; build=build-arm64 ;;
        x86_64) target=linux-x86_64; cc=ohos-clang-x86_64; build=build-x86_64 ;;
        *) echo "ERROR: unknown ABI $abi"; exit 1 ;;
    esac
    stage="$WORK_DIR/stage/$abi"
    prefix="/opt/remotedesk-openssl/$abi"
    echo "Building OpenSSL ${OPENSSL_VERSION} for $abi"
    # Out-of-tree build inside the source tree, as the original archives were
    # built: generated headers then name their templates relative to "..".
    mkdir "$SRC/$build"
    (
        cd "$SRC/$build"
        export PATH="$WORK_DIR/bin:/usr/bin:/bin:/usr/sbin:/sbin"
        export CC="$cc" AR="$OHOS_NATIVE_HOME/llvm/bin/llvm-ar" RANLIB="$OHOS_NATIVE_HOME/llvm/bin/llvm-ranlib"
        export SOURCE_DATE_EPOCH
        perl ../Configure "$target" "--prefix=$prefix" "--libdir=lib" \
            "--openssldir=/opt/remotedesk-openssl/$abi/ssl" "${OPTIONS[@]}" > configure.log 2>&1
        make -j"$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)" build_libs apps/openssl tools/c_rehash > build.log 2>&1
        make install_dev "DESTDIR=$stage" > install.log 2>&1
    )

    local archive
    for archive in "$SRC/$build/libcrypto.a" "$SRC/$build/libssl.a"; do
        # Strings go to a file first: with pipefail, grep -q closing the pipe
        # early would turn a found leak into a SIGPIPE "no match".
        "$OHOS_NATIVE_HOME/llvm/bin/llvm-strings" -a "$archive" > "$WORK_DIR/strings.txt"
        if grep -e "$WORK_DIR" -e "$PROJECT_DIR" -e '/Users/' -e '/home/' -e '\\Users\\' \
            "$WORK_DIR/strings.txt" > /dev/null; then
            echo "ERROR: $(basename "$archive") embeds a local path"
            exit 1
        fi
    done
}

install_abi() {
    local abi="$1" build="$2" pc cmake source="$WORK_DIR/stage/$1/opt/remotedesk-openssl/$1"
    mkdir -p "$INSTALL_ROOT/$abi/bin" "$INSTALL_ROOT/$abi/lib" "$INSTALL_ROOT/$abi/include/openssl"
    cp "$source/lib/libcrypto.a" "$source/lib/libssl.a" "$INSTALL_ROOT/$abi/lib/"
    cp -R "$source/lib/cmake" "$source/lib/pkgconfig" "$INSTALL_ROOT/$abi/lib/"
    for cmake in "$source/lib/cmake/OpenSSL/"*.cmake; do
        sed 's/[[:blank:]]*$//' "$cmake" > "$INSTALL_ROOT/$abi/lib/cmake/OpenSSL/$(basename "$cmake")"
    done
    for pc in "$source/lib/pkgconfig/"*.pc; do
        sed -e 's|^prefix=.*|prefix=${pcfiledir}/../..|' -e 's/[[:blank:]]*$//' "$pc" > "$INSTALL_ROOT/$abi/lib/pkgconfig/$(basename "$pc")"
    done
    cp "$source/include/openssl/"*.h "$INSTALL_ROOT/$abi/include/openssl/"
    "$OHOS_NATIVE_HOME/llvm/bin/llvm-strip" --strip-debug -o "$INSTALL_ROOT/$abi/bin/openssl" "$SRC/$build/apps/openssl"
    cp "$SRC/$build/tools/c_rehash" "$INSTALL_ROOT/$abi/bin/c_rehash"
    # Keep both historical include layouts available for existing consumers.
    if [ "$abi" = arm64-v8a ]; then
        mkdir -p "$INSTALL_ROOT/include/openssl"
        cp "$source/include/openssl/"*.h "$INSTALL_ROOT/include/openssl/"
        cp "$source/include/openssl/"*.h "$INSTALL_ROOT/include/"
    fi
    echo "Installed $abi"
}

case "${1:-all}" in
    arm64-v8a|arm64) build_abi arm64-v8a; install_abi arm64-v8a build-arm64 ;;
    x86_64) build_abi x86_64; install_abi x86_64 build-x86_64 ;;
    all)
        build_abi arm64-v8a
        build_abi x86_64
        install_abi arm64-v8a build-arm64
        install_abi x86_64 build-x86_64
        ;;
    *) echo "Usage: $0 [arm64-v8a|x86_64|all]"; exit 1 ;;
esac
echo "Done. Verify docs/compliance/THIRD_PARTY_ARTIFACTS.sha256 against the rebuilt archives."
