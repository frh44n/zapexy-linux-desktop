#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace zapexy::compositor {

enum class GraphicsPath : int32_t {
    // Path B (Primary): Android allocates AHardwareBuffer, shares fd via SCM_RIGHTS
    // to Turnip/Freedreno KGSL client, presents exact AHB via ASurfaceControl/Vulkan.
    PathB_AhbNative = 0,
    // Path A (Compatibility): VirGL / Venus or SHM client renders into Android-owned
    // AHardwareBuffer/staging textures and presents via Vulkan/ASurfaceControl.
    PathA_Compat = 1,
};

enum class BufferKind : uint8_t {
    None = 0,
    Shm = 1,
    DmaBuf = 2,
    AndroidAhb = 3,
};

struct OutputConfig {
    uint32_t physicalWidth = 2880;
    uint32_t physicalHeight = 1800;
    uint32_t logicalWidth = 2880;
    uint32_t logicalHeight = 1800;
    int32_t physicalMmWidth = 236;   // Xiaomi Pad 6 11" LCD approximate active width
    int32_t physicalMmHeight = 148;  // Xiaomi Pad 6 11" LCD approximate active height
    uint32_t refreshMhz = 144000;    // 144 Hz in millihertz
    int32_t scale = 2;               // HiDPI default for 11" 2880x1800
    int32_t transform = 0;           // WL_OUTPUT_TRANSFORM_NORMAL (0..7)
    bool fullscreen = true;
};

enum class InputEventType : uint8_t {
    TouchDown = 0,
    TouchMotion = 1,
    TouchUp = 2,
    TouchFrame = 3,
    TouchCancel = 4,

    PointerEnter = 10,
    PointerMotion = 11,
    PointerButton = 12,
    PointerAxis = 13,
    PointerFrame = 14,

    KeyDown = 20,
    KeyUp = 21,
    KeyModifiers = 22,
};

struct InputEvent {
    InputEventType type = InputEventType::TouchMotion;
    uint32_t timeMs = 0;
    int32_t pointerId = 0;     // touch slot id
    double x = 0.0;            // logical/surface coordinates
    double y = 0.0;
    uint32_t button = 0;       // Linux input-event-codes BTN_LEFT=0x110, etc.
    uint32_t state = 0;        // 0=released, 1=pressed
    double axisValue = 0.0;    // scroll delta
    uint32_t keycode = 0;      // Linux evdev keycode
    uint32_t modsDepressed = 0;
    uint32_t modsLatched = 0;
    uint32_t modsLocked = 0;
    uint32_t modGroup = 0;
};

struct RenderedSurfaceLayer {
    uint64_t uniqueId = 0;     // (clientId << 32) | surfaceObjectId
    uint32_t clientId = 0;
    uint32_t surfaceId = 0;
    uint64_t commitSeq = 0;

    std::string title;
    std::string appId;
    bool isToplevel = false;
    bool fullscreen = false;
    bool maximized = false;

    int32_t x = 0;
    int32_t y = 0;
    int32_t width = 0;         // buffer width in pixels
    int32_t height = 0;        // buffer height in pixels
    int32_t stride = 0;        // bytes per row for SHM
    uint32_t format = 0;       // wl_shm / DRM fourcc
    int32_t bufferScale = 1;
    int32_t bufferTransform = 0;

    BufferKind bufferKind = BufferKind::None;
    // RGBA8888 / BGRA8888 CPU-accessible copy of SHM pixels for Vulkan staging upload.
    // For zero-copy AHB surfaces, ahbNativeHandle points to an AHardwareBuffer.
    std::shared_ptr<const std::vector<uint8_t>> shmPixels;
    void* ahbNativeHandle = nullptr;
    int acquireFenceFd = -1;
};

struct CompositorSceneSnapshot {
    uint64_t generation = 0;
    OutputConfig output{};
    std::vector<RenderedSurfaceLayer> layers;
};

struct CompositorStats {
    bool running = false;
    std::string socketPath;
    std::string brokerSocketPath;
    GraphicsPath activePath = GraphicsPath::PathB_AhbNative;
    uint32_t connectedClients = 0;
    uint32_t activeSurfaces = 0;
    uint32_t toplevelCount = 0;
    uint64_t totalCommits = 0;
    uint64_t shmCommits = 0;
    uint64_t dmabufCommits = 0;
    uint64_t dmabufRejects = 0;
    uint64_t inputEventsDispatched = 0;
    uint32_t outputWidth = 0;
    uint32_t outputHeight = 0;
    uint32_t outputRefreshMhz = 0;
    std::string lastClientTitle;
    std::string lastError;
};

} // namespace zapexy::compositor
