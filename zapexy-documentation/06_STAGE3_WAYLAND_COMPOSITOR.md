# ZAPEXY Stage 3 — Native Display Integration (`ZapexyCompositor`)

**Status:** **PASSED on Xiaomi Pad 6 (`pipa`)** (`0.3.1-stage3-fix`, `2026-12-21`) — live `ZapexyCompositor` Wayland server, `wl_shm` compositing on Adreno 650 Vulkan, windowed resize (`1415×1147` in landscape `90°`), and `wl_touch` roundtrip verified empirically. *(Cross-chroot IPC bridge and Path A/B KGSL GPU benchmarks pending next.)*

---

## 1. Architecture Locked by Stages 0–2 Hardware Evidence
Verified facts on Xiaomi Pad 6 (`pipa`, real kernel `4.19.325-cip136-st20-perf-g3c936b1dffdb`, SELinux `Enforcing`):
- **GPU:** `Adreno650v3` (`/dev/kgsl-3d0`, `0666`, max `670 MHz`). `/dev/dri/*` binds to `msm_drm` display controller only.
- **Allocator:** `/dev/ion` present; `/dev/dma_heap` absent.
- **Vendor Vulkan `1.1.295`:** `AHardwareBuffer` import **PASS**, `VK_KHR_external_memory_fd` **PASS**, `VK_KHR_external_semaphore_fd` **PASS**, **`VK_EXT_external_memory_dma_buf` NOT importable (`features=0x0`)**.
- **Presentation:** `ASurfaceControl` + `ASurfaceTransaction_setBuffer` **PASS** (`10.38 ms` roundtrip); Vulkan FIFO locked **`143.8 FPS`** at native `1800×2880` / `2880×1800`.

Therefore Stage 3 embeds **`ZapexyCompositor`** directly inside `zapexy-android` (`libzapexy_gfx.so`):
```
Wayland Client (in-APK demo, chroot Arch apps, or Stage 4 kwin_wayland)
  → Unix socket (`wayland-zapexy` + `zapexy-ahb-broker.sock`)
  → ZapexyCompositor (C++20, zero external APK deps, epoll multi-client)
      ├── SHM surface path (Path A / compat): wl_shm → Vulkan staging VkBuffer → VkImage
      └── Android AHB Pool (Path B / zero-copy foundation): triple-buffered AHardwareBuffer + SCM_RIGHTS prime fd export
  → VulkanRenderer (Adreno 650, BGRA/RGBA swizzle shader, VSync-paced wl_surface.frame callbacks @ 144 Hz)
  → Android SurfaceView / ANativeWindow → SurfaceFlinger → Physical Display
```

---

## 2. Implemented Components (`zapexy-compositor/` + `zapexy-android/`)
1. **Spec-Exact Protocol Definitions** ([`gen_protocol_defs.py`](../zapexy-compositor/scripts/gen_protocol_defs.py) → `ProtocolDefs.h`): generated straight from `/usr/share/wayland/wayland.xml` + `wayland-protocols` `1.45`.
2. **Wayland Wire Transport** (`WireProtocol.h` / `.cpp`): 4-byte-aligned framing + `SCM_RIGHTS` FD ancillary passing.
3. **Android-Owned AHB Triple-Buffer Pool & Broker** (`BufferPool.h` / `.cpp`): allocates triple-buffered `AHardwareBuffer`s (`GPU_SAMPLED_IMAGE | GPU_COLOR_OUTPUT | COMPOSER_OVERLAY`), exports prime FDs via `SCM_RIGHTS` on `zapexy-ahb-broker.sock`, and includes `memfd` host simulation for Linux unit tests.
4. **Multi-Client Epoll Wayland Server** (`WaylandServer.h` / `.cpp`):
   - `wl_display`, `wl_registry`, `wl_callback`, `wl_compositor`, `wl_surface`, `wl_region`, `wl_subcompositor`, `wl_subsurface`
   - `wl_shm`, `wl_shm_pool`, `wl_buffer` (`ARGB8888`, `XRGB8888`, `ABGR8888`, `XBGR8888`)
   - `wl_output` + `zxdg_output_manager_v1` / `zxdg_output_v1` (dynamic Fullscreen ↔ Windowed resize & rotation broadcasts)
   - `xdg_wm_base`, `xdg_positioner`, `xdg_surface`, `xdg_toplevel`, `xdg_popup`
   - `zwp_linux_dmabuf_v1` / `zwp_linux_buffer_params_v1` (advertises linear/invalid modifiers; rejects invalid empty imports cleanly with `EV_FAILED`)
   - `wl_seat` + `wl_touch` (multi-touch), `wl_pointer` (mouse motion/buttons/scroll), `wl_keyboard` (with XKB US keymap FD)
   - `zwp_text_input_manager_v3` stub for future Android IME bridge
5. **Vulkan Wayland Surface Compositing Pipeline** (`VulkanRenderer.cpp` + `wayland_surface.vert/.frag`): texture cache keyed by `(uniqueId, w, h)`, dirty-only staging upload, BGRA/RGBA shader swizzle, aspect-preserving window composition, and 144 Hz `wl_surface.frame` pacing. Preserves Stage 0 benchmark mode untouched.
6. **Android Input Forwarding & Controls** (`ZapexySurfaceView.kt`, `NativeDisplayEngine.kt`, `MainActivity.kt`, `activity_main.xml`): forwards touch/multi-touch, mouse, scroll, and hardware keyboard events into `wl_seat`; adds **`Wayland: OFF/ON`** and **`WL Demo: OFF/ON`** controls and live compositor HUD telemetry.
7. **Interactive Wayland Demo Client** (`DemoWaylandClient.cpp` + `tools/zapexy_wl_demo_main.cpp`): zero-dependency client that connects over the real `wayland-zapexy` Unix socket, draws an animated window with title bar, VSync cadence bar, and live touch-ripple rings.

---

## 3. Host Verification (Linux x86_64)
`zapexy_wayland_test` (compiled against real system `libwayland-client` `1.22.0` + `wayland-scanner`):
- `[PASS]` AHB broker `SCM_RIGHTS` `Alloc(640x480)` FD received
- `[PASS]` Bound all 7 core globals (`wl_compositor`, `wl_shm`, `xdg_wm_base`, `wl_seat`, `wl_output`, `zxdg_output_manager_v1`, `zwp_linux_dmabuf_v1`)
- `[PASS]` `wl_output` (`2880x1800@144Hz`), `zxdg_output_v1`, `wl_shm` formats, `linux-dmabuf-v1` modifiers
- `[PASS]` `wl_seat` touch/pointer/keyboard + XKB keymap FD
- `[PASS]` `xdg_toplevel` configure (`2880x1800`) + ack
- `[PASS]` `wl_shm` frame commit, pixel snapshot, `wl_buffer.release`, `wl_callback.done`
- `[PASS]` Dynamic resize broadcast (`2880x1800` → `1600x900` windowed)
- `[PASS]` `wl_touch`, `wl_pointer`, `wl_keyboard` dispatch
- `[PASS]` `linux-dmabuf-v1` invalid empty params rejected with `EV_FAILED`

---

## 4. On-Device Validation Procedure (Xiaomi Pad 6)
1. Install `zapexy-display-engine-stage3-debug.apk` (`0.3.0-stage3`).
2. Launch ZAPEXY and verify Stage 0 scene still runs at `144 Hz` Vulkan.
3. Tap **`WL Demo: ON`** (automatically enables **`Wayland: ON`**).
4. Confirm:
   - An animated desktop-like Wayland window appears with a moving bottom VSync cadence bar.
   - HUD shows `Wayland : clients=1 surf=1 commits=... touch=...` and `Title : ZAPEXY Live Wayland Client`.
   - Touching/dragging inside the window produces live golden ripple rings (proving Android `MotionEvent` → `ZapexyCompositor` `wl_touch` → `DemoWaylandClient` → `wl_shm` → Vulkan `Adreno 650` roundtrip).
   - Toggle **`View: Fullscreen` ↔ `View: Windowed`** and rotate tablet; verify window scales cleanly without crashing.

**Pending next:** Cross-chroot `zapexy-rootd` IPC socket forwarding into `/run/user/1000/wayland-zapexy`, Path A (`virglrenderer`/Venus) vs Path B (Turnip/Freedreno KGSL + `AHardwareBuffer` prime FD) hardware benchmark, and **Stage 4 (KDE Plasma 6 / `kwin_wayland`)**.

---

## 5. Verified On-Device Validation Results (Xiaomi Pad 6 / `pipa`, 2026-12-21)
Executed on physical hardware (`0.3.1-stage3-fix`, `versionCode=4`, `OPPO OPD2515` / `pipa`, `SM8250`, Android 17 API 37, KernelSU `uid=0` `u:r:ksu:s0`, SELinux `Enforcing`):
- **Viewport & Refresh:** `1415×1147` (windowed mode, rotation `90°`), active mode `1800×2880 @ 144 Hz`, Choreographer measured **`142.63 Hz`**.
- **Vulkan / `VK_SUBOPTIMAL_KHR` Fix Verified:** Landscape `90°` windowed rendering sustained **`16,610` total frames** cleanly (`CPU Submit = 0.505 ms`, **`HW GPU Exec = 0.367 ms`**, `Avg Interval = 0.82 ms`, `P95 = 2.49 ms`, `P99 = 3.53 ms`, `1214.1 FPS` uncapped/mailbox or decoupled present; `0` errors).
- **AHB & `ASurfaceControl` Probe:** `AHB Allocate=true`, `EGLImage Import=true`, `Vulkan AHB Import=true`, `ASurfaceControl Tx=true` (`12.8583 ms`), `DMA_BUF_BIT_EXT importable=false`.
- **Stage 3 `ZapexyCompositor` Live Telemetry:**
  - `Running: true | Wayland Mode: true | Demo Client: true`
  - Socket: `/data/user/0/org.zapexy.core/files/zapexy_ipc/wayland-zapexy`
  - AHB Broker: `/data/user/0/org.zapexy.core/files/zapexy_ipc/zapexy-ahb-broker.sock`
  - `Clients / Surfaces / Toplevels: 1 / 1 / 1`
  - `Commits: total=854, shm=854, dmabuf=0, rejected=0`
  - `Inputs Dispatched: 161 | Demo Frames: 854 | Demo Touches: 104`
  - `Client Title: ZAPEXY Live Wayland Client | Error: ''`

*(Notes: Automated `Bench Sweep (8s)` was not included in this exported report; `dmabuf=0` because the in-APK demo client exercises `wl_shm` — Path B `AHardwareBuffer` prime FD / KGSL and cross-chroot socket wiring are the next step before/with Stage 4 KDE Plasma 6.)*

