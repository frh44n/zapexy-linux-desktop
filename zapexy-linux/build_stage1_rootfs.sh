#!/usr/bin/env bash
set -euo pipefail

#
# ZAPEXY Stage 1 — Reproducible Arch Linux ARM64 Base Rootfs Builder
# Deliverable: dist/zapexy-pipa-base-arm64.tar.zst (+ .sha256 + .packages.manifest)
#
# Runs cleanly as a non-root user using fakeroot + bsdtar to preserve root ownership,
# symlinks, permissions, and setuid bits without modifying the host system.
#

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
CONFIG_DIR="${SCRIPT_DIR}/configs"
HELPER_DIR="${SCRIPT_DIR}/scripts"

CACHE_DIR="${ROOT_DIR}/out/cache"
WORK_DIR="${ROOT_DIR}/out/stage1_work"
ROOTFS_DIR="${WORK_DIR}/rootfs"
DIST_DIR="${ROOT_DIR}/dist"

ALARM_URL="${ALARM_URL:-http://os.archlinuxarm.org/os/ArchLinuxARM-aarch64-latest.tar.gz}"
ALARM_TAR="${CACHE_DIR}/ArchLinuxARM-aarch64-latest.tar.gz"
ALARM_MD5="${CACHE_DIR}/ArchLinuxARM-aarch64-latest.tar.gz.md5"
ALARM_SIG="${CACHE_DIR}/ArchLinuxARM-aarch64-latest.tar.gz.sig"

OUT_NAME="zapexy-pipa-base-arm64"
OUT_TAR_ZST="${DIST_DIR}/${OUT_NAME}.tar.zst"
OUT_MANIFEST="${DIST_DIR}/${OUT_NAME}.packages.manifest"
OUT_REMOVED="${DIST_DIR}/${OUT_NAME}.removed.txt"
OUT_REPORT="${DIST_DIR}/${OUT_NAME}.build_report.json"

for tool in curl bsdtar tar zstd fakeroot python3 md5sum sha256sum; do
    command -v "${tool}" >/dev/null || { echo "ERROR: missing required tool '${tool}'"; exit 1; }
done

mkdir -p "${CACHE_DIR}" "${DIST_DIR}"

echo "==> [1/6] Ensuring official Arch Linux ARM64 bootstrap tarball is cached"
if [[ ! -f "${ALARM_MD5}" ]]; then
    curl -fSL --retry 3 -o "${ALARM_MD5}" "${ALARM_URL}.md5"
fi
if [[ ! -f "${ALARM_SIG}" ]]; then
    curl -fSL --retry 3 -o "${ALARM_SIG}" "${ALARM_URL}.sig" || true
fi
if [[ ! -f "${ALARM_TAR}" ]]; then
    curl -fSL --retry 3 -o "${ALARM_TAR}" "${ALARM_URL}"
fi

echo "==> [2/6] Verifying official Arch Linux ARM64 bootstrap checksum"
EXPECTED_MD5="$(awk '{print $1}' "${ALARM_MD5}")"
ACTUAL_MD5="$(md5sum "${ALARM_TAR}" | awk '{print $1}')"
if [[ "${EXPECTED_MD5}" != "${ACTUAL_MD5}" ]]; then
    echo "ERROR: MD5 mismatch! expected=${EXPECTED_MD5} actual=${ACTUAL_MD5}"
    exit 1
fi
ALARM_SHA256="$(sha256sum "${ALARM_TAR}" | awk '{print $1}')"
echo "    MD5 OK:    ${ACTUAL_MD5}"
echo "    SHA-256:   ${ALARM_SHA256}"

echo "==> [3/6] Extracting bootstrap into fakeroot staging tree"
rm -rf "${WORK_DIR}"
mkdir -p "${ROOTFS_DIR}"
FAKE_ENV="${WORK_DIR}/fakeroot.state"

# Extract with fakeroot + bsdtar to preserve Arch Linux ARM ownership & mode metadata
fakeroot -s "${FAKE_ENV}" -- bsdtar -xpf "${ALARM_TAR}" -C "${ROOTFS_DIR}"

echo "==> [4/6] Pruning PC/kernel/bootloader/firmware packages & verifying pacman DB"
fakeroot -i "${FAKE_ENV}" -s "${FAKE_ENV}" -- \
    python3 "${HELPER_DIR}/prune_pacman_db.py" \
        "${ROOTFS_DIR}" \
        "${OUT_MANIFEST}" \
        "${OUT_REMOVED}" \
        "${OUT_REPORT}"

# Clean any leftover kernel/boot/module/firmware payload directories
rm -rf "${ROOTFS_DIR}/boot/"* \
       "${ROOTFS_DIR}/usr/lib/modules/"* \
       "${ROOTFS_DIR}/usr/lib/firmware/"* \
       "${ROOTFS_DIR}/var/cache/pacman/pkg/"* \
       "${ROOTFS_DIR}/tmp/"* \
       "${ROOTFS_DIR}/var/tmp/"*

mkdir -p \
    "${ROOTFS_DIR}/boot" \
    "${ROOTFS_DIR}/proc" \
    "${ROOTFS_DIR}/sys" \
    "${ROOTFS_DIR}/dev" \
    "${ROOTFS_DIR}/dev/pts" \
    "${ROOTFS_DIR}/dev/shm" \
    "${ROOTFS_DIR}/run/user/1000" \
    "${ROOTFS_DIR}/tmp" \
    "${ROOTFS_DIR}/var/tmp" \
    "${ROOTFS_DIR}/etc/zapexy" \
    "${ROOTFS_DIR}/etc/profile.d" \
    "${ROOTFS_DIR}/etc/pacman.d" \
    "${ROOTFS_DIR}/usr/local/bin" \
    "${ROOTFS_DIR}/mnt/android"

echo "==> [5/6] Applying ZAPEXY base configuration, branding, and helper scripts"
install_file() {
    local src="$1" dst="$2" mode="$3"
    fakeroot -i "${FAKE_ENV}" -s "${FAKE_ENV}" -- install -D -m "${mode}" "${src}" "${dst}"
}

install_file "${CONFIG_DIR}/os-release"          "${ROOTFS_DIR}/etc/os-release"              0644
install_file "${CONFIG_DIR}/zapexy-release"      "${ROOTFS_DIR}/etc/zapexy-release"          0644
install_file "${CONFIG_DIR}/hostname"            "${ROOTFS_DIR}/etc/hostname"                0644
install_file "${CONFIG_DIR}/hosts"               "${ROOTFS_DIR}/etc/hosts"                   0644
install_file "${CONFIG_DIR}/pacman.conf"         "${ROOTFS_DIR}/etc/pacman.conf"             0644
install_file "${CONFIG_DIR}/mirrorlist"          "${ROOTFS_DIR}/etc/pacman.d/mirrorlist"     0644
install_file "${CONFIG_DIR}/locale.conf"         "${ROOTFS_DIR}/etc/locale.conf"             0644
install_file "${CONFIG_DIR}/locale.gen"          "${ROOTFS_DIR}/etc/locale.gen"              0644
install_file "${CONFIG_DIR}/resolv.conf"         "${ROOTFS_DIR}/etc/resolv.conf"             0644
install_file "${CONFIG_DIR}/nsswitch.conf"       "${ROOTFS_DIR}/etc/nsswitch.conf"           0644
install_file "${CONFIG_DIR}/zapexy-pipa.sh"      "${ROOTFS_DIR}/etc/profile.d/zapexy-pipa.sh" 0755
install_file "${CONFIG_DIR}/zapexy-environment"  "${ROOTFS_DIR}/etc/environment"             0644
install_file "${CONFIG_DIR}/motd"                "${ROOTFS_DIR}/etc/motd"                    0644
install_file "${HELPER_DIR}/zapexy-firstboot-init" "${ROOTFS_DIR}/usr/local/bin/zapexy-firstboot-init" 0755
install_file "${HELPER_DIR}/zapexy-sysinfo"        "${ROOTFS_DIR}/usr/local/bin/zapexy-sysinfo"        0755

# Embed manifest and metadata inside rootfs for on-device auditing
install_file "${OUT_MANIFEST}" "${ROOTFS_DIR}/etc/zapexy/base-packages.manifest" 0644
install_file "${OUT_REPORT}"   "${ROOTFS_DIR}/etc/zapexy/stage1-build-report.json" 0644

# Ensure sticky bit on /tmp and /var/tmp, and restrict /run/user/1000
fakeroot -i "${FAKE_ENV}" -s "${FAKE_ENV}" -- chmod 1777 "${ROOTFS_DIR}/tmp" "${ROOTFS_DIR}/var/tmp"
fakeroot -i "${FAKE_ENV}" -s "${FAKE_ENV}" -- chmod 0700 "${ROOTFS_DIR}/run/user/1000"

# Sanity-check ARM64 ELF binary presence before packaging
if [[ ! -f "${ROOTFS_DIR}/usr/bin/bash" || ! -f "${ROOTFS_DIR}/usr/bin/pacman" ]]; then
    echo "ERROR: Required ARM64 binaries (/usr/bin/bash or /usr/bin/pacman) missing!"
    exit 1
fi
echo "    ELF check (bash):   $(file "${ROOTFS_DIR}/usr/bin/bash")"
echo "    ELF check (pacman): $(file "${ROOTFS_DIR}/usr/bin/pacman")"

echo "==> [6/6] Packing reproducible ${OUT_TAR_ZST} and generating SHA-256"
SOURCE_DATE_EPOCH="${SOURCE_DATE_EPOCH:-1766275200}"
export SOURCE_DATE_EPOCH

# Reproducible tar ordering + clamped mtime + numeric ownership + zstd compression
TMP_TAR="${WORK_DIR}/${OUT_NAME}.tar"
fakeroot -i "${FAKE_ENV}" -- \
    tar \
        --sort=name \
        --mtime="@${SOURCE_DATE_EPOCH}" \
        --numeric-owner \
        --xattrs \
        --acls \
        -C "${ROOTFS_DIR}" \
        -cf "${TMP_TAR}" .

zstd -T0 -15 -f "${TMP_TAR}" -o "${OUT_TAR_ZST}"
rm -f "${TMP_TAR}"

(
    cd "${DIST_DIR}"
    sha256sum "${OUT_NAME}.tar.zst" > "${OUT_NAME}.tar.zst.sha256"
    sha256sum "${OUT_NAME}.packages.manifest" > "${OUT_NAME}.packages.manifest.sha256"
)

echo ""
echo "==> Stage 1 Rootfs Build Complete!"
echo "    Image:    ${OUT_TAR_ZST} ($(du -h "${OUT_TAR_ZST}" | awk '{print $1}'))"
echo "    SHA-256:  $(cat "${OUT_TAR_ZST}.sha256")"
echo "    Manifest: ${OUT_MANIFEST} ($(wc -l < "${OUT_MANIFEST}") packages)"
echo "    Removed:  ${OUT_REMOVED} ($(wc -l < "${OUT_REMOVED}") packages)"
echo "    Source:   ArchLinuxARM-aarch64-latest.tar.gz (sha256=${ALARM_SHA256})"
