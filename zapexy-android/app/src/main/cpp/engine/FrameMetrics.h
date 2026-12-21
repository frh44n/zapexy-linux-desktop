#pragma once

#include <array>
#include <cstdint>
#include <mutex>

namespace zapexy {

struct FrameTelemetrySnapshot {
    uint64_t totalFrames = 0;
    double fps = 0.0;
    double avgFrameIntervalMs = 0.0;
    double p95FrameIntervalMs = 0.0;
    double p99FrameIntervalMs = 0.0;
    double maxFrameIntervalMs = 0.0;
    double jitterStdDevMs = 0.0;
    double avgCpuSubmitMs = 0.0;
    double avgGpuExecMs = 0.0;
    bool gpuTimingSupported = false;
    uint32_t missedTargetFrames = 0;
};

class FrameMetrics {
public:
    static constexpr size_t kWindowSize = 180;

    void reset();
    void setTargetRefreshHz(float hz);

    void recordFrame(double frameIntervalMs,
                     double cpuSubmitMs,
                     double gpuExecMs,
                     bool gpuValid);

    FrameTelemetrySnapshot snapshot() const;

private:
    mutable std::mutex mutex_;
    std::array<double, kWindowSize> intervalsMs_{};
    std::array<double, kWindowSize> cpuMs_{};
    std::array<double, kWindowSize> gpuMs_{};
    size_t writeIdx_ = 0;
    size_t count_ = 0;
    uint64_t totalFrames_ = 0;
    uint32_t missedTargetFrames_ = 0;
    double targetBudgetMs_ = 16.6667;
    bool gpuTimingSupported_ = false;
};

} // namespace zapexy
