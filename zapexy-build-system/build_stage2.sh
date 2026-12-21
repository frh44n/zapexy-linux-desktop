#!/usr/bin/env bash
set -euo pipefail

#
# ZAPEXY Stage 2 — Build & Cross-Compile zapexy-rootd (Rust) for Android ARM64
# Deliverable: dist/zapexy-rootd-arm64 (+ .sha256)
#

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
RUNTIME_DIR="${ROOT_DIR}/zapexy-runtime"
OUT_DIR="${ROOT_DIR}/dist"

NDK_VERSION="${NDK_VERSION:-27.3.13750724}"
ANDROID_API="${ANDROID_API:-30}"
ANDROID_HOME="${ANDROID_HOME:-/opt/android-sdk}"
NDK_DIR="${ANDROID_NDK_HOME:-${ANDROID_HOME}/ndk/${NDK_VERSION}}"
NDK_BIN="${NDK_DIR}/toolchains/llvm/prebuilt/linux-x86_64/bin"
LINKER="${NDK_BIN}/aarch64-linux-android${ANDROID_API}-clang"
AR_TOOL="${NDK_BIN}/llvm-ar"

if [[ ! -x "${LINKER}" ]]; then
    echo "ERROR: Android NDK linker not found at ${LINKER}"
    echo "Set ANDROID_HOME or ANDROID_NDK_HOME appropriately."
    exit 1
fi

command -v cargo >/dev/null || { echo "ERROR: cargo not found"; exit 1; }
command -v rustup >/dev/null || { echo "ERROR: rustup not found"; exit 1; }

if ! rustup target list --installed | grep -qx "aarch64-linux-android"; then
    echo "==> Installing Rust target aarch64-linux-android"
    rustup target add aarch64-linux-android
fi

echo "==> Running host unit tests for zapexy-rootd"
cargo test --manifest-path "${RUNTIME_DIR}/Cargo.toml"

echo "==> Cross-compiling zapexy-rootd for aarch64-linux-android (API ${ANDROID_API}, release)"
export CARGO_TARGET_AARCH64_LINUX_ANDROID_LINKER="${LINKER}"
export CARGO_TARGET_AARCH64_LINUX_ANDROID_AR="${AR_TOOL}"
export CC_aarch64_linux_android="${LINKER}"

cargo build \
    --manifest-path "${RUNTIME_DIR}/Cargo.toml" \
    --target aarch64-linux-android \
    --release

BIN_SRC="${RUNTIME_DIR}/target/aarch64-linux-android/release/zapexy-rootd"
if [[ ! -f "${BIN_SRC}" ]]; then
    echo "ERROR: expected binary not found at ${BIN_SRC}"
    exit 1
fi

mkdir -p "${OUT_DIR}"
BIN_DST="${OUT_DIR}/zapexy-rootd-arm64"
cp "${BIN_SRC}" "${BIN_DST}"
chmod 0755 "${BIN_DST}"
(
    cd "${OUT_DIR}"
    sha256sum "zapexy-rootd-arm64" > "zapexy-rootd-arm64.sha256"
)

echo ""
echo "==> Stage 2 Build Complete!"
echo "    Binary:  ${BIN_DST} ($(du -h "${BIN_DST}" | awk '{print $1}'))"
echo "    SHA-256: $(cat "${OUT_DIR}/zapexy-rootd-arm64.sha256")"
if command -v file >/dev/null; then
    echo "    ELF:     $(file "${BIN_DST}")"
fi
