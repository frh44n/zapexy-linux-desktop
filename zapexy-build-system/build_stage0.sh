#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
ANDROID_DIR="${ROOT_DIR}/zapexy-android"
OUT_DIR="${ROOT_DIR}/dist"

echo "==> Checking toolchain prerequisites"
: "${ANDROID_HOME:?ANDROID_HOME must point to your Android SDK directory}"
command -v java >/dev/null || { echo "ERROR: java not found"; exit 1; }

if [[ ! -d "${ANDROID_HOME}/ndk/27.3.13750724" ]]; then
    echo "ERROR: Android NDK 27.3.13750724 not found under ${ANDROID_HOME}/ndk"
    echo "Install via: sdkmanager \"ndk;27.3.13750724\" \"cmake;3.31.6\""
    exit 1
fi

cd "${ANDROID_DIR}"
if [[ ! -x "./gradlew" ]]; then
    command -v gradle >/dev/null || { echo "ERROR: neither ./gradlew nor system gradle found"; exit 1; }
    gradle wrapper --gradle-version 8.8
fi

echo "==> Building ZAPEXY Graphics Core Debug APK (arm64-v8a)"
./gradlew :app:assembleDebug --no-daemon

APK_SRC="${ANDROID_DIR}/app/build/outputs/apk/debug/app-debug.apk"
if [[ ! -f "${APK_SRC}" ]]; then
    echo "ERROR: Expected APK not found at ${APK_SRC}"
    exit 1
fi

mkdir -p "${OUT_DIR}"
APK_DST="${OUT_DIR}/zapexy-graphics-core-stage0-debug.apk"
cp "${APK_SRC}" "${APK_DST}"
sha256sum "${APK_DST}" > "${APK_DST}.sha256"

echo "==> Build succeeded!"
echo "    APK:    ${APK_DST}"
echo "    SHA256: $(cat "${APK_DST}.sha256")"
