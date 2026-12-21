#!/usr/bin/env bash
set -euo pipefail

#
# ZAPEXY Stage 4 — Build Reproducible KDE Plasma 6 Overlay Archive
# Produces dist/zapexy-pipa-kde-overlay-arm64.tar.zst + .sha256
# Safe to apply on top of the existing Stage 1 Arch Linux ARM64 rootfs without wiping user data.
#

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
OUT_WORK="${ROOT_DIR}/out/stage4_overlay_work"
DIST_DIR="${ROOT_DIR}/dist"
ARCHIVE_NAME="zapexy-pipa-kde-overlay-arm64.tar.zst"
OUT_ARCHIVE="${DIST_DIR}/${ARCHIVE_NAME}"

rm -rf "${OUT_WORK}"
mkdir -p "${OUT_WORK}/usr/local/bin" \
         "${OUT_WORK}/etc/skel/.config" \
         "${OUT_WORK}/home/zapexy/.config" \
         "${OUT_WORK}/home/zapexy/Desktop" \
         "${OUT_WORK}/etc" \
         "${DIST_DIR}"

# Scripts
for s in zapexy-install-kde zapexy-plasma-session zapexy-wayland-probe zapexy-kde-status zapexy-sysinfo; do
    cp -f "${SCRIPT_DIR}/scripts/${s}" "${OUT_WORK}/usr/local/bin/${s}"
    chmod 0755 "${OUT_WORK}/usr/local/bin/${s}"
done

# KDE configs (both /etc/skel and default user home)
for cfg in kwinrc kdeglobals kscreenlockerrc; do
    cp -f "${SCRIPT_DIR}/configs/kde/${cfg}" "${OUT_WORK}/etc/skel/.config/${cfg}"
    cp -f "${SCRIPT_DIR}/configs/kde/${cfg}" "${OUT_WORK}/home/zapexy/.config/${cfg}"
    chmod 0644 "${OUT_WORK}/etc/skel/.config/${cfg}" "${OUT_WORK}/home/zapexy/.config/${cfg}"
done

cp -f "${SCRIPT_DIR}/configs/kde/zapexy-terminal.desktop" "${OUT_WORK}/home/zapexy/Desktop/zapexy-terminal.desktop"
chmod 0755 "${OUT_WORK}/home/zapexy/Desktop/zapexy-terminal.desktop"

# Update zapexy-release marker
cat > "${OUT_WORK}/etc/zapexy-release" <<'EOF'
ZAPEXY_DISTRO=zapexy-linux
ZAPEXY_STAGE=stage4-kde-overlay
ZAPEXY_DEVICE=pipa
ZAPEXY_SOC=SM8250-AC
ZAPEXY_GPU=Adreno650v3
ZAPEXY_GPU_BACKEND=kgsl
ZAPEXY_GPU_NODE=/dev/kgsl-3d0
ZAPEXY_ALLOCATOR_NODE=/dev/ion
ZAPEXY_ARCH=aarch64
ZAPEXY_BASE_DISTRO=archlinuxarm
ZAPEXY_DESKTOP=kde-plasma-6-wayland
ZAPEXY_KERNEL_PROVIDER=android-host
EOF
chmod 0644 "${OUT_WORK}/etc/zapexy-release"

# Build deterministic uncompressed .tar (immune to Android aapt2 .gz stripping; APK zips it down to ~4 KB)
ARCHIVE_TAR_NAME="zapexy-pipa-kde-overlay-arm64.tar"
OUT_ARCHIVE_TAR="${DIST_DIR}/${ARCHIVE_TAR_NAME}"
tar --sort=name --mtime='UTC 2026-01-01' --owner=0 --group=0 --numeric-owner \
    -C "${OUT_WORK}" -cf "${OUT_ARCHIVE_TAR}" .
(cd "${DIST_DIR}" && sha256sum "${ARCHIVE_TAR_NAME}" > "${ARCHIVE_TAR_NAME}.sha256")

# Build deterministic tar.gz (native Android toybox tar support — no Termux/zstd required!)
ARCHIVE_GZ_NAME="zapexy-pipa-kde-overlay-arm64.tar.gz"
OUT_ARCHIVE_GZ="${DIST_DIR}/${ARCHIVE_GZ_NAME}"
gzip -9 -n -c "${OUT_ARCHIVE_TAR}" > "${OUT_ARCHIVE_GZ}"
gzip -t "${OUT_ARCHIVE_GZ}"
(cd "${DIST_DIR}" && sha256sum "${ARCHIVE_GZ_NAME}" > "${ARCHIVE_GZ_NAME}.sha256")

# Build deterministic tar.zst as well for archival consistency
zstd -19 -T0 -f -q "${OUT_ARCHIVE_TAR}" -o "${OUT_ARCHIVE}"

zstd -t "${OUT_ARCHIVE}"
(cd "${DIST_DIR}" && sha256sum "${ARCHIVE_NAME}" > "${ARCHIVE_NAME}.sha256")
echo "==> Stage 4 KDE overlays built:"
ls -lh "${OUT_ARCHIVE_TAR}" "${OUT_ARCHIVE_GZ}" "${OUT_ARCHIVE}"
cat "${OUT_ARCHIVE_TAR}.sha256" "${OUT_ARCHIVE_GZ}.sha256" "${OUT_ARCHIVE}.sha256"
