#include "zapexy/compositor/DemoWaylandClient.h"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

static std::atomic<bool> gStop{false};
static void onSig(int) { gStop.store(true); }

int main(int argc, char** argv) {
    std::signal(SIGINT, onSig);
    std::signal(SIGTERM, onSig);

    std::string sockPath;
    if (argc > 1) {
        sockPath = argv[1];
    } else {
        const char* xdg = getenv("XDG_RUNTIME_DIR");
        const char* dpy = getenv("WAYLAND_DISPLAY");
        sockPath = std::string(xdg ? xdg : "/run/user/1000") + "/" + (dpy ? dpy : "wayland-zapexy");
    }

    printf("Connecting ZAPEXY Wayland Demo Client to %s ...\n", sockPath.c_str());
    zapexy::compositor::DemoWaylandClient client;
    if (!client.start(sockPath, 960, 600)) {
        fprintf(stderr, "Failed to start client\n");
        return 1;
    }

    while (!gStop.load() && client.isRunning()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    printf("Committed %llu frames, received %llu input events.\n",
           static_cast<unsigned long long>(client.framesCommitted()),
           static_cast<unsigned long long>(client.touchEventsReceived()));
    client.stop();
    return 0;
}
