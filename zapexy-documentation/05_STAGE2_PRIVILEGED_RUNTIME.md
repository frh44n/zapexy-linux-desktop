# ZAPEXY Stage 2 — Privileged Runtime (`zapexy-rootd`) Report

**Deliverable:** `dist/zapexy-rootd-arm64` (`408 KB`, `aarch64-linux-android` API 30+)  
**SHA-256:** `b7b154d6facbb7337e0cad768ee489013b2cd8ee5e5800ae3a50b042392e28a0`  
**Status:** Built, unit-tested, and IPC-verified on Linux x86_64 host; **pending live ARM64 chroot smoke-test on Xiaomi Pad 6 (`pipa`)**.

---

## 1. Architecture & Security Design
`zapexy-rootd` is a **zero-external-dependency Rust** privileged helper designed to run under **KernelSU** (`uid=0`, `SELinux Enforcing`) instead of executing arbitrary shell commands from the Android app:

1. **Root Authorization & IPC Boundary (`auth.rs`, `server.rs`):**
   - Binds strictly to a local Unix domain socket (`/data/local/zapexy/run/rootd.sock`, `mode 0600`).
   - Enforces kernel-verified **`SO_PEERCRED`** on every connection: permits only `uid == 0` or the explicit `--allow-uid <ZAPEXY_APP_UID>`.
   - Supports `--watch-pid <APP_PID>` so daemon exit cleanly terminates chroot processes and unmounts filesystems when the Android Foreground Service dies.
   - Publishes minimal scoped KernelSU SELinux rules (`zapexy-rootd sepolicy`) — **never calls `setenforce 0`**.

2. **Isolated Mount Management (`mounts.rs`):**
   - Uses a fresh `tmpfs` at `<rootfs>/dev` (`mode=0755,nosuid`) rather than exposing the full Android `/dev`.
   - Bind-mounts **only** standard devices (`null`, `zero`, `full`, `random`, `urandom`, `tty`, `ptmx`), `/dev/pts`, `/dev/shm`, Stage 0–verified **`/dev/kgsl-3d0`** and **`/dev/ion`**, and the dedicated IPC socket directory (`<base_dir>/ipc` → `<rootfs>/run/user/1000`).
   - Deliberately excludes `/sdcard`, Android `/data/data`, and display-only `/dev/dri/*` (`msm_drm`).
   - Idempotent against `/proc/mounts` and unmounts strictly in reverse order (`umount2` with retry + `MNT_DETACH` fallback only if busy).

3. **Controlled Process Supervision (`process.rs`):**
   - Enables `prctl(PR_SET_CHILD_SUBREAPER, 1)` so child processes cannot escape teardown.
   - Rejects arbitrary shell strings; only allow-listed actions run: `firstboot`, `sysinfo`, `pacman-version`, `verify-userspace`, `check-network`.
   - Applies scrubbed environment with verified `pipa` KGSL/Wayland defaults and Android supplemental GIDs (`aid_inet=3003`, `aid_net_raw=3004`, `aid_graphics=1003`, `aid_input=1004`, `aid_audio=1005`).
   - Terminates tracked PIDs plus any process whose `/proc/<pid>/root` matches `<rootfs>` (`SIGTERM` → 2 s wait → `SIGKILL`).

4. **SHA-256 Rootfs Installer (`sha256.rs`, `installer.rs`):**
   - Built-in FIPS 180-4 SHA-256 verifier checks `zapexy-pipa-base-arm64.tar.zst` before extraction and refuses path traversal or overwriting an already-populated rootfs.

---

## 2. Host Verification Performed
- **Unit tests (`cargo test`):** **8 / 8 passed** (NIST SHA-256 vectors, config traversal rejection, mount scoping & ordering, arbitrary command rejection, JSON escaping & parsing).
- **Cross-compilation (`build_stage2.sh`):** Zero warnings, stripped `ELF 64-bit LSB pie executable, ARM aarch64, interpreter /system/bin/linker64` (`408 KB`).
- **Live Unix Socket IPC Test (host debug build):**
  - `ping-daemon` verified `SO_PEERCRED` (`peerUid=1001`).
  - `{"cmd":"exec","action":"rm -rf /"}` rejected cleanly (`disallowed action 'rm -rf /'`).
  - `status` & `shutdown` returned structured JSON and exited cleanly with code `0`.

---

## 3. On-Device Validation Procedure (Xiaomi Pad 6)
Run from a Linux PC with ADB connected:
```bash
./zapexy-build-system/test_stage2_on_device.sh
```
Or manually in Termux on the tablet (with `zapexy-rootd-arm64` and `zapexy-pipa-base-arm64.tar.zst` copied to `/data/local/tmp/zapexy_stage2/`):
```bash
su -c '
chmod 0755 /data/local/tmp/zapexy_stage2/zapexy-rootd
/data/local/tmp/zapexy_stage2/zapexy-rootd probe
/data/local/tmp/zapexy_stage2/zapexy-rootd install \
  --archive /data/local/tmp/zapexy_stage2/zapexy-pipa-base-arm64.tar.zst \
  --sha256 c42e7bcf4c64016715fd82c7aeccce808a2f48ec1349a2f1b76862b30e3d5de8
/data/local/tmp/zapexy_stage2/zapexy-rootd smoke-test
/data/local/tmp/zapexy_stage2/zapexy-rootd status
'
```
*(If Android's built-in `tar` lacks zstd support, run Termux's `tar`/`zstd` or let `test_stage2_on_device.sh` verify extraction.)*
