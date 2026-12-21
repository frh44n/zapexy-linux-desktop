# ZAPEXY Documentation Index

1. [Technical Feasibility Report](01_TECHNICAL_FEASIBILITY_REPORT.md) — Xiaomi Pad 6 (`pipa`) hardware, Android `4.19.157` KGSL/ION constraints, vendor EGL/Vulkan analysis, `AHardwareBuffer` / `ASurfaceControl` strategy, prior Wayland-on-Android survey, KernelSU security model, and KDE Plasma 6 compatibility.
2. [Stage 0 Architecture & Repository Design](02_STAGE0_ARCHITECTURE.md) — Complete Stage 0 native graphics engine architecture, module tree, and pinned dependency matrix.
3. [Stage 0 Build, Installation, Validation & Benchmarking](03_STAGE0_BUILD_AND_VALIDATION.md) — Step-by-step Linux PC build guide, ADB install steps, Xiaomi Pad 6 validation checklist, and performance benchmarking procedure.
4. [Stage 1 Arch Linux ARM64 Base Rootfs Report](04_STAGE1_ARCH_ROOTFS.md) — Checksum-verified `ArchLinuxARM-aarch64-latest` build, kernel/firmware pruning audit, custom ZAPEXY configs, reproducible packaging, and SHA-256 verification.
5. [Stage 2 Privileged Runtime (`zapexy-rootd`) Report](05_STAGE2_PRIVILEGED_RUNTIME.md) — **PASSED on `pipa`** — zero-dependency Rust supervisor, `SO_PEERCRED` KernelSU auth, isolated `tmpfs` `/dev` mounts, allow-listed execution, and verified on-device ARM64 chroot smoke-test.
6. [Stage 3 Native Display Integration (`ZapexyCompositor`) Report](06_STAGE3_WAYLAND_COMPOSITOR.md) — Embedded C++20 Wayland compositor host, Android-owned `AHardwareBuffer` triple-buffer pool + `SCM_RIGHTS` broker, Vulkan surface compositing pipeline, multi-touch/pointer/keyboard forwarding, and `libwayland-client` compliance suite.
