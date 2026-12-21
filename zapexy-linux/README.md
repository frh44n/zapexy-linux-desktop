# zapexy-linux (Stage 1 — Arch Linux ARM64 Image)

**Stage Status:** **Stage 1 implemented** (`zapexy-pipa-base-arm64.tar.zst` reproducible builder + package manifest + SHA-256). Stage 4 (KDE Plasma 6 profile) follows Stages 2–3.

## Structure
- `build_stage1_rootfs.sh` — Reproducible non-root (`fakeroot` + `bsdtar` + `zstd`) builder producing:
  - `dist/zapexy-pipa-base-arm64.tar.zst`
  - `dist/zapexy-pipa-base-arm64.tar.zst.sha256`
  - `dist/zapexy-pipa-base-arm64.packages.manifest` (+ `.sha256`)
  - `dist/zapexy-pipa-base-arm64.removed.txt`
  - `dist/zapexy-pipa-base-arm64.build_report.json`
- `configs/` — ZAPEXY branding (`os-release`, `zapexy-release`, `motd`), `pacman.conf` (with kernel/bootloader/firmware `IgnorePkg` + `NoExtract`), `mirrorlist`, `nsswitch.conf`, `locale.*`, `resolv.conf`, and `zapexy-pipa.sh` (verified Stage 0 KGSL/ION/Wayland env vars).
- `scripts/prune_pacman_db.py` — Safely removes kernel/bootloader/firmware/RAID/FS-tool packages only when zero remaining packages hard-depend on them, validates remaining `pacman` local DB dependency integrity, and outputs a deterministic sorted manifest.
- `scripts/zapexy-firstboot-init` — Installed at `/usr/local/bin/zapexy-firstboot-init` inside the rootfs for Stage 2 first-boot execution (`locale-gen`, Android paranoid-network groups `aid_inet`/`aid_net_raw`, unprivileged `zapexy` desktop user, `pacman-key --init/--populate archlinuxarm`).
- `scripts/zapexy-sysinfo` — Stage 2 in-chroot smoke-test script verifying `aarch64`, `glibc`, `pacman`, `/dev/kgsl-3d0`, `/dev/ion`, and Wayland environment.

## Rebuild
```bash
./zapexy-linux/build_stage1_rootfs.sh
```
