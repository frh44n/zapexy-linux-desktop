# zapexy-compositor (Stage 3 — ZapexyCompositor Wayland Host)

**Stage Status:** **Built & Host-Verified** — embedded directly into `zapexy-android` (`0.3.0-stage3`). Pending on-device Xiaomi Pad 6 (`pipa`) visual & 144 Hz touch verification.

## Components
- **`scripts/gen_protocol_defs.py` → `include/zapexy/compositor/ProtocolDefs.h`:** Exact opcodes, events, and enums generated directly from official `wayland.xml` + `wayland-protocols` 1.45 (`xdg-shell`, `linux-dmabuf-v1`, `xdg-output-unstable-v1`, `text-input-unstable-v3`).
- **`WireProtocol.h` / `.cpp`:** Zero-dependency Wayland wire framing with `SCM_RIGHTS` FD ancillary passing.
- **`BufferPool.h` / `.cpp`:** Android-owned triple-buffered `AHardwareBuffer` pool + `zapexy-ahb-broker.sock` (`Alloc` / `Submit` / `Release` / `QueryInfo`) exporting `prime` FDs via `SCM_RIGHTS` (respecting Stage 0 hardware finding that `vulkan.adreno.so` `1.1.295` does NOT import raw `DMA_BUF_BIT_EXT`). Includes Linux `memfd` host simulation for x86_64 unit testing.
- **`WaylandServer.h` / `.cpp`:** Multi-client `epoll`-driven Wayland host implementing `wl_display`, `wl_registry`, `wl_compositor`, `wl_surface`, `wl_region`, `wl_subcompositor`, `wl_shm`/`wl_shm_pool`/`wl_buffer`, `wl_output`, `zxdg_output_manager_v1`/`zxdg_output_v1`, `xdg_wm_base`/`xdg_positioner`/`xdg_surface`/`xdg_toplevel`/`xdg_popup`, `zwp_linux_dmabuf_v1`/`zwp_linux_buffer_params_v1`, `wl_seat` (`wl_touch`, `wl_pointer`, `wl_keyboard` with XKB US keymap FD), and `zwp_text_input_manager_v3`.
- **`DemoWaylandClient.h` / `.cpp` + `tools/zapexy_wl_demo_main.cpp`:** Zero-dependency interactive Wayland client used both in-APK (`WL Demo: ON`) and as a standalone binary for testing across the chroot Unix socket.
- **`tests/test_wayland_suite.cpp`:** Compliance suite compiled against real system `libwayland-client` 1.22.0 + `wayland-scanner` generated protocol code.

## Host Build & Test
```bash
cmake -S zapexy-compositor -B out/compositor_host -G Ninja
cmake --build out/compositor_host
ctest --test-dir out/compositor_host --output-on-failure
```
