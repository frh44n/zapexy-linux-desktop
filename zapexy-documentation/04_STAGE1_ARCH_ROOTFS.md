# ZAPEXY Stage 1 — Arch Linux ARM64 Base Rootfs Report

**Deliverable:** `dist/zapexy-pipa-base-arm64.tar.zst`  
**Status:** Built and structurally verified on Linux x86_64 host; **pending on-device ARM64 chroot execution test in Stage 2** (Xiaomi Pad 6 / `pipa`).

---

## 1. Source & Checksum Verification
- **Upstream Bootstrap:** Official `ArchLinuxARM-aarch64-latest.tar.gz` (`http://os.archlinuxarm.org/os/ArchLinuxARM-aarch64-latest.tar.gz`)
  - **MD5 Verified:** `23eec86365b24f7913c403e8f4e8719b` (**MATCH**)
  - **SHA-256 Recorded:** `42a4eeaa038994ffd31fa173256ef2f0ef511358eeb41b9ea1f8626391b9b319`
  - **Signature File:** `ArchLinuxARM-aarch64-latest.tar.gz.sig` cached in `out/cache/` alongside the tarball (for optional GPG verification with the Arch Linux ARM builder key).

---

## 2. Deliverable Artifacts (`dist/`)
| File | Size | SHA-256 / Details |
| :--- | :---: | :--- |
| `zapexy-pipa-base-arm64.tar.zst` | **`175 MiB`** (`753 MiB` uncompressed, 23.18%) | `c42e7bcf4c64016715fd82c7aeccce808a2f48ec1349a2f1b76862b30e3d5de8` |
| `zapexy-pipa-base-arm64.tar.zst.sha256` | 97 B | Passes `sha256sum -c` |
| `zapexy-pipa-base-arm64.packages.manifest` | 2.8 KB | **148 packages** (deterministic sorted `name version`) |
| `zapexy-pipa-base-arm64.packages.manifest.sha256` | 107 B | Passes `sha256sum -c` |
| `zapexy-pipa-base-arm64.removed.txt` | 1.7 KB | **17 packages removed** (`1,301.0 MiB` installed size saved) |
| `zapexy-pipa-base-arm64.build_report.json` | 969 B | Full pruning & dependency-integrity audit |

---

## 3. Kernel-less Pruning Decisions
Android kernel `5.10.325` hosts hardware drivers, firmware loading, and networking on `pipa`. Using [`prune_pacman_db.py`](../zapexy-linux/scripts/prune_pacman_db.py):

- **Removed (17 packages, `1,301.0 MiB`):**
  - `linux-aarch64` (`7.1.6-1`), `mkinitcpio`, `mkinitcpio-busybox`
  - All 12 `linux-firmware*` packages (`amdgpu`, `atheros`, `broadcom`, `cirrus`, `intel`, `mediatek`, `nvidia`, `other`, `radeon`, `realtek`, `whence`, meta)
  - `dhcpcd`, `netctl` (networking is managed by Android host)
- **Kept intentionally due to hard dependency:** `cryptsetup` (required by `systemd`).
- **Remaining packages:** **148**, with **`BrokenDeps = 0`** across all non-soname hard dependencies.
- **Core toolchain versions:** `glibc 2.43+r22+g8362e8ce10b2-2`, `pacman 7.1.0.r9.g54d9411-2`, `bash 5.3.15-1`, `coreutils 9.11-2`, `openssl 3.6.3-1`, `curl 8.21.0-1`, `systemd 261.2-1`, `archlinuxarm-keyring 20240419-2`, `zstd 1.5.7-3`.
- **Leftover payload check:** `0` entries remain under `./boot/`, `./usr/lib/modules/`, or `./usr/lib/firmware/`.

---

## 4. ZAPEXY Customizations Embedded in Rootfs
- **Branding:** `/etc/os-release` (`ID=zapexy`, `ID_LIKE=arch`), `/etc/zapexy-release`, `/etc/hostname` (`zapexy-pipa`), `/etc/motd`.
- **`pacman` Configuration (`/etc/pacman.conf`):** `Architecture = aarch64`, `ParallelDownloads = 5`, `CheckSpace` commented out (avoids chroot `statvfs` quirks), `IgnorePkg` & `NoExtract` blocking reinstallation of `linux-aarch64`, `linux-firmware*`, `mkinitcpio`, `grub`, `uboot-tools`, and commented `[zapexy]` custom repo block ready for Stage 4/7.
- **Verified `pipa` Environment (`/etc/profile.d/zapexy-pipa.sh` & `/etc/environment`):**
  - `ZAPEXY_TARGET=pipa`
  - `MESA_LOADER_DRIVER_OVERRIDE=kgsl`, `FD_KGSL_ENABLE_DMABUF=1`
  - `XDG_RUNTIME_DIR=/run/user/1000`, `WAYLAND_DISPLAY=wayland-zapexy`
- **First-Boot & Diagnostics Scripts:**
  - `/usr/local/bin/zapexy-firstboot-init`: runs `locale-gen`, creates Android paranoid-network/graphics groups (`aid_graphics` 1003, `aid_input` 1004, `aid_audio` 1005, `aid_inet` 3003, `aid_net_raw` 3004), creates unprivileged user `zapexy` (uid `1000`), and runs `pacman-key --init && pacman-key --populate archlinuxarm`.
  - `/usr/local/bin/zapexy-sysinfo`: quick chroot smoke-test reporting `uname`, `glibc`, `pacman`, graphics nodes, and Wayland environment.

---

## 5. Host Verification Performed (Reproducible Build)
- `fakeroot` + `bsdtar` extraction + GNU `tar --sort=name --mtime=@$SOURCE_DATE_EPOCH --numeric-owner` + `zstd -T0 -15`.
- `zstd -t` passed cleanly (`789,821,440` bytes uncompressed).
- `sha256sum -c` passed on both `.tar.zst` and `.packages.manifest`.
- `file` confirmed `/usr/bin/bash` and `/usr/bin/pacman` are `ELF 64-bit LSB pie executable, ARM aarch64`.
- Verified numeric ownership `0/0`, FHS symlinks (`./bin -> usr/bin`, `./lib -> usr/lib`, `./sbin -> usr/bin`), `/usr/bin/su` setuid bit (`-rwsr-xr-x`), `/tmp` sticky bit (`drwxrwxrwt`), and `/run/user/1000` (`drwx------`).

## 6. Pending On-Device Test (Stage 2 Gate)
Not yet executed on Xiaomi Pad 6 hardware. Stage 2 (`zapexy-rootd`) will extract this archive, bind-mount virtual filesystems and device nodes safely, execute `/usr/local/bin/zapexy-firstboot-init` and `/usr/local/bin/zapexy-sysinfo`, and verify `pacman -Sy` networking over Android Wi-Fi.
