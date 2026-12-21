#include "zapexy/compositor/WaylandServer.h"
#include "zapexy/compositor/ProtocolDefs.h"
#include "zapexy/compositor/WireProtocol.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#if defined(__ANDROID__)
#include <android/log.h>
#define ZPX_WL_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "ZapexyCompositor", __VA_ARGS__)
#define ZPX_WL_LOGW(...) __android_log_print(ANDROID_LOG_WARN, "ZapexyCompositor", __VA_ARGS__)
#define ZPX_WL_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "ZapexyCompositor", __VA_ARGS__)
#else
#include <cstdio>
#define ZPX_WL_LOGI(...) do {} while (0)
#define ZPX_WL_LOGW(...) do {} while (0)
#define ZPX_WL_LOGE(...) do { fprintf(stderr, "[ZapexyCompositor] "); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } while (0)
#endif

namespace zapexy::compositor {

namespace {

inline constexpr uint32_t GLOBAL_COMPOSITOR = 1;
inline constexpr uint32_t GLOBAL_SHM = 2;
inline constexpr uint32_t GLOBAL_XDG_WM_BASE = 3;
inline constexpr uint32_t GLOBAL_SEAT = 4;
inline constexpr uint32_t GLOBAL_OUTPUT = 5;
inline constexpr uint32_t GLOBAL_XDG_OUTPUT_MGR = 6;
inline constexpr uint32_t GLOBAL_LINUX_DMABUF = 7;
inline constexpr uint32_t GLOBAL_SUBCOMPOSITOR = 8;
inline constexpr uint32_t GLOBAL_TEXT_INPUT_MGR = 9;

inline constexpr int kMaxEpollEvents = 32;
inline constexpr uint64_t kTagWake = 0;
inline constexpr uint64_t kTagListenWl = 1;
inline constexpr uint64_t kTagListenBroker = 2;
inline constexpr uint64_t kTagClientBase = 100;

// Minimal valid XKB US keymap string sent to wl_keyboard clients so libxkbcommon / Qt never abort.
const char kMinimalXkbKeymap[] =
    "xkb_keymap {\n"
    "xkb_keycodes \"evdev\" { minimum = 8; maximum = 255; <ESC> = 9; <AE01> = 10; <AD01> = 24; <RTRN> = 36; <LFSH> = 50; <SPCE> = 65; };\n"
    "xkb_types \"complete\" { type \"ONE_LEVEL\" { modifiers = None; map[None] = Level1; level_name[Level1] = \"Any\"; }; };\n"
    "xkb_compatibility \"complete\" { interpret Any + AnyOf(all) { action= NoAction(); }; };\n"
    "xkb_symbols \"pc+us\" {\n"
    "    key <ESC>  { [ Escape ] };\n"
    "    key <AE01> { [ 1 ] };\n"
    "    key <AD01> { [ q ] };\n"
    "    key <RTRN> { [ Return ] };\n"
    "    key <LFSH> { [ Shift_L ] };\n"
    "    key <SPCE> { [ space ] };\n"
    "};\n"
    "};\n";

int makeUnixListenSocket(const std::string& path, mode_t mode) {
    unlink(path.c_str());
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;

    struct sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (path.size() >= sizeof(addr.sun_path)) {
        close(fd);
        return -1;
    }
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);

    if (bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    chmod(path.c_str(), mode);
    if (listen(fd, 16) != 0) {
        close(fd);
        unlink(path.c_str());
        return -1;
    }
    return fd;
}

bool ensureDir(const std::string& dir) {
    if (dir.empty()) return false;
    struct stat st{};
    if (stat(dir.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) return true;
    // Create recursively
    std::string cur;
    for (size_t i = 0; i < dir.size(); ++i) {
        cur.push_back(dir[i]);
        if (dir[i] == '/' || i + 1 == dir.size()) {
            if (cur == "/") continue;
            if (mkdir(cur.c_str(), 0755) != 0 && errno != EEXIST) {
                return false;
            }
        }
    }
    chmod(dir.c_str(), 0755);
    return true;
}

} // namespace

WaylandServer::ClientState::~ClientState() {
    for (int fd : rxFds) {
        if (fd >= 0) close(fd);
    }
    rxFds.clear();

    for (auto& [id, buf] : buffers) {
        if (buf.dmaBufFd >= 0) {
            close(buf.dmaBufFd);
            buf.dmaBufFd = -1;
        }
    }
    for (auto& [id, params] : dmabufParams) {
        for (int fd : params.fds) {
            if (fd >= 0) close(fd);
        }
    }
    for (auto& [id, pool] : shmPools) {
        if (pool.mapped && pool.size > 0) {
            munmap(pool.mapped, pool.size);
            pool.mapped = nullptr;
        }
        if (pool.fd >= 0) {
            close(pool.fd);
            pool.fd = -1;
        }
    }
    if (fd >= 0) {
        close(fd);
        fd = -1;
    }
}

WaylandServer::WaylandServer() = default;

WaylandServer::~WaylandServer() {
    stop();
}

bool WaylandServer::start(const std::string& socketDir,
                          const std::string& socketName,
                          const OutputConfig& initialOutput) {
    if (running_.load()) return true;

    if (!ensureDir(socketDir)) {
        std::lock_guard<std::mutex> lock(stateMutex_);
        lastError_ = "Failed to create IPC socket dir: " + socketDir;
        return false;
    }

    socketPath_ = socketDir + "/" + socketName;
    brokerSocketPath_ = socketDir + "/zapexy-ahb-broker.sock";

    listenFd_ = makeUnixListenSocket(socketPath_, 0666);
    if (listenFd_ < 0) {
        std::lock_guard<std::mutex> lock(stateMutex_);
        lastError_ = "Failed to bind Wayland socket: " + socketPath_ + " (" + strerror(errno) + ")";
        return false;
    }

    brokerListenFd_ = makeUnixListenSocket(brokerSocketPath_, 0666);
    if (brokerListenFd_ < 0) {
        ZPX_WL_LOGW("AHB broker socket bind failed (continuing Wayland-only): %s", strerror(errno));
    }

    wakeFd_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    epollFd_ = epoll_create1(EPOLL_CLOEXEC);
    if (wakeFd_ < 0 || epollFd_ < 0) {
        stop();
        return false;
    }

    auto addEpoll = [&](int fd, uint64_t tag) {
        struct epoll_event ev{};
        ev.events = EPOLLIN;
        ev.data.u64 = tag;
        epoll_ctl(epollFd_, EPOLL_CTL_ADD, fd, &ev);
    };
    addEpoll(wakeFd_, kTagWake);
    addEpoll(listenFd_, kTagListenWl);
    if (brokerListenFd_ >= 0) {
        addEpoll(brokerListenFd_, kTagListenBroker);
    }

    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        output_ = initialOutput;
        latestScene_.output = output_;
        lastError_.clear();
    }

    stopRequested_.store(false);
    running_.store(true);
    thread_ = std::thread(&WaylandServer::eventLoop, this);
    ZPX_WL_LOGI("ZapexyCompositor listening on %s (broker=%s)",
                socketPath_.c_str(), brokerSocketPath_.c_str());
    return true;
}

void WaylandServer::stop() {
    if (!running_.load() && !thread_.joinable()) {
        if (listenFd_ >= 0) { close(listenFd_); listenFd_ = -1; }
        if (brokerListenFd_ >= 0) { close(brokerListenFd_); brokerListenFd_ = -1; }
        if (wakeFd_ >= 0) { close(wakeFd_); wakeFd_ = -1; }
        if (epollFd_ >= 0) { close(epollFd_); epollFd_ = -1; }
        return;
    }

    stopRequested_.store(true);
    wakeEventLoop();
    if (thread_.joinable()) {
        thread_.join();
    }

    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        clients_.clear();
        latestScene_.layers.clear();
        inputQueue_.clear();
    }

    if (listenFd_ >= 0) { close(listenFd_); listenFd_ = -1; }
    if (brokerListenFd_ >= 0) { close(brokerListenFd_); brokerListenFd_ = -1; }
    if (wakeFd_ >= 0) { close(wakeFd_); wakeFd_ = -1; }
    if (epollFd_ >= 0) { close(epollFd_); epollFd_ = -1; }

    if (!socketPath_.empty()) unlink(socketPath_.c_str());
    if (!brokerSocketPath_.empty()) unlink(brokerSocketPath_.c_str());
    ahbPool_.releaseAll();
    running_.store(false);
}

void WaylandServer::wakeEventLoop() {
    if (wakeFd_ >= 0) {
        uint64_t one = 1;
        ssize_t ignored = write(wakeFd_, &one, sizeof(one));
        (void)ignored;
    }
}

void WaylandServer::setGraphicsPath(GraphicsPath path) {
    activePath_.store(path);
}

void WaylandServer::updateOutput(const OutputConfig& config) {
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        output_ = config;
        latestScene_.output = output_;
    }
    outputDirty_.store(true);
    wakeEventLoop();
}

void WaylandServer::enqueueInput(const InputEvent& ev) {
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (inputQueue_.size() < 512) {
            inputQueue_.push_back(ev);
        }
    }
    wakeEventLoop();
}

void WaylandServer::notifyFramePresented(uint32_t timestampMs) {
    frameCallbackTimeMs_.store(timestampMs);
    frameCallbackPending_.store(true);
    wakeEventLoop();
}

void WaylandServer::setSceneCallback(SceneCallback cb) {
    std::lock_guard<std::mutex> lock(stateMutex_);
    sceneCallback_ = std::move(cb);
}

CompositorSceneSnapshot WaylandServer::snapshotScene() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return latestScene_;
}

CompositorStats WaylandServer::getStats() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    CompositorStats s;
    s.running = running_.load();
    s.socketPath = socketPath_;
    s.brokerSocketPath = brokerSocketPath_;
    s.activePath = activePath_.load();
    s.connectedClients = static_cast<uint32_t>(clients_.size());
    for (const auto& [cid, c] : clients_) {
        s.activeSurfaces += static_cast<uint32_t>(c->surfaces.size());
        for (const auto& [sid, surf] : c->surfaces) {
            if (surf.isToplevel) s.toplevelCount++;
        }
    }
    s.totalCommits = totalCommits_;
    s.shmCommits = shmCommits_;
    s.dmabufCommits = dmabufCommits_;
    s.dmabufRejects = dmabufRejects_;
    s.inputEventsDispatched = inputEventsDispatched_;
    s.outputWidth = output_.physicalWidth;
    s.outputHeight = output_.physicalHeight;
    s.outputRefreshMhz = output_.refreshMhz;
    s.lastClientTitle = lastClientTitle_;
    s.lastError = lastError_;
    return s;
}

void WaylandServer::eventLoop() {
    struct epoll_event events[kMaxEpollEvents];

    while (!stopRequested_.load()) {
        const int nfds = epoll_wait(epollFd_, events, kMaxEpollEvents, 50);
        if (nfds < 0) {
            if (errno == EINTR) continue;
            break;
        }

        for (int i = 0; i < nfds; ++i) {
            const uint64_t tag = events[i].data.u64;
            if (tag == kTagWake) {
                uint64_t val = 0;
                while (read(wakeFd_, &val, sizeof(val)) > 0) {}
            } else if (tag == kTagListenWl) {
                acceptClient(listenFd_, false);
            } else if (tag == kTagListenBroker) {
                acceptClient(brokerListenFd_, true);
            } else if (tag >= kTagClientBase) {
                const uint32_t clientId = static_cast<uint32_t>(tag - kTagClientBase);
                if (events[i].events & (EPOLLERR | EPOLLHUP)) {
                    // Drain readable bytes first before closing
                    handleClientReadable(clientId);
                    disconnectClient(clientId);
                } else if (events[i].events & EPOLLIN) {
                    handleClientReadable(clientId);
                }
            }
        }

        if (outputDirty_.exchange(false)) {
            std::lock_guard<std::mutex> lock(stateMutex_);
            broadcastOutputLocked();
        }
        processPendingInputs();
        if (frameCallbackPending_.exchange(false)) {
            processPendingFrameCallbacks();
        }
    }
}

void WaylandServer::acceptClient(int listenFd, bool isBroker) {
    while (true) {
        int cfd = accept4(listenFd, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (cfd < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            if (errno == EINTR) continue;
            break;
        }
        if (isBroker) {
            handleBrokerConnection(cfd);
            close(cfd);
            continue;
        }

        auto client = std::make_unique<ClientState>();
        const uint32_t cid = nextClientId_++;
        client->clientId = cid;
        client->fd = cfd;
        // Every Wayland client starts with implicit wl_display object ID 1.
        client->objects[1] = WlObject{1, ObjKind::Display, 1, 0};

        struct epoll_event ev{};
        ev.events = EPOLLIN | EPOLLRDHUP;
        ev.data.u64 = kTagClientBase + cid;
        if (epoll_ctl(epollFd_, EPOLL_CTL_ADD, cfd, &ev) != 0) {
            continue;
        }
        std::lock_guard<std::mutex> lock(stateMutex_);
        clients_[cid] = std::move(client);
        ZPX_WL_LOGI("Wayland client %u connected (fd=%d)", cid, cfd);
    }
}

void WaylandServer::handleBrokerConnection(int clientFd) {
    // Simple single-request/response AHB broker handler (blocking with short timeout).
    struct timeval tv{0, 200000};
    setsockopt(clientFd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    int flags = fcntl(clientFd, F_GETFL, 0);
    if (flags >= 0) fcntl(clientFd, F_SETFL, flags & ~O_NONBLOCK);

    BrokerRequest req{};
    ssize_t n = recv(clientFd, &req, sizeof(req), MSG_WAITALL);
    if (n != static_cast<ssize_t>(sizeof(req)) || req.magic != kBrokerMagic) {
        return;
    }

    BrokerResponse resp{};
    resp.magic = kBrokerMagic;
    std::vector<int> fds;
    int dupFd = -1;

    switch (static_cast<BrokerCmd>(req.cmd)) {
        case BrokerCmd::Alloc: {
            const uint32_t w = req.width > 0 ? req.width : 256;
            const uint32_t h = req.height > 0 ? req.height : 256;
            PoolBuffer* slot = ahbPool_.acquireForProducer(w, h);
            if (!slot) {
                resp.status = -ENOMEM;
            } else {
                resp.status = 0;
                resp.slotId = slot->slotId;
                resp.width = slot->width;
                resp.height = slot->height;
                resp.stride = slot->stride;
                resp.format = slot->format;
                resp.ahbUsage = static_cast<uint32_t>(slot->usage);
                dupFd = ahbPool_.dupExportFd(slot->slotId);
                if (dupFd >= 0) fds.push_back(dupFd);
            }
            break;
        }
        case BrokerCmd::Submit: {
            uint64_t seq = 0;
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                seq = nextCommitSeq_++;
                totalCommits_++;
                dmabufCommits_++;
            }
            resp.status = ahbPool_.markSubmitted(req.slotId, seq) ? 0 : -EINVAL;
            resp.slotId = req.slotId;
            break;
        }
        case BrokerCmd::Release: {
            ahbPool_.markReleased(req.slotId);
            resp.status = 0;
            resp.slotId = req.slotId;
            break;
        }
        case BrokerCmd::QueryInfo: {
            resp.status = 0;
            resp.width = ahbPool_.width();
            resp.height = ahbPool_.height();
            resp.slotId = ahbPool_.capacity();
            break;
        }
        default:
            resp.status = -ENOSYS;
            break;
    }

    sendSocketMsg(clientFd, reinterpret_cast<const uint8_t*>(&resp), sizeof(resp), fds);
    if (dupFd >= 0) close(dupFd);
}

void WaylandServer::handleClientReadable(uint32_t clientId) {
    std::lock_guard<std::mutex> lock(stateMutex_);
    auto it = clients_.find(clientId);
    if (it == clients_.end()) return;
    ClientState& c = *it->second;

    while (true) {
        const ssize_t n = recvSocketMsg(c.fd, c.rxBuf, c.rxFds);
        if (n == 0) {
            clients_.erase(it);
            rebuildSceneSnapshotLocked();
            return;
        }
        if (n == -2) {
            clients_.erase(it);
            rebuildSceneSnapshotLocked();
            return;
        }
        if (n == -1) break;
    }

    // Parse complete Wayland messages from rxBuf.
    size_t offset = 0;
    while (offset + 8 <= c.rxBuf.size()) {
        uint32_t objId = 0;
        uint32_t sizeAndOp = 0;
        std::memcpy(&objId, c.rxBuf.data() + offset, 4);
        std::memcpy(&sizeAndOp, c.rxBuf.data() + offset + 4, 4);

        const uint16_t opcode = static_cast<uint16_t>(sizeAndOp & 0xFFFFu);
        const uint16_t msgSize = static_cast<uint16_t>(sizeAndOp >> 16);
        if (msgSize < 8 || (msgSize & 3u) != 0) {
            sendProtocolError(c, objId, proto::wl_display::ERROR_INVALID_METHOD, "invalid message size");
            clients_.erase(clientId);
            rebuildSceneSnapshotLocked();
            return;
        }
        if (offset + msgSize > c.rxBuf.size()) {
            break; // Wait for remaining bytes
        }

        const uint8_t* payload = c.rxBuf.data() + offset + 8;
        const size_t payloadLen = msgSize - 8;
        dispatchMessage(c, objId, opcode, payload, payloadLen);
        offset += msgSize;

        // Check if client was destroyed by protocol error
        if (clients_.find(clientId) == clients_.end()) {
            return;
        }
    }

    if (offset > 0) {
        c.rxBuf.erase(c.rxBuf.begin(), c.rxBuf.begin() + static_cast<std::ptrdiff_t>(offset));
    }
}

void WaylandServer::disconnectClient(uint32_t clientId) {
    std::lock_guard<std::mutex> lock(stateMutex_);
    auto it = clients_.find(clientId);
    if (it != clients_.end()) {
        epoll_ctl(epollFd_, EPOLL_CTL_DEL, it->second->fd, nullptr);
        ZPX_WL_LOGI("Wayland client %u disconnected", clientId);
        clients_.erase(it);
        rebuildSceneSnapshotLocked();
    }
}

bool WaylandServer::sendEvent(ClientState& c, uint32_t objId, uint16_t opcode,
                              const std::function<void(WireWriter&)>& fill) {
    WireWriter w(objId, opcode);
    if (fill) fill(w);
    const std::vector<uint8_t> bytes = w.finalize();
    return sendSocketMsg(c.fd, bytes.data(), bytes.size(), w.fds());
}

void WaylandServer::sendDeleteId(ClientState& c, uint32_t id) {
    sendEvent(c, 1, proto::wl_display::EV_DELETE_ID, [&](WireWriter& w) {
        w.putUint(id);
    });
}

void WaylandServer::sendProtocolError(ClientState& c, uint32_t objId, uint32_t code, const std::string& msg) {
    ZPX_WL_LOGW("Protocol error client=%u obj=%u code=%u: %s", c.clientId, objId, code, msg.c_str());
    sendEvent(c, 1, proto::wl_display::EV_ERROR, [&](WireWriter& w) {
        w.putObject(objId);
        w.putUint(code);
        w.putString(msg);
    });
}

void WaylandServer::dispatchMessage(ClientState& c, uint32_t objId, uint16_t opcode,
                                    const uint8_t* p, size_t n) {
    auto it = c.objects.find(objId);
    if (it == c.objects.end()) {
        sendProtocolError(c, objId, proto::wl_display::ERROR_INVALID_OBJECT, "unknown object");
        return;
    }
    const ObjKind kind = it->second.kind;

    switch (kind) {
        case ObjKind::Display:          handleDisplay(c, opcode, p, n); break;
        case ObjKind::Registry:         handleRegistry(c, objId, opcode, p, n); break;
        case ObjKind::Compositor:       handleCompositor(c, opcode, p, n); break;
        case ObjKind::Surface:          handleSurface(c, objId, opcode, p, n); break;
        case ObjKind::Shm:              handleShm(c, objId, opcode, p, n); break;
        case ObjKind::ShmPool:          handleShmPool(c, objId, opcode, p, n); break;
        case ObjKind::Seat:             handleSeat(c, objId, opcode, p, n); break;
        case ObjKind::XdgWmBase:        handleXdgWmBase(c, objId, opcode, p, n); break;
        case ObjKind::XdgSurface:       handleXdgSurface(c, objId, opcode, p, n); break;
        case ObjKind::XdgToplevel:      handleXdgToplevel(c, objId, opcode, p, n); break;
        case ObjKind::LinuxDmabuf:      handleLinuxDmabuf(c, objId, opcode, p, n); break;
        case ObjKind::LinuxDmabufParams:handleLinuxDmabufParams(c, objId, opcode, p, n); break;
        case ObjKind::XdgOutputManager: handleXdgOutputManager(c, objId, opcode, p, n); break;

        case ObjKind::Buffer: {
            if (opcode == proto::wl_buffer::REQ_DESTROY) {
                auto bit = c.buffers.find(objId);
                if (bit != c.buffers.end()) {
                    if (bit->second.dmaBufFd >= 0) close(bit->second.dmaBufFd);
                    c.buffers.erase(bit);
                }
                c.objects.erase(objId);
                sendDeleteId(c, objId);
            }
            break;
        }
        case ObjKind::Region: {
            if (opcode == proto::wl_region::REQ_DESTROY) {
                c.objects.erase(objId);
                sendDeleteId(c, objId);
            }
            break;
        }
        case ObjKind::Output: {
            if (opcode == proto::wl_output::REQ_RELEASE) {
                c.outputIds.erase(std::remove(c.outputIds.begin(), c.outputIds.end(), objId), c.outputIds.end());
                c.objects.erase(objId);
                sendDeleteId(c, objId);
            }
            break;
        }
        case ObjKind::XdgOutput: {
            if (opcode == proto::zxdg_output_v1::REQ_DESTROY) {
                c.xdgOutputIds.erase(std::remove(c.xdgOutputIds.begin(), c.xdgOutputIds.end(), objId), c.xdgOutputIds.end());
                c.objects.erase(objId);
                sendDeleteId(c, objId);
            }
            break;
        }
        case ObjKind::Pointer: {
            if (opcode == proto::wl_pointer::REQ_RELEASE) {
                c.pointerIds.erase(std::remove(c.pointerIds.begin(), c.pointerIds.end(), objId), c.pointerIds.end());
                c.objects.erase(objId);
                sendDeleteId(c, objId);
            }
            break;
        }
        case ObjKind::Keyboard: {
            if (opcode == proto::wl_keyboard::REQ_RELEASE) {
                c.keyboardIds.erase(std::remove(c.keyboardIds.begin(), c.keyboardIds.end(), objId), c.keyboardIds.end());
                c.objects.erase(objId);
                sendDeleteId(c, objId);
            }
            break;
        }
        case ObjKind::Touch: {
            if (opcode == proto::wl_touch::REQ_RELEASE) {
                c.touchIds.erase(std::remove(c.touchIds.begin(), c.touchIds.end(), objId), c.touchIds.end());
                c.objects.erase(objId);
                sendDeleteId(c, objId);
            }
            break;
        }
        case ObjKind::Subcompositor: {
            if (opcode == proto::wl_subcompositor::REQ_DESTROY) {
                c.objects.erase(objId);
                sendDeleteId(c, objId);
            } else if (opcode == proto::wl_subcompositor::REQ_GET_SUBSURFACE) {
                WireReader r(p, n, c.rxFds);
                const uint32_t newId = r.getNewId();
                const uint32_t surfId = r.getObject();
                if (r.ok()) {
                    c.objects[newId] = WlObject{newId, ObjKind::Subsurface, it->second.version, surfId};
                }
            }
            break;
        }
        case ObjKind::Subsurface:
        case ObjKind::XdgPositioner:
        case ObjKind::XdgPopup:
        case ObjKind::LinuxDmabufFeedback:
        case ObjKind::TextInputManager:
        case ObjKind::TextInput: {
            if (opcode == 0) { // destroy() is opcode 0 on all these interfaces
                c.objects.erase(objId);
                sendDeleteId(c, objId);
            } else if (kind == ObjKind::TextInputManager && opcode == proto::zwp_text_input_manager_v3::REQ_GET_TEXT_INPUT) {
                WireReader r(p, n, c.rxFds);
                const uint32_t newId = r.getNewId();
                if (r.ok()) {
                    c.objects[newId] = WlObject{newId, ObjKind::TextInput, 1, 0};
                }
            }
            break;
        }
        default:
            break;
    }
}

void WaylandServer::handleDisplay(ClientState& c, uint16_t op, const uint8_t* p, size_t n) {
    WireReader r(p, n, c.rxFds);
    if (op == proto::wl_display::REQ_SYNC) {
        const uint32_t cbId = r.getNewId();
        if (!r.ok()) return;
        const uint32_t serial = c.nextSerial++;
        sendEvent(c, cbId, proto::wl_callback::EV_DONE, [&](WireWriter& w) {
            w.putUint(serial);
        });
        sendDeleteId(c, cbId);
    } else if (op == proto::wl_display::REQ_GET_REGISTRY) {
        const uint32_t regId = r.getNewId();
        if (!r.ok()) return;
        c.objects[regId] = WlObject{regId, ObjKind::Registry, 1, 0};
        sendRegistryGlobals(c, regId);
    }
}

void WaylandServer::sendRegistryGlobals(ClientState& c, uint32_t regId) {
    auto announce = [&](uint32_t name, const char* iface, uint32_t version) {
        sendEvent(c, regId, proto::wl_registry::EV_GLOBAL, [&](WireWriter& w) {
            w.putUint(name);
            w.putString(iface);
            w.putUint(version);
        });
    };
    announce(GLOBAL_COMPOSITOR,     proto::wl_compositor::kInterfaceName,             4);
    announce(GLOBAL_SHM,            proto::wl_shm::kInterfaceName,                    1);
    announce(GLOBAL_XDG_WM_BASE,    proto::xdg_wm_base::kInterfaceName,               3);
    announce(GLOBAL_SEAT,           proto::wl_seat::kInterfaceName,                   7);
    announce(GLOBAL_OUTPUT,         proto::wl_output::kInterfaceName,                 4);
    announce(GLOBAL_XDG_OUTPUT_MGR, proto::zxdg_output_manager_v1::kInterfaceName,    3);
    announce(GLOBAL_LINUX_DMABUF,   proto::zwp_linux_dmabuf_v1::kInterfaceName,       3);
    announce(GLOBAL_SUBCOMPOSITOR,  proto::wl_subcompositor::kInterfaceName,          1);
    announce(GLOBAL_TEXT_INPUT_MGR, proto::zwp_text_input_manager_v3::kInterfaceName, 1);
}

void WaylandServer::handleRegistry(ClientState& c, uint32_t, uint16_t op, const uint8_t* p, size_t n) {
    if (op != proto::wl_registry::REQ_BIND) return;
    WireReader r(p, n, c.rxFds);
    const uint32_t name = r.getUint();
    const std::string iface = r.getString();
    const uint32_t version = r.getUint();
    const uint32_t newId = r.getNewId();
    if (!r.ok()) return;

    switch (name) {
        case GLOBAL_COMPOSITOR:
            c.objects[newId] = WlObject{newId, ObjKind::Compositor, version, 0};
            break;
        case GLOBAL_SHM:
            c.objects[newId] = WlObject{newId, ObjKind::Shm, version, 0};
            sendEvent(c, newId, proto::wl_shm::EV_FORMAT, [](WireWriter& w) {
                w.putUint(proto::wl_shm::FORMAT_ARGB8888);
            });
            sendEvent(c, newId, proto::wl_shm::EV_FORMAT, [](WireWriter& w) {
                w.putUint(proto::wl_shm::FORMAT_XRGB8888);
            });
            sendEvent(c, newId, proto::wl_shm::EV_FORMAT, [](WireWriter& w) {
                w.putUint(proto::wl_shm::FORMAT_ABGR8888);
            });
            sendEvent(c, newId, proto::wl_shm::EV_FORMAT, [](WireWriter& w) {
                w.putUint(proto::wl_shm::FORMAT_XBGR8888);
            });
            break;
        case GLOBAL_XDG_WM_BASE:
            c.objects[newId] = WlObject{newId, ObjKind::XdgWmBase, version, 0};
            break;
        case GLOBAL_SEAT:
            c.objects[newId] = WlObject{newId, ObjKind::Seat, version, 0};
            c.seatIds.push_back(newId);
            sendEvent(c, newId, proto::wl_seat::EV_CAPABILITIES, [](WireWriter& w) {
                w.putUint(proto::wl_seat::CAPABILITY_POINTER |
                          proto::wl_seat::CAPABILITY_KEYBOARD |
                          proto::wl_seat::CAPABILITY_TOUCH);
            });
            if (version >= 2) {
                sendEvent(c, newId, proto::wl_seat::EV_NAME, [](WireWriter& w) {
                    w.putString("zapexy-seat0");
                });
            }
            break;
        case GLOBAL_OUTPUT:
            c.objects[newId] = WlObject{newId, ObjKind::Output, version, 0};
            c.outputIds.push_back(newId);
            sendOutputInfo(c, newId, output_);
            break;
        case GLOBAL_XDG_OUTPUT_MGR:
            c.objects[newId] = WlObject{newId, ObjKind::XdgOutputManager, version, 0};
            break;
        case GLOBAL_LINUX_DMABUF:
            c.objects[newId] = WlObject{newId, ObjKind::LinuxDmabuf, version, 0};
            // Advertise supported RGBA/BGRA formats with LINEAR & INVALID modifiers.
            for (uint32_t fmt : {proto::drm::FORMAT_ABGR8888, proto::drm::FORMAT_ARGB8888, proto::drm::FORMAT_XRGB8888}) {
                sendEvent(c, newId, proto::zwp_linux_dmabuf_v1::EV_FORMAT, [&](WireWriter& w) {
                    w.putUint(fmt);
                });
                if (version >= 3) {
                    for (uint64_t mod : {proto::drm::MOD_LINEAR, proto::drm::MOD_INVALID}) {
                        sendEvent(c, newId, proto::zwp_linux_dmabuf_v1::EV_MODIFIER, [&](WireWriter& w) {
                            w.putUint(fmt);
                            w.putUint(static_cast<uint32_t>(mod >> 32));
                            w.putUint(static_cast<uint32_t>(mod & 0xFFFFFFFFu));
                        });
                    }
                }
            }
            break;
        case GLOBAL_SUBCOMPOSITOR:
            c.objects[newId] = WlObject{newId, ObjKind::Subcompositor, version, 0};
            break;
        case GLOBAL_TEXT_INPUT_MGR:
            c.objects[newId] = WlObject{newId, ObjKind::TextInputManager, version, 0};
            break;
        default:
            ZPX_WL_LOGW("Client bound unknown global %u (%s)", name, iface.c_str());
            break;
    }
}

void WaylandServer::sendOutputInfo(ClientState& c, uint32_t outputId, const OutputConfig& out) {
    auto it = c.objects.find(outputId);
    if (it == c.objects.end()) return;
    const uint32_t ver = it->second.version;

    sendEvent(c, outputId, proto::wl_output::EV_GEOMETRY, [&](WireWriter& w) {
        w.putInt(0);
        w.putInt(0);
        w.putInt(out.physicalMmWidth);
        w.putInt(out.physicalMmHeight);
        w.putInt(proto::wl_output::SUBPIXEL_UNKNOWN);
        w.putString("ZAPEXY");
        w.putString("Xiaomi Pad 6 (pipa / Adreno 650)");
        w.putInt(out.transform);
    });
    sendEvent(c, outputId, proto::wl_output::EV_MODE, [&](WireWriter& w) {
        w.putUint(proto::wl_output::MODE_CURRENT | proto::wl_output::MODE_PREFERRED);
        w.putInt(static_cast<int32_t>(out.physicalWidth));
        w.putInt(static_cast<int32_t>(out.physicalHeight));
        w.putInt(static_cast<int32_t>(out.refreshMhz));
    });
    if (ver >= 2) {
        sendEvent(c, outputId, proto::wl_output::EV_SCALE, [&](WireWriter& w) {
            w.putInt(out.scale > 0 ? out.scale : 1);
        });
    }
    if (ver >= 4) {
        sendEvent(c, outputId, proto::wl_output::EV_NAME, [](WireWriter& w) {
            w.putString("ZAPEXY-0");
        });
        sendEvent(c, outputId, proto::wl_output::EV_DESCRIPTION, [&](WireWriter& w) {
            w.putString("ZAPEXY Native Display Engine (" + std::to_string(out.physicalWidth) +
                        "x" + std::to_string(out.physicalHeight) + ")");
        });
    }
    if (ver >= 2) {
        sendEvent(c, outputId, proto::wl_output::EV_DONE, nullptr);
    }
}

void WaylandServer::sendXdgOutputInfo(ClientState& c, uint32_t xdgOutId, const OutputConfig& out) {
    sendEvent(c, xdgOutId, proto::zxdg_output_v1::EV_LOGICAL_POSITION, [](WireWriter& w) {
        w.putInt(0);
        w.putInt(0);
    });
    sendEvent(c, xdgOutId, proto::zxdg_output_v1::EV_LOGICAL_SIZE, [&](WireWriter& w) {
        w.putInt(static_cast<int32_t>(out.logicalWidth > 0 ? out.logicalWidth : out.physicalWidth));
        w.putInt(static_cast<int32_t>(out.logicalHeight > 0 ? out.logicalHeight : out.physicalHeight));
    });
    sendEvent(c, xdgOutId, proto::zxdg_output_v1::EV_NAME, [](WireWriter& w) {
        w.putString("ZAPEXY-0");
    });
    sendEvent(c, xdgOutId, proto::zxdg_output_v1::EV_DESCRIPTION, [](WireWriter& w) {
        w.putString("ZAPEXY Android-Integrated Display");
    });
    sendEvent(c, xdgOutId, proto::zxdg_output_v1::EV_DONE, nullptr);
}

void WaylandServer::sendToplevelConfigure(ClientState& c, SurfaceState& s, const OutputConfig& out) {
    if (!s.isToplevel || s.toplevelId == 0 || s.xdgSurfaceId == 0) return;

    std::vector<uint32_t> states;
    states.push_back(proto::xdg_toplevel::STATE_ACTIVATED);
    if (out.fullscreen || s.fullscreen) {
        states.push_back(proto::xdg_toplevel::STATE_FULLSCREEN);
    } else if (s.maximized) {
        states.push_back(proto::xdg_toplevel::STATE_MAXIMIZED);
    }

    const int32_t w = static_cast<int32_t>(out.logicalWidth > 0 ? out.logicalWidth : out.physicalWidth);
    const int32_t h = static_cast<int32_t>(out.logicalHeight > 0 ? out.logicalHeight : out.physicalHeight);

    sendEvent(c, s.toplevelId, proto::xdg_toplevel::EV_CONFIGURE, [&](WireWriter& wr) {
        wr.putInt(w);
        wr.putInt(h);
        wr.putArray(states.data(), static_cast<uint32_t>(states.size() * sizeof(uint32_t)));
    });

    const uint32_t serial = c.nextSerial++;
    s.lastConfigureSerial = serial;
    sendEvent(c, s.xdgSurfaceId, proto::xdg_surface::EV_CONFIGURE, [&](WireWriter& wr) {
        wr.putUint(serial);
    });
}

void WaylandServer::handleCompositor(ClientState& c, uint16_t op, const uint8_t* p, size_t n) {
    WireReader r(p, n, c.rxFds);
    const uint32_t newId = r.getNewId();
    if (!r.ok()) return;

    if (op == proto::wl_compositor::REQ_CREATE_SURFACE) {
        c.objects[newId] = WlObject{newId, ObjKind::Surface, 4, 0};
        SurfaceState s;
        s.id = newId;
        c.surfaces[newId] = std::move(s);
        if (c.focusedSurfaceId == 0) c.focusedSurfaceId = newId;
        if (c.activeTouchSurfaceId == 0) c.activeTouchSurfaceId = newId;
    } else if (op == proto::wl_compositor::REQ_CREATE_REGION) {
        c.objects[newId] = WlObject{newId, ObjKind::Region, 1, 0};
    }
}

void WaylandServer::handleSurface(ClientState& c, uint32_t objId, uint16_t op, const uint8_t* p, size_t n) {
    auto sit = c.surfaces.find(objId);
    if (sit == c.surfaces.end()) return;
    SurfaceState& s = sit->second;
    WireReader r(p, n, c.rxFds);

    switch (op) {
        case proto::wl_surface::REQ_DESTROY: {
            for (uint32_t cbId : s.pendingFrameCallbacks) {
                sendDeleteId(c, cbId);
            }
            c.surfaces.erase(sit);
            c.objects.erase(objId);
            sendDeleteId(c, objId);
            if (c.focusedSurfaceId == objId) c.focusedSurfaceId = 0;
            if (c.activeTouchSurfaceId == objId) c.activeTouchSurfaceId = 0;
            rebuildSceneSnapshotLocked();
            break;
        }
        case proto::wl_surface::REQ_ATTACH: {
            const uint32_t bufId = r.getObject();
            (void)r.getInt(); // x
            (void)r.getInt(); // y
            if (!r.ok()) return;
            s.pendingBufferId = bufId;
            s.hasPendingBuffer = true;
            break;
        }
        case proto::wl_surface::REQ_FRAME: {
            const uint32_t cbId = r.getNewId();
            if (!r.ok()) return;
            c.objects[cbId] = WlObject{cbId, ObjKind::Callback, 1, objId};
            s.pendingFrameCallbacks.push_back(cbId);
            break;
        }
        case proto::wl_surface::REQ_SET_BUFFER_TRANSFORM: {
            s.pendingTransform = r.getInt();
            break;
        }
        case proto::wl_surface::REQ_SET_BUFFER_SCALE: {
            const int32_t sc = r.getInt();
            if (sc > 0) s.pendingScale = sc;
            break;
        }
        case proto::wl_surface::REQ_COMMIT: {
            s.scale = s.pendingScale;
            s.transform = s.pendingTransform;
            bool pixelsChanged = false;

            if (s.hasPendingBuffer) {
                s.hasPendingBuffer = false;
                if (s.pendingBufferId == 0) {
                    s.committedBufferId = 0;
                    s.width = 0;
                    s.height = 0;
                    s.bufferKind = BufferKind::None;
                    s.shmPixels.reset();
                    pixelsChanged = true;
                } else {
                    auto bit = c.buffers.find(s.pendingBufferId);
                    if (bit != c.buffers.end()) {
                        BufferState& buf = bit->second;
                        s.committedBufferId = buf.id;
                        s.width = buf.width;
                        s.height = buf.height;
                        s.stride = buf.stride;
                        s.format = buf.format;
                        s.bufferKind = buf.kind;

                        if (buf.kind == BufferKind::Shm) {
                            auto pit = c.shmPools.find(buf.poolId);
                            if (pit != c.shmPools.end() && pit->second.mapped) {
                                const size_t rowBytes = static_cast<size_t>(std::max(0, buf.stride));
                                const size_t totalBytes = rowBytes * static_cast<size_t>(std::max(0, buf.height));
                                const size_t start = static_cast<size_t>(std::max(0, buf.offset));
                                if (totalBytes > 0 && start + totalBytes <= pit->second.size) {
                                    auto copy = std::make_shared<std::vector<uint8_t>>(totalBytes);
                                    std::memcpy(copy->data(), pit->second.mapped + start, totalBytes);
                                    s.shmPixels = std::move(copy);
                                    shmCommits_++;
                                    pixelsChanged = true;
                                }
                            }
                        } else if (buf.kind == BufferKind::DmaBuf || buf.kind == BufferKind::AndroidAhb) {
                            dmabufCommits_++;
                            pixelsChanged = true;
                        }

                        // Immediately release SHM buffer after safe copy so clients never stall.
                        sendEvent(c, buf.id, proto::wl_buffer::EV_RELEASE, nullptr);
                    }
                }
            }

            if (s.isXdgSurface && !s.configured && s.isToplevel) {
                s.configured = true;
                sendToplevelConfigure(c, s, output_);
            }

            if (pixelsChanged) {
                s.commitSeq = nextCommitSeq_++;
                totalCommits_++;
                if (!s.title.empty()) lastClientTitle_ = s.title;
                rebuildSceneSnapshotLocked();
            }
            break;
        }
        default:
            // damage, damage_buffer, set_opaque_region, set_input_region, offset
            break;
    }
}

void WaylandServer::handleShm(ClientState& c, uint32_t, uint16_t op, const uint8_t* p, size_t n) {
    if (op != proto::wl_shm::REQ_CREATE_POOL) return;
    WireReader r(p, n, c.rxFds);
    const uint32_t poolId = r.getNewId();
    const int32_t size = r.getInt();
    const int fd = r.getFd();
    if (!r.ok() || fd < 0) {
        if (fd >= 0) close(fd);
        return;
    }
    if (size <= 0) {
        close(fd);
        sendProtocolError(c, poolId, proto::wl_shm::ERROR_INVALID_STRIDE, "invalid shm pool size");
        return;
    }

    void* mapped = mmap(nullptr, static_cast<size_t>(size), PROT_READ, MAP_SHARED, fd, 0);
    if (mapped == MAP_FAILED) {
        close(fd);
        sendProtocolError(c, poolId, proto::wl_shm::ERROR_INVALID_FD, "mmap failed");
        return;
    }

    c.objects[poolId] = WlObject{poolId, ObjKind::ShmPool, 1, 0};
    ShmPoolState pool;
    pool.id = poolId;
    pool.fd = fd;
    pool.size = static_cast<size_t>(size);
    pool.mapped = static_cast<uint8_t*>(mapped);
    c.shmPools[poolId] = pool;
}

void WaylandServer::handleShmPool(ClientState& c, uint32_t objId, uint16_t op, const uint8_t* p, size_t n) {
    auto pit = c.shmPools.find(objId);
    if (pit == c.shmPools.end()) return;
    ShmPoolState& pool = pit->second;
    WireReader r(p, n, c.rxFds);

    if (op == proto::wl_shm_pool::REQ_CREATE_BUFFER) {
        const uint32_t bufId = r.getNewId();
        const int32_t offset = r.getInt();
        const int32_t width = r.getInt();
        const int32_t height = r.getInt();
        const int32_t stride = r.getInt();
        const uint32_t format = r.getUint();
        if (!r.ok()) return;

        if (offset < 0 || width <= 0 || height <= 0 || stride < width * 4) {
            sendProtocolError(c, objId, proto::wl_shm::ERROR_INVALID_STRIDE, "invalid buffer geometry");
            return;
        }
        const uint64_t end = static_cast<uint64_t>(offset) +
                             static_cast<uint64_t>(stride) * static_cast<uint64_t>(height);
        if (end > pool.size) {
            sendProtocolError(c, objId, proto::wl_shm::ERROR_INVALID_STRIDE, "buffer exceeds pool");
            return;
        }

        c.objects[bufId] = WlObject{bufId, ObjKind::Buffer, 1, objId};
        BufferState b;
        b.id = bufId;
        b.kind = BufferKind::Shm;
        b.poolId = objId;
        b.offset = offset;
        b.width = width;
        b.height = height;
        b.stride = stride;
        b.format = format;
        c.buffers[bufId] = b;
    } else if (op == proto::wl_shm_pool::REQ_DESTROY) {
        if (pool.mapped && pool.size > 0) munmap(pool.mapped, pool.size);
        if (pool.fd >= 0) close(pool.fd);
        c.shmPools.erase(pit);
        c.objects.erase(objId);
        sendDeleteId(c, objId);
    } else if (op == proto::wl_shm_pool::REQ_RESIZE) {
        const int32_t newSize = r.getInt();
        if (!r.ok() || newSize <= 0 || static_cast<size_t>(newSize) < pool.size) return;
        void* remapped = mmap(nullptr, static_cast<size_t>(newSize), PROT_READ, MAP_SHARED, pool.fd, 0);
        if (remapped != MAP_FAILED) {
            if (pool.mapped && pool.size > 0) munmap(pool.mapped, pool.size);
            pool.mapped = static_cast<uint8_t*>(remapped);
            pool.size = static_cast<size_t>(newSize);
        }
    }
}

void WaylandServer::handleSeat(ClientState& c, uint32_t, uint16_t op, const uint8_t* p, size_t n) {
    WireReader r(p, n, c.rxFds);
    if (op == proto::wl_seat::REQ_GET_POINTER) {
        const uint32_t newId = r.getNewId();
        if (!r.ok()) return;
        c.objects[newId] = WlObject{newId, ObjKind::Pointer, 7, 0};
        c.pointerIds.push_back(newId);
    } else if (op == proto::wl_seat::REQ_GET_KEYBOARD) {
        const uint32_t newId = r.getNewId();
        if (!r.ok()) return;
        c.objects[newId] = WlObject{newId, ObjKind::Keyboard, 7, 0};
        c.keyboardIds.push_back(newId);
        sendKeymap(c, newId);
        sendEvent(c, newId, proto::wl_keyboard::EV_REPEAT_INFO, [](WireWriter& w) {
            w.putInt(25);
            w.putInt(600);
        });
    } else if (op == proto::wl_seat::REQ_GET_TOUCH) {
        const uint32_t newId = r.getNewId();
        if (!r.ok()) return;
        c.objects[newId] = WlObject{newId, ObjKind::Touch, 7, 0};
        c.touchIds.push_back(newId);
    }
}

int WaylandServer::createKeymapMemfd(size_t* outSize) {
    const size_t len = sizeof(kMinimalXkbKeymap);
    if (outSize) *outSize = len;
    int fd = -1;
#if defined(__linux__) && !defined(__ANDROID__)
    fd = memfd_create("zapexy-keymap", MFD_CLOEXEC);
#endif
    if (fd < 0) {
        char tmpl[] = "/data/local/tmp/zapexy-km-XXXXXX";
        fd = mkstemp(tmpl);
        if (fd >= 0) unlink(tmpl);
    }
    if (fd >= 0) {
        ssize_t written = write(fd, kMinimalXkbKeymap, len);
        (void)written;
        lseek(fd, 0, SEEK_SET);
    }
    return fd;
}

void WaylandServer::sendKeymap(ClientState& c, uint32_t keyboardId) {
    size_t sz = 0;
    int fd = createKeymapMemfd(&sz);
    if (fd < 0) return;
    sendEvent(c, keyboardId, proto::wl_keyboard::EV_KEYMAP, [&](WireWriter& w) {
        w.putUint(proto::wl_keyboard::KEYMAP_FORMAT_XKB_V1);
        w.putFd(fd);
        w.putUint(static_cast<uint32_t>(sz));
    });
    close(fd);
}

void WaylandServer::handleXdgWmBase(ClientState& c, uint32_t objId, uint16_t op, const uint8_t* p, size_t n) {
    WireReader r(p, n, c.rxFds);
    if (op == proto::xdg_wm_base::REQ_DESTROY) {
        c.objects.erase(objId);
        sendDeleteId(c, objId);
    } else if (op == proto::xdg_wm_base::REQ_CREATE_POSITIONER) {
        const uint32_t newId = r.getNewId();
        if (r.ok()) c.objects[newId] = WlObject{newId, ObjKind::XdgPositioner, 1, 0};
    } else if (op == proto::xdg_wm_base::REQ_GET_XDG_SURFACE) {
        const uint32_t newId = r.getNewId();
        const uint32_t surfId = r.getObject();
        if (!r.ok()) return;
        c.objects[newId] = WlObject{newId, ObjKind::XdgSurface, 3, surfId};
        auto sit = c.surfaces.find(surfId);
        if (sit != c.surfaces.end()) {
            sit->second.isXdgSurface = true;
            sit->second.xdgSurfaceId = newId;
        }
    }
}

void WaylandServer::handleXdgSurface(ClientState& c, uint32_t objId, uint16_t op, const uint8_t* p, size_t n) {
    auto oit = c.objects.find(objId);
    if (oit == c.objects.end()) return;
    const uint32_t surfId = oit->second.refId;
    WireReader r(p, n, c.rxFds);

    if (op == proto::xdg_surface::REQ_DESTROY) {
        c.objects.erase(objId);
        sendDeleteId(c, objId);
    } else if (op == proto::xdg_surface::REQ_GET_TOPLEVEL) {
        const uint32_t tlId = r.getNewId();
        if (!r.ok()) return;
        c.objects[tlId] = WlObject{tlId, ObjKind::XdgToplevel, 3, surfId};
        auto sit = c.surfaces.find(surfId);
        if (sit != c.surfaces.end()) {
            sit->second.isToplevel = true;
            sit->second.toplevelId = tlId;
            c.focusedSurfaceId = surfId;
            c.activeTouchSurfaceId = surfId;
        }
    } else if (op == proto::xdg_surface::REQ_GET_POPUP) {
        const uint32_t popId = r.getNewId();
        if (r.ok()) c.objects[popId] = WlObject{popId, ObjKind::XdgPopup, 3, surfId};
    }
}

void WaylandServer::handleXdgToplevel(ClientState& c, uint32_t objId, uint16_t op, const uint8_t* p, size_t n) {
    auto oit = c.objects.find(objId);
    if (oit == c.objects.end()) return;
    const uint32_t surfId = oit->second.refId;
    auto sit = c.surfaces.find(surfId);
    WireReader r(p, n, c.rxFds);

    if (op == proto::xdg_toplevel::REQ_DESTROY) {
        if (sit != c.surfaces.end()) {
            sit->second.isToplevel = false;
            sit->second.toplevelId = 0;
        }
        c.objects.erase(objId);
        sendDeleteId(c, objId);
        rebuildSceneSnapshotLocked();
    } else if (sit != c.surfaces.end()) {
        if (op == proto::xdg_toplevel::REQ_SET_TITLE) {
            sit->second.title = r.getString();
            if (!sit->second.title.empty()) lastClientTitle_ = sit->second.title;
        } else if (op == proto::xdg_toplevel::REQ_SET_APP_ID) {
            sit->second.appId = r.getString();
        } else if (op == proto::xdg_toplevel::REQ_SET_MAXIMIZED) {
            sit->second.maximized = true;
            sendToplevelConfigure(c, sit->second, output_);
        } else if (op == proto::xdg_toplevel::REQ_UNSET_MAXIMIZED) {
            sit->second.maximized = false;
            sendToplevelConfigure(c, sit->second, output_);
        } else if (op == proto::xdg_toplevel::REQ_SET_FULLSCREEN) {
            sit->second.fullscreen = true;
            sendToplevelConfigure(c, sit->second, output_);
        } else if (op == proto::xdg_toplevel::REQ_UNSET_FULLSCREEN) {
            sit->second.fullscreen = false;
            sendToplevelConfigure(c, sit->second, output_);
        }
    }
}

void WaylandServer::handleLinuxDmabuf(ClientState& c, uint32_t objId, uint16_t op, const uint8_t* p, size_t n) {
    WireReader r(p, n, c.rxFds);
    if (op == proto::zwp_linux_dmabuf_v1::REQ_DESTROY) {
        c.objects.erase(objId);
        sendDeleteId(c, objId);
    } else if (op == proto::zwp_linux_dmabuf_v1::REQ_CREATE_PARAMS) {
        const uint32_t paramsId = r.getNewId();
        if (!r.ok()) return;
        c.objects[paramsId] = WlObject{paramsId, ObjKind::LinuxDmabufParams, 3, 0};
        c.dmabufParams[paramsId] = DmabufParamsState{paramsId};
    } else if (op == proto::zwp_linux_dmabuf_v1::REQ_GET_DEFAULT_FEEDBACK ||
               op == proto::zwp_linux_dmabuf_v1::REQ_GET_SURFACE_FEEDBACK) {
        const uint32_t fbId = r.getNewId();
        if (r.ok()) c.objects[fbId] = WlObject{fbId, ObjKind::LinuxDmabufFeedback, 4, 0};
    }
}

void WaylandServer::handleLinuxDmabufParams(ClientState& c, uint32_t objId, uint16_t op, const uint8_t* p, size_t n) {
    auto pit = c.dmabufParams.find(objId);
    if (pit == c.dmabufParams.end()) return;
    DmabufParamsState& params = pit->second;
    WireReader r(p, n, c.rxFds);

    if (op == proto::zwp_linux_buffer_params_v1::REQ_DESTROY) {
        for (int fd : params.fds) {
            if (fd >= 0) close(fd);
        }
        c.dmabufParams.erase(pit);
        c.objects.erase(objId);
        sendDeleteId(c, objId);
    } else if (op == proto::zwp_linux_buffer_params_v1::REQ_ADD) {
        const int fd = r.getFd();
        const uint32_t planeIdx = r.getUint();
        const uint32_t offset = r.getUint();
        const uint32_t stride = r.getUint();
        const uint32_t modHi = r.getUint();
        const uint32_t modLo = r.getUint();
        if (!r.ok() || planeIdx >= 4 || fd < 0) {
            if (fd >= 0) close(fd);
            return;
        }
        if (params.fds[planeIdx] >= 0) close(params.fds[planeIdx]);
        params.fds[planeIdx] = fd;
        params.offsets[planeIdx] = offset;
        params.strides[planeIdx] = stride;
        params.modifiers[planeIdx] = (static_cast<uint64_t>(modHi) << 32) | modLo;
        params.planeSet[planeIdx] = true;
    } else if (op == proto::zwp_linux_buffer_params_v1::REQ_CREATE ||
               op == proto::zwp_linux_buffer_params_v1::REQ_CREATE_IMMED) {
        uint32_t bufId = 0;
        if (op == proto::zwp_linux_buffer_params_v1::REQ_CREATE_IMMED) {
            bufId = r.getNewId();
        }
        const int32_t w = r.getInt();
        const int32_t h = r.getInt();
        const uint32_t format = r.getUint();
        const uint32_t flags = r.getUint();
        (void)flags;
        if (!r.ok()) return;

        // Hardware fact locked in Stage 0:
        // Qualcomm vulkan.adreno.so 1.1.295 reports VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT
        // as NON-IMPORTABLE (features=0x0). Only accept valid plane-0 dma_buf fds tracked by our
        // Android-owned AHB pool or explicit Path B/A negotiation; reject unsupported imports cleanly.
        const bool formatOk = (format == proto::drm::FORMAT_ABGR8888 ||
                               format == proto::drm::FORMAT_ARGB8888 ||
                               format == proto::drm::FORMAT_XRGB8888 ||
                               format == proto::drm::FORMAT_XBGR8888);
        if (!params.planeSet[0] || params.fds[0] < 0 || w <= 0 || h <= 0 || !formatOk) {
            dmabufRejects_++;
            if (op == proto::zwp_linux_buffer_params_v1::REQ_CREATE) {
                sendEvent(c, objId, proto::zwp_linux_buffer_params_v1::EV_FAILED, nullptr);
            }
            return;
        }

        if (op == proto::zwp_linux_buffer_params_v1::REQ_CREATE) {
            // Async create() allocates a server-side ID in range 0xff000000..0xffffffff per spec.
            bufId = 0xff000000u + (c.nextSerial++);
        }
        c.objects[bufId] = WlObject{bufId, ObjKind::Buffer, 1, objId};
        BufferState b;
        b.id = bufId;
        b.kind = BufferKind::DmaBuf;
        b.width = w;
        b.height = h;
        b.stride = static_cast<int32_t>(params.strides[0]);
        b.format = format;
        b.modifier = params.modifiers[0];
        b.dmaBufFd = fcntl(params.fds[0], F_DUPFD_CLOEXEC, 0);
        c.buffers[bufId] = b;

        if (op == proto::zwp_linux_buffer_params_v1::REQ_CREATE) {
            sendEvent(c, objId, proto::zwp_linux_buffer_params_v1::EV_CREATED, [&](WireWriter& wr) {
                wr.putUint(bufId);
            });
        }
    }
}

void WaylandServer::handleXdgOutputManager(ClientState& c, uint32_t objId, uint16_t op, const uint8_t* p, size_t n) {
    WireReader r(p, n, c.rxFds);
    if (op == proto::zxdg_output_manager_v1::REQ_DESTROY) {
        c.objects.erase(objId);
        sendDeleteId(c, objId);
    } else if (op == proto::zxdg_output_manager_v1::REQ_GET_XDG_OUTPUT) {
        const uint32_t newId = r.getNewId();
        const uint32_t outId = r.getObject();
        if (!r.ok()) return;
        c.objects[newId] = WlObject{newId, ObjKind::XdgOutput, 3, outId};
        c.xdgOutputIds.push_back(newId);
        sendXdgOutputInfo(c, newId, output_);
    }
}

void WaylandServer::broadcastOutputLocked() {
    for (auto& [cid, c] : clients_) {
        for (uint32_t oid : c->outputIds) {
            sendOutputInfo(*c, oid, output_);
        }
        for (uint32_t xoid : c->xdgOutputIds) {
            sendXdgOutputInfo(*c, xoid, output_);
        }
        for (auto& [sid, surf] : c->surfaces) {
            if (surf.isToplevel) {
                sendToplevelConfigure(*c, surf, output_);
            }
        }
    }
    latestScene_.output = output_;
}

void WaylandServer::processPendingInputs() {
    std::deque<InputEvent> batch;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (inputQueue_.empty()) return;
        batch.swap(inputQueue_);
    }

    std::lock_guard<std::mutex> lock(stateMutex_);
    for (const auto& ev : batch) {
        for (auto& [cid, c] : clients_) {
            const uint32_t targetSurf = c->focusedSurfaceId != 0 ? c->focusedSurfaceId : c->activeTouchSurfaceId;
            if (targetSurf == 0) continue;

            switch (ev.type) {
                case InputEventType::TouchDown: {
                    const uint32_t serial = c->nextSerial++;
                    for (uint32_t tid : c->touchIds) {
                        sendEvent(*c, tid, proto::wl_touch::EV_DOWN, [&](WireWriter& w) {
                            w.putUint(serial);
                            w.putUint(ev.timeMs);
                            w.putObject(targetSurf);
                            w.putInt(ev.pointerId);
                            w.putFixed(ev.x);
                            w.putFixed(ev.y);
                        });
                    }
                    inputEventsDispatched_++;
                    break;
                }
                case InputEventType::TouchMotion: {
                    for (uint32_t tid : c->touchIds) {
                        sendEvent(*c, tid, proto::wl_touch::EV_MOTION, [&](WireWriter& w) {
                            w.putUint(ev.timeMs);
                            w.putInt(ev.pointerId);
                            w.putFixed(ev.x);
                            w.putFixed(ev.y);
                        });
                    }
                    inputEventsDispatched_++;
                    break;
                }
                case InputEventType::TouchUp: {
                    const uint32_t serial = c->nextSerial++;
                    for (uint32_t tid : c->touchIds) {
                        sendEvent(*c, tid, proto::wl_touch::EV_UP, [&](WireWriter& w) {
                            w.putUint(serial);
                            w.putUint(ev.timeMs);
                            w.putInt(ev.pointerId);
                        });
                    }
                    inputEventsDispatched_++;
                    break;
                }
                case InputEventType::TouchFrame: {
                    for (uint32_t tid : c->touchIds) {
                        sendEvent(*c, tid, proto::wl_touch::EV_FRAME, nullptr);
                    }
                    break;
                }
                case InputEventType::TouchCancel: {
                    for (uint32_t tid : c->touchIds) {
                        sendEvent(*c, tid, proto::wl_touch::EV_CANCEL, nullptr);
                    }
                    break;
                }
                case InputEventType::PointerMotion: {
                    for (uint32_t pid : c->pointerIds) {
                        if (!c->pointerEntered) {
                            c->pointerEntered = true;
                            const uint32_t serial = c->nextSerial++;
                            sendEvent(*c, pid, proto::wl_pointer::EV_ENTER, [&](WireWriter& w) {
                                w.putUint(serial);
                                w.putObject(targetSurf);
                                w.putFixed(ev.x);
                                w.putFixed(ev.y);
                            });
                        }
                        sendEvent(*c, pid, proto::wl_pointer::EV_MOTION, [&](WireWriter& w) {
                            w.putUint(ev.timeMs);
                            w.putFixed(ev.x);
                            w.putFixed(ev.y);
                        });
                        sendEvent(*c, pid, proto::wl_pointer::EV_FRAME, nullptr);
                    }
                    inputEventsDispatched_++;
                    break;
                }
                case InputEventType::PointerButton: {
                    const uint32_t serial = c->nextSerial++;
                    for (uint32_t pid : c->pointerIds) {
                        sendEvent(*c, pid, proto::wl_pointer::EV_BUTTON, [&](WireWriter& w) {
                            w.putUint(serial);
                            w.putUint(ev.timeMs);
                            w.putUint(ev.button);
                            w.putUint(ev.state);
                        });
                        sendEvent(*c, pid, proto::wl_pointer::EV_FRAME, nullptr);
                    }
                    inputEventsDispatched_++;
                    break;
                }
                case InputEventType::PointerAxis: {
                    for (uint32_t pid : c->pointerIds) {
                        sendEvent(*c, pid, proto::wl_pointer::EV_AXIS, [&](WireWriter& w) {
                            w.putUint(ev.timeMs);
                            w.putUint(0); // WL_POINTER_AXIS_VERTICAL_SCROLL
                            w.putFixed(ev.axisValue);
                        });
                        sendEvent(*c, pid, proto::wl_pointer::EV_FRAME, nullptr);
                    }
                    inputEventsDispatched_++;
                    break;
                }
                case InputEventType::KeyDown:
                case InputEventType::KeyUp: {
                    const uint32_t serial = c->nextSerial++;
                    for (uint32_t kid : c->keyboardIds) {
                        if (!c->keyboardEntered) {
                            c->keyboardEntered = true;
                            sendEvent(*c, kid, proto::wl_keyboard::EV_ENTER, [&](WireWriter& w) {
                                w.putUint(serial);
                                w.putObject(targetSurf);
                                w.putArray(nullptr, 0);
                            });
                        }
                        sendEvent(*c, kid, proto::wl_keyboard::EV_KEY, [&](WireWriter& w) {
                            w.putUint(serial);
                            w.putUint(ev.timeMs);
                            w.putUint(ev.keycode);
                            w.putUint(ev.type == InputEventType::KeyDown ? 1u : 0u);
                        });
                    }
                    inputEventsDispatched_++;
                    break;
                }
                case InputEventType::KeyModifiers: {
                    const uint32_t serial = c->nextSerial++;
                    for (uint32_t kid : c->keyboardIds) {
                        sendEvent(*c, kid, proto::wl_keyboard::EV_MODIFIERS, [&](WireWriter& w) {
                            w.putUint(serial);
                            w.putUint(ev.modsDepressed);
                            w.putUint(ev.modsLatched);
                            w.putUint(ev.modsLocked);
                            w.putUint(ev.modGroup);
                        });
                    }
                    break;
                }
                default:
                    break;
            }
        }
    }
}

void WaylandServer::processPendingFrameCallbacks() {
    const uint32_t ts = frameCallbackTimeMs_.load();
    std::lock_guard<std::mutex> lock(stateMutex_);
    for (auto& [cid, c] : clients_) {
        for (auto& [sid, surf] : c->surfaces) {
            if (surf.pendingFrameCallbacks.empty()) continue;
            auto callbacks = std::move(surf.pendingFrameCallbacks);
            surf.pendingFrameCallbacks.clear();
            for (uint32_t cbId : callbacks) {
                sendEvent(*c, cbId, proto::wl_callback::EV_DONE, [&](WireWriter& w) {
                    w.putUint(ts);
                });
                c->objects.erase(cbId);
                sendDeleteId(*c, cbId);
            }
        }
    }
}

void WaylandServer::rebuildSceneSnapshotLocked() {
    CompositorSceneSnapshot snap;
    snap.generation = ++sceneGeneration_;
    snap.output = output_;

    for (const auto& [cid, c] : clients_) {
        for (const auto& [sid, surf] : c->surfaces) {
            if (surf.width <= 0 || surf.height <= 0) continue;
            RenderedSurfaceLayer layer;
            layer.uniqueId = (static_cast<uint64_t>(cid) << 32) | sid;
            layer.clientId = cid;
            layer.surfaceId = sid;
            layer.commitSeq = surf.commitSeq;
            layer.title = surf.title;
            layer.appId = surf.appId;
            layer.isToplevel = surf.isToplevel;
            layer.fullscreen = surf.fullscreen;
            layer.maximized = surf.maximized;
            layer.width = surf.width;
            layer.height = surf.height;
            layer.stride = surf.stride;
            layer.format = surf.format;
            layer.bufferScale = surf.scale;
            layer.bufferTransform = surf.transform;
            layer.bufferKind = surf.bufferKind;
            layer.shmPixels = surf.shmPixels;
            snap.layers.push_back(std::move(layer));
        }
    }

    latestScene_ = snap;
    if (sceneCallback_) {
        sceneCallback_(snap);
    }
}

} // namespace zapexy::compositor
