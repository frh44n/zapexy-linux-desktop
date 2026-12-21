#include "engine/EngineController.h"

#include <android/log.h>

#include <chrono>
#include <iomanip>
#include <sstream>

#define LOG_TAG "ZapexyEngine"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace zapexy {
namespace {

std::string jsonEscape(const std::string& s) {
    std::ostringstream o;
    for (char c : s) {
        switch (c) {
            case '"': o << "\\\""; break;
            case '\\': o << "\\\\"; break;
            case '\b': o << "\\b"; break;
            case '\f': o << "\\f"; break;
            case '\n': o << "\\n"; break;
            case '\r': o << "\\r"; break;
            case '\t': o << "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    o << "\\u" << std::hex << std::setw(4) << std::setfill('0')
                      << static_cast<int>(static_cast<unsigned char>(c));
                } else {
                    o << c;
                }
        }
    }
    return o.str();
}

} // namespace

EngineController::EngineController() {
    sysProbe_ = runSystemProbe();
}

EngineController::~EngineController() {
    stop();
}

void EngineController::start() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (threadStarted_) return;
    quitRequested_ = false;
    threadStarted_ = true;
    renderThread_ = std::thread(&EngineController::renderLoop, this);
}

void EngineController::stop() {
    demoClient_.stop();
    waylandServer_.stop();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!threadStarted_) return;
        quitRequested_ = true;
        cv_.notify_all();
    }
    if (renderThread_.joinable()) {
        renderThread_.join();
    }
    std::lock_guard<std::mutex> lock(mutex_);
    threadStarted_ = false;
    if (pendingWindow_) {
        ANativeWindow_release(pendingWindow_);
        pendingWindow_ = nullptr;
    }
}

void EngineController::onSurfaceCreated(ANativeWindow* window, uint32_t width, uint32_t height) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (pendingWindow_) {
        ANativeWindow_release(pendingWindow_);
    }
    pendingWindow_ = window;
    if (pendingWindow_) {
        ANativeWindow_acquire(pendingWindow_);
    }
    targetWidth_ = width;
    targetHeight_ = height;
    surfaceDirty_ = true;
    destroyPending_ = false;
    cv_.notify_all();
}

void EngineController::onSurfaceChanged(uint32_t width, uint32_t height) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        targetWidth_ = width;
        targetHeight_ = height;
        surfaceDirty_ = true;
        cv_.notify_all();
    }
    if (waylandServer_.isRunning() && width > 0 && height > 0) {
        compositor::OutputConfig out{};
        out.physicalWidth = width;
        out.physicalHeight = height;
        out.logicalWidth = width;
        out.logicalHeight = height;
        out.refreshMhz = 144000;
        out.scale = 2;
        out.fullscreen = outputFullscreen_.load();
        waylandServer_.updateOutput(out);
    }
}

void EngineController::onSurfaceDestroyed() {
    std::unique_lock<std::mutex> lock(mutex_);
    if (!threadStarted_) return;
    destroyPending_ = true;
    if (pendingWindow_) {
        ANativeWindow_release(pendingWindow_);
        pendingWindow_ = nullptr;
    }
    cv_.notify_all();
    ackCv_.wait(lock, [&] { return !destroyPending_ || quitRequested_; });
}

void EngineController::setPaused(bool paused) {
    std::lock_guard<std::mutex> lock(mutex_);
    paused_ = paused;
    cv_.notify_all();
}

void EngineController::setBackend(GraphicsBackend backend) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (requestedBackend_ != backend) {
        requestedBackend_ = backend;
        backendDirty_ = true;
        cv_.notify_all();
    }
}

void EngineController::setPresentMode(PresentModePreference pref) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (requestedPresentMode_ != pref) {
        requestedPresentMode_ = pref;
        backendDirty_ = true;
        cv_.notify_all();
    }
}

void EngineController::setWorkloadConfig(uint32_t windowCount, float shaderOctaves, float targetHz) {
    windowCount_.store(windowCount);
    shaderOctaves_.store(shaderOctaves);
    metrics_.setTargetRefreshHz(targetHz);
}

void EngineController::requestAhbProbe() {
    std::unique_lock<std::mutex> lock(mutex_);
    probePending_ = true;
    cv_.notify_all();
    ackCv_.wait_for(lock, std::chrono::seconds(5), [&] { return !probePending_ || quitRequested_; });
}

void EngineController::teardownActiveRenderer() {
    // Caller must hold mutex_.
    if (vulkan_) {
        vulkan_->shutdown();
        vulkan_.reset();
    }
    if (egl_) {
        egl_->shutdown();
        egl_.reset();
    }
    if (activeWindow_) {
        ANativeWindow_release(activeWindow_);
        activeWindow_ = nullptr;
    }
}

bool EngineController::initActiveRenderer(ANativeWindow* win,
                                          uint32_t width,
                                          uint32_t height,
                                          GraphicsBackend backend,
                                          PresentModePreference pref) {
    // Move existing renderers out under lock so getHudState()/buildDiagnosticsJson()
    // never race with teardown/initialization.
    std::unique_ptr<VulkanRenderer> oldVk;
    std::unique_ptr<EglRenderer> oldGl;
    ANativeWindow* oldWin = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        oldVk = std::move(vulkan_);
        oldGl = std::move(egl_);
        oldWin = activeWindow_;
        activeWindow_ = nullptr;
    }

    if (oldVk) {
        oldVk->shutdown();
        oldVk.reset();
    }
    if (oldGl) {
        oldGl->shutdown();
        oldGl.reset();
    }
    if (oldWin) {
        ANativeWindow_release(oldWin);
    }

    if (!win || width == 0 || height == 0) {
        return false;
    }

    std::string initErr;
    if (backend == GraphicsBackend::Vulkan) {
        auto vk = std::make_unique<VulkanRenderer>();
        if (vk->initialize(win, width, height, pref)) {
            std::lock_guard<std::mutex> lock(mutex_);
            activeWindow_ = win;
            ANativeWindow_acquire(activeWindow_);
            activeBackend_ = GraphicsBackend::Vulkan;
            activePresentMode_ = pref;
            lastVulkanCaps_ = vk->capabilities();
            lastError_.clear();
            vulkan_ = std::move(vk);
            metrics_.reset();
            return true;
        }
        const auto vkCaps = vk->capabilities();
        initErr = "Vulkan init failed: " + vkCaps.error;
        LOGW("%s; falling back to OpenGL ES", initErr.c_str());
        {
            std::lock_guard<std::mutex> lock(mutex_);
            lastVulkanCaps_ = vkCaps;
            lastError_ = initErr;
        }
        backend = GraphicsBackend::OpenGLES;
    }

    auto gl = std::make_unique<EglRenderer>();
    if (gl->initialize(win, pref)) {
        std::lock_guard<std::mutex> lock(mutex_);
        activeWindow_ = win;
        ANativeWindow_acquire(activeWindow_);
        activeBackend_ = GraphicsBackend::OpenGLES;
        activePresentMode_ = pref;
        lastEglCaps_ = gl->capabilities();
        lastError_ = initErr;
        egl_ = std::move(gl);
        metrics_.reset();
        return true;
    }
    const auto glCaps = gl->capabilities();
    const std::string glErr = "EGL/GLES init failed: " + glCaps.error;
    LOGE("%s", glErr.c_str());
    {
        std::lock_guard<std::mutex> lock(mutex_);
        lastEglCaps_ = glCaps;
        lastError_ = glErr;
    }
    return false;
}

void EngineController::renderLoop() {
    using clock = std::chrono::steady_clock;
    const auto startTime = clock::now();
    auto prevFrameTime = clock::time_point{};

    while (true) {
        bool doRender = false;
        GraphicsBackend desiredBackend = GraphicsBackend::Vulkan;
        PresentModePreference desiredPref = PresentModePreference::Fifo;

        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [&] {
                return quitRequested_ || destroyPending_ || probePending_ ||
                       (!paused_ && (pendingWindow_ != nullptr || activeWindow_ != nullptr));
            });

            if (quitRequested_) {
                teardownActiveRenderer();
                destroyPending_ = false;
                probePending_ = false;
                ackCv_.notify_all();
                break;
            }

            if (destroyPending_) {
                teardownActiveRenderer();
                destroyPending_ = false;
                surfaceDirty_ = false;
                prevFrameTime = clock::time_point{};
                ackCv_.notify_all();
                continue;
            }

            if (probePending_) {
                ANativeWindow* probeWin = pendingWindow_ ? pendingWindow_ : activeWindow_;
                if (probeWin) {
                    ANativeWindow_acquire(probeWin);
                }
                const uint32_t w = targetWidth_;
                const uint32_t h = targetHeight_;
                const GraphicsBackend curBackend = requestedBackend_;
                const PresentModePreference curPref = requestedPresentMode_;
                // Pause/teardown active GPU context so GLES/Vulkan probe never collides on KGSL
                teardownActiveRenderer();
                lock.unlock();

                AhbInteropReport probeRep = runAhbInteropProbe(probeWin);
                SystemHardwareProbe sysRep = runSystemProbe();

                lock.lock();
                lastAhbReport_ = std::move(probeRep);
                sysProbe_ = std::move(sysRep);
                hasAhbReport_ = true;
                probePending_ = false;
                if (probeWin) {
                    if (!pendingWindow_) {
                        pendingWindow_ = probeWin;
                    } else {
                        ANativeWindow_release(probeWin);
                    }
                    targetWidth_ = w;
                    targetHeight_ = h;
                    requestedBackend_ = curBackend;
                    requestedPresentMode_ = curPref;
                    surfaceDirty_ = true;
                }
                prevFrameTime = clock::time_point{};
                ackCv_.notify_all();
                continue;
            }

            desiredBackend = requestedBackend_;
            desiredPref = requestedPresentMode_;

            const bool needFullInit = (pendingWindow_ != nullptr && pendingWindow_ != activeWindow_) ||
                                      (!vulkan_ && !egl_ && pendingWindow_ != nullptr) ||
                                      backendDirty_;

            if (needFullInit) {
                ANativeWindow* win = nullptr;
                if (pendingWindow_) {
                    // Transfer ownership of pendingWindow_'s reference directly to win.
                    win = pendingWindow_;
                    pendingWindow_ = nullptr;
                } else if (activeWindow_) {
                    // MUST acquire a reference before initActiveRenderer() releases activeWindow_!
                    win = activeWindow_;
                    ANativeWindow_acquire(win);
                }
                const uint32_t w = targetWidth_;
                const uint32_t h = targetHeight_;
                surfaceDirty_ = false;
                backendDirty_ = false;
                lock.unlock();

                initActiveRenderer(win, w, h, desiredBackend, desiredPref);
                if (win) {
                    ANativeWindow_release(win);
                }
                prevFrameTime = clock::time_point{};
                continue;
            }

            if (surfaceDirty_) {
                const uint32_t w = targetWidth_;
                const uint32_t h = targetHeight_;
                surfaceDirty_ = false;
                lock.unlock();

                if (vulkan_) {
                    if (vulkan_->recreateSwapchain(w, h, desiredPref)) {
                        std::lock_guard<std::mutex> lk(mutex_);
                        lastVulkanCaps_ = vulkan_->capabilities();
                    }
                } else if (egl_) {
                    egl_->updateSurfaceSize(desiredPref);
                    std::lock_guard<std::mutex> lk(mutex_);
                    lastEglCaps_ = egl_->capabilities();
                }
                metrics_.reset();
                prevFrameTime = clock::time_point{};
                continue;
            }

            doRender = (!paused_ && (vulkan_ != nullptr || egl_ != nullptr));
        }

        if (!doRender) {
            continue;
        }

        const auto now = clock::now();
        const float timeSec = std::chrono::duration<float>(now - startTime).count();
        const uint32_t winCount = windowCount_.load();
        const float octaves = shaderOctaves_.load();

        RenderFrameResult res{};
        const bool wlActive = compositorMode_.load() && waylandServer_.isRunning();
        if (vulkan_) {
            if (wlActive) {
                const auto scene = waylandServer_.snapshotScene();
                res = vulkan_->renderFrame(timeSec, winCount, octaves, &scene);
            } else {
                res = vulkan_->renderFrame(timeSec, winCount, octaves, nullptr);
            }
            if (res.swapchainOutOfDate) {
                uint32_t w = 0, h = 0;
                PresentModePreference pref = PresentModePreference::Fifo;
                {
                    std::lock_guard<std::mutex> lk(mutex_);
                    w = targetWidth_;
                    h = targetHeight_;
                    pref = requestedPresentMode_;
                }
                if (w > 0 && h > 0 && vulkan_->recreateSwapchain(w, h, pref)) {
                    std::lock_guard<std::mutex> lk(mutex_);
                    lastVulkanCaps_ = vulkan_->capabilities();
                }
                continue;
            }
        } else if (egl_) {
            res = egl_->renderFrame(timeSec, winCount, octaves);
        }

        if (res.ok) {
            const auto afterPresent = clock::now();
            double intervalMs = 0.0;
            if (prevFrameTime != clock::time_point{}) {
                intervalMs = std::chrono::duration<double, std::milli>(afterPresent - prevFrameTime).count();
            }
            prevFrameTime = afterPresent;
            metrics_.recordFrame(intervalMs, res.cpuSubmitMs, res.gpuExecMs, res.gpuTimingValid);
            if (wlActive) {
                const uint32_t ms = static_cast<uint32_t>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(afterPresent - startTime).count());
                waylandServer_.notifyFramePresented(ms);
            }
        }
    }
}

LiveHudState EngineController::getHudState() const {
    std::lock_guard<std::mutex> lock(mutex_);
    LiveHudState state{};
    state.metrics = metrics_.snapshot();
    state.lastError = lastError_;

    if (vulkan_ && lastVulkanCaps_.initialized) {
        state.running = !paused_;
        state.backendName = "Vulkan";
        state.gpuName = lastVulkanCaps_.deviceName;
        state.isAdreno650 = lastVulkanCaps_.isAdreno650;
        state.activePresentMode = lastVulkanCaps_.activePresentMode;
        state.surfaceWidth = lastVulkanCaps_.swapchainWidth;
        state.surfaceHeight = lastVulkanCaps_.swapchainHeight;
    } else if (egl_ && lastEglCaps_.initialized) {
        state.running = !paused_;
        state.backendName = "OpenGL ES 3";
        state.gpuName = lastEglCaps_.glRenderer;
        state.isAdreno650 = lastEglCaps_.isAdreno650;
        state.activePresentMode = (lastEglCaps_.swapInterval == 1) ? "VSYNC(1)" : "UNCAPPED(0)";
        state.surfaceWidth = static_cast<uint32_t>(std::max(0, lastEglCaps_.surfaceWidth));
        state.surfaceHeight = static_cast<uint32_t>(std::max(0, lastEglCaps_.surfaceHeight));
    } else {
        state.running = false;
        state.backendName = (requestedBackend_ == GraphicsBackend::Vulkan) ? "Vulkan (idle)" : "GLES (idle)";
        state.gpuName = lastVulkanCaps_.deviceName.empty() ? lastEglCaps_.glRenderer : lastVulkanCaps_.deviceName;
    }
    return state;
}

std::string EngineController::buildDiagnosticsJson() const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto m = metrics_.snapshot();
    std::ostringstream o;
    o << "{\n";
    o << "  \"system\": {\n"
      << "    \"kernelSysname\": \"" << jsonEscape(sysProbe_.kernelSysname) << "\",\n"
      << "    \"kernelRelease\": \"" << jsonEscape(sysProbe_.kernelRelease) << "\",\n"
      << "    \"kernelVersion\": \"" << jsonEscape(sysProbe_.kernelVersion) << "\",\n"
      << "    \"arch\": \"" << jsonEscape(sysProbe_.machineArch) << "\",\n"
      << "    \"cpuOnlineCores\": " << sysProbe_.cpuOnlineCores << ",\n"
      << "    \"cpuMaxFreqMhz\": " << sysProbe_.cpuMaxFreqMhz << ",\n"
      << "    \"kgslModel\": \"" << jsonEscape(sysProbe_.kgslModel) << "\",\n"
      << "    \"kgslMaxClockHz\": \"" << jsonEscape(sysProbe_.kgslMaxClockHz) << "\",\n"
      << "    \"selinux\": \"" << jsonEscape(sysProbe_.selinuxEnforceReadable) << "\",\n"
      << "    \"nodes\": {\n"
      << "      \"kgsl3d0\": {\"exists\": " << (sysProbe_.kgslNode.exists ? "true" : "false")
      << ", \"rw\": " << ((sysProbe_.kgslNode.readable && sysProbe_.kgslNode.writable) ? "true" : "false")
      << ", \"detail\": \"" << jsonEscape(sysProbe_.kgslNode.modeString) << "\"},\n"
      << "      \"ion\": {\"exists\": " << (sysProbe_.ionNode.exists ? "true" : "false")
      << ", \"detail\": \"" << jsonEscape(sysProbe_.ionNode.modeString) << "\"},\n"
      << "      \"dmaHeapSystem\": {\"exists\": " << (sysProbe_.dmaHeapSystemNode.exists ? "true" : "false")
      << ", \"detail\": \"" << jsonEscape(sysProbe_.dmaHeapSystemNode.modeString) << "\"},\n"
      << "      \"driRenderD128\": {\"exists\": " << (sysProbe_.driRenderNode.exists ? "true" : "false")
      << ", \"detail\": \"" << jsonEscape(sysProbe_.driRenderNode.modeString) << "\"}\n"
      << "    },\n"
      << "    \"notes\": \"" << jsonEscape(sysProbe_.notes) << "\"\n"
      << "  },\n";

    o << "  \"vulkan\": {\n"
      << "    \"probed\": " << (lastVulkanCaps_.deviceName.empty() ? "false" : "true") << ",\n"
      << "    \"deviceName\": \"" << jsonEscape(lastVulkanCaps_.deviceName) << "\",\n"
      << "    \"vendorId\": \"0x" << std::hex << lastVulkanCaps_.vendorId << std::dec << "\",\n"
      << "    \"deviceId\": \"0x" << std::hex << lastVulkanCaps_.deviceId << std::dec << "\",\n"
      << "    \"apiVersion\": \"" << VK_API_VERSION_MAJOR(lastVulkanCaps_.apiVersion) << "."
      << VK_API_VERSION_MINOR(lastVulkanCaps_.apiVersion) << "."
      << VK_API_VERSION_PATCH(lastVulkanCaps_.apiVersion) << "\",\n"
      << "    \"isAdreno650\": " << (lastVulkanCaps_.isAdreno650 ? "true" : "false") << ",\n"
      << "    \"timestampSupported\": " << (lastVulkanCaps_.timestampSupported ? "true" : "false") << ",\n"
      << "    \"timestampPeriodNs\": " << lastVulkanCaps_.timestampPeriodNs << ",\n"
      << "    \"activePresentMode\": \"" << jsonEscape(lastVulkanCaps_.activePresentMode) << "\",\n"
      << "    \"swapchainExtent\": \"" << lastVulkanCaps_.swapchainWidth << "x" << lastVulkanCaps_.swapchainHeight << "\",\n"
      << "    \"extensions\": {\n"
      << "      \"VK_ANDROID_external_memory_android_hardware_buffer\": " << (lastVulkanCaps_.extAndroidAhb ? "true" : "false") << ",\n"
      << "      \"VK_KHR_external_memory_fd\": " << (lastVulkanCaps_.extExternalMemoryFd ? "true" : "false") << ",\n"
      << "      \"VK_EXT_external_memory_dma_buf\": " << (lastVulkanCaps_.extExternalMemoryDmaBuf ? "true" : "false") << ",\n"
      << "      \"VK_EXT_image_drm_format_modifier\": " << (lastVulkanCaps_.extDrmFormatModifier ? "true" : "false") << ",\n"
      << "      \"VK_KHR_external_semaphore_fd\": " << (lastVulkanCaps_.extExternalSemaphoreFd ? "true" : "false") << "\n"
      << "    }\n"
      << "  },\n";

    o << "  \"egl\": {\n"
      << "    \"probed\": " << (lastEglCaps_.glRenderer.empty() ? "false" : "true") << ",\n"
      << "    \"eglVendor\": \"" << jsonEscape(lastEglCaps_.eglVendor) << "\",\n"
      << "    \"glVendor\": \"" << jsonEscape(lastEglCaps_.glVendor) << "\",\n"
      << "    \"glRenderer\": \"" << jsonEscape(lastEglCaps_.glRenderer) << "\",\n"
      << "    \"glVersion\": \"" << jsonEscape(lastEglCaps_.glVersion) << "\",\n"
      << "    \"extensions\": {\n"
      << "      \"EGL_ANDROID_get_native_client_buffer\": " << (lastEglCaps_.extAndroidGetNativeClientBuffer ? "true" : "false") << ",\n"
      << "      \"EGL_ANDROID_image_native_buffer\": " << (lastEglCaps_.extAndroidImageNativeBuffer ? "true" : "false") << ",\n"
      << "      \"EGL_ANDROID_native_fence_sync\": " << (lastEglCaps_.extAndroidNativeFenceSync ? "true" : "false") << ",\n"
      << "      \"EGL_EXT_image_dma_buf_import\": " << (lastEglCaps_.extDmaBufImport ? "true" : "false") << ",\n"
      << "      \"GL_EXT_memory_object_fd\": " << (lastEglCaps_.glExtMemoryObjectFd ? "true" : "false") << ",\n"
      << "      \"GL_EXT_disjoint_timer_query\": " << (lastEglCaps_.glExtDisjointTimerQuery ? "true" : "false") << "\n"
      << "    }\n"
      << "  },\n";

    o << "  \"ahbInteropProbe\": {\n"
      << "    \"ran\": " << (hasAhbReport_ ? "true" : "false") << ",\n"
      << "    \"ahbAllocateOk\": " << (lastAhbReport_.ahbAllocateOk ? "true" : "false") << ",\n"
      << "    \"ahbDetail\": \"" << jsonEscape(lastAhbReport_.ahbDetail) << "\",\n"
      << "    \"eglImageImportOk\": " << (lastAhbReport_.eglImageImportOk ? "true" : "false") << ",\n"
      << "    \"eglImageDetail\": \"" << jsonEscape(lastAhbReport_.eglImageDetail) << "\",\n"
      << "    \"vulkanAhbImportOk\": " << (lastAhbReport_.vulkanAhbImportOk ? "true" : "false") << ",\n"
      << "    \"vulkanAhbDetail\": \"" << jsonEscape(lastAhbReport_.vulkanAhbDetail) << "\",\n"
      << "    \"vulkanDmaBufPropsSupported\": " << (lastAhbReport_.vulkanDmaBufPropsSupported ? "true" : "false") << ",\n"
      << "    \"vulkanDmaBufDetail\": \"" << jsonEscape(lastAhbReport_.vulkanDmaBufDetail) << "\",\n"
      << "    \"surfaceControlTxOk\": " << (lastAhbReport_.surfaceControlTxOk ? "true" : "false") << ",\n"
      << "    \"surfaceControlDetail\": \"" << jsonEscape(lastAhbReport_.surfaceControlDetail) << "\"\n"
      << "  },\n";

    o << "  \"telemetry\": {\n"
      << "    \"totalFrames\": " << m.totalFrames << ",\n"
      << "    \"fps\": " << m.fps << ",\n"
      << "    \"avgFrameIntervalMs\": " << m.avgFrameIntervalMs << ",\n"
      << "    \"p95FrameIntervalMs\": " << m.p95FrameIntervalMs << ",\n"
      << "    \"p99FrameIntervalMs\": " << m.p99FrameIntervalMs << ",\n"
      << "    \"jitterStdDevMs\": " << m.jitterStdDevMs << ",\n"
      << "    \"avgCpuSubmitMs\": " << m.avgCpuSubmitMs << ",\n"
      << "    \"avgGpuExecMs\": " << m.avgGpuExecMs << ",\n"
      << "    \"gpuTimingSupported\": " << (m.gpuTimingSupported ? "true" : "false") << ",\n"
      << "    \"missedTargetFrames\": " << m.missedTargetFrames << "\n"
      << "  }\n";
    o << "}";
    return o.str();
}

bool EngineController::startCompositor(const std::string& ipcDir) {
    uint32_t w = 2880, h = 1800;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (targetWidth_ > 0 && targetHeight_ > 0) {
            w = targetWidth_;
            h = targetHeight_;
        }
    }
    compositor::OutputConfig out{};
    out.physicalWidth = w;
    out.physicalHeight = h;
    out.logicalWidth = w;
    out.logicalHeight = h;
    out.refreshMhz = 144000;
    out.scale = 2;
    out.fullscreen = outputFullscreen_.load();
    return waylandServer_.start(ipcDir, "wayland-zapexy", out);
}

void EngineController::stopCompositor() {
    demoClient_.stop();
    waylandServer_.stop();
}

void EngineController::setCompositorMode(bool enabled) {
    compositorMode_.store(enabled);
}

void EngineController::setDemoClientEnabled(bool enabled) {
    if (enabled) {
        if (!waylandServer_.isRunning()) return;
        demoClient_.start(waylandServer_.socketPath(), 960, 600);
    } else {
        demoClient_.stop();
    }
}

void EngineController::setOutputFullscreen(bool fullscreen) {
    outputFullscreen_.store(fullscreen);
    if (!waylandServer_.isRunning()) return;
    uint32_t w = 0, h = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        w = targetWidth_;
        h = targetHeight_;
    }
    if (w > 0 && h > 0) {
        compositor::OutputConfig out{};
        out.physicalWidth = w;
        out.physicalHeight = h;
        out.logicalWidth = w;
        out.logicalHeight = h;
        out.refreshMhz = 144000;
        out.scale = 2;
        out.fullscreen = fullscreen;
        waylandServer_.updateOutput(out);
    }
}

void EngineController::onTouchEvent(int32_t action, int32_t pointerId, float x, float y, uint32_t timeMs) {
    if (!waylandServer_.isRunning()) return;

    // Map SurfaceView coordinates to the active top-level Wayland surface when present.
    double sx = x;
    double sy = y;
    const auto scene = waylandServer_.snapshotScene();
    if (!scene.layers.empty() && scene.output.physicalWidth > 0 && scene.output.physicalHeight > 0) {
        const auto& l = scene.layers.front();
        const float sw = static_cast<float>(scene.output.physicalWidth);
        const float sh = static_cast<float>(scene.output.physicalHeight);
        const float aspectL = static_cast<float>(l.width) / static_cast<float>(l.height);
        const float aspectS = sw / sh;
        const float fitScale = scene.output.fullscreen ? 1.0f : 0.94f;
        float halfW = fitScale, halfH = fitScale;
        if (aspectL > aspectS) halfH = halfW * (aspectS / aspectL);
        else halfW = halfH * (aspectL / aspectS);
        const float ndcX = (x / sw) * 2.0f - 1.0f;
        const float ndcY = (y / sh) * 2.0f - 1.0f;
        const float u = (ndcX + halfW) / (2.0f * halfW);
        const float v = (ndcY + halfH) / (2.0f * halfH);
        sx = u * static_cast<double>(l.width);
        sy = v * static_cast<double>(l.height);
    }

    compositor::InputEvent ev{};
    ev.timeMs = timeMs;
    ev.pointerId = pointerId;
    ev.x = sx;
    ev.y = sy;
    // Android MotionEvent action constants: 0=DOWN, 1=UP, 2=MOVE, 3=CANCEL, 5=POINTER_DOWN, 6=POINTER_UP
    if (action == 0 || action == 5) ev.type = compositor::InputEventType::TouchDown;
    else if (action == 2) ev.type = compositor::InputEventType::TouchMotion;
    else if (action == 1 || action == 6) ev.type = compositor::InputEventType::TouchUp;
    else if (action == 3) ev.type = compositor::InputEventType::TouchCancel;
    else return;
    waylandServer_.enqueueInput(ev);
    compositor::InputEvent frame{};
    frame.type = compositor::InputEventType::TouchFrame;
    waylandServer_.enqueueInput(frame);
}

void EngineController::onPointerEvent(int32_t action, float x, float y, uint32_t button, uint32_t timeMs, float scrollY) {
    if (!waylandServer_.isRunning()) return;
    compositor::InputEvent ev{};
    ev.timeMs = timeMs;
    ev.x = x;
    ev.y = y;
    ev.button = button;
    if (action == 0) {
        ev.type = compositor::InputEventType::PointerMotion;
    } else if (action == 1 || action == 2) {
        ev.type = compositor::InputEventType::PointerButton;
        ev.state = (action == 1) ? 1u : 0u;
    } else if (action == 3) {
        ev.type = compositor::InputEventType::PointerAxis;
        ev.axisValue = scrollY;
    } else {
        return;
    }
    waylandServer_.enqueueInput(ev);
}

void EngineController::onKeyEvent(int32_t action, uint32_t evdevKeycode, uint32_t timeMs) {
    if (!waylandServer_.isRunning()) return;
    compositor::InputEvent ev{};
    ev.type = (action == 0) ? compositor::InputEventType::KeyDown : compositor::InputEventType::KeyUp;
    ev.keycode = evdevKeycode;
    ev.timeMs = timeMs;
    waylandServer_.enqueueInput(ev);
}

std::string EngineController::getCompositorStatsJson() const {
    const auto s = waylandServer_.getStats();
    std::ostringstream o;
    o << "{"
      << "\"running\":" << (s.running ? "true" : "false") << ","
      << "\"compositorMode\":" << (compositorMode_.load() ? "true" : "false") << ","
      << "\"demoRunning\":" << (demoClient_.isRunning() ? "true" : "false") << ","
      << "\"socketPath\":\"" << jsonEscape(s.socketPath) << "\","
      << "\"brokerSocketPath\":\"" << jsonEscape(s.brokerSocketPath) << "\","
      << "\"clients\":" << s.connectedClients << ","
      << "\"surfaces\":" << s.activeSurfaces << ","
      << "\"toplevels\":" << s.toplevelCount << ","
      << "\"commits\":" << s.totalCommits << ","
      << "\"shmCommits\":" << s.shmCommits << ","
      << "\"dmabufCommits\":" << s.dmabufCommits << ","
      << "\"dmabufRejects\":" << s.dmabufRejects << ","
      << "\"inputs\":" << s.inputEventsDispatched << ","
      << "\"demoFrames\":" << demoClient_.framesCommitted() << ","
      << "\"demoTouches\":" << demoClient_.touchEventsReceived() << ","
      << "\"title\":\"" << jsonEscape(s.lastClientTitle) << "\","
      << "\"error\":\"" << jsonEscape(s.lastError) << "\""
      << "}";
    return o.str();
}

} // namespace zapexy
