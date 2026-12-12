#ifndef _WIN32

#include "core/ipc/framed_transport.hpp"

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <thread>

namespace aidu::ipc {

namespace {

class UnixStream final : public IpcStream {
public:
    UnixStream(int fd, PeerIdentity peer) : fd_(fd), peer_(std::move(peer)) {}
    ~UnixStream() override { close(); }

    bool send_raw(std::span<const uint8_t> bytes) override {
        size_t sent = 0;
        while (sent < bytes.size()) {
            if (!open_.load()) return false;
            ssize_t n = ::send(fd_, bytes.data() + sent, bytes.size() - sent, MSG_NOSIGNAL);
            if (n <= 0) {
                close();
                return false;
            }
            sent += static_cast<size_t>(n);
        }
        return true;
    }

    bool recv_raw(std::span<uint8_t> out) override {
        size_t got = 0;
        while (got < out.size()) {
            if (!open_.load()) return false;
            ssize_t n = ::recv(fd_, out.data() + got, out.size() - got, 0);
            if (n <= 0) {
                close();
                return false;
            }
            got += static_cast<size_t>(n);
        }
        return true;
    }

    void close() override {
        bool expected = true;
        if (open_.compare_exchange_strong(expected, false)) {
            if (fd_ >= 0) {
                ::shutdown(fd_, SHUT_RDWR);
                ::close(fd_);
                fd_ = -1;
            }
        }
    }

    PeerIdentity peer() const override { return peer_; }
    bool is_open() const override { return open_.load() && fd_ >= 0; }

private:
    int fd_ = -1;
    PeerIdentity peer_;
    std::atomic<bool> open_{true};
};

PeerIdentity query_unix_peer(int fd) {
    PeerIdentity id;
    struct ucred cred{};
    socklen_t len = sizeof(cred);
    if (::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) == 0) {
        id.pid = static_cast<uint32_t>(cred.pid);
        id.uid = static_cast<uint64_t>(cred.uid);
        id.authenticated = true;
    }
    return id;
}

class UnixServer final : public IpcServer {
public:
    ~UnixServer() override { stop(); }

    bool start(const std::string& endpoint) override {
        endpoint_ = endpoint;
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(endpoint).parent_path(), ec);
        ::unlink(endpoint_.c_str());

        listen_fd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (listen_fd_ < 0) return false;

        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        if (endpoint_.size() >= sizeof(addr.sun_path)) {
            ::close(listen_fd_);
            listen_fd_ = -1;
            return false;
        }
        std::strncpy(addr.sun_path, endpoint_.c_str(), sizeof(addr.sun_path) - 1);
        if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
            ::close(listen_fd_);
            listen_fd_ = -1;
            return false;
        }
        ::chmod(endpoint_.c_str(), 0660);
        if (::listen(listen_fd_, 64) != 0) {
            ::close(listen_fd_);
            listen_fd_ = -1;
            return false;
        }
        running_.store(true);
        return true;
    }

    std::unique_ptr<FramedConnection> accept_one() override {
        if (!running_.load() || listen_fd_ < 0) return nullptr;
        int client = ::accept(listen_fd_, nullptr, nullptr);
        if (client < 0 || !running_.load()) {
            if (client >= 0) ::close(client);
            return nullptr;
        }
        return std::make_unique<FramedConnection>(
            std::make_unique<UnixStream>(client, query_unix_peer(client)));
    }

    void stop() override {
        if (!running_.exchange(false)) return;
        if (listen_fd_ >= 0) {
            ::shutdown(listen_fd_, SHUT_RDWR);
            ::close(listen_fd_);
            listen_fd_ = -1;
        }
        if (!endpoint_.empty()) ::unlink(endpoint_.c_str());
    }

private:
    std::string endpoint_;
    int listen_fd_ = -1;
    std::atomic<bool> running_{false};
};

} // namespace

std::unique_ptr<IpcServer> create_platform_server() {
    return std::make_unique<UnixServer>();
}

std::unique_ptr<FramedConnection> connect_platform_client(const std::string& endpoint,
                                                          uint32_t timeout_ms) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (true) {
        int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) return nullptr;
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        if (endpoint.size() >= sizeof(addr.sun_path)) {
            ::close(fd);
            return nullptr;
        }
        std::strncpy(addr.sun_path, endpoint.c_str(), sizeof(addr.sun_path) - 1);
        if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
            return std::make_unique<FramedConnection>(
                std::make_unique<UnixStream>(fd, query_unix_peer(fd)));
        }
        ::close(fd);
        if (std::chrono::steady_clock::now() >= deadline) return nullptr;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

} // namespace aidu::ipc

#endif
