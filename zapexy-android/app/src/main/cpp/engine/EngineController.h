#pragma once

#include "engine/FrameMetrics.h"
#include "gfx/AhbInteropProbe.h"
#include "gfx/EglRenderer.h"
#include "gfx/VulkanRenderer.h"
#include "probe/SystemProbe.h"

#include <android/native_window.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace zapexy {

enum class GraphicsBackend : int32_t {
    Vulkan = 0,
    OpenGLES = 1
};

struct LiveHudState {
    std::string backendName;
    std::string gpuName;
    bool isAdreno650 = false;
    std::string activePresentMode;
    uint32_t surfaceWidth = 0;
    uint32_t surfaceHeight = 0;
    bool running = false;
    std::string lastError;
    FrameTelemetrySnapshot metrics;
};

class EngineController {
public:
    EngineController();
    ~EngineController();

    EngineController(const EngineController&) = delete;
    EngineController& operator=(const EngineController&) = delete;

    void start();
    void stop();

    void onSurfaceCreated(ANativeWindow* window, uint32_t width, uint32_t height);
    void onSurfaceChanged(uint32_t width, uint32_t height);
    void onSurfaceDestroyed();

    void setPaused(bool paused);
    void setBackend(GraphicsBackend backend);
    void setPresentMode(PresentModePreference pref);
    void setWorkloadConfig(uint32_t windowCount, float shaderOctaves, float targetHz);

    void requestAhbProbe();
    LiveHudState getHudState() const;
    std::string buildDiagnosticsJson() const;

private:
    void renderLoop();
    void teardownActiveRenderer();
    bool initActiveRenderer(ANativeWindow* win,
                            uint32_t width,
                            uint32_t height,
                            GraphicsBackend backend,
                            PresentModePreference pref);

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::condition_variable ackCv_;

    std::thread renderThread_;
    bool threadStarted_ = false;
    bool quitRequested_ = false;

    ANativeWindow* pendingWindow_ = nullptr;
    ANativeWindow* activeWindow_ = nullptr;
    uint32_t targetWidth_ = 0;
    uint32_t targetHeight_ = 0;
    bool surfaceDirty_ = false;
    bool destroyPending_ = false;
    bool probePending_ = false;
    bool paused_ = false;

    GraphicsBackend requestedBackend_ = GraphicsBackend::Vulkan;
    GraphicsBackend activeBackend_ = GraphicsBackend::Vulkan;
    PresentModePreference requestedPresentMode_ = PresentModePreference::Fifo;
    PresentModePreference activePresentMode_ = PresentModePreference::Fifo;
    bool backendDirty_ = false;

    std::atomic<uint32_t> windowCount_{10};
    std::atomic<float> shaderOctaves_{6.0f};

    std::unique_ptr<VulkanRenderer> vulkan_;
    std::unique_ptr<EglRenderer> egl_;
    FrameMetrics metrics_;

    // Cached capability snapshots for diagnostics
    VulkanCapabilities lastVulkanCaps_{};
    EglCapabilities lastEglCaps_{};
    AhbInteropReport lastAhbReport_{};
    SystemHardwareProbe sysProbe_{};
    bool hasAhbReport_ = false;
    std::string lastError_;
};

} // namespace zapexy
