#include "zapexy/compositor/BufferPool.h"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__ANDROID__)
#include <android/hardware_buffer.h>
#include <android/log.h>
#include <dlfcn.h>
#include <sys/mman.h>
#define ZPX_BP_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "ZapexyAHB", __VA_ARGS__)
#define ZPX_BP_LOGW(...) __android_log_print(ANDROID_LOG_WARN, "ZapexyAHB", __VA_ARGS__)
#else
#include <sys/mman.h>
#endif

namespace zapexy::compositor {

namespace {

#if defined(__ANDROID__)
// Minimal ABI layout of Android's native_handle_t (stable since Android 1.0, cutils/native_handle.h)
struct ZapexyNativeHandle {
    int version;
    int numFds;
    int numInts;
    int data[1];
};

using PfnGetNativeHandle = const ZapexyNativeHandle* (*)(const AHardwareBuffer*);

int extractAhbPrimeFd(AHardwareBuffer* ahb) {
    if (!ahb) return -1;
    // Dynamically resolve AHardwareBuffer_getNativeHandle (NDK API 26+, libnativewindow.so)
    // or fall back cleanly to -1 if hidden/unavailable on a vendor build.
    static PfnGetNativeHandle sGetHandle = nullptr;
    static bool sResolved = false;
    if (!sResolved) {
        sResolved = true;
        void* sym = dlsym(RTLD_DEFAULT, "AHardwareBuffer_getNativeHandle");
        if (!sym) {
            void* lib = dlopen("libandroid.so", RTLD_NOW);
            if (lib) sym = dlsym(lib, "AHardwareBuffer_getNativeHandle");
        }
        sGetHandle = reinterpret_cast<PfnGetNativeHandle>(sym);
    }
    if (!sGetHandle) return -1;
    const ZapexyNativeHandle* h = sGetHandle(ahb);
    if (!h || h->numFds < 1 || h->data[0] < 0) return -1;
    struct stat st{};
    if (fstat(h->data[0], &st) != 0) return -1;
    return fcntl(h->data[0], F_DUPFD_CLOEXEC, 0);
}
#endif

#if !defined(__ANDROID__)
int createHostMemfd(uint32_t width, uint32_t height, uint32_t slotId) {
    const size_t size = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
    if (size == 0) return -1;
#if defined(__linux__)
    int fd = memfd_create(("zapexy-ahb-" + std::to_string(slotId)).c_str(), MFD_CLOEXEC);
    if (fd >= 0) {
        if (ftruncate(fd, static_cast<off_t>(size)) == 0) {
            return fd;
        }
        close(fd);
    }
#else
    (void)slotId;
#endif
    return -1;
}
#endif

} // namespace

AhbBufferPool::AhbBufferPool(uint32_t poolSize)
    : poolSize_(poolSize == 0 ? 3 : poolSize) {
    slots_.resize(poolSize_);
}

AhbBufferPool::~AhbBufferPool() {
    releaseAll();
}

bool AhbBufferPool::allocate(uint32_t width, uint32_t height, uint32_t format) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (width == 0 || height == 0) return false;
    if (allocated_ && width_ == width && height_ == height && format_ == format) {
        return true;
    }

    for (auto& s : slots_) {
        releaseSlotLocked(s);
    }
    slots_.assign(poolSize_, PoolBuffer{});

    for (uint32_t i = 0; i < poolSize_; ++i) {
        if (!allocateSlotLocked(i, width, height, format)) {
            for (auto& s : slots_) {
                releaseSlotLocked(s);
            }
            allocated_ = false;
            return false;
        }
    }

    width_ = width;
    height_ = height;
    format_ = format;
    allocated_ = true;
    return true;
}

bool AhbBufferPool::allocateSlotLocked(uint32_t idx, uint32_t width, uint32_t height, uint32_t format) {
    PoolBuffer& buf = slots_[idx];
    buf.slotId = idx;
    buf.width = width;
    buf.height = height;
    buf.format = format;
    buf.inUseByClient = false;
    buf.readyForPresent = false;
    buf.lastSubmitSeq = 0;

#if defined(__ANDROID__)
    AHardwareBuffer_Desc desc{};
    desc.width = width;
    desc.height = height;
    desc.layers = 1;
    desc.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
    desc.usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
                 AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT |
                 AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY;

    AHardwareBuffer* ahb = nullptr;
    const int rc = AHardwareBuffer_allocate(&desc, &ahb);
    if (rc != 0 || !ahb) {
        ZPX_BP_LOGW("AHardwareBuffer_allocate(%ux%u) failed: %d", width, height, rc);
        return false;
    }
    AHardwareBuffer_Desc outDesc{};
    AHardwareBuffer_describe(ahb, &outDesc);
    buf.ahb = ahb;
    buf.stride = outDesc.stride;
    buf.usage = outDesc.usage;
    buf.sharedFd = extractAhbPrimeFd(ahb);
    ZPX_BP_LOGI("Allocated AHB slot %u: %ux%u stride=%u primeFd=%d",
                idx, buf.width, buf.height, buf.stride, buf.sharedFd);
    return true;
#else
    buf.stride = width;
    buf.usage = 0xb00; // GPU_SAMPLED | GPU_COLOR_OUTPUT | COMPOSER_OVERLAY equivalent
    buf.sharedFd = createHostMemfd(width, height, idx);
    return buf.sharedFd >= 0;
#endif
}

void AhbBufferPool::releaseSlotLocked(PoolBuffer& buf) {
    if (buf.sharedFd >= 0) {
        close(buf.sharedFd);
        buf.sharedFd = -1;
    }
#if defined(__ANDROID__)
    if (buf.ahb) {
        AHardwareBuffer_release(buf.ahb);
        buf.ahb = nullptr;
    }
#endif
    buf.inUseByClient = false;
    buf.readyForPresent = false;
    buf.width = 0;
    buf.height = 0;
    buf.stride = 0;
}

void AhbBufferPool::releaseAll() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& s : slots_) {
        releaseSlotLocked(s);
    }
    allocated_ = false;
    width_ = 0;
    height_ = 0;
}

PoolBuffer* AhbBufferPool::acquireForProducer(uint32_t width, uint32_t height) {
    if (!allocated_ || width != width_ || height != height_) {
        if (!allocate(width, height, format_)) return nullptr;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& s : slots_) {
        if (!s.inUseByClient && !s.readyForPresent) {
            s.inUseByClient = true;
            return &s;
        }
    }
    // Triple-buffer fallback: recycle oldest non-ready slot if producer ran ahead.
    for (auto& s : slots_) {
        if (!s.readyForPresent) {
            s.inUseByClient = true;
            return &s;
        }
    }
    return nullptr;
}

bool AhbBufferPool::markSubmitted(uint32_t slotId, uint64_t seq) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (slotId >= slots_.size()) return false;
    auto& s = slots_[slotId];
    s.inUseByClient = false;
    s.readyForPresent = true;
    s.lastSubmitSeq = seq;
    return true;
}

void AhbBufferPool::markReleased(uint32_t slotId) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (slotId >= slots_.size()) return;
    auto& s = slots_[slotId];
    s.readyForPresent = false;
    s.inUseByClient = false;
}

int AhbBufferPool::dupExportFd(uint32_t slotId) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (slotId >= slots_.size() || slots_[slotId].sharedFd < 0) return -1;
    return fcntl(slots_[slotId].sharedFd, F_DUPFD_CLOEXEC, 0);
}

void* AhbBufferPool::nativeHandle(uint32_t slotId) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (slotId >= slots_.size()) return nullptr;
#if defined(__ANDROID__)
    return slots_[slotId].ahb;
#else
    return nullptr;
#endif
}

std::string AhbBufferPool::backendDescription() const {
#if defined(__ANDROID__)
    return "Android AHardwareBuffer Pool (triple-buffered, SCM_RIGHTS prime fd export)";
#else
    return "Host memfd AHB-simulation Pool (triple-buffered)";
#endif
}

} // namespace zapexy::compositor
