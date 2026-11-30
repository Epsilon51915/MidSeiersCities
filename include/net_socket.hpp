#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace civnet {

class TcpConnection {
public:
    TcpConnection() = default;
    explicit TcpConnection(int fd);
    ~TcpConnection();

    TcpConnection(const TcpConnection&) = delete;
    TcpConnection& operator=(const TcpConnection&) = delete;
    TcpConnection(TcpConnection&& other) noexcept;
    TcpConnection& operator=(TcpConnection&& other) noexcept;

    int fd() const { return fd_; }
    bool isOpen() const { return fd_ >= 0; }
    void close();

    void queuePacket(std::vector<uint8_t> packet);
    bool hasPendingWrites() const { return !sendBuf_.empty(); }

    // Non-blocking I/O helpers; return false if connection closed or fatal error.
    bool flushWrites();
    bool readIncoming(std::vector<std::vector<uint8_t>>& outPayloads);

    // Blocking helpers for simple CLI/bot clients
    bool sendBlocking(const std::vector<uint8_t>& packet);
    bool recvOneBlocking(std::vector<uint8_t>& outPayload, int timeoutMs = -1);

    static bool connectTo(const std::string& host, uint16_t port, TcpConnection& outConn, std::string& err);

private:
    int fd_ = -1;
    std::vector<uint8_t> recvBuf_;
    std::vector<uint8_t> sendBuf_;
};

class TcpListener {
public:
    TcpListener() = default;
    ~TcpListener();

    TcpListener(const TcpListener&) = delete;
    TcpListener& operator=(const TcpListener&) = delete;

    bool listenOn(uint16_t port, std::string& err);
    int fd() const { return fd_; }
    bool acceptOne(TcpConnection& outConn, std::string& peerAddr);
    void close();

private:
    int fd_ = -1;
};

} // namespace civnet
