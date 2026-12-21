#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#if defined(__ANDROID__)
struct AHardwareBuffer;
#endif

namespace zapexy::compositor {

// Wire messages for the Android-owned AHardwareBuffer broker socket
// (`<ipc_dir>/zapexy-ahb-broker.sock`).
// Enables Path B (Turnip/Freedreno KGSL inside Arch chroot) to render into
// Android-allocated buffers without requiring VK_EXT_external_memory_dma_buf import.
inline constexpr uint32_t kBrokerMagic = 0x5A414842u; // "ZAHB"

enum class BrokerCmd : uint32_t {
    Alloc = 1,
    Submit = 2,
    Release = 3,
    QueryInfo = 4,
};

struct BrokerRequest {
    uint32_t magic = kBrokerMagic;
    uint32_t cmd = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t format = 0;   // DRM fourcc or AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM (1)
    uint32_t slotId = 0;
    uint32_t flags = 0;
    uint32_t reserved = 0;
};

struct BrokerResponse {
    uint32_t magic = kBrokerMagic;
    int32_t status = 0;    // 0 = OK, negative = -errno
    uint32_t slotId = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride = 0;   // pixels
    uint32_t format = 0;
    uint32_t ahbUsage = 0;
};

struct PoolBuffer {
    uint32_t slotId = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride = 0;
    uint32_t format = 0;
    uint64_t usage = 0;
    int sharedFd = -1;       // Exported dma_buf/ION fd (Android) or memfd (Linux host test)
    bool inUseByClient = false;
    bool readyForPresent = false;
    uint64_t lastSubmitSeq = 0;
#if defined(__ANDROID__)
    AHardwareBuffer* ahb = nullptr;
#endif
};

class AhbBufferPool {
public:
    explicit AhbBufferPool(uint32_t poolSize = 3);
    ~AhbBufferPool();

    AhbBufferPool(const AhbBufferPool&) = delete;
    AhbBufferPool& operator=(const AhbBufferPool&) = delete;

    // Allocates or reallocates triple-buffered Android AHardwareBuffers (or memfd on host).
    bool allocate(uint32_t width, uint32_t height, uint32_t format = 1);
    void releaseAll();

    // Acquires a free slot for a chroot/client producer. Returns nullptr if exhausted.
    PoolBuffer* acquireForProducer(uint32_t width, uint32_t height);
    // Marks a slot submitted with an optional acquire fence fd (ownership taken).
    bool markSubmitted(uint32_t slotId, uint64_t seq);
    // Marks a slot released after presentation completes.
    void markReleased(uint32_t slotId);

    // Duplicates the exportable dma_buf/ION/memfd fd for SCM_RIGHTS transfer. Caller closes.
    int dupExportFd(uint32_t slotId) const;

    // Returns the native AHardwareBuffer* for Android zero-copy Vulkan / ASurfaceControl present.
    void* nativeHandle(uint32_t slotId) const;

    uint32_t width() const { return width_; }
    uint32_t height() const { return height_; }
    uint32_t capacity() const { return poolSize_; }
    bool isAllocated() const { return allocated_; }
    std::string backendDescription() const;

private:
    bool allocateSlotLocked(uint32_t idx, uint32_t width, uint32_t height, uint32_t format);
    void releaseSlotLocked(PoolBuffer& buf);

    mutable std::mutex mutex_;
    uint32_t poolSize_ = 3;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t format_ = 1;
    bool allocated_ = false;
    std::vector<PoolBuffer> slots_;
};

} // namespace zapexy::compositor
