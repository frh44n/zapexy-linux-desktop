#include "zapexy/compositor/DemoWaylandClient.h"
#include "zapexy/compositor/ProtocolDefs.h"
#include "zapexy/compositor/WireProtocol.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <vector>

namespace zapexy::compositor {

namespace {

int createShmFd(size_t size) {
    int fd = -1;
#if defined(__linux__) && !defined(__ANDROID__)
    fd = memfd_create("zapexy-demo-shm", MFD_CLOEXEC);
#endif
    if (fd < 0) {
        char tmpl[] = "/data/local/tmp/zapexy-demo-XXXXXX";
        fd = mkstemp(tmpl);
        if (fd >= 0) {
            unlink(tmpl);
        } else {
            // Android untrusted_app fallback when /data/local/tmp is not writable
            const char* tmpdir = getenv("TMPDIR");
            if (tmpdir && tmpdir[0] != '\0') {
                std::string p = std::string(tmpdir) + "/zapexy-demo-XXXXXX";
                fd = mkstemp(p.data());
                if (fd >= 0) unlink(p.c_str());
            }
        }
    }
    if (fd >= 0 && ftruncate(fd, static_cast<off_t>(size)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

void drawDemoFrame(uint8_t* bgra, uint32_t w, uint32_t h, uint32_t frame,
                   float touchX, float touchY, float touchPulse, uint32_t keyFlash) {
    const float t = static_cast<float>(frame) * 0.03f;
    const uint32_t titleH = std::max(36u, h / 14u);

    for (uint32_t y = 0; y < h; ++y) {
        const float fy = static_cast<float>(y) / static_cast<float>(h);
        uint8_t* row = bgra + static_cast<size_t>(y) * w * 4u;
        for (uint32_t x = 0; x < w; ++x) {
            const float fx = static_cast<float>(x) / static_cast<float>(w);
            float r = 14.0f, g = 22.0f, b = 38.0f;

            if (y < titleH) {
                // Sleek window title bar gradient
                const float wave = 0.5f + 0.5f * std::sin(fx * 5.0f + t);
                r = 22.0f + 16.0f * wave;
                g = 38.0f + 42.0f * wave;
                b = 68.0f + 78.0f * wave;
                // Window traffic lights (top-right)
                if (x > w - 96 && x < w - 16 && y > titleH / 3 && y < titleH * 2 / 3) {
                    const uint32_t local = (x - (w - 96)) / 26;
                    if (local == 0) { r = 56; g = 189; b = 248; }
                    else if (local == 1) { r = 251; g = 191; b = 36; }
                    else { r = 244; g = 63; b = 94; }
                }
            } else {
                // Animated dark desktop plasma wave + subtle pixel grid
                const float cx = fx - 0.5f + 0.2f * std::cos(t * 0.7f);
                const float cy = fy - 0.55f + 0.15f * std::sin(t * 0.9f);
                const float dist = std::sqrt(cx * cx + cy * cy);
                const float glow = std::exp(-dist * 3.8f);
                r = 12.0f + 22.0f * glow + (keyFlash > 0 ? 30.0f : 0.0f);
                g = 24.0f + 110.0f * glow + 18.0f * (0.5f + 0.5f * std::sin(fx * 8.0f - t));
                b = 46.0f + 165.0f * glow + 26.0f * (0.5f + 0.5f * std::cos(fy * 6.0f + t));

                if ((x % 48 == 0) || (y % 48 == 0)) {
                    r += 10.0f; g += 16.0f; b += 26.0f;
                }

                // Moving VSync cadence bar near bottom (visually confirms 144 Hz smoothness)
                if (y > h - 28 && y < h - 10) {
                    const float barPos = 0.5f + 0.45f * std::sin(t * 2.1f);
                    const float dx = std::fabs(fx - barPos);
                    if (dx < 0.06f) {
                        r = 56.0f; g = 230.0f; b = 180.0f;
                    }
                }
            }

            // Interactive touch / stylus ripple ring
            if (touchPulse > 0.01f) {
                const float dx = static_cast<float>(x) - touchX;
                const float dy = static_cast<float>(y) - touchY;
                const float d = std::sqrt(dx * dx + dy * dy);
                const float radius = (1.0f - touchPulse) * 140.0f + 16.0f;
                const float ring = std::exp(-std::fabs(d - radius) * 0.14f) * touchPulse;
                r += 220.0f * ring;
                g += 190.0f * ring;
                b += 90.0f * ring;
            }

            // Window border accent
            if (x < 3 || x >= w - 3 || y < 3 || y >= h - 3) {
                r = 56.0f; g = 189.0f; b = 248.0f;
            }

            row[x * 4u + 0] = static_cast<uint8_t>(std::clamp(b, 0.0f, 255.0f));
            row[x * 4u + 1] = static_cast<uint8_t>(std::clamp(g, 0.0f, 255.0f));
            row[x * 4u + 2] = static_cast<uint8_t>(std::clamp(r, 0.0f, 255.0f));
            row[x * 4u + 3] = 255;
        }
    }
}

} // namespace

DemoWaylandClient::~DemoWaylandClient() {
    stop();
}

bool DemoWaylandClient::start(const std::string& socketPath, uint32_t width, uint32_t height) {
    if (running_.load()) return true;
    stopRequested_.store(false);
    running_.store(true);
    framesCommitted_.store(0);
    touchEvents_.store(0);
    thread_ = std::thread(&DemoWaylandClient::runLoop, this, socketPath, width, height);
    return true;
}

void DemoWaylandClient::stop() {
    stopRequested_.store(true);
    if (thread_.joinable()) {
        thread_.join();
    }
    running_.store(false);
}

void DemoWaylandClient::runLoop(std::string socketPath, uint32_t initW, uint32_t initH) {
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) { running_.store(false); return; }

    struct sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (socketPath.size() >= sizeof(addr.sun_path)) {
        close(fd); running_.store(false); return;
    }
    std::memcpy(addr.sun_path, socketPath.c_str(), socketPath.size() + 1);
    if (connect(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0) {
        close(fd); running_.store(false); return;
    }
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);

    auto sendReq = [&](uint32_t obj, uint16_t op, auto&& fn) {
        WireWriter w(obj, op);
        fn(w);
        auto b = w.finalize();
        sendSocketMsg(fd, b.data(), b.size(), w.fds());
    };

    // Reserve fixed client object IDs
    constexpr uint32_t ID_REG      = 2;
    constexpr uint32_t ID_COMP     = 3;
    constexpr uint32_t ID_SHM      = 4;
    constexpr uint32_t ID_WM_BASE  = 5;
    constexpr uint32_t ID_SEAT     = 6;
    constexpr uint32_t ID_TOUCH    = 7;
    constexpr uint32_t ID_POINTER  = 8;
    constexpr uint32_t ID_KEYBOARD = 9;
    constexpr uint32_t ID_SURFACE  = 10;
    constexpr uint32_t ID_XDG_SURF = 11;
    constexpr uint32_t ID_TOPLEVEL = 12;
    constexpr uint32_t ID_POOL     = 13;
    constexpr uint32_t ID_BUFFER   = 14;
    uint32_t nextCbId = 100;

    // 1. Request global registry
    sendReq(1, proto::wl_display::REQ_GET_REGISTRY, [&](WireWriter& w) {
        w.putUint(ID_REG);
    });

    uint32_t w = initW > 0 ? initW : 960;
    uint32_t h = initH > 0 ? initH : 600;
    size_t bufSize = static_cast<size_t>(w) * static_cast<size_t>(h) * 4u;
    int shmFd = createShmFd(bufSize);
    if (shmFd < 0) { close(fd); running_.store(false); return; }
    uint8_t* pixels = static_cast<uint8_t*>(mmap(nullptr, bufSize, PROT_READ | PROT_WRITE, MAP_SHARED, shmFd, 0));
    if (pixels == MAP_FAILED) { close(shmFd); close(fd); running_.store(false); return; }

    bool boundAll = false;
    bool gotComp = false, gotShm = false, gotWm = false, gotSeat = false;
    bool frameReady = true;
    uint32_t activeCb = 0;
    uint32_t frameNum = 0;
    float touchX = w * 0.5f, touchY = h * 0.5f, touchPulse = 0.0f;
    uint32_t keyFlash = 0;

    std::vector<uint8_t> rx;
    std::deque<int> rxFds;

    while (!stopRequested_.load()) {
        struct pollfd pfd{fd, POLLIN, 0};
        poll(&pfd, 1, 8);

        while (true) {
            ssize_t n = recvSocketMsg(fd, rx, rxFds);
            if (n == 0 || n == -2) goto cleanup;
            if (n == -1) break;
        }
        // Close any received keymap fds promptly to prevent leaks
        while (!rxFds.empty()) {
            close(rxFds.front());
            rxFds.pop_front();
        }

        size_t off = 0;
        while (off + 8 <= rx.size()) {
            uint32_t oid = 0, szOp = 0;
            std::memcpy(&oid, rx.data() + off, 4);
            std::memcpy(&szOp, rx.data() + off + 4, 4);
            uint16_t op = static_cast<uint16_t>(szOp & 0xffffu);
            uint16_t sz = static_cast<uint16_t>(szOp >> 16);
            if (sz < 8 || off + sz > rx.size()) break;

            WireReader r(rx.data() + off + 8, sz - 8, rxFds);
            if (oid == ID_REG && op == proto::wl_registry::EV_GLOBAL) {
                uint32_t name = r.getUint();
                std::string iface = r.getString();
                uint32_t ver = r.getUint();
                auto bind = [&](uint32_t id, uint32_t bindVer) {
                    sendReq(ID_REG, proto::wl_registry::REQ_BIND, [&](WireWriter& wr) {
                        wr.putUint(name);
                        wr.putString(iface);
                        wr.putUint(bindVer);
                        wr.putUint(id);
                    });
                };
                if (iface == proto::wl_compositor::kInterfaceName) { bind(ID_COMP, std::min(ver, 4u)); gotComp = true; }
                else if (iface == proto::wl_shm::kInterfaceName) { bind(ID_SHM, 1u); gotShm = true; }
                else if (iface == proto::xdg_wm_base::kInterfaceName) { bind(ID_WM_BASE, std::min(ver, 3u)); gotWm = true; }
                else if (iface == proto::wl_seat::kInterfaceName) { bind(ID_SEAT, std::min(ver, 7u)); gotSeat = true; }

                if (!boundAll && gotComp && gotShm && gotWm && gotSeat) {
                    boundAll = true;
                    sendReq(ID_SEAT, proto::wl_seat::REQ_GET_TOUCH, [&](WireWriter& wr) { wr.putUint(ID_TOUCH); });
                    sendReq(ID_SEAT, proto::wl_seat::REQ_GET_POINTER, [&](WireWriter& wr) { wr.putUint(ID_POINTER); });
                    sendReq(ID_SEAT, proto::wl_seat::REQ_GET_KEYBOARD, [&](WireWriter& wr) { wr.putUint(ID_KEYBOARD); });
                    sendReq(ID_COMP, proto::wl_compositor::REQ_CREATE_SURFACE, [&](WireWriter& wr) { wr.putUint(ID_SURFACE); });
                    sendReq(ID_WM_BASE, proto::xdg_wm_base::REQ_GET_XDG_SURFACE, [&](WireWriter& wr) {
                        wr.putUint(ID_XDG_SURF); wr.putObject(ID_SURFACE);
                    });
                    sendReq(ID_XDG_SURF, proto::xdg_surface::REQ_GET_TOPLEVEL, [&](WireWriter& wr) { wr.putUint(ID_TOPLEVEL); });
                    sendReq(ID_TOPLEVEL, proto::xdg_toplevel::REQ_SET_TITLE, [&](WireWriter& wr) { wr.putString("ZAPEXY Live Wayland Client"); });
                    sendReq(ID_SHM, proto::wl_shm::REQ_CREATE_POOL, [&](WireWriter& wr) {
                        wr.putUint(ID_POOL); wr.putInt(static_cast<int32_t>(bufSize)); wr.putFd(shmFd);
                    });
                    sendReq(ID_POOL, proto::wl_shm_pool::REQ_CREATE_BUFFER, [&](WireWriter& wr) {
                        wr.putUint(ID_BUFFER); wr.putInt(0);
                        wr.putInt(static_cast<int32_t>(w)); wr.putInt(static_cast<int32_t>(h));
                        wr.putInt(static_cast<int32_t>(w * 4));
                        wr.putUint(proto::wl_shm::FORMAT_ARGB8888);
                    });
                    sendReq(ID_SURFACE, proto::wl_surface::REQ_COMMIT, [](WireWriter&) {});
                }
            } else if (oid == ID_XDG_SURF && op == proto::xdg_surface::EV_CONFIGURE) {
                uint32_t serial = r.getUint();
                sendReq(ID_XDG_SURF, proto::xdg_surface::REQ_ACK_CONFIGURE, [&](WireWriter& wr) { wr.putUint(serial); });
            } else if (oid == activeCb && op == proto::wl_callback::EV_DONE) {
                activeCb = 0;
                frameReady = true;
            } else if (oid == ID_TOUCH && (op == proto::wl_touch::EV_DOWN || op == proto::wl_touch::EV_MOTION)) {
                if (op == proto::wl_touch::EV_DOWN) {
                    (void)r.getUint(); (void)r.getUint(); (void)r.getObject(); (void)r.getInt();
                } else {
                    (void)r.getUint(); (void)r.getInt();
                }
                touchX = static_cast<float>(r.getFixed());
                touchY = static_cast<float>(r.getFixed());
                touchPulse = 1.0f;
                touchEvents_.fetch_add(1);
            } else if (oid == ID_POINTER && op == proto::wl_pointer::EV_MOTION) {
                (void)r.getUint();
                touchX = static_cast<float>(r.getFixed());
                touchY = static_cast<float>(r.getFixed());
                touchPulse = std::max(touchPulse, 0.6f);
                touchEvents_.fetch_add(1);
            } else if (oid == ID_KEYBOARD && op == proto::wl_keyboard::EV_KEY) {
                keyFlash = 8;
            }

            off += sz;
        }
        if (off > 0) rx.erase(rx.begin(), rx.begin() + static_cast<std::ptrdiff_t>(off));

        if (boundAll && frameReady) {
            drawDemoFrame(pixels, w, h, frameNum++, touchX, touchY, touchPulse, keyFlash);
            touchPulse *= 0.94f;
            if (keyFlash > 0) keyFlash--;

            activeCb = nextCbId++;
            if (nextCbId > 1000000) nextCbId = 100;
            sendReq(ID_SURFACE, proto::wl_surface::REQ_ATTACH, [&](WireWriter& wr) {
                wr.putObject(ID_BUFFER); wr.putInt(0); wr.putInt(0);
            });
            sendReq(ID_SURFACE, proto::wl_surface::REQ_DAMAGE_BUFFER, [&](WireWriter& wr) {
                wr.putInt(0); wr.putInt(0); wr.putInt(static_cast<int32_t>(w)); wr.putInt(static_cast<int32_t>(h));
            });
            sendReq(ID_SURFACE, proto::wl_surface::REQ_FRAME, [&](WireWriter& wr) {
                wr.putUint(activeCb);
            });
            sendReq(ID_SURFACE, proto::wl_surface::REQ_COMMIT, [](WireWriter&) {});
            framesCommitted_.fetch_add(1);
            frameReady = false;
        }
    }

cleanup:
    munmap(pixels, bufSize);
    close(shmFd);
    close(fd);
    running_.store(false);
}

} // namespace zapexy::compositor
