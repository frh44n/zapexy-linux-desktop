# zapexy-runtime (Stage 2 — Privileged Chroot & Supervisor)

**Stage Status:** **Implemented & cross-compiled for `aarch64-linux-android` (API 30+)** — pending live chroot execution test on Xiaomi Pad 6 (`pipa`) with KernelSU.

## Deliverable
- `dist/zapexy-rootd-arm64` (`408 KB`, stripped ARM64 Android PIE executable, zero external Rust crate dependencies)
- `dist/zapexy-rootd-arm64.sha256`

## Modules (`src/`)
- `config.rs` — Path safety validation (blocks relative/`..` traversals), verified `pipa` device constants (`/dev/kgsl-3d0`, `/dev/ion`, no `/dev/dma_heap`), Android supplemental GIDs (`aid_inet`, `aid_net_raw`, `aid_graphics`, `aid_input`, `aid_audio`).
- `sys.rs` — Explicit Linux / Android Bionic syscall wrappers (`mount`, `umount2`, `chroot`, `prctl(PR_SET_CHILD_SUBREAPER)`, `setsid`, `setgroups`, `setgid`, `setuid`, `kill`, `SO_PEERCRED`).
- `auth.rs` — Kernel-enforced `SO_PEERCRED` peer authorization (only `uid=0` or explicitly configured `--allow-uid`) and minimal scoped KernelSU `ksud sepolicy` rules (never `setenforce 0`).
- `sha256.rs` — Pure-Rust FIPS 180-4 streaming SHA-256 verifier (with NIST unit test vectors) used before rootfs extraction.
- `mounts.rs` — Isolated `tmpfs` `/dev` mount plan (exposes only standard char devices + `/dev/kgsl-3d0` + `/dev/ion` + dedicated `/run/user/1000` IPC bind mount; does **not** leak `/sdcard`, `/data/data`, or display-only `/dev/dri/*`) and strict reverse-order `umount2`.
- `process.rs` — Subreaper-managed chroot execution with **strictly allow-listed actions only** (`firstboot`, `sysinfo`, `pacman-version`, `verify-userspace`, `check-network`) and graceful `SIGTERM` → `SIGKILL` cleanup scanning `/proc/<pid>/root`.
- `installer.rs` — Hardware probe and SHA-256-verified `.tar.zst` rootfs extractor.
- `protocol.rs` & `server.rs` — Zero-dependency line-delimited JSON Unix domain socket IPC server with optional `--watch-pid` Android lifecycle watchdog.
- `main.rs` — Direct CLI & daemon mode (`probe`, `sepolicy`, `status`, `install`, `mount`, `exec`, `smoke-test`, `stop`, `serve`, `ping-daemon`).

## Build & On-Device Validation
```bash
# Build & test on Linux host + cross-compile ARM64 Android binary
./zapexy-build-system/build_stage2.sh

# Push & run smoke-test on rooted Xiaomi Pad 6 over ADB
./zapexy-build-system/test_stage2_on_device.sh
```
