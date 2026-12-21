# ZAPEXY Stage 4 — KDE Plasma 6 Desktop & Cross-Chroot IPC Bridge

**Status:** Built & host-verified (`0.4.0-stage4`, `versionCode=5`); **pending on-device Xiaomi Pad 6 (`pipa`) validation** of cross-chroot Wayland socket IPC, Arch Linux ARM64 KDE Plasma 6 installation, and live nested `kwin_wayland` startup.

---

## 1. Architecture
Stage 4 connects the verified Stage 2 privileged runtime (`zapexy-rootd`) and Stage 3 embedded Wayland compositor (`ZapexyCompositor`) directly to **Arch Linux ARM64 + KDE Plasma 6 (Wayland)** with **zero manual terminal file copying**:

```
ZAPEXY Android APK (0.4.0-stage4)
  ├── assets/zapexy-rootd-arm64 (v0.4.0-stage4, 412 KB, bundled)
  ├── assets/zapexy-pipa-kde-overlay-arm64.tar.zst (4.1 KB, SHA-256 verified)
  ├── KdeDesktopBridge.kt (allow-listed KernelSU actions only)
  └── ZapexyCompositor (/data/user/0/org.zapexy.core/files/zapexy_ipc/wayland-zapexy)
           ▲
           │  bind-mounted directly into <rootfs>/run/user/1000 (app ownership preserved)
           ▼
Arch Linux ARM64 Chroot (/data/local/zapexy/rootfs, uid=1000 zapexy)
  ├── /usr/local/bin/zapexy-wayland-probe
  ├── /usr/local/bin/zapexy-install-kde     (curated KDE Plasma 6 Wayland package set)
  ├── /usr/local/bin/zapexy-plasma-session  (--software default | --kgsl experimental)
  └── kwin_wayland (nested) → plasmashell → Konsole / Dolphin / Kate / Qt6 Wayland apps
```

### Security & Isolation Preserved
- **No arbitrary shell execution:** `zapexy-rootd` only accepts fixed allow-listed actions (`firstboot`, `sysinfo`, `pacman-version`, `verify-userspace`, `check-network`, `wl-probe`, `install-kde`, `start-kde`, `start-kde-kgsl`, `stop-kde`, `kde-status`).
- **App data ownership intact:** When `--ipc-dir` points to the Android app's `filesDir/zapexy_ipc`, `zapexy-rootd` skips `chown`/`chmod 0700` so the app retains ownership while `WaylandServer` sets traversal mode `0755` on the socket directory and `0666` on `wayland-zapexy`.
- **SELinux remains `Enforcing`:** Never runs `setenforce 0`.
- **Verified vs Experimental Graphics Paths:**
  - **Default (`--software` / `KWIN_COMPOSE=Q`):** `kwin_wayland` renders via `wl_shm` into our **Stage 3-verified `ZapexyCompositor` Vulkan pipeline** (`0.367 ms` HW GPU exec on Adreno 650).
  - **Experimental (`--kgsl` / `KWIN_COMPOSE=O2ES`):** Exposes `/dev/kgsl-3d0` with `MESA_LOADER_DRIVER_OVERRIDE=kgsl`, `FD_KGSL_ENABLE_DMABUF=1` for upcoming Stage 5/6 native Turnip/Freedreno benchmarking.

---

## 2. Implemented Deliverables
- **Bundled runtime:** `zapexy-runtime` v0.4.0-stage4 (`--ipc-dir`, `apply-overlay`, 6 new KDE/Wayland allow-listed actions, `status` reports `overlay_present` & `kde_present`).
- **Stage 4 KDE Overlay (`zapexy-linux/build_stage4_kde_overlay.sh`):**
  - Scripts: `zapexy-install-kde`, `zapexy-plasma-session`, `zapexy-wayland-probe`, `zapexy-kde-status`, `zapexy-sysinfo`.
  - Branded configs: `kwinrc` (`MaxFPS=144`, `LatencyPolicy=Low`, blur disabled for nested smoothness), `kdeglobals` (`BreezeDark`, `ScaleFactor=1.5`), `kscreenlockerrc` (autolock disabled inside chroot), `zapexy-terminal.desktop`.
- **Self-contained APK (`0.4.0-stage4`):**
  - Bundles `zapexy-rootd-arm64` + `zapexy-pipa-kde-overlay-arm64.tar.zst` + `.sha256` inside `app/src/main/assets/`.
  - Adds **`Probe IPC`**, **`Install KDE`**, **`Start KDE`**, and **`Stop KDE`** controls + scrollable log dialogs in `MainActivity.kt` / `KdeDesktopBridge.kt`.
  - Edge-to-edge fullscreen desktop scaling (`fitScale = 1.0f` in fullscreen, `0.94f` in windowed) synchronized between `VulkanRenderer.cpp` and `EngineController.cpp` touch mapping.

---

## 3. On-Device Validation Steps (Xiaomi Pad 6)
Prerequisites: Stage 1 Arch Linux ARM64 rootfs already installed at `/data/local/zapexy/rootfs` (verified in Stage 2).

1. Install **`zapexy-kde-stage4-debug.apk`** (`0.4.0-stage4`).
2. Tap **`Probe IPC`** and grant KernelSU root if prompted.
   - Automatically deploys bundled `zapexy-rootd` v0.4.0-stage4 + SHA-256-verified KDE overlay into `/data/local/zapexy/`.
   - Verifies `wayland_socket=present` and `wayland_connect=OK` as chroot `uid=1000(zapexy)`.
3. Tap **`Install KDE`** (keep screen on & tablet connected to Wi-Fi; downloads Arch Linux ARM64 KDE Plasma 6 packages via `pacman`).
4. Tap **`Start KDE`** — automatically enables **`Wayland: ON`** and launches nested KDE Plasma 6 inside `ZapexyCompositor`.
5. Tap **`Hide HUD`** to inspect the desktop, and **`Stop KDE`** when finished for clean process teardown and unmount.

*(If `Probe IPC` reports `Permission denied` on `wayland_connect` due to SELinux `app_data_file` labeling on your ROM, share the dialog log — we'll add the exact minimal `ksud sepolicy` rule or switch to a shared `/data/local/zapexy/ipc` socket path.)*
