#include "net_socket.hpp"
#include "protocol.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace civnet {

namespace {
bool setNonBlocking(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) return false;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}
} // namespace

TcpConnection::TcpConnection(int fd) : fd_(fd) {
    if (fd_ >= 0) {
        setNonBlocking(fd_);
    }
}

TcpConnection::~TcpConnection() {
    close();
}

TcpConnection::TcpConnection(TcpConnection&& other) noexcept
    : fd_(other.fd_), recvBuf_(std::move(other.recvBuf_)), sendBuf_(std::move(other.sendBuf_)) {
    other.fd_ = -1;
}

TcpConnection& TcpConnection::operator=(TcpConnection&& other) noexcept {
    if (this != &other) {
        close();
        fd_ = other.fd_;
        recvBuf_ = std::move(other.recvBuf_);
        sendBuf_ = std::move(other.sendBuf_);
        other.fd_ = -1;
    }
    return *this;
}

void TcpConnection::close() {
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    recvBuf_.clear();
    sendBuf_.clear();
}

void TcpConnection::queuePacket(std::vector<uint8_t> packet) {
    sendBuf_.insert(sendBuf_.end(), packet.begin(), packet.end());
}

bool TcpConnection::flushWrites() {
    if (fd_ < 0) return false;
    while (!sendBuf_.empty()) {
        ssize_t n = ::send(fd_, sendBuf_.data(), sendBuf_.size(), MSG_NOSIGNAL);
        if (n > 0) {
            sendBuf_.erase(sendBuf_.begin(), sendBuf_.begin() + n);
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            return true; // Try again on next POLLOUT
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            return false;
        }
    }
    return true;
}

bool TcpConnection::readIncoming(std::vector<std::vector<uint8_t>>& outPayloads) {
    if (fd_ < 0) return false;
    uint8_t tmp[4096];
    while (true) {
        ssize_t n = ::recv(fd_, tmp, sizeof(tmp), 0);
        if (n > 0) {
            recvBuf_.insert(recvBuf_.end(), tmp, tmp + n);
        } else if (n == 0) {
            return false; // Peer disconnected cleanly
        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            break;
        } else if (errno == EINTR) {
            continue;
        } else {
            return false;
        }
    }

    while (recvBuf_.size() >= 4) {
        uint32_t netLen = 0;
        std::memcpy(&netLen, recvBuf_.data(), 4);
        uint32_t payloadLen = ntohl(netLen);
        if (payloadLen == 0 || payloadLen > MAX_PACKET_SIZE) {
            return false; // Invalid frame
        }
        if (recvBuf_.size() < 4 + payloadLen) {
            break; // Wait for rest of packet
        }
        std::vector<uint8_t> payload(recvBuf_.begin() + 4, recvBuf_.begin() + 4 + payloadLen);
        recvBuf_.erase(recvBuf_.begin(), recvBuf_.begin() + 4 + payloadLen);
        outPayloads.push_back(std::move(payload));
    }
    return true;
}

bool TcpConnection::sendBlocking(const std::vector<uint8_t>& packet) {
    if (fd_ < 0) return false;
    queuePacket(packet);
    while (!sendBuf_.empty()) {
        if (!flushWrites()) return false;
        if (!sendBuf_.empty()) {
            struct pollfd pfd{fd_, POLLOUT, 0};
            if (::poll(&pfd, 1, 5000) <= 0) return false;
        }
    }
    return true;
}

bool TcpConnection::recvOneBlocking(std::vector<uint8_t>& outPayload, int timeoutMs) {
    std::vector<std::vector<uint8_t>> batch;
    // First check if a full packet is already buffered
    while (recvBuf_.size() >= 4) {
        uint32_t netLen = 0;
        std::memcpy(&netLen, recvBuf_.data(), 4);
        uint32_t payloadLen = ntohl(netLen);
        if (payloadLen == 0 || payloadLen > MAX_PACKET_SIZE) return false;
        if (recvBuf_.size() < 4 + payloadLen) break;
        outPayload.assign(recvBuf_.begin() + 4, recvBuf_.begin() + 4 + payloadLen);
        recvBuf_.erase(recvBuf_.begin(), recvBuf_.begin() + 4 + payloadLen);
        return true;
    }

    while (true) {
        struct pollfd pfd{fd_, POLLIN, 0};
        int rc = ::poll(&pfd, 1, timeoutMs);
        if (rc <= 0) return false;
        if (!readIncoming(batch)) return false;
        if (!batch.empty()) {
            outPayload = std::move(batch.front());
            // Re-prepend any extra packets back? No, keep them in a queue?
            // Simpler: if batch has >1, push extras back? Better: store in recvBuf_ or handle in caller.
            // Since client reads in a loop, let's re-frame extras into recvBuf_ front so none are lost.
            if (batch.size() > 1) {
                std::vector<uint8_t> leftover;
                for (size_t i = 1; i < batch.size(); ++i) {
                    uint32_t nl = htonl(static_cast<uint32_t>(batch[i].size()));
                    const auto* p = reinterpret_cast<const uint8_t*>(&nl);
                    leftover.insert(leftover.end(), p, p + 4);
                    leftover.insert(leftover.end(), batch[i].begin(), batch[i].end());
                }
                recvBuf_.insert(recvBuf_.begin(), leftover.begin(), leftover.end());
            }
            return true;
        }
    }
}

bool TcpConnection::connectTo(const std::string& host, uint16_t port, TcpConnection& outConn, std::string& err) {
    struct addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    struct addrinfo* res = nullptr;
    std::string portStr = std::to_string(port);
    int rc = ::getaddrinfo(host.c_str(), portStr.c_str(), &hints, &res);
    if (rc != 0) {
        err = gai_strerror(rc);
        return false;
    }

    int sock = -1;
    for (auto* p = res; p != nullptr; p = p->ai_next) {
        sock = ::socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (sock < 0) continue;
        if (::connect(sock, p->ai_addr, p->ai_addrlen) == 0) {
            break;
        }
        ::close(sock);
        sock = -1;
    }
    ::freeaddrinfo(res);

    if (sock < 0) {
        err = std::strerror(errno);
        return false;
    }

    outConn = TcpConnection(sock);
    return true;
}

TcpListener::~TcpListener() {
    close();
}

bool TcpListener::listenOn(uint16_t port, std::string& err) {
    fd_ = ::socket(AF_INET6, SOCK_STREAM, 0);
    if (fd_ < 0) {
        // Fallback to IPv4
        fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd_ < 0) {
            err = std::strerror(errno);
            return false;
        }
        int opt = 1;
        ::setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        addr.sin_port = htons(port);
        if (::bind(fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
            err = std::strerror(errno);
            close();
            return false;
        }
    } else {
        int opt = 1;
        ::setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
        int v6only = 0;
        ::setsockopt(fd_, IPPROTO_IPV6, IPV6_V6ONLY, &v6only, sizeof(v6only));
        sockaddr_in6 addr6{};
        addr6.sin6_family = AF_INET6;
        addr6.sin6_addr = in6addr_any;
        addr6.sin6_port = htons(port);
        if (::bind(fd_, reinterpret_cast<sockaddr*>(&addr6), sizeof(addr6)) < 0) {
            err = std::strerror(errno);
            close();
            return false;
        }
    }

    if (::listen(fd_, 32) < 0) {
        err = std::strerror(errno);
        close();
        return false;
    }
    setNonBlocking(fd_);
    return true;
}

bool TcpListener::acceptOne(TcpConnection& outConn, std::string& peerAddr) {
    if (fd_ < 0) return false;
    sockaddr_storage ss{};
    socklen_t slen = sizeof(ss);
    int clientFd = ::accept(fd_, reinterpret_cast<sockaddr*>(&ss), &slen);
    if (clientFd < 0) return false;

    char buf[INET6_ADDRSTRLEN] = {};
    if (ss.ss_family == AF_INET) {
        auto* s4 = reinterpret_cast<sockaddr_in*>(&ss);
        ::inet_ntop(AF_INET, &s4->sin_addr, buf, sizeof(buf));
    } else if (ss.ss_family == AF_INET6) {
        auto* s6 = reinterpret_cast<sockaddr_in6*>(&ss);
        ::inet_ntop(AF_INET6, &s6->sin6_addr, buf, sizeof(buf));
    }
    peerAddr = buf;
    outConn = TcpConnection(clientFd);
    return true;
}

void TcpListener::close() {
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
}

} // namespace civnet
