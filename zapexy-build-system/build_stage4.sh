#!/usr/bin/env bash
set -euo pipefail

#
# ZAPEXY Stage 4 — Full Reproducible Build & Host Verification Script
# 1. Rebuilds Stage 4 KDE Plasma 6 overlay tarball (zapexy-pipa-kde-overlay-arm64.tar.zst)
# 2. Runs Rust unit tests + cross-compiles zapexy-rootd-arm64 v0.4.0-stage4
# 3. Bundles runtime + overlay into zapexy-android/app/src/main/assets/
# 4. Runs host Wayland compliance suite (libwayland-client 1.22.0)
# 5. Builds Stage 4 self-contained APK (0.4.0-stage4, versionCode=5)
#

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
DIST_DIR="${ROOT_DIR}/dist"
ASSETS_DIR="${ROOT_DIR}/zapexy-android/app/src/main/assets"
mkdir -p "${DIST_DIR}" "${ASSETS_DIR}"

export ANDROID_HOME="${ANDROID_HOME:-/opt/android-sdk}"
export JAVA_HOME="${JAVA_HOME:-/usr/lib/jvm/java-21-openjdk-amd64}"

echo "==> [1/5] Building Stage 4 KDE Plasma 6 overlay tarball"
"${ROOT_DIR}/zapexy-linux/build_stage4_kde_overlay.sh"

echo "==> [2/5] Building & unit-testing zapexy-rootd v0.4.0-stage4"
"${ROOT_DIR}/zapexy-build-system/build_stage2.sh"

echo "==> [3/5] Bundling runtime + plain .tar overlay into APK assets (avoids aapt2 .gz stripping)"
rm -f "${ASSETS_DIR}"/zapexy-pipa-kde-overlay-arm64.tar.*
cp -f "${DIST_DIR}/zapexy-rootd-arm64" "${ASSETS_DIR}/"
cp -f "${DIST_DIR}/zapexy-pipa-kde-overlay-arm64.tar" "${ASSETS_DIR}/"
cp -f "${DIST_DIR}/zapexy-pipa-kde-overlay-arm64.tar.sha256" "${ASSETS_DIR}/"

echo "==> [4/5] Running host Wayland compliance suite (libwayland-client)"
cmake -S "${ROOT_DIR}/zapexy-compositor" -B "${ROOT_DIR}/out/compositor_host" -G Ninja
cmake --build "${ROOT_DIR}/out/compositor_host"
ctest --test-dir "${ROOT_DIR}/out/compositor_host" --output-on-failure

echo "==> [5/5] Building Stage 4 Android APK (0.4.2-stage4-fix)"
"${ROOT_DIR}/zapexy-android/gradlew" -p "${ROOT_DIR}/zapexy-android" assembleDebug --no-daemon

SRC_APK="${ROOT_DIR}/zapexy-android/app/build/outputs/apk/debug/app-debug.apk"
DST_APK="${DIST_DIR}/zapexy-kde-stage4-debug.apk"
cp -f "${SRC_APK}" "${DST_APK}"
(cd "${DIST_DIR}" && sha256sum "$(basename "${DST_APK}")" > "$(basename "${DST_APK}").sha256")

echo "==> Verifying bundled APK assets:"
ASSETS_LIST="$(unzip -l "${DST_APK}")"
echo "${ASSETS_LIST}" | grep 'assets/'
echo "${ASSETS_LIST}" | grep -q 'assets/zapexy-pipa-kde-overlay-arm64.tar$'
echo "${ASSETS_LIST}" | grep -q 'assets/zapexy-pipa-kde-overlay-arm64.tar.sha256$'
echo "${ASSETS_LIST}" | grep -q 'assets/zapexy-rootd-arm64$'

echo "==> Stage 4 build complete!"
ls -lh "${DST_APK}" "${DIST_DIR}/zapexy-rootd-arm64" "${DIST_DIR}/zapexy-pipa-kde-overlay-arm64.tar.zst"
cat "${DST_APK}.sha256"
