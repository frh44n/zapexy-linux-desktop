#pragma once

#include "zapexy/compositor/BufferPool.h"
#include "zapexy/compositor/CompositorTypes.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace zapexy::compositor {

// Embedded, zero-external-dependency Wayland compositor server.
// Implements core Wayland 1.x + xdg-shell + linux-dmabuf-v1 + xdg-output-v1 + wl_seat
// + text-input-v3 hook + Android-owned AHardwareBuffer SCM_RIGHTS broker socket.
class WaylandServer {
public:
    using SceneCallback = std::function<void(const CompositorSceneSnapshot&)>;

    WaylandServer();
    ~WaylandServer();

    WaylandServer(const WaylandServer&) = delete;
    WaylandServer& operator=(const WaylandServer&) = delete;

    // Starts the Wayland socket at `<socketDir>/<socketName>` (e.g. `wayland-zapexy`)
    // and the AHB broker socket at `<socketDir>/zapexy-ahb-broker.sock`.
    bool start(const std::string& socketDir,
               const std::string& socketName = "wayland-zapexy",
               const OutputConfig& initialOutput = {});
    void stop();

    bool isRunning() const { return running_.load(); }
    std::string socketPath() const { return socketPath_; }
    std::string brokerSocketPath() const { return brokerSocketPath_; }

    void setGraphicsPath(GraphicsPath path);
    GraphicsPath graphicsPath() const { return activePath_.load(); }

    // Updates output resolution/refresh/rotation/fullscreen state and broadcasts
    // wl_output + zxdg_output_v1 + xdg_toplevel.configure to all connected clients.
    void updateOutput(const OutputConfig& config);

    // Enqueues touch/multi-touch/stylus/pointer/keyboard input events for dispatch
    // on the compositor event loop thread.
    void enqueueInput(const InputEvent& ev);

    // Fires pending wl_surface.frame callbacks (call from Android Choreographer/Vulkan VSync).
    void notifyFramePresented(uint32_t timestampMs);

    // Optional callback invoked whenever a surface commits new pixels or geometry.
    void setSceneCallback(SceneCallback cb);

    // Thread-safe copy of the latest composited scene state for Vulkan rendering.
    CompositorSceneSnapshot snapshotScene() const;

    CompositorStats getStats() const;
    AhbBufferPool& ahbPool() { return ahbPool_; }

private:
    enum class ObjKind : uint8_t {
        Display,
        Registry,
        Callback,
        Compositor,
        Surface,
        Region,
        Subcompositor,
        Subsurface,
        Shm,
        ShmPool,
        Buffer,
        Output,
        Seat,
        Pointer,
        Keyboard,
        Touch,
        XdgWmBase,
        XdgPositioner,
        XdgSurface,
        XdgToplevel,
        XdgPopup,
        LinuxDmabuf,
        LinuxDmabufParams,
        LinuxDmabufFeedback,
        XdgOutputManager,
        XdgOutput,
        TextInputManager,
        TextInput,
    };

    struct WlObject {
        uint32_t id = 0;
        ObjKind kind = ObjKind::Display;
        uint32_t version = 1;
        uint32_t refId = 0; // Parent/linked object (e.g., surfaceId for xdg_surface)
    };

    struct ShmPoolState {
        uint32_t id = 0;
        int fd = -1;
        size_t size = 0;
        uint8_t* mapped = nullptr;
    };

    struct BufferState {
        uint32_t id = 0;
        BufferKind kind = BufferKind::None;
        uint32_t poolId = 0;
        int32_t offset = 0;
        int32_t width = 0;
        int32_t height = 0;
        int32_t stride = 0;
        uint32_t format = 0;
        int dmaBufFd = -1;
        uint64_t modifier = 0;
        bool busy = false;
    };

    struct DmabufParamsState {
        uint32_t id = 0;
        int fds[4]{-1, -1, -1, -1};
        uint32_t offsets[4]{0, 0, 0, 0};
        uint32_t strides[4]{0, 0, 0, 0};
        uint64_t modifiers[4]{0, 0, 0, 0};
        bool planeSet[4]{false, false, false, false};
    };

    struct SurfaceState {
        uint32_t id = 0;
        uint32_t pendingBufferId = 0;
        bool hasPendingBuffer = false;
        int32_t pendingScale = 1;
        int32_t pendingTransform = 0;
        std::vector<uint32_t> pendingFrameCallbacks;

        uint32_t committedBufferId = 0;
        int32_t width = 0;
        int32_t height = 0;
        int32_t stride = 0;
        uint32_t format = 0;
        int32_t scale = 1;
        int32_t transform = 0;
        BufferKind bufferKind = BufferKind::None;
        std::shared_ptr<const std::vector<uint8_t>> shmPixels;
        uint64_t commitSeq = 0;

        bool isXdgSurface = false;
        uint32_t xdgSurfaceId = 0;
        bool isToplevel = false;
        uint32_t toplevelId = 0;
        std::string title;
        std::string appId;
        bool maximized = false;
        bool fullscreen = false;
        bool configured = false;
        uint32_t lastConfigureSerial = 0;
    };

    struct ClientState {
        uint32_t clientId = 0;
        int fd = -1;
        std::vector<uint8_t> rxBuf;
        std::deque<int> rxFds;
        std::unordered_map<uint32_t, WlObject> objects;
        std::unordered_map<uint32_t, ShmPoolState> shmPools;
        std::unordered_map<uint32_t, BufferState> buffers;
        std::unordered_map<uint32_t, DmabufParamsState> dmabufParams;
        std::unordered_map<uint32_t, SurfaceState> surfaces;
        std::vector<uint32_t> outputIds;
        std::vector<uint32_t> xdgOutputIds;
        std::vector<uint32_t> seatIds;
        std::vector<uint32_t> pointerIds;
        std::vector<uint32_t> keyboardIds;
        std::vector<uint32_t> touchIds;
        uint32_t focusedSurfaceId = 0;
        uint32_t activeTouchSurfaceId = 0;
        bool pointerEntered = false;
        bool keyboardEntered = false;
        uint32_t nextSerial = 1;

        ~ClientState();
    };

    void eventLoop();
    void acceptClient(int listenFd, bool isBroker);
    void handleClientReadable(uint32_t clientId);
    void disconnectClient(uint32_t clientId);
    void handleBrokerConnection(int clientFd);

    void dispatchMessage(ClientState& c, uint32_t objId, uint16_t opcode,
                         const uint8_t* payload, size_t payloadLen);

    void handleDisplay(ClientState& c, uint16_t op, const uint8_t* p, size_t n);
    void handleRegistry(ClientState& c, uint32_t objId, uint16_t op, const uint8_t* p, size_t n);
    void handleCompositor(ClientState& c, uint16_t op, const uint8_t* p, size_t n);
    void handleSurface(ClientState& c, uint32_t objId, uint16_t op, const uint8_t* p, size_t n);
    void handleShm(ClientState& c, uint32_t objId, uint16_t op, const uint8_t* p, size_t n);
    void handleShmPool(ClientState& c, uint32_t objId, uint16_t op, const uint8_t* p, size_t n);
    void handleSeat(ClientState& c, uint32_t objId, uint16_t op, const uint8_t* p, size_t n);
    void handleXdgWmBase(ClientState& c, uint32_t objId, uint16_t op, const uint8_t* p, size_t n);
    void handleXdgSurface(ClientState& c, uint32_t objId, uint16_t op, const uint8_t* p, size_t n);
    void handleXdgToplevel(ClientState& c, uint32_t objId, uint16_t op, const uint8_t* p, size_t n);
    void handleLinuxDmabuf(ClientState& c, uint32_t objId, uint16_t op, const uint8_t* p, size_t n);
    void handleLinuxDmabufParams(ClientState& c, uint32_t objId, uint16_t op, const uint8_t* p, size_t n);
    void handleXdgOutputManager(ClientState& c, uint32_t objId, uint16_t op, const uint8_t* p, size_t n);

    void sendRegistryGlobals(ClientState& c, uint32_t registryId);
    void sendOutputInfo(ClientState& c, uint32_t outputId, const OutputConfig& out);
    void sendXdgOutputInfo(ClientState& c, uint32_t xdgOutId, const OutputConfig& out);
    void sendToplevelConfigure(ClientState& c, SurfaceState& s, const OutputConfig& out);
    void sendKeymap(ClientState& c, uint32_t keyboardId);
    void sendDeleteId(ClientState& c, uint32_t id);
    void sendProtocolError(ClientState& c, uint32_t objId, uint32_t code, const std::string& msg);

    void processPendingInputs();
    void processPendingFrameCallbacks();
    void broadcastOutputLocked();
    void rebuildSceneSnapshotLocked();

    bool sendEvent(ClientState& c, uint32_t objId, uint16_t opcode,
                   const std::function<void(class WireWriter&)>& fill);

    void wakeEventLoop();
    int createKeymapMemfd(size_t* outSize);

    std::atomic<bool> running_{false};
    std::atomic<bool> stopRequested_{false};
    std::atomic<GraphicsPath> activePath_{GraphicsPath::PathB_AhbNative};

    std::string socketPath_;
    std::string brokerSocketPath_;
    int listenFd_ = -1;
    int brokerListenFd_ = -1;
    int epollFd_ = -1;
    int wakeFd_ = -1;
    std::thread thread_;

    mutable std::mutex stateMutex_;
    OutputConfig output_{};
    std::deque<InputEvent> inputQueue_;
    std::atomic<bool> frameCallbackPending_{false};
    std::atomic<uint32_t> frameCallbackTimeMs_{0};
    std::atomic<bool> outputDirty_{false};

    std::unordered_map<uint32_t, std::unique_ptr<ClientState>> clients_;
    uint32_t nextClientId_ = 1;
    uint64_t nextCommitSeq_ = 1;
    uint64_t sceneGeneration_ = 0;
    CompositorSceneSnapshot latestScene_{};
    SceneCallback sceneCallback_;

    // Telemetry counters
    uint64_t totalCommits_ = 0;
    uint64_t shmCommits_ = 0;
    uint64_t dmabufCommits_ = 0;
    uint64_t dmabufRejects_ = 0;
    uint64_t inputEventsDispatched_ = 0;
    std::string lastClientTitle_;
    std::string lastError_;

    AhbBufferPool ahbPool_{3};
};

} // namespace zapexy::compositor
