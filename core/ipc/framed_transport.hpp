#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace aidu::ipc {

constexpr uint32_t kFrameMagic = 0x41494455U; // "AIDU"
constexpr uint32_t kMaxFramePayloadBytes = 4U * 1024U * 1024U;
constexpr uint32_t kDefaultStreamWindowBytes = 262144U; // 256 KB

enum FrameFlag : uint16_t {
    kFlagReq          = 0x0001,
    kFlagResp         = 0x0002,
    kFlagStreamData   = 0x0004,
    kFlagStreamEnd    = 0x0008,
    kFlagWindowUpdate = 0x0010,
    kFlagCancel       = 0x0020,
    kFlagHeartbeat    = 0x0040,
    kFlagError        = 0x0080,
};

struct Frame {
    uint16_t stream_id = 0;
    uint16_t flags = 0;
    std::vector<uint8_t> payload;
};

struct PeerIdentity {
    uint32_t pid = 0;
    uint64_t uid = 0;
    std::string sid;
    bool authenticated = false;
};

class IpcStream {
public:
    virtual ~IpcStream() = default;
    virtual bool send_raw(std::span<const uint8_t> bytes) = 0;
    virtual bool recv_raw(std::span<uint8_t> out) = 0;
    virtual void close() = 0;
    virtual PeerIdentity peer() const = 0;
    virtual bool is_open() const = 0;
};

class FramedConnection {
public:
    explicit FramedConnection(std::unique_ptr<IpcStream> stream);
    ~FramedConnection();

    bool send_frame(uint16_t stream_id, uint16_t flags, std::span<const uint8_t> payload);
    bool recv_frame(Frame& out_frame);
    bool send_window_update(uint16_t stream_id, uint32_t credit_delta);
    void credit_remote_window(uint16_t stream_id, uint32_t credit_delta);
    uint32_t available_send_window(uint16_t stream_id) const;

    void close();
    bool is_open() const;
    PeerIdentity peer() const;

private:
    std::unique_ptr<IpcStream> stream_;
    mutable std::mutex send_mu_;
    mutable std::mutex recv_mu_;
    mutable std::mutex credit_mu_;
    std::unordered_map<uint16_t, int64_t> send_credits_;
};

class IpcServer {
public:
    virtual ~IpcServer() = default;
    virtual bool start(const std::string& endpoint) = 0;
    virtual std::unique_ptr<FramedConnection> accept_one() = 0;
    virtual void stop() = 0;
};

std::unique_ptr<IpcServer> create_platform_server();
std::unique_ptr<FramedConnection> connect_platform_client(const std::string& endpoint,
                                                          uint32_t timeout_ms = 5000);

} // namespace aidu::ipc
