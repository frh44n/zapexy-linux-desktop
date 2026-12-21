#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>

namespace zapexy::compositor {

// Zero-external-dependency Wayland wire client that connects to a live
// `wayland-zapexy` socket, opens an xdg_toplevel window, animates a wl_shm
// framebuffer paced by wl_surface.frame callbacks, and reacts visually to
// wl_touch / wl_pointer / wl_keyboard events sent by the compositor.
class DemoWaylandClient {
public:
    DemoWaylandClient() = default;
    ~DemoWaylandClient();

    DemoWaylandClient(const DemoWaylandClient&) = delete;
    DemoWaylandClient& operator=(const DemoWaylandClient&) = delete;

    bool start(const std::string& socketPath, uint32_t width = 960, uint32_t height = 600);
    void stop();
    bool isRunning() const { return running_.load(); }
    uint64_t framesCommitted() const { return framesCommitted_.load(); }
    uint64_t touchEventsReceived() const { return touchEvents_.load(); }

private:
    void runLoop(std::string socketPath, uint32_t initW, uint32_t initH);

    std::atomic<bool> running_{false};
    std::atomic<bool> stopRequested_{false};
    std::atomic<uint64_t> framesCommitted_{0};
    std::atomic<uint64_t> touchEvents_{0};
    std::thread thread_;
};

} // namespace zapexy::compositor
