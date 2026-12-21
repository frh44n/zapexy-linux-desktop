#pragma once

#include <cstdint>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

namespace zapexy::compositor {

// Wayland fixed-point 24.8 conversion helpers (matches wl_fixed_t).
inline int32_t wlFixedFromDouble(double d) {
    return static_cast<int32_t>(d * 256.0);
}
inline double wlFixedToDouble(int32_t f) {
    return static_cast<double>(f) / 256.0;
}

inline uint32_t align4(uint32_t n) {
    return (n + 3u) & ~3u;
}

class WireWriter {
public:
    WireWriter(uint32_t objectId, uint16_t opcode);

    void putInt(int32_t v);
    void putUint(uint32_t v);
    void putFixed(double v);
    void putObject(uint32_t id);
    void putString(const std::string& s);
    void putArray(const void* data, uint32_t byteSize);
    void putFd(int fd); // Takes no ownership; caller duplicates or keeps alive until send.

    std::vector<uint8_t> finalize();
    const std::vector<int>& fds() const { return fds_; }

private:
    uint32_t objectId_ = 0;
    uint16_t opcode_ = 0;
    std::vector<uint8_t> buf_;
    std::vector<int> fds_;
};

class WireReader {
public:
    WireReader(const uint8_t* payload, size_t len, std::deque<int>& incomingFds);

    bool ok() const { return ok_; }
    size_t remaining() const { return len_ - pos_; }

    int32_t getInt();
    uint32_t getUint();
    double getFixed();
    uint32_t getObject();
    uint32_t getNewId();
    std::string getString();
    std::vector<uint8_t> getArray();
    int getFd(); // Pops next SCM_RIGHTS fd; returns -1 on underflow.

private:
    bool readBytes(void* dst, size_t n);

    const uint8_t* payload_ = nullptr;
    size_t len_ = 0;
    size_t pos_ = 0;
    std::deque<int>& fds_;
    bool ok_ = true;
};

// Sends bytes + optional SCM_RIGHTS file descriptors over a Unix stream socket.
// Returns true if the complete message was queued/sent.
bool sendSocketMsg(int sockFd, const uint8_t* data, size_t len, const std::vector<int>& fds);

// Receives available bytes + any SCM_RIGHTS fds into `outBuf` and `outFds`.
// Returns >0 bytes read, 0 on clean EOF, -1 on EAGAIN/EWOULDBLOCK, -2 on fatal error.
ssize_t recvSocketMsg(int sockFd, std::vector<uint8_t>& outBuf, std::deque<int>& outFds);

} // namespace zapexy::compositor
