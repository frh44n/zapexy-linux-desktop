#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
APK_PATH="${ROOT_DIR}/dist/zapexy-graphics-core-stage0-debug.apk"
PKG="org.zapexy.core"

if [[ ! -f "${APK_PATH}" ]]; then
    echo "APK not found at ${APK_PATH}. Run ./zapexy-build-system/build_stage0.sh first."
    exit 1
fi

echo "==> Checking connected ADB device"
adb devices -l

DEVICE_CODENAME="$(adb shell getprop ro.product.device | tr -d '\r')"
DEVICE_MODEL="$(adb shell getprop ro.product.model | tr -d '\r')"
KERNEL_REL="$(adb shell uname -r | tr -d '\r')"
echo "==> Target: ${DEVICE_MODEL} (device=${DEVICE_CODENAME}, kernel=${KERNEL_REL})"

echo "==> Installing ZAPEXY Graphics Core APK"
adb install -r "${APK_PATH}"

echo "==> Launching MainActivity"
adb shell am start -n "${PKG}/.MainActivity"

echo ""
echo "Next steps on Xiaomi Pad 6:"
echo "  1. Tap 'Probe AHB / SC' and 'Bench Sweep (8s)'"
echo "  2. Optionally tap 'Probe Root (KSU)' and grant KernelSU access for read-only KGSL/SELinux inspection"
echo "  3. Tap 'Inspect & Export Hardware Report'"
echo "  4. Pull reports back to PC with:"
echo "       adb pull /sdcard/Android/data/${PKG}/files/reports/ ${ROOT_DIR}/out/reports/"
