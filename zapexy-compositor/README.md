# zapexy-compositor (Stage 3 — ZapexyCompositor Wayland Host)

**Stage Status:** Planned for **Stage 3** (after Stage 0 GPU & `AHardwareBuffer`/`ASurfaceControl` probe telemetry from Xiaomi Pad 6).

## Planned Architecture
- Embedded native Wayland compositor (`libzapexy_compositor.so`, C/C++ or Rust) integrated directly into `zapexy-android` (`SurfaceView` / `ASurfaceControl`).
- Exposes `wl_compositor`, `xdg_shell`, `zwp_linux_dmabuf_v1`, `wl_seat` (touch, multi-touch, stylus/`zwp_tablet_v2`, keyboard, pointer), `zwp_text_input_v3`, and `xdg_output_manager`.
- Designed to host nested **`kwin_wayland`** (`startplasma-wayland`) dynamically sized to both Full-Screen (`2880 × 1800`) and Resizable Windowed viewports.
- Dual graphics backend benchmarks planned for Stage 3:
  - **Path A (Compatibility):** `virglrenderer` / Venus over Unix socket → Android Vulkan/EGL `AHardwareBuffer`.
  - **Path B (Native Adreno):** Freedreno / Turnip over `/dev/kgsl-3d0` → DMA-BUF / `AHardwareBuffer` zero-CPU-copy presentation.
