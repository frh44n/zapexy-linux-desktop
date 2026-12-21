#!/usr/bin/env bash
set -euo pipefail

#
# ZAPEXY Stage 3 — Build & Verify Script
# 1. Builds & runs host libwayland-client compliance tests for ZapexyCompositor
# 2. Builds Stage 3 Android APK (embeds ZapexyCompositor + Vulkan surface pipeline)
# 3. Cross-compiles standalone zapexy-wl-demo-arm64 client for testing
#

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
DIST_DIR="${ROOT_DIR}/dist"
mkdir -p "${DIST_DIR}"

export ANDROID_HOME="${ANDROID_HOME:-/opt/android-sdk}"
export JAVA_HOME="${JAVA_HOME:-/usr/lib/jvm/java-21-openjdk-amd64}"
export ANDROID_NDK_HOME="${ANDROID_NDK_HOME:-${ANDROID_HOME}/ndk/27.3.13750724}"

echo "==> [1/3] Host Wayland compliance suite (libwayland-client)"
cmake -S "${ROOT_DIR}/zapexy-compositor" -B "${ROOT_DIR}/out/compositor_host" -G Ninja
cmake --build "${ROOT_DIR}/out/compositor_host"
ctest --test-dir "${ROOT_DIR}/out/compositor_host" --output-on-failure

echo "==> [2/3] Building Stage 3 Android APK (0.3.0-stage3)"
"${ROOT_DIR}/zapexy-android/gradlew" -p "${ROOT_DIR}/zapexy-android" assembleDebug --no-daemon

SRC_APK="${ROOT_DIR}/zapexy-android/app/build/outputs/apk/debug/app-debug.apk"
DST_APK="${DIST_DIR}/zapexy-display-engine-stage3-debug.apk"
cp -f "${SRC_APK}" "${DST_APK}"
(cd "${DIST_DIR}" && sha256sum "$(basename "${DST_APK}")" > "$(basename "${DST_APK}").sha256")

echo "==> [3/3] Cross-compiling standalone zapexy-wl-demo-arm64 (NDK API 30)"
CLANGXX="${ANDROID_NDK_HOME}/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android30-clang++"
if [[ -x "${CLANGXX}" ]]; then
    "${CLANGXX}" -std=c++20 -O2 -Wall -Wextra \
        -I"${ROOT_DIR}/zapexy-compositor/include" \
        "${ROOT_DIR}/zapexy-compositor/src/WireProtocol.cpp" \
        "${ROOT_DIR}/zapexy-compositor/src/DemoWaylandClient.cpp" \
        "${ROOT_DIR}/zapexy-compositor/tools/zapexy_wl_demo_main.cpp" \
        -pthread -o "${DIST_DIR}/zapexy-wl-demo-arm64"
    (cd "${DIST_DIR}" && sha256sum zapexy-wl-demo-arm64 > zapexy-wl-demo-arm64.sha256)
else
    echo "WARN: ${CLANGXX} not found; skipped standalone ARM64 demo binary."
fi

echo "==> Stage 3 build complete!"
ls -lh "${DST_APK}" "${DIST_DIR}/zapexy-wl-demo-arm64" 2>/dev/null || true
