#!/usr/bin/env bash
set -euo pipefail

#
# ZAPEXY Stage 2 — On-Device Validation Script (Xiaomi Pad 6 / KernelSU)
#
# Pushes zapexy-rootd-arm64 + zapexy-pipa-base-arm64.tar.zst to /data/local/tmp/zapexy_stage2/,
# verifies checksums, runs hardware probe, installs rootfs, runs smoke-test inside chroot,
# and verifies clean reverse unmount.
#

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
DIST_DIR="${ROOT_DIR}/dist"

BIN="${DIST_DIR}/zapexy-rootd-arm64"
ROOTFS="${DIST_DIR}/zapexy-pipa-base-arm64.tar.zst"
ROOTFS_SHA_FILE="${DIST_DIR}/zapexy-pipa-base-arm64.tar.zst.sha256"
REMOTE_TMP="/data/local/tmp/zapexy_stage2"

[[ -f "${BIN}" ]] || { echo "Missing ${BIN}. Run ./zapexy-build-system/build_stage2.sh first."; exit 1; }
[[ -f "${ROOTFS}" ]] || { echo "Missing ${ROOTFS}. Run ./zapexy-linux/build_stage1_rootfs.sh first."; exit 1; }
[[ -f "${ROOTFS_SHA_FILE}" ]] || { echo "Missing ${ROOTFS_SHA_FILE}."; exit 1; }

EXPECTED_SHA="$(awk '{print $1}' "${ROOTFS_SHA_FILE}")"

echo "==> Checking ADB device"
adb devices -l

echo "==> Pushing Stage 2 artifacts to ${REMOTE_TMP}"
adb shell "mkdir -p ${REMOTE_TMP}"
adb push "${BIN}" "${REMOTE_TMP}/zapexy-rootd"
adb push "${ROOTFS}" "${REMOTE_TMP}/zapexy-pipa-base-arm64.tar.zst"
adb shell "chmod 0755 ${REMOTE_TMP}/zapexy-rootd"

echo "==> [1/5] Running KernelSU root hardware probe"
adb shell "su -c '${REMOTE_TMP}/zapexy-rootd probe'"

echo "==> [2/5] Installing SHA-256-verified Arch Linux ARM64 rootfs"
adb shell "su -c '${REMOTE_TMP}/zapexy-rootd install --archive ${REMOTE_TMP}/zapexy-pipa-base-arm64.tar.zst --sha256 ${EXPECTED_SHA}'"

echo "==> [3/5] Running ARM64 chroot smoke-test (firstboot + sysinfo + verify + pacman + clean unmount)"
adb shell "su -c '${REMOTE_TMP}/zapexy-rootd smoke-test'"

echo "==> [4/5] Verifying zero lingering mounts"
adb shell "su -c '${REMOTE_TMP}/zapexy-rootd status'"

echo "==> [5/5] Stage 2 on-device validation complete!"
