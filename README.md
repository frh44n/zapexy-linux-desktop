# PROJECT ZAPEXY

**ZAPEXY** is an Android-integrated ARM64 Linux desktop platform targeting the **Xiaomi Pad 6 (`pipa`, Qualcomm Snapdragon 870 / Adreno 650)** using the existing Android kernel and KernelSU root authorization, presenting a full **Arch Linux ARM64 + KDE Plasma 6 (Wayland)** desktop through the native **ZAPEXY Display Engine** without VNC, Termux, Termux:X11, or kernel replacement.

---

## Repository Structure

```
ZAPEXY/
├── zapexy-android/         # Native Android APK (Kotlin + C++20 NDK + JNI) & ZAPEXY Display Engine
├── zapexy-runtime/         # Stage 2: Privileged Rust Chroot / Mount / Process Supervisor (KernelSU)
├── zapexy-compositor/      # Stage 3: ZapexyCompositor Wayland Host & Buffer-Sharing Engine
├── zapexy-linux/           # Stage 1 & 4: Arch Linux ARM64 rootfs builder & KDE Plasma configs
├── zapexy-build-system/    # Reproducible host build scripts & environment verification
└── zapexy-documentation/   # Feasibility report, architecture specs, build & hardware validation guides
```

## Current Status
- **Stage 0 (`zapexy-android/`):** **PASSED on Xiaomi Pad 6 (`pipa`)** — `0.1.1-stage0-fix` verified **`143.8 FPS`** Vulkan `FIFO`, **`350.2 FPS`** Vulkan `MAILBOX`, `AHardwareBuffer` + `EGLImage` + `VkImage` + `ASurfaceControl` **PASS**, `/dev/kgsl-3d0` + `/dev/ion` confirmed (`msm_drm` display-only on `/dev/dri/*`).
- **Stage 1 (`zapexy-linux/`):** **Built & host-verified** — `dist/zapexy-pipa-base-arm64.tar.zst` (`175 MiB`, 148 packages, 17 kernel/firmware packages pruned, `BrokenDeps=0`).
- **Stage 2 (`zapexy-runtime/`):** **PASSED on Xiaomi Pad 6 (`pipa`)** — `dist/zapexy-rootd-arm64` (`408 KB`, zero-dep Rust ARM64 Android PIE); verified real kernel `4.19.325-cip136-st20-perf-g3c936b1dffdb`, SHA-256 rootfs install, `firstboot`, `sysinfo`, `verify-userspace`, `pacman v7.1.0`, and clean 15-mount reverse unmount.
- **Stage 3 (`zapexy-compositor/` + `zapexy-android/`):** **PASSED on Xiaomi Pad 6 (`pipa`)** — `0.3.1-stage3-fix` verified embedded `ZapexyCompositor` (`wayland-zapexy`), `854/854` `wl_shm` commits, `161` input events (`104` demo touches), `1415×1147` windowed landscape `90°` (`142.63 Hz` display, **`0.367 ms` HW GPU exec**, `16,610` frames, `0` errors), and `libwayland-client` `1.22.0` compliance suite **PASSED**. *(Cross-chroot IPC bridge & Path A/B KGSL GPU benchmarks pending next.)*

Next in roadmap order:
- **Stage 4–7:** KDE Plasma 6 integration (`kwin_wayland` nested inside `ZapexyCompositor`), audio/input/hardware, profiling, and production APK UX

## Quick Start

See:
- [Technical Feasibility Report](zapexy-documentation/01_TECHNICAL_FEASIBILITY_REPORT.md)
- [Stage 0 Architecture](zapexy-documentation/02_STAGE0_ARCHITECTURE.md)
- [Stage 0 Build & Validation Guide](zapexy-documentation/03_STAGE0_BUILD_AND_VALIDATION.md)
- [Stage 1 Arch Linux ARM64 Rootfs Report](zapexy-documentation/04_STAGE1_ARCH_ROOTFS.md)
- [Stage 2 Privileged Runtime Report](zapexy-documentation/05_STAGE2_PRIVILEGED_RUNTIME.md)
- [Stage 3 Native Display Integration Report](zapexy-documentation/06_STAGE3_WAYLAND_COMPOSITOR.md)

```bash
# Stage 0 APK
./zapexy-build-system/build_stage0.sh

# Stage 1 Arch Linux ARM64 rootfs
./zapexy-linux/build_stage1_rootfs.sh

# Stage 2 Rust privileged supervisor (ARM64 Android)
./zapexy-build-system/build_stage2.sh

# Stage 3 ZapexyCompositor host tests + APK (0.3.0-stage3)
./zapexy-build-system/build_stage3.sh
```
