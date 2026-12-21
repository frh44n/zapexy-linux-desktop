#include "engine/FrameMetrics.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <vector>

namespace zapexy {

void FrameMetrics::reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    intervalsMs_.fill(0.0);
    cpuMs_.fill(0.0);
    gpuMs_.fill(0.0);
    writeIdx_ = 0;
    count_ = 0;
    totalFrames_ = 0;
    missedTargetFrames_ = 0;
    gpuTimingSupported_ = false;
}

void FrameMetrics::setTargetRefreshHz(float hz) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (hz > 1.0f) {
        targetBudgetMs_ = 1000.0 / static_cast<double>(hz);
    }
}

void FrameMetrics::recordFrame(double frameIntervalMs,
                               double cpuSubmitMs,
                               double gpuExecMs,
                               bool gpuValid) {
    std::lock_guard<std::mutex> lock(mutex_);
    ++totalFrames_;

    // Ignore the very first synthetic interval of 0ms
    if (frameIntervalMs > 0.05) {
        intervalsMs_[writeIdx_] = frameIntervalMs;
        cpuMs_[writeIdx_] = cpuSubmitMs;
        gpuMs_[writeIdx_] = gpuValid ? gpuExecMs : 0.0;
        if (gpuValid) {
            gpuTimingSupported_ = true;
        }
        // Frame pacing miss threshold: > 1.25x target refresh budget
        if (frameIntervalMs > targetBudgetMs_ * 1.25) {
            ++missedTargetFrames_;
        }
        writeIdx_ = (writeIdx_ + 1) % kWindowSize;
        if (count_ < kWindowSize) {
            ++count_;
        }
    }
}

FrameTelemetrySnapshot FrameMetrics::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    FrameTelemetrySnapshot out{};
    out.totalFrames = totalFrames_;
    out.missedTargetFrames = missedTargetFrames_;
    out.gpuTimingSupported = gpuTimingSupported_;

    if (count_ == 0) {
        return out;
    }

    std::vector<double> sortedIntervals;
    sortedIntervals.reserve(count_);

    double sumInterval = 0.0;
    double sumCpu = 0.0;
    double sumGpu = 0.0;
    size_t validGpuCount = 0;

    for (size_t i = 0; i < count_; ++i) {
        const double iv = intervalsMs_[i];
        sortedIntervals.push_back(iv);
        sumInterval += iv;
        sumCpu += cpuMs_[i];
        if (gpuMs_[i] > 0.0) {
            sumGpu += gpuMs_[i];
            ++validGpuCount;
        }
    }

    const double n = static_cast<double>(count_);
    const double avgInterval = sumInterval / n;
    out.avgFrameIntervalMs = avgInterval;
    out.fps = (avgInterval > 0.001) ? (1000.0 / avgInterval) : 0.0;
    out.avgCpuSubmitMs = sumCpu / n;
    out.avgGpuExecMs = (validGpuCount > 0) ? (sumGpu / static_cast<double>(validGpuCount)) : 0.0;

    double variance = 0.0;
    for (double v : sortedIntervals) {
        const double d = v - avgInterval;
        variance += d * d;
    }
    out.jitterStdDevMs = std::sqrt(variance / n);

    std::sort(sortedIntervals.begin(), sortedIntervals.end());
    auto percentile = [&](double p) -> double {
        const size_t idx = std::min(
            sortedIntervals.size() - 1,
            static_cast<size_t>(std::ceil(p * static_cast<double>(sortedIntervals.size())) - 1.0)
        );
        return sortedIntervals[idx];
    };

    out.p95FrameIntervalMs = percentile(0.95);
    out.p99FrameIntervalMs = percentile(0.99);
    out.maxFrameIntervalMs = sortedIntervals.back();
    return out;
}

} // namespace zapexy
