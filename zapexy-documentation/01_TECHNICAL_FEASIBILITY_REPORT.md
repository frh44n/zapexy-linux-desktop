# PROJECT ZAPEXY — Technical Feasibility Report (Xiaomi Pad 6 / `pipa`)

**Status:** Engineering Baseline & Feasibility Analysis  
**Target Hardware:** Xiaomi Pad 6 (`pipa`, Qualcomm Snapdragon 870 / `SM8250-AC`, Adreno 650v3)  
**Host Environment:** Stock / Rooted Android 13 (MIUI Pad 14) or Android 14 (HyperOS 1/2) with KernelSU  
**Linux Target:** Arch Linux ARM64 (`glibc`) + KDE Plasma 6 (Wayland) via privileged Chroot  

> **On-Device Hardware Update (`2026-12-21`):** Initial Stage 0 telemetry has been collected from the target Xiaomi Pad 6 (`pipa`) via `zapexy_stage0_report_20261221_124918.json`. See **Section 9 — Verified Stage 0 Hardware Evidence** below for empirical findings that supersede stock MIUI/4.19 assumptions (including kernel `5.10.325`, Android `17` / SDK `37`, `/dev/ion` still active with no `/dev/dma_heap/system`, and Qualcomm Vulkan `1.1.295` lacking advertised `VK_EXT_external_memory_dma_buf`).

---

## Executive Summary

Building **ZAPEXY**—an Android-integrated, hardware-accelerated Arch Linux ARM64 + KDE Plasma Wayland desktop environment owned directly by a single Android APK without VNC, Termux, Termux:X11, or kernel replacement—is **technically feasible** on the Xiaomi Pad 6 (`pipa`), **provided the graphics sharing architecture specifically accommodates Qualcomm `msm-4.19` KGSL + ION constraints**.

Critically, public evidence from Qualcomm SM8250/SM8750 Wayland-on-Android efforts (`wlroots-android-bridge`, `anlabwc`, `trierarch`, `mesa-for-android-container`, `android-wayland-apps`, and `DroidDeck` bug reports on Adreno 650 kernel 4.19 devices) reveals a pivotal architectural hazard:

> **The naive assumption that Linux Mesa Turnip DMA-BUFs can always be imported directly via `EGL_EXT_image_dma_buf_import` or `VK_EXT_external_memory_dma_buf` into Android's proprietary Qualcomm graphics stack FAILS or requires non-standard workarounds on Android, especially on kernel 4.19 ION-only devices.**

Therefore, ZAPEXY's **Native Display Engine** and **GPU Engineering** plan are designed around **empirical on-device probing (Stage 0)** and a **multi-tier zero-CPU-copy presentation pipeline** that leverages Android `SurfaceView`, `AHardwareBuffer`, `ASurfaceControl` / `ANativeWindow`, and both Compatibility (VirGL/Venus + `AHardwareBuffer`) and Native Adreno (Turnip/Freedreno over KGSL + DMA-BUF/AHB) paths.

---

## 1. Xiaomi Pad 6 (`pipa`) Hardware & Android Kernel Architecture

| Subsystem | Verified Specification / Finding | Implication for ZAPEXY |
| :--- | :--- | :--- |
| **Device / Board** | Xiaomi Pad 6 (`pipa`, model M82 / 23043RP34G / 23043RP34C) | Single-target optimization is well-scoped; dual panel vendor variants exist (CSOT / Tianma). |
| **SoC / CPU** | Qualcomm Snapdragon 870 (`SM8250-AC`), Kryo 585 (1×3.2 GHz + 3×2.42 GHz + 4×1.80 GHz) | Full ARMv8.2-A `aarch64` (`arm64-v8a`) with strong single-thread performance suitable for KWin + KDE Plasma 6. |
| **GPU** | Qualcomm Adreno 650 (`Adreno650v3`, chip ID `0x06050002`, stock max ~670 MHz) | Mature open-source Mesa `freedreno` (OpenGL) and `turnip` (Vulkan) target (`a6xx` gen3). |
| **Display Panel** | 11.0" IPS LCD, dual-DSI video mode (`mdss_dsi_m82_36_02_0a_dual_dphy_video`), native hardware scanout `1800 × 2880` (portrait), logical landscape `2880 × 1800`, up to 144 Hz | **Pre-rotation & mode control matter:** Android `SurfaceFlinger` / `HWC` expects properly rotated buffers or `SurfaceControl` transforms; MIUI/HyperOS per-app refresh policies may cap apps at 60 Hz unless `Display.Mode` / `Surface.setFrameRate` is explicitly negotiated. |
| **Android Kernel** | `4.19.157-perf` (Xiaomi OSS tree `MiCode/Xiaomi_Kernel_OpenSource`, branch `pipa-t-oss`), A/B partitions | **Critical Constraint:** Kernel 4.19 uses **`/dev/kgsl-3d0`** (Qualcomm proprietary GPU driver, NOT mainline DRM/KMS `/dev/dri/card0`) and **`/dev/ion`** (NOT `/dev/dma_heap/system` introduced in Linux 5.4/5.10). |
| **Root Model** | KernelSU (custom GKI/non-GKI boot patch by user; ZAPEXY itself never modifies boot partitions) | KernelSU grants privileged execution (`uid=0`) and supports custom SELinux policy injection (`ksud sepolicy`) or controlled helper transitions without globally disabling SELinux (`setenforce 0`). |

### Key Kernel 4.19 Constraints Verified
1. **No Mainline DRM/KMS Render Nodes:** Stock Android Qualcomm BSP kernels expose `/dev/kgsl-3d0` rather than `/dev/dri/renderD128`. Linux userspace libraries (e.g., Mesa GBM, `kwin_wayland --drm`, Chromium DMA-BUF probing, `wlroots` DRM backend) fail if they strictly expect DRM ioctls unless routed through KGSL-aware Mesa (`-Dfreedreno-kmds=kgsl,msm`) and a Wayland-nested or Android-backed display host.
2. **ION Instead of `dma_heap`:** On 4.19.157-perf, `/dev/dma_heap/system` is typically absent; Android `gralloc` allocates via `/dev/ion` and shares buffers as `dma_buf` file descriptors wrapped inside Qualcomm vendor `native_handle_t` metadata. Any Linux-side allocator or bridge assuming `/dev/dma_heap/system` will fail (`DroidDeck#2102`).
3. **HyperOS / Android 14 Phantom Process Killer:** On Android 12–14, Android's `ActivityManager` limits untrusted app child processes (`max_phantom_processes = 32` by default) unless processes live under a properly managed root/system helper or foreground service + cgroup awareness. Running the chroot supervisor via a controlled KernelSU privileged helper avoids app-cgroup phantom-process kills while keeping lifecycle bound to the ZAPEXY Foreground Service.

---

## 2. Vendor EGL, Vulkan, KGSL & `AHardwareBuffer` Stack Analysis

### 2.1 Android-Side Proprietary Graphics Stack (`/vendor/lib64/`)
On Snapdragon 870 Android 13/14 devices, Android provides:
- **Vendor EGL / GLES:** Qualcomm Adreno EGL/GLES (`libEGL_adreno.so`, `libGLESv2_adreno.so`) exposing:
  - `EGL_KHR_image_base`, `EGL_ANDROID_image_native_buffer`, `EGL_ANDROID_get_native_client_buffer` (`AHardwareBuffer` → `EGLClientBuffer` → `EGLImageKHR` → `GL_TEXTURE_2D` via `glEGLImageTargetTexture2DOES`)
  - `EGL_ANDROID_native_fence_sync` / `EGL_KHR_fence_sync` (sync fd interop)
  - **Missing on Android EGL:** `EGL_EXT_image_dma_buf_import` and `EGL_EXT_image_dma_buf_import_modifiers` are generally **NOT exposed** by Android's `libEGL` / Qualcomm vendor EGL!
- **Vendor Vulkan:** `vulkan.kona.so` / `vulkan.adreno.so` (Vulkan 1.1 on SM8250 Android 13/14, loaded through `/system/lib64/libvulkan.so`):
  - Advertises `VK_ANDROID_external_memory_android_hardware_buffer`, `VK_KHR_external_memory_fd`, `VK_KHR_external_semaphore_fd`.
  - **Critical Caveat (`VK_EXT_external_memory_dma_buf`):** Qualcomm's Android Vulkan driver often **does NOT advertise** `VK_EXT_external_memory_dma_buf` or `VK_EXT_image_drm_format_modifier` (documented in `DroidDeck#1106` on Adreno 650 / 4.19 and `phiresky/android-wayland-apps` on SM8750). On newer Adreno blobs, `VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT` can still succeed unadvertised; on older Adreno 650 Android 10–13 blobs, bare `DMA_BUF_BIT_EXT` import or missing extensions can cause `vkCreateDevice` or `vkAllocateMemory` failures unless probed dynamically!
- **GL/VK Mixed-API KGSL Hazard:** Testing on Qualcomm Adreno (`phiresky`) showed that mixing Android GLES (`glTexImage2D`) and Vulkan (`vkCmdCopyBufferToImage`) on the same KGSL driver in one process can cause cache/page-table desync corruption. The compositor renderer must standardize on a **single active GPU API per pipeline** (either pure Vulkan or pure EGL/GLES).

### 2.2 `AHardwareBuffer` + `ASurfaceControl` Compatibility
- **`AHardwareBuffer` (`android/hardware_buffer.h`, NDK API 26+):** Allocates GPU-compatible `gralloc` buffers directly on Android (`AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM`, `AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT | AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY`).
- **`ASurfaceControl` & `ASurfaceTransaction` (`android/surface_control.h`, NDK API 29+):**
  - Allows an Android app owning a `SurfaceView` (`SurfaceControl` parent) to attach child `ASurfaceControl` layers and submit `AHardwareBuffer` + `acquire_fence_fd` directly to `SurfaceFlinger` via `ASurfaceTransaction_setBuffer`, `ASurfaceTransaction_setGeometry`, `ASurfaceTransaction_setFrameRate` (API 30+), and `ASurfaceTransaction_setOnComplete` (exact presentation timestamps + vsync backpressure).
  - Enables **direct hardware overlay / HWC scanout** and **bypassing Vulkan/EGL swapchain double-compositing**, while still supporting a standard `ANativeWindow` Vulkan/GLES swapchain inside `SurfaceView` as a rock-solid baseline.
- **Stage 0 Verification Requirement:** Stage 0 MUST test both:
  1. `ANativeWindow` swapchain presentation (Vulkan & EGL/GLES) inside `SurfaceView`, AND
  2. Live `AHardwareBuffer` allocation + import (`EGLImage` & `VkImage`) + `ASurfaceControl` transaction verification on the actual Xiaomi Pad 6 firmware.

---

## 3. Existing Android-to-Wayland Compositor Projects (Prior Art Assessment)

Per Engineering Rule #3, existing open-source projects were surveyed before designing `ZapexyCompositor`:

| Project | Architecture | Strengths | Limitations / Lessons for ZAPEXY |
| :--- | :--- | :--- | :--- |
| **`Xtr126/wlroots-android-bridge` & `labwc-android`** | `wlroots` + `labwc` running natively on Android; uses `minigbm`/`cros_gralloc_handle.h` to extract Gralloc metadata from `AHardwareBuffer` and presents per-window via `ASurfaceControl`. | True zero-copy GPU path with `ASurfaceControl` overlays; clean multi-window model; works with `wlroots`. | Relies on Termux/PRoot tooling (`TermuxAm`, `app_process`), `minigbm` gralloc handle layout assumptions (which vary across Qualcomm `gralloc3`/`gralloc4` vendor handles!), and builds inside Termux. |
| **`taowen/anlabwc`** | Fork of `labwc` + `wlroots` compiled into `libanlabwc.so` embedded directly in Android Activity via `ANativeWindow` (EGL/Pixman + `android_wlegl` / AHB). | Clean single-process APK embedding (`anlabwc_run` on `ANativeWindow`), no external daemon/Termux app, cross-compilable via Meson + NDK. | Bionic libc lacks `shm_open` (requires `memfd_create` patch); does not target full KDE Plasma desktop protocols out of the box. |
| **`GlassHaven/Haven` (#47)** | Cross-compiles `wayland`, `wlroots`, `labwc`, and 20+ C deps as static `.a` libs with Android NDK + Meson for embedding inside an Android app. | Proves full `wlroots` + `labwc` static cross-compilation from Linux host with Android NDK (`memfd_create` patch + optional `librt`). | Still integrating `AHardwareBuffer` + `SurfaceControl` presenter. |
| **`Beauty114514/trierarch-app` & `trierarch-packages`** | Android APK hosting a native Wayland/X11 server + PipeWire + VirGL/AdrenoTools; runs **nested KDE Plasma (`kwin_wayland`)** or Hyprland inside **chroot** / PRoot / DroidSpaces with `lfdevs/mesa-for-android-container`. | **Directly proves Arch Linux ARM64 + KDE Plasma 6 Wayland (`kwin_wayland`) works inside rooted Android chroot using Freedreno + Turnip over KGSL**, with touch/mouse/keyboard/IME/PipeWire. | Still marks nested GPU paths as experimental with intermittent glitches on some devices; uses Termux terminal/Lorie roots for UI components. |
| **`phiresky/android-wayland-apps`** | Rust (`smithay`) Wayland compositor inside Android APK; imports Turnip KGSL DMA-BUFs into Qualcomm proprietary Vulkan (`DMA_BUF_BIT_EXT`), GPU-blits BGRA→RGBA into `AHardwareBuffer`, presents via `ASurfaceTransaction_setBuffer`. | Avoids fragile `minigbm` gralloc handle hacking and avoids GLES/VK KGSL corruption by keeping everything in Vulkan; ~280 µs GPU blit overhead (<2% of 16 ms budget). | Tested on Android 16 / SM8750; needs `VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT` compatibility verified on SM8250 / kernel 4.19. |
| **`zorrobyte/razr-fold-2026-lindroid`** | Allocates `AHardwareBuffer` on Android side, shares DMA-BUF fd into container where Turnip renders into it, presents via `SurfaceFlinger`. | **Reverses allocation direction** so vendor `gralloc` owns the buffer handle—eliminating `AHardwareBuffer_createFromHandle` `EINVAL` rejections! | Early prototype; needs synchronization fence wiring. |

### Architectural Takeaway for ZAPEXY
Combining the best proven ideas across these projects yields a clear, resilient architecture:
- **Host Compositor (`ZapexyCompositor`):** Embedded directly inside `zapexy-android` (`libzapexy_compositor.so`, loaded via JNI onto `SurfaceView`)—using **`wlroots` cross-compiled for Android NDK** (or a clean modular Wayland host in C++/Rust) advertising `wl_compositor`, `xdg_shell`, `zwp_linux_dmabuf_v1`, `zwp_linux_explicit_synchronization_v1`, `wl_seat` (touch, stylus/`zwp_tablet_v2`, pointer, keyboard), `zwp_text_input_v3` (IME), and `xdg_output_manager`.
- **Dual Cross-Process Buffer-Sharing Strategy (Android <-> Chroot):**
  1. **Android-allocated `AHardwareBuffer` pool (or Vulkan DMA-BUF import + GPU blit fallback):** Wait—because `pipa` kernel 4.19 `gralloc` rejects bare KGSL handles in `AHardwareBuffer_createFromHandle`, **either**:
     - **(Path B1 - Native Adreno Zero/One-Copy):** Client inside chroot imports Android-allocated `AHardwareBuffer` DMA-BUF fd into Turnip/Freedreno (`zorrobyte` / `GBM-proxy` pattern) **OR** exports KGSL DMA-BUF fd to `ZapexyCompositor`, which imports it via Qualcomm Vulkan `DMA_BUF_BIT_EXT` and GPU-blits to an `AHardwareBuffer` presented via `ASurfaceTransaction_setBuffer` (`phiresky` pattern).
     - **(Path A - Compatibility VirGL / Venus):** Chroot Mesa `virpipe` / `venus` talks over Unix socket to an in-APK `virglrenderer` host backed by Android's proprietary Adreno Vulkan/EGL context rendering directly to `AHardwareBuffer` / `SurfaceView`. This is completely immune to kernel 4.19 KGSL `dma_buf` interop quirks and serves as our guaranteed compatibility baseline for benchmarking against Path B!

---

## 4. Adreno 650 Linux Driver Compatibility (`Freedreno` + `Turnip` over KGSL)

1. **Chip Support:** Adreno 650 (`0x06050002`, `a650`) is one of the best-supported GPUs in upstream Mesa `freedreno` (OpenGL 4.6 / GLES 3.2) and `turnip` (Vulkan 1.3/1.4).
2. **KGSL Support (`lfdevs/mesa-for-android-container`):**
   - Mesa built with `-Dfreedreno-kmds=kgsl,msm` enables Turnip (`VK`) and Freedreno (`GL`/`GLES`) directly over `/dev/kgsl-3d0` inside an ARM64 `glibc` chroot without any DRM kernel driver.
   - `FD_KGSL_ENABLE_DMABUF=1` enables Freedreno KGSL DMA-BUF export (`winsys_handle.size` populated for Wayland/Gallium consumers).
   - **Known Adreno 650 / Kernel 4.19 Issues to Watch:**
     - **ION vs `dma_heap`:** Mesa builds that attempt `/dev/dma_heap/system` without falling back to KGSL/ION buffer allocation fail on 4.19.157-perf (`DroidDeck#2102`). Mesa's KGSL backend natively uses `IOCTL_KGSL_GPUMEM_ALLOC_ID` / `IOCTL_KGSL_GPUOBJ_ALLOC` + `IOCTL_KGSL_GPUOBJ_EXPORT_DMABUF` (or ION), which must be verified directly against Xiaomi's `4.19.157-perf` `msm_kgsl.h` UAPI!
     - **Zink vs Direct Freedreno:** In a **rooted chroot**, Freedreno (`MESA_LOADER_DRIVER_OVERRIDE=kgsl`) provides native OpenGL ES/OpenGL directly without Zink overhead; Turnip provides native Vulkan. Both must be benchmarked against VirGL/Venus (Path A).
     - **Thermal / Clock Stability:** Adreno 650 stock max clock is 670 MHz; desktop workloads are less bursty than gaming, so sustained thermal throttling on `pipa` must be profiled in Stage 6.

---

## 5. Rooted Chroot Access & Security Model (KernelSU + SELinux)

1. **Why Rooted Chroot Works Here:**
   - Android uses `bionic` libc and App-sandbox SELinux domains (`untrusted_app`), which forbid opening `/dev/kgsl-3d0` in certain ways, forbid mounting `proc`/`sys`/`devpts`, and enforce `W^X`/exec restrictions in app data dirs.
   - A **privileged chroot** (`chroot` into `/data/local/zapexy/rootfs` or `/data/adb/zapexy/rootfs`, mounted with `dev`, `pts`, `proc`, `sys`, `tmpfs /dev/shm`) provides full **ARM64 `glibc`** compatibility for Arch Linux ARM64, `pacman`, `dbus`, `pipewire`, Qt6, and KDE Plasma 6—without `PRoot` `ptrace`/seccomp syscall overhead!
2. **Preserving Android Security & Avoiding Global `setenforce 0`:**
   - **Never disable SELinux globally.** Instead:
     - Use a dedicated native Rust/C++ privileged helper daemon (`zapexy-rootd`) started via KernelSU root authorization (`su` / `ksud`), bound to an explicit UID-verified (`SO_PEERCRED`) Unix domain socket accessible only to the `ZAPEXY` app UID.
     - Apply minimal, scoped KernelSU `ksud sepolicy` live rules (or scoped `magiskpolicy`/policy patches if needed) **only** for the chroot GPU/IPC path (e.g., permitting FD passing across Unix sockets between `zapexy_chroot` and `ZAPEXY` app UID, and `/dev/kgsl-3d0` / `/dev/ion` access inside the chroot domain) without weakening Android app isolation or exposing `/sdcard` / Android private `/data/data` to Linux unless explicitly shared.
   - **Clean Teardown:** `zapexy-rootd` acts as PID/process-group supervisor (or subreaper `PR_SET_CHILD_SUBREAPER`) tied to Android's Foreground Service binder/socket liveness. If the app terminates or crashes, `zapexy-rootd` cleanly sends `SIGTERM` → `SIGKILL` to chroot processes and lazily/cleanly unmounts bind mounts (`umount -R`) in reverse order so no orphaned mounts remain.

---

## 6. KDE Plasma 6 Wayland Compatibility

Running full **KDE Plasma 6** inside an Android-integrated Wayland host presents two architectural options:

1. **Recommended Architecture — Nested `kwin_wayland` inside `ZapexyCompositor`:**
   - `ZapexyCompositor` runs inside the Android APK process, owns the Android `SurfaceView` / `ASurfaceControl` / `AHardwareBuffer` / `AChoreographer` vsync, and exposes a Wayland display socket (`wayland-zapexy`) bind-mounted into the chroot `/run/user/1000/`.
   - Inside the chroot, `dbus-run-session` + `seatd` (or virtual input/DRM-less nested mode) launches **`kwin_wayland --wayland-display wayland-zapexy --width <W> --height <H> --scale <S> --xwayland`** followed by `startplasma-wayland` (or `plasma-session` with `KWIN_DRM_NO_AMS=1` disabled since nested uses KWin's Wayland backend).
   - **Why nested `kwin_wayland` is essential for KDE Plasma:** `plasmashell`, KDE System Settings, KWin effects, window tiling, Breeze SSD decorations, Task Manager, Xwayland integration, and `layer-shell` protocols tightly depend on `kwin_wayland` and KDE-specific Wayland protocols (`org_kde_plasma_shell`, `org_kde_kwin_blur`, `kde_output_device_v2`). Trying to make a third-party `wlroots` compositor natively satisfy all of Plasma 6's internal protocols leads to broken panels, mispositioned menus, and missing window management (`trierarch` proved nested `kwin_wayland` solves this cleanly).
   - **Dynamic Resize & Full-Screen/Windowed Mode:** When Android switches between Full-Screen (`2880 × 1800`) and Windowed mode (arbitrary size `W × H`), `ZapexyCompositor` issues an `xdg_toplevel.configure(W, H)` (and `xdg_output` / `wl_output.mode` update) to `kwin_wayland`, causing KWin + `plasmashell` to dynamically reflow the taskbar, desktop wallpaper, and open Linux windows smoothly.
2. **Gotcha to Mitigate in Stage 4:**
   - `startplasma-wayland` sometimes forces default `1024×768` when invoking `kwin_wayland` nested unless wrapped or configured via KWin `wayland` backend arguments / dynamic `xdg_toplevel` configure events (`KDE Discuss #15366`).
   - D-Bus session bus, `xdg-desktop-portal-kde`, and `systemd --user` replacement (`turnstile` / `dbus-launch` / lightweight service supervisor since chroot runs without full PID 1 systemd unless containerized) must be configured in the Arch rootfs.

---

## 7. Full-Screen and Windowed Display Modes

| Requirement | Implementation Mechanism on Xiaomi Pad 6 (`pipa`) |
| :--- | :--- |
| **Full-Screen Mode** | `WindowCompat.setDecorFitsSystemWindows(window, false)`, `WindowInsetsControllerCompat.hide(systemBars())`, `LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES`. `SurfaceView` occupies `2880 × 1800` physical pixels in landscape (or `1800 × 2880` in portrait). |
| **Windowed Mode** | Two complementary capabilities:<br>1. **Android System Multi-Window / HyperOS Workstation Freeform:** `android:resizeableActivity="true"` + `configChanges="orientation|screenSize|smallestScreenSize|screenLayout|..."` keeps `ZapexyNativeEngine` alive across arbitrary window resizes.<br>2. **In-App Floating Resizable Desktop Viewport:** A resizable frame inside the app UI exercising `SurfaceHolder.Callback.surfaceChanged(format, w, h)` dynamically across arbitrary aspect ratios and resolutions without Activity recreation. |
| **Up to 144 Hz Frame Pacing** | Query `display.supportedModes`, request highest matching `Display.Mode` (`preferredDisplayModeId`) + `Surface.setFrameRate(hz, FRAME_RATE_COMPATIBILITY_FIXED_SOURCE, CHANGE_FRAME_RATE_ALWAYS)`, drive render loop via `Choreographer` / `AChoreographer` vsync callbacks and `ASurfaceTransaction_setOnComplete` / Vulkan FIFO/Mailbox pacing. |
| **Rotation** | Native C++ engine handles `surfaceChanged(w, h)` swapchain/viewport rebuilds cleanly and queries `VkSurfaceCapabilitiesKHR.currentTransform` (or handles `ANativeWindow` pre-transform) to avoid tearing or aspect distortion during 90°/180°/270° rotation. |

---

## 8. Feasibility Verdict & Risk Matrix

| Risk | Severity | Mitigation Strategy |
| :--- | :--- | :--- |
| **Kernel `4.19.157` lacks `/dev/dma_heap` and older `vulkan.adreno.so` lacks `VK_EXT_external_memory_dma_buf`** | **HIGH** | Stage 0 empirically probes Android Vulkan/EGL extensions and `AHardwareBuffer` interop on `pipa`. Stage 3 supports both **Android-owned `AHardwareBuffer` sharing** AND **VirGL/Venus over Unix socket** as guaranteed fallback. |
| **HyperOS / MIUI caps third-party APKs at 60 Hz** | **MEDIUM** | Stage 0 enumerates `Display.getSupportedModes()`, sets `preferredDisplayModeId` and `Surface.setFrameRate()`, and measures actual `Choreographer` vsync period to verify whether 120 Hz / 144 Hz is active. |
| **Mixing GLES and Vulkan on KGSL causes driver corruption** | **HIGH** | Stage 0 cleanly isolates Vulkan and EGL/GLES backends; Stage 3 compositor keeps all buffer blits and client presentation within a single GPU API (Vulkan-only or EGL-only). |
| **SELinux blocks `/dev/kgsl-3d0` or Unix FD passing between chroot and APK** | **MEDIUM** | `zapexy-rootd` uses KernelSU scoped policy rules (`ksud sepolicy`) rather than `setenforce 0`; validated in Stage 2 before Stage 3. |
| **KDE Plasma 6 expects `systemd --user` / `logind`** | **MEDIUM** | Use `dbus-run-session`, `seatd` (or headless/nested KWin seat), and `elogind`/compat shims in `zapexy-linux` Arch image (Stage 1/4). |

**Conclusion:** Proceed immediately with **Stage 0 (`ZAPEXY Graphics Core APK`)** to collect verified empirical measurements from the user's actual Xiaomi Pad 6 (`pipa`) hardware before locking in Stage 2/3 buffer-sharing code.

---

## 9. Verified Stage 0 Hardware Evidence (`pipa`, `2026-12-21`)

Sources:
- `zapexy_stage0_report_20261221_124918.json` (Portrait `1800×2880`, Vulkan `FIFO`)
- `zapexy_stage0_report_20261221_125600.json` (Landscape `2880×1800`, Vulkan `MAILBOX`, KernelSU Root Probe)

### 9.1 Verified Environment, Kernel & Root Access
- **Hardware / Props:** `device=pipa`, `board=kona`, `socModel=SM8250` (reported props `OPPO OPD2515`, likely custom ROM / prop spoof), `arm64-v8a`, 8 online cores, max CPU clock `3187 MHz`.
- **Android / Kernel:** **Android 17 (API 37)** running **Linux `5.10.325`** (`#13 SMP PREEMPT Sat Nov 21 10:38:18 CET 2026`, `aarch64`).
- **KernelSU Root & SELinux (verified via `Probe Root (KSU)`):**
  - `uid=0(root) gid=0(root) context=u:r:ksu:s0`
  - **SELinux mode:** **`Enforcing`** (must stay enforcing; use scoped `ksud sepolicy` rules in Stage 2).
- **Graphics & Memory Allocator Device Nodes (verified as root):**
  - `/dev/kgsl-3d0`: `crw-rw-rw- 1 system system u:object_r:gpu_device:s0 503, 0` — `gpu_model=Adreno650v3`, `max_gpuclk=670000000` Hz (670 MHz).
  - `/dev/ion`: `crw-rw-r-- 1 system system u:object_r:ion_device:s0 10, 61` — ION allocator is **still used** even on kernel `5.10.325`.
  - `/dev/dma_heap`: **absent (`No such file or directory`)** — confirms ZAPEXY must **not** assume `dma_heap` availability.
  - **`/dev/dri/card0`:** `crw-rw-rw- 1 root graphics u:object_r:graphics_device:s0 226, 0` — bound to **`msm_drm`** (`qcom,mdss_mdp@ae00000`, `OF_COMPATIBLE_0=qcom,sde-kms`).
  - **`/dev/dri/renderD128`:** `crw-rw-rw- 1 root graphics u:object_r:graphics_device:s0 226, 128` — **also bound to `msm_drm` (`qcom,sde-kms`, display/MDSS controller only, NOT an Adreno 3D GPU DRM node!)**. All 3D GPU rendering MUST go through **`/dev/kgsl-3d0`**.

### 9.2 Verified Display Modes, Rotation & Vulkan Stack
- **Supported Display Modes (native `1800×2880` panel):** `144 Hz (id=2)`, `120 Hz (id=1)`, `90 Hz (id=3)`, `60 Hz (id=4)`.
- **Landscape `2880×1800` @ `144 Hz` Verified:** `surfaceViewport=2880x1800`, `swapchainExtent=2880x1800`, `rotationDegrees=90`, **`measuredDisplayVsyncHz=143.77 Hz`**.
- **Vulkan Physical Device:** **`Adreno (TM) 650`** (`vendorId=0x5143`, `deviceId=0x6050002`, **`apiVersion=1.1.295`**), hardware timestamp queries supported (`52.0833 ns/tick`, 19.2 MHz).
- **Vulkan Present Modes Verified:** `FIFO` and **`MAILBOX`**.
- **Vulkan External Memory Extensions:**
  - `VK_ANDROID_external_memory_android_hardware_buffer`: **`true`**
  - `VK_KHR_external_memory_fd`: **`true`**
  - `VK_KHR_external_semaphore_fd`: **`true`**
  - `VK_EXT_external_memory_dma_buf`: **`false`** *(not advertised!)*
  - `VK_EXT_image_drm_format_modifier`: **`false`** *(not advertised!)*

### 9.3 Verified EGL / OpenGL ES 3.2 Stack
- **Renderer:** `Adreno (TM) 650`
- **Version:** `OpenGL ES 3.2 V@0819.0.2 (GIT@651341e91d, I8d46b3bbb7, 1754290135) (Date:08/04/25)`
- **Extensions:** `EGL_ANDROID_get_native_client_buffer=true`, `EGL_ANDROID_image_native_buffer=true`, `EGL_ANDROID_native_fence_sync=true`, `GL_EXT_memory_object_fd=true`, `GL_EXT_disjoint_timer_query=true`, **`EGL_EXT_image_dma_buf_import=false`**.

### 9.4 Verified Automated Benchmark Sweep (`0.1.1-stage0-fix`, `1800×2880` Native)
| Backend / Present Mode | FPS | Avg Interval | P99 Interval | CPU Submit | HW GPU Exec | Notes |
| :--- | :---: | :---: | :---: | :---: | :---: | :--- |
| **Vulkan `FIFO` (VSync)** | **`143.8`** | `6.96 ms` | `8.34 ms` | `6.94 ms` | **`4.74 ms`** | Locked native **144 Hz** on Adreno 650 |
| **Vulkan Uncapped (`MAILBOX`)** | **`350.2`** | `2.86 ms` | `4.88 ms` | `2.84 ms` | **`2.83 ms`** | Live snapshot: `670` frames, `σ=0.41 ms`, **`0` missed** |
| **OpenGL ES 3.2 VSync** | **`60.6`** | `16.49 ms` | `20.07 ms` | `16.48 ms` | **`4.72 ms`** | GPU cost matches Vulkan, but EGL VSync capped at ~60 Hz |

> **Engineering Takeaway:** Adreno 650 renders the full `1800×2880` layered compositor stress scene in **`2.83–4.74 ms`** on hardware — providing massive headroom for `144 Hz` desktop compositing. **Vulkan** is the clear primary compositor backend over EGL/GLES because it locks cleanly at `143.8 Hz` (`FIFO`) and reaches `350.2 FPS` (`MAILBOX`), whereas EGL VSync fell back to `60.6 Hz`.

### 9.5 Verified `AHardwareBuffer` & `ASurfaceControl` Empirical Probe (**DECISIVE FOR STAGE 3**)
| Probe Check | Result | Empirical Detail |
| :--- | :--- | :--- |
| `AHardwareBuffer_allocate` | **PASS** | `256×256 RGBA_8888`, `stride=256`, `usage=0xb00` (`GPU_SAMPLED_IMAGE \| GPU_COLOR_OUTPUT \| COMPOSER_OVERLAY`) |
| `EGLImageKHR` import (GLES) | **PASS** | `AHardwareBuffer → EGLClientBuffer → EGLImageKHR → GL_TEXTURE_2D` FBO complete |
| `VkImage` AHB import (Vulkan) | **PASS** | `AHardwareBuffer → VkImage` bound (`allocSize=262144`, `vkFormat=37` / `R8G8B8A8_UNORM`) |
| `VK_EXT_external_memory_dma_buf` / `DMA_BUF_BIT_EXT` | **FAIL** | `EXT_dma_buf advertised=no`, `KHR_external_memory_fd=yes`, `DMA_BUF_BIT_EXT importable=no (features=0x0)` |
| `ASurfaceControl` / `ASurfaceTransaction` | **PASS** | Presented directly to `SurfaceFlinger` (`roundtrip=10.3831 ms`, `latchNs=3629179379551`) |

> **Stage 0 Sign-Off: PASSED (`2026-12-21`)**  
> **Stage 3 Architecture Locked by Hardware Evidence:**  
> Because `vulkan.adreno.so` (`1.1.295`) reports `VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT` **non-importable (`features=0x0`)**, Stage 3 **`ZapexyCompositor` MUST NOT rely on importing raw Linux KGSL DMA-BUFs into Android Vulkan**.  
> Instead, Stage 3 will use **Android-owned `AHardwareBuffer` pools** + **Vulkan** + **`ASurfaceTransaction_setBuffer`**:
> - **Path B (Primary — Zero-CPU-Copy Native Adreno):** Android allocates `AHardwareBuffer`, shares its `dma_buf` fd via `SCM_RIGHTS` into the chroot where Turnip/Freedreno renders directly over `/dev/kgsl-3d0`, and `ZapexyCompositor` presents that exact `AHardwareBuffer` + fence via `ASurfaceTransaction_setBuffer`.
> - **Path A (Compatibility Fallback):** In-APK `virglrenderer`/Venus renders into the same proven `AHardwareBuffer` targets and presents via `ASurfaceTransaction_setBuffer`.

*Verified `renderD128` finding:* Both `/dev/dri/card0` and `/dev/dri/renderD128` bind to `msm_drm` (`qcom,mdss_mdp@ae00000` / `qcom,sde-kms` — display controller only). Therefore, **Linux chroot GPU acceleration MUST use `/dev/kgsl-3d0` (Mesa KGSL backend)**, and **Android `SurfaceFlinger` retains sole ownership of the MDSS display controller**.

*Verified kernel version (Stage 2 root probe, 2026-12-21):* From root (`zapexy-rootd probe` and inside the chroot), `/proc/sys/kernel/osrelease` reports **`4.19.325-cip136-st20-perf-g3c936b1dffdb`** (`aarch64`), consistent with the presence of `/dev/ion` and absence of `/dev/dma_heap`. The `5.10.325` string seen earlier in the untrusted app sandbox was spoofed/filtered.



