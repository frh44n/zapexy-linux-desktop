#include "zapexy/compositor/BufferPool.h"
#include "zapexy/compositor/WaylandServer.h"
#include "zapexy/compositor/WireProtocol.h"

#include <wayland-client.h>
#include "xdg-shell-client-protocol.h"
#include "linux-dmabuf-v1-client-protocol.h"
#include "xdg-output-unstable-v1-client-protocol.h"

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>

using namespace zapexy::compositor;

struct ClientCtx {
    struct wl_compositor* compositor = nullptr;
    struct wl_shm* shm = nullptr;
    struct xdg_wm_base* wm_base = nullptr;
    struct wl_seat* seat = nullptr;
    struct wl_output* output = nullptr;
    struct zxdg_output_manager_v1* xdg_out_mgr = nullptr;
    struct zwp_linux_dmabuf_v1* dmabuf = nullptr;

    struct wl_touch* touch = nullptr;
    struct wl_pointer* pointer = nullptr;
    struct wl_keyboard* keyboard = nullptr;

    uint32_t shm_formats = 0;
    int dmabuf_formats = 0;
    int dmabuf_modifiers = 0;
    int output_w = 0;
    int output_h = 0;
    int output_refresh = 0;
    int output_scale = 0;
    int xdg_logical_w = 0;
    int xdg_logical_h = 0;
    uint32_t seat_caps = 0;

    bool xdg_configured = false;
    uint32_t configure_serial = 0;
    int toplevel_w = 0;
    int toplevel_h = 0;
    bool buffer_released = false;
    bool frame_done = false;
    bool keymap_received = false;
    bool touch_down_received = false;
    bool touch_up_received = false;
    bool pointer_motion_received = false;
    bool key_received = false;
    bool dmabuf_failed_received = false;
    bool dmabuf_created_received = false;
    double last_touch_x = 0.0;
    double last_touch_y = 0.0;
    uint32_t last_key = 0;
};

static void on_registry_global(void* data, struct wl_registry* reg, uint32_t name,
                               const char* iface, uint32_t ver) {
    auto* c = static_cast<ClientCtx*>(data);
    if (strcmp(iface, wl_compositor_interface.name) == 0) {
        c->compositor = static_cast<wl_compositor*>(wl_registry_bind(reg, name, &wl_compositor_interface, ver < 4 ? ver : 4));
    } else if (strcmp(iface, wl_shm_interface.name) == 0) {
        c->shm = static_cast<wl_shm*>(wl_registry_bind(reg, name, &wl_shm_interface, 1));
    } else if (strcmp(iface, xdg_wm_base_interface.name) == 0) {
        c->wm_base = static_cast<xdg_wm_base*>(wl_registry_bind(reg, name, &xdg_wm_base_interface, ver < 3 ? ver : 3));
    } else if (strcmp(iface, wl_seat_interface.name) == 0) {
        c->seat = static_cast<wl_seat*>(wl_registry_bind(reg, name, &wl_seat_interface, ver < 7 ? ver : 7));
    } else if (strcmp(iface, wl_output_interface.name) == 0) {
        c->output = static_cast<wl_output*>(wl_registry_bind(reg, name, &wl_output_interface, ver < 4 ? ver : 4));
    } else if (strcmp(iface, zxdg_output_manager_v1_interface.name) == 0) {
        c->xdg_out_mgr = static_cast<zxdg_output_manager_v1*>(wl_registry_bind(reg, name, &zxdg_output_manager_v1_interface, ver < 3 ? ver : 3));
    } else if (strcmp(iface, zwp_linux_dmabuf_v1_interface.name) == 0) {
        c->dmabuf = static_cast<zwp_linux_dmabuf_v1*>(wl_registry_bind(reg, name, &zwp_linux_dmabuf_v1_interface, ver < 3 ? ver : 3));
    }
}
static void on_registry_remove(void*, struct wl_registry*, uint32_t) {}
static const struct wl_registry_listener kRegListener = { on_registry_global, on_registry_remove };

static void on_shm_format(void* data, struct wl_shm*, uint32_t) {
    static_cast<ClientCtx*>(data)->shm_formats++;
}
static const struct wl_shm_listener kShmListener = { on_shm_format };

static void on_output_geom(void*, struct wl_output*, int32_t, int32_t, int32_t, int32_t,
                           int32_t, const char*, const char*, int32_t) {}
static void on_output_mode(void* data, struct wl_output*, uint32_t, int32_t w, int32_t h, int32_t refresh) {
    auto* c = static_cast<ClientCtx*>(data);
    c->output_w = w;
    c->output_h = h;
    c->output_refresh = refresh;
}
static void on_output_done(void*, struct wl_output*) {}
static void on_output_scale(void* data, struct wl_output*, int32_t factor) {
    static_cast<ClientCtx*>(data)->output_scale = factor;
}
static void on_output_name(void*, struct wl_output*, const char*) {}
static void on_output_desc(void*, struct wl_output*, const char*) {}
static const struct wl_output_listener kOutListener = {
    on_output_geom, on_output_mode, on_output_done, on_output_scale, on_output_name, on_output_desc
};

static void on_xdg_out_pos(void*, struct zxdg_output_v1*, int32_t, int32_t) {}
static void on_xdg_out_size(void* data, struct zxdg_output_v1*, int32_t w, int32_t h) {
    auto* c = static_cast<ClientCtx*>(data);
    c->xdg_logical_w = w;
    c->xdg_logical_h = h;
}
static void on_xdg_out_done(void*, struct zxdg_output_v1*) {}
static void on_xdg_out_name(void*, struct zxdg_output_v1*, const char*) {}
static void on_xdg_out_desc(void*, struct zxdg_output_v1*, const char*) {}
static const struct zxdg_output_v1_listener kXdgOutListener = {
    on_xdg_out_pos, on_xdg_out_size, on_xdg_out_done, on_xdg_out_name, on_xdg_out_desc
};

static void on_dmabuf_format(void* data, struct zwp_linux_dmabuf_v1*, uint32_t) {
    static_cast<ClientCtx*>(data)->dmabuf_formats++;
}
static void on_dmabuf_mod(void* data, struct zwp_linux_dmabuf_v1*, uint32_t, uint32_t, uint32_t) {
    static_cast<ClientCtx*>(data)->dmabuf_modifiers++;
}
static const struct zwp_linux_dmabuf_v1_listener kDmabufListener = { on_dmabuf_format, on_dmabuf_mod };

static void on_dmabuf_created(void* data, struct zwp_linux_buffer_params_v1*, struct wl_buffer* buf) {
    static_cast<ClientCtx*>(data)->dmabuf_created_received = true;
    wl_buffer_destroy(buf);
}
static void on_dmabuf_failed(void* data, struct zwp_linux_buffer_params_v1*) {
    static_cast<ClientCtx*>(data)->dmabuf_failed_received = true;
}
static const struct zwp_linux_buffer_params_v1_listener kDmabufParamsListener = {
    on_dmabuf_created, on_dmabuf_failed
};

static void on_seat_caps(void* data, struct wl_seat*, uint32_t caps) {
    static_cast<ClientCtx*>(data)->seat_caps = caps;
}
static void on_seat_name(void*, struct wl_seat*, const char*) {}
static const struct wl_seat_listener kSeatListener = { on_seat_caps, on_seat_name };

static void on_touch_down(void* data, struct wl_touch*, uint32_t, uint32_t, struct wl_surface*,
                          int32_t, wl_fixed_t x, wl_fixed_t y) {
    auto* c = static_cast<ClientCtx*>(data);
    c->touch_down_received = true;
    c->last_touch_x = wl_fixed_to_double(x);
    c->last_touch_y = wl_fixed_to_double(y);
}
static void on_touch_up(void* data, struct wl_touch*, uint32_t, uint32_t, int32_t) {
    static_cast<ClientCtx*>(data)->touch_up_received = true;
}
static void on_touch_motion(void*, struct wl_touch*, uint32_t, int32_t, wl_fixed_t, wl_fixed_t) {}
static void on_touch_frame(void*, struct wl_touch*) {}
static void on_touch_cancel(void*, struct wl_touch*) {}
static void on_touch_shape(void*, struct wl_touch*, int32_t, wl_fixed_t, wl_fixed_t) {}
static void on_touch_orient(void*, struct wl_touch*, int32_t, wl_fixed_t) {}
static const struct wl_touch_listener kTouchListener = {
    on_touch_down, on_touch_up, on_touch_motion, on_touch_frame, on_touch_cancel, on_touch_shape, on_touch_orient
};

static void on_ptr_enter(void*, struct wl_pointer*, uint32_t, struct wl_surface*, wl_fixed_t, wl_fixed_t) {}
static void on_ptr_leave(void*, struct wl_pointer*, uint32_t, struct wl_surface*) {}
static void on_ptr_motion(void* data, struct wl_pointer*, uint32_t, wl_fixed_t, wl_fixed_t) {
    static_cast<ClientCtx*>(data)->pointer_motion_received = true;
}
static void on_ptr_button(void*, struct wl_pointer*, uint32_t, uint32_t, uint32_t, uint32_t) {}
static void on_ptr_axis(void*, struct wl_pointer*, uint32_t, uint32_t, wl_fixed_t) {}
static void on_ptr_frame(void*, struct wl_pointer*) {}
static void on_ptr_axis_src(void*, struct wl_pointer*, uint32_t) {}
static void on_ptr_axis_stop(void*, struct wl_pointer*, uint32_t, uint32_t) {}
static void on_ptr_axis_disc(void*, struct wl_pointer*, uint32_t, int32_t) {}
static void on_ptr_axis_v120(void*, struct wl_pointer*, uint32_t, int32_t) {}
static void on_ptr_axis_rel(void*, struct wl_pointer*, uint32_t, uint32_t) {}
static const struct wl_pointer_listener kPtrListener = {
    on_ptr_enter, on_ptr_leave, on_ptr_motion, on_ptr_button, on_ptr_axis,
    on_ptr_frame, on_ptr_axis_src, on_ptr_axis_stop, on_ptr_axis_disc, on_ptr_axis_v120, on_ptr_axis_rel
};

static void on_kb_keymap(void* data, struct wl_keyboard*, uint32_t fmt, int32_t fd, uint32_t sz) {
    auto* c = static_cast<ClientCtx*>(data);
    if (fmt == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 && sz > 0 && fd >= 0) {
        c->keymap_received = true;
    }
    if (fd >= 0) close(fd);
}
static void on_kb_enter(void*, struct wl_keyboard*, uint32_t, struct wl_surface*, struct wl_array*) {}
static void on_kb_leave(void*, struct wl_keyboard*, uint32_t, struct wl_surface*) {}
static void on_kb_key(void* data, struct wl_keyboard*, uint32_t, uint32_t, uint32_t key, uint32_t) {
    auto* c = static_cast<ClientCtx*>(data);
    c->key_received = true;
    c->last_key = key;
}
static void on_kb_mods(void*, struct wl_keyboard*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) {}
static void on_kb_repeat(void*, struct wl_keyboard*, int32_t, int32_t) {}
static const struct wl_keyboard_listener kKbListener = {
    on_kb_keymap, on_kb_enter, on_kb_leave, on_kb_key, on_kb_mods, on_kb_repeat
};

static void on_wm_ping(void*, struct xdg_wm_base* wm, uint32_t serial) {
    xdg_wm_base_pong(wm, serial);
}
static const struct xdg_wm_base_listener kWmListener = { on_wm_ping };

static void on_xdg_surf_cfg(void* data, struct xdg_surface* xs, uint32_t serial) {
    auto* c = static_cast<ClientCtx*>(data);
    c->xdg_configured = true;
    c->configure_serial = serial;
    xdg_surface_ack_configure(xs, serial);
}
static const struct xdg_surface_listener kXdgSurfListener = { on_xdg_surf_cfg };

static void on_tl_cfg(void* data, struct xdg_toplevel*, int32_t w, int32_t h, struct wl_array*) {
    auto* c = static_cast<ClientCtx*>(data);
    c->toplevel_w = w;
    c->toplevel_h = h;
}
static void on_tl_close(void*, struct xdg_toplevel*) {}
static void on_tl_bounds(void*, struct xdg_toplevel*, int32_t, int32_t) {}
static void on_tl_caps(void*, struct xdg_toplevel*, struct wl_array*) {}
static const struct xdg_toplevel_listener kTlListener = { on_tl_cfg, on_tl_close, on_tl_bounds, on_tl_caps };

static void on_buf_release(void* data, struct wl_buffer*) {
    static_cast<ClientCtx*>(data)->buffer_released = true;
}
static const struct wl_buffer_listener kBufListener = { on_buf_release };

static void on_frame_done(void* data, struct wl_callback* cb, uint32_t) {
    static_cast<ClientCtx*>(data)->frame_done = true;
    wl_callback_destroy(cb);
}
static const struct wl_callback_listener kFrameListener = { on_frame_done };

static void testAhbBrokerClient(const std::string& brokerPath) {
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    assert(fd >= 0);
    struct sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, brokerPath.c_str(), brokerPath.size() + 1);
    assert(connect(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) == 0);

    BrokerRequest req{};
    req.cmd = static_cast<uint32_t>(BrokerCmd::Alloc);
    req.width = 640;
    req.height = 480;
    req.format = 1;
    assert(sendSocketMsg(fd, reinterpret_cast<const uint8_t*>(&req), sizeof(req), {}));

    std::vector<uint8_t> rx;
    std::deque<int> fds;
    while (rx.size() < sizeof(BrokerResponse)) {
        ssize_t n = recvSocketMsg(fd, rx, fds);
        assert(n > 0);
    }
    BrokerResponse resp{};
    std::memcpy(&resp, rx.data(), sizeof(resp));
    assert(resp.magic == kBrokerMagic);
    assert(resp.status == 0);
    assert(resp.width == 640 && resp.height == 480);
    assert(fds.size() == 1 && fds.front() >= 0);
    close(fds.front());
    close(fd);
    printf("[PASS] AHB broker SCM_RIGHTS Alloc(640x480) fd received\n");
}

int main() {
    const std::string ipcDir = "/tmp/zapexy_wl_test_" + std::to_string(getpid());
    WaylandServer server;
    OutputConfig out;
    out.physicalWidth = 2880;
    out.physicalHeight = 1800;
    out.logicalWidth = 2880;
    out.logicalHeight = 1800;
    out.refreshMhz = 144000;
    out.scale = 2;
    out.fullscreen = true;

    std::atomic<bool> sceneReceived{false};
    server.setSceneCallback([&](const CompositorSceneSnapshot& snap) {
        if (!snap.layers.empty() && snap.layers[0].shmPixels &&
            snap.layers[0].width == 128 && snap.layers[0].height == 64) {
            sceneReceived.store(true);
        }
    });

    assert(server.start(ipcDir, "wayland-zapexy", out));
    printf("[PASS] ZapexyCompositor started at %s\n", server.socketPath().c_str());

    // 1. Test AHB broker SCM_RIGHTS allocation
    testAhbBrokerClient(server.brokerSocketPath());

    // 2. Connect real libwayland-client
    setenv("XDG_RUNTIME_DIR", ipcDir.c_str(), 1);
    struct wl_display* dpy = wl_display_connect("wayland-zapexy");
    assert(dpy != nullptr);
    ClientCtx ctx{};

    struct wl_registry* reg = wl_display_get_registry(dpy);
    wl_registry_add_listener(reg, &kRegListener, &ctx);
    wl_display_roundtrip(dpy);

    assert(ctx.compositor && ctx.shm && ctx.wm_base && ctx.seat && ctx.output && ctx.xdg_out_mgr && ctx.dmabuf);
    printf("[PASS] Real libwayland-client bound all 7 core globals\n");

    wl_shm_add_listener(ctx.shm, &kShmListener, &ctx);
    wl_output_add_listener(ctx.output, &kOutListener, &ctx);
    struct zxdg_output_v1* xout = zxdg_output_manager_v1_get_xdg_output(ctx.xdg_out_mgr, ctx.output);
    zxdg_output_v1_add_listener(xout, &kXdgOutListener, &ctx);
    zwp_linux_dmabuf_v1_add_listener(ctx.dmabuf, &kDmabufListener, &ctx);
    wl_seat_add_listener(ctx.seat, &kSeatListener, &ctx);
    xdg_wm_base_add_listener(ctx.wm_base, &kWmListener, &ctx);
    wl_display_roundtrip(dpy);

    assert(ctx.shm_formats >= 4);
    assert(ctx.dmabuf_formats >= 3 && ctx.dmabuf_modifiers >= 6);
    assert(ctx.output_w == 2880 && ctx.output_h == 1800 && ctx.output_refresh == 144000);
    assert(ctx.xdg_logical_w == 2880 && ctx.xdg_logical_h == 1800);
    printf("[PASS] wl_output (2880x1800@144Hz), zxdg_output_v1, wl_shm, linux-dmabuf-v1 verified\n");

    // 3. Test seat devices & XKB keymap fd
    ctx.touch = wl_seat_get_touch(ctx.seat);
    wl_touch_add_listener(ctx.touch, &kTouchListener, &ctx);
    ctx.pointer = wl_seat_get_pointer(ctx.seat);
    wl_pointer_add_listener(ctx.pointer, &kPtrListener, &ctx);
    ctx.keyboard = wl_seat_get_keyboard(ctx.seat);
    wl_keyboard_add_listener(ctx.keyboard, &kKbListener, &ctx);
    wl_display_roundtrip(dpy);
    assert(ctx.keymap_received);
    printf("[PASS] wl_seat touch/pointer/keyboard + XKB keymap fd received\n");

    // 4. Create xdg_toplevel surface and verify initial configure
    struct wl_surface* surf = wl_compositor_create_surface(ctx.compositor);
    struct xdg_surface* xs = xdg_wm_base_get_xdg_surface(ctx.wm_base, surf);
    xdg_surface_add_listener(xs, &kXdgSurfListener, &ctx);
    struct xdg_toplevel* tl = xdg_surface_get_toplevel(xs);
    xdg_toplevel_add_listener(tl, &kTlListener, &ctx);
    xdg_toplevel_set_title(tl, "ZAPEXY Compliance Window");
    xdg_toplevel_set_app_id(tl, "org.zapexy.test");
    wl_surface_commit(surf);
    wl_display_roundtrip(dpy);
    assert(ctx.xdg_configured && ctx.toplevel_w == 2880 && ctx.toplevel_h == 1800);
    printf("[PASS] xdg_toplevel configure (2880x1800) + ack verified\n");

    // 5. Commit a real 128x64 ARGB8888 wl_shm frame & request frame callback
    const int w = 128, h = 64, stride = w * 4, size = stride * h;
    int memfd = memfd_create("test-shm", MFD_CLOEXEC);
    assert(memfd >= 0 && ftruncate(memfd, size) == 0);
    uint8_t* pix = static_cast<uint8_t*>(mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, memfd, 0));
    assert(pix != MAP_FAILED);
    for (int i = 0; i < w * h; ++i) {
        pix[i * 4 + 0] = 0xFF; // B
        pix[i * 4 + 1] = 0x99; // G
        pix[i * 4 + 2] = 0x22; // R
        pix[i * 4 + 3] = 0xFF; // A
    }
    struct wl_shm_pool* pool = wl_shm_create_pool(ctx.shm, memfd, size);
    struct wl_buffer* buf = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
    wl_buffer_add_listener(buf, &kBufListener, &ctx);
    struct wl_callback* cb = wl_surface_frame(surf);
    wl_callback_add_listener(cb, &kFrameListener, &ctx);
    wl_surface_attach(surf, buf, 0, 0);
    wl_surface_damage_buffer(surf, 0, 0, w, h);
    wl_surface_commit(surf);
    wl_display_roundtrip(dpy);
    server.notifyFramePresented(12345);
    for (int i = 0; i < 20 && !ctx.frame_done; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        wl_display_roundtrip(dpy);
    }

    assert(ctx.buffer_released);
    assert(ctx.frame_done);
    assert(sceneReceived.load());
    printf("[PASS] wl_shm frame commit, pixel snapshot, wl_buffer.release & wl_callback.done verified\n");

    // 6. Test dynamic resize (windowed mode 1600x900)
    out.physicalWidth = 1600;
    out.physicalHeight = 900;
    out.logicalWidth = 1600;
    out.logicalHeight = 900;
    out.fullscreen = false;
    server.updateOutput(out);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    wl_display_roundtrip(dpy);
    assert(ctx.output_w == 1600 && ctx.output_h == 900 && ctx.toplevel_w == 1600 && ctx.toplevel_h == 900);
    printf("[PASS] Dynamic resize broadcast (2880x1800 -> 1600x900 windowed) verified\n");

    // 7. Test multi-touch, pointer & keyboard dispatch
    InputEvent td;
    td.type = InputEventType::TouchDown; td.timeMs = 10; td.pointerId = 0; td.x = 512.5; td.y = 320.25;
    server.enqueueInput(td);
    InputEvent tu;
    tu.type = InputEventType::TouchUp; tu.timeMs = 20; tu.pointerId = 0;
    server.enqueueInput(tu);
    InputEvent pm;
    pm.type = InputEventType::PointerMotion; pm.timeMs = 25; pm.x = 100.0; pm.y = 200.0;
    server.enqueueInput(pm);
    InputEvent kd;
    kd.type = InputEventType::KeyDown; kd.timeMs = 30; kd.keycode = 16; // KEY_Q
    server.enqueueInput(kd);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    wl_display_roundtrip(dpy);
    assert(ctx.touch_down_received && ctx.touch_up_received);
    assert(ctx.last_touch_x == 512.5 && ctx.last_touch_y == 320.25);
    assert(ctx.pointer_motion_received && ctx.key_received && ctx.last_key == 16);
    printf("[PASS] wl_touch, wl_pointer & wl_keyboard input dispatch verified\n");

    // 8. Test linux-dmabuf-v1 rejects invalid empty params cleanly
    struct zwp_linux_buffer_params_v1* params = zwp_linux_dmabuf_v1_create_params(ctx.dmabuf);
    zwp_linux_buffer_params_v1_add_listener(params, &kDmabufParamsListener, &ctx);
    zwp_linux_buffer_params_v1_create(params, 64, 64, 0x34324241u, 0); // no plane added -> expect failed
    wl_display_roundtrip(dpy);
    assert(ctx.dmabuf_failed_received);
    printf("[PASS] linux-dmabuf-v1 invalid params rejected cleanly with EV_FAILED\n");

    auto stats = server.getStats();
    assert(stats.shmCommits == 1 && stats.dmabufRejects == 1 && stats.inputEventsDispatched >= 4);
    assert(stats.lastClientTitle == "ZAPEXY Compliance Window");

    zwp_linux_buffer_params_v1_destroy(params);
    wl_buffer_destroy(buf);
    wl_shm_pool_destroy(pool);
    munmap(pix, size);
    close(memfd);
    xdg_toplevel_destroy(tl);
    xdg_surface_destroy(xs);
    wl_surface_destroy(surf);
    zxdg_output_v1_destroy(xout);
    wl_touch_destroy(ctx.touch);
    wl_pointer_destroy(ctx.pointer);
    wl_keyboard_destroy(ctx.keyboard);
    wl_seat_destroy(ctx.seat);
    wl_output_destroy(ctx.output);
    zxdg_output_manager_v1_destroy(ctx.xdg_out_mgr);
    zwp_linux_dmabuf_v1_destroy(ctx.dmabuf);
    xdg_wm_base_destroy(ctx.wm_base);
    wl_shm_destroy(ctx.shm);
    wl_compositor_destroy(ctx.compositor);
    wl_registry_destroy(reg);
    wl_display_disconnect(dpy);
    server.stop();
    rmdir(ipcDir.c_str());

    printf("\n=== ALL ZAPEXY STAGE 3 WAYLAND COMPLIANCE TESTS PASSED ===\n");
    return 0;
}
