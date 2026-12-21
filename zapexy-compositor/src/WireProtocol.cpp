#include "zapexy/compositor/WireProtocol.h"

#include <cerrno>
#include <sys/socket.h>
#include <unistd.h>

namespace zapexy::compositor {

WireWriter::WireWriter(uint32_t objectId, uint16_t opcode)
    : objectId_(objectId), opcode_(opcode) {
    buf_.resize(8, 0); // Reserve header: object_id (4) + (size<<16 | opcode) (4)
}

void WireWriter::putInt(int32_t v) {
    const size_t off = buf_.size();
    buf_.resize(off + 4);
    std::memcpy(buf_.data() + off, &v, 4);
}

void WireWriter::putUint(uint32_t v) {
    const size_t off = buf_.size();
    buf_.resize(off + 4);
    std::memcpy(buf_.data() + off, &v, 4);
}

void WireWriter::putFixed(double v) {
    putInt(wlFixedFromDouble(v));
}

void WireWriter::putObject(uint32_t id) {
    putUint(id);
}

void WireWriter::putString(const std::string& s) {
    // Wayland strings include the terminating NUL in the length field.
    const uint32_t lenWithNul = static_cast<uint32_t>(s.size() + 1);
    const uint32_t padded = align4(lenWithNul);
    putUint(lenWithNul);
    const size_t off = buf_.size();
    buf_.resize(off + padded, 0);
    std::memcpy(buf_.data() + off, s.c_str(), lenWithNul);
}

void WireWriter::putArray(const void* data, uint32_t byteSize) {
    const uint32_t padded = align4(byteSize);
    putUint(byteSize);
    const size_t off = buf_.size();
    buf_.resize(off + padded, 0);
    if (data && byteSize > 0) {
        std::memcpy(buf_.data() + off, data, byteSize);
    }
}

void WireWriter::putFd(int fd) {
    fds_.push_back(fd);
}

std::vector<uint8_t> WireWriter::finalize() {
    const uint32_t size = static_cast<uint32_t>(buf_.size());
    const uint32_t sizeAndOp = (size << 16) | static_cast<uint32_t>(opcode_);
    std::memcpy(buf_.data(), &objectId_, 4);
    std::memcpy(buf_.data() + 4, &sizeAndOp, 4);
    return std::move(buf_);
}

WireReader::WireReader(const uint8_t* payload, size_t len, std::deque<int>& incomingFds)
    : payload_(payload), len_(len), fds_(incomingFds) {}

bool WireReader::readBytes(void* dst, size_t n) {
    if (!ok_ || pos_ + n > len_) {
        ok_ = false;
        return false;
    }
    if (dst && n > 0) {
        std::memcpy(dst, payload_ + pos_, n);
    }
    pos_ += n;
    return true;
}

int32_t WireReader::getInt() {
    int32_t v = 0;
    readBytes(&v, 4);
    return v;
}

uint32_t WireReader::getUint() {
    uint32_t v = 0;
    readBytes(&v, 4);
    return v;
}

double WireReader::getFixed() {
    return wlFixedToDouble(getInt());
}

uint32_t WireReader::getObject() {
    return getUint();
}

uint32_t WireReader::getNewId() {
    return getUint();
}

std::string WireReader::getString() {
    const uint32_t lenWithNul = getUint();
    if (!ok_) return {};
    if (lenWithNul == 0) return {}; // Nullable string
    const uint32_t padded = align4(lenWithNul);
    if (pos_ + padded > len_) {
        ok_ = false;
        return {};
    }
    std::string s(reinterpret_cast<const char*>(payload_ + pos_), lenWithNul - 1);
    pos_ += padded;
    return s;
}

std::vector<uint8_t> WireReader::getArray() {
    const uint32_t byteSize = getUint();
    if (!ok_) return {};
    const uint32_t padded = align4(byteSize);
    if (pos_ + padded > len_) {
        ok_ = false;
        return {};
    }
    std::vector<uint8_t> out(byteSize);
    if (byteSize > 0) {
        std::memcpy(out.data(), payload_ + pos_, byteSize);
    }
    pos_ += padded;
    return out;
}

int WireReader::getFd() {
    if (fds_.empty()) {
        ok_ = false;
        return -1;
    }
    const int fd = fds_.front();
    fds_.pop_front();
    return fd;
}

bool sendSocketMsg(int sockFd, const uint8_t* data, size_t len, const std::vector<int>& fds) {
    if (sockFd < 0 || len == 0) return false;

    size_t sent = 0;
    bool fdsPending = !fds.empty();

    while (sent < len) {
        struct msghdr msg{};
        struct iovec iov{};
        iov.iov_base = const_cast<uint8_t*>(data + sent);
        iov.iov_len = len - sent;
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;

        std::vector<uint8_t> cmsgBuf;
        if (fdsPending) {
            const size_t fdBytes = fds.size() * sizeof(int);
            cmsgBuf.resize(CMSG_SPACE(fdBytes), 0);
            msg.msg_control = cmsgBuf.data();
            msg.msg_controllen = cmsgBuf.size();

            struct cmsghdr* cmsg = CMSG_FIRSTHDR(&msg);
            cmsg->cmsg_level = SOL_SOCKET;
            cmsg->cmsg_type = SCM_RIGHTS;
            cmsg->cmsg_len = CMSG_LEN(fdBytes);
            std::memcpy(CMSG_DATA(cmsg), fds.data(), fdBytes);
        }

        const ssize_t n = sendmsg(sockFd, &msg, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                // Spin-wait briefly isn't ideal; retry a tiny slice to avoid dropping protocol frames.
                usleep(200);
                continue;
            }
            return false;
        }
        if (n == 0) return false;
        sent += static_cast<size_t>(n);
        fdsPending = false;
    }
    return true;
}

ssize_t recvSocketMsg(int sockFd, std::vector<uint8_t>& outBuf, std::deque<int>& outFds) {
    uint8_t scratch[16384];
    uint8_t cmsgBuf[CMSG_SPACE(sizeof(int) * 32)];

    struct iovec iov{};
    iov.iov_base = scratch;
    iov.iov_len = sizeof(scratch);

    struct msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = cmsgBuf;
    msg.msg_controllen = sizeof(cmsgBuf);

    ssize_t n = 0;
    do {
        n = recvmsg(sockFd, &msg, MSG_CMSG_CLOEXEC);
    } while (n < 0 && errno == EINTR);

    if (n > 0) {
        outBuf.insert(outBuf.end(), scratch, scratch + n);
        for (struct cmsghdr* cmsg = CMSG_FIRSTHDR(&msg); cmsg != nullptr;
             cmsg = CMSG_NXTHDR(&msg, cmsg)) {
            if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS) {
                const size_t fdBytes = cmsg->cmsg_len - CMSG_LEN(0);
                const size_t count = fdBytes / sizeof(int);
                const int* fds = reinterpret_cast<const int*>(CMSG_DATA(cmsg));
                for (size_t i = 0; i < count; ++i) {
                    outFds.push_back(fds[i]);
                }
            }
        }
        return n;
    }
    if (n == 0) return 0; // EOF
    if (errno == EAGAIN || errno == EWOULDBLOCK) return -1;
    return -2;
}

} // namespace zapexy::compositor
