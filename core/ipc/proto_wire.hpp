#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace aidu::ipc {

enum class WireType : uint8_t {
    Varint = 0,
    Fixed64 = 1,
    LengthDelimited = 2,
    Fixed32 = 5,
};

class ProtoWriter {
public:
    void write_varint(uint64_t value);
    void write_tag(uint32_t field_number, WireType wire_type);
    void write_uint64(uint32_t field_number, uint64_t value);
    void write_uint32(uint32_t field_number, uint32_t value);
    void write_int32(uint32_t field_number, int32_t value);
    void write_bool(uint32_t field_number, bool value);
    void write_double(uint32_t field_number, double value);
    void write_string(uint32_t field_number, std::string_view value);
    void write_bytes(uint32_t field_number, std::span<const uint8_t> value);
    void write_submessage(uint32_t field_number, const ProtoWriter& sub);

    const std::vector<uint8_t>& buffer() const noexcept { return buf_; }
    std::vector<uint8_t> take() noexcept { return std::move(buf_); }

private:
    std::vector<uint8_t> buf_;
};

class ProtoReader {
public:
    explicit ProtoReader(std::span<const uint8_t> data) : data_(data) {}

    bool empty() const noexcept { return pos_ >= data_.size(); }
    bool next_field(uint32_t& field_number, WireType& wire_type);
    bool read_varint(uint64_t& value);
    bool read_fixed64(uint64_t& value);
    bool read_fixed32(uint32_t& value);
    bool read_double(double& value);
    bool read_bytes(std::span<const uint8_t>& out);
    bool read_string(std::string& out);
    bool skip_field(WireType wire_type);

private:
    std::span<const uint8_t> data_;
    size_t pos_ = 0;
};

// High-level IPC message structs matching schemas/proto/*.proto
struct HelloMsg {
    std::string client_name;
    uint64_t last_epoch = 0;
    uint64_t last_config_rev = 0;
    uint32_t initial_window_bytes = 262144;
};

struct HelloAckMsg {
    uint64_t session_epoch = 0;
    uint64_t config_rev = 0;
    std::string config_sha256;
    std::string os_platform;
};

struct WindowUpdateMsg {
    uint32_t stream_id = 0;
    uint32_t credit_delta_bytes = 0;
};

struct ErrorDetailMsg {
    std::string code;
    std::string message;
    bool retryable = false;
};

struct ConfigSyncEventMsg {
    uint64_t config_rev = 0;
    std::string sha256;
    std::vector<std::string> changed_sections;
    std::string source;
};

struct EnvelopeMsg {
    enum class BodyKind {
        None,
        Hello,
        HelloAck,
        PingMs,
        Pong,
        WindowUpdate,
        Error,
        ConfigSync,
        Payload,
        Method
    };

    uint64_t seq = 0;
    std::string idempotency_key;
    uint64_t session_epoch = 0;
    BodyKind kind = BodyKind::None;

    HelloMsg hello;
    HelloAckMsg hello_ack;
    uint64_t ping_ms = 0;
    uint64_t pong_ms = 0;
    uint64_t pong_epoch = 0;
    WindowUpdateMsg window_update;
    ErrorDetailMsg error;
    ConfigSyncEventMsg config_sync;
    std::vector<uint8_t> payload;
    std::string method;

    std::string action;
    std::string raw_json;

    std::vector<uint8_t> encode() const;
    static std::optional<EnvelopeMsg> decode(std::span<const uint8_t> data);
};

// Broker proto structs matching schemas/proto/broker.proto
struct ScopeTokenMsg {
    std::string token_id;
    std::string subject;
    std::vector<std::string> scopes;
    uint64_t issued_at_ms = 0;
    uint64_t expires_at_ms = 0;
    uint64_t nonce = 0;
    std::vector<uint8_t> signature;

    std::vector<uint8_t> canonical_signing_bytes() const;
    std::vector<uint8_t> encode() const;
    static std::optional<ScopeTokenMsg> decode(std::span<const uint8_t> data);
};

struct PrivilegedActionReqMsg {
    ScopeTokenMsg token;
    std::string action_type;
    std::string target;
    std::string arguments_json;
    std::string caller_trace_id;

    std::vector<uint8_t> encode() const;
    static std::optional<PrivilegedActionReqMsg> decode(std::span<const uint8_t> data);
};

struct PrivilegedActionRespMsg {
    bool allowed = false;
    int32_t exit_code = 0;
    std::string output;
    std::string error;
    std::string audit_hash;

    std::vector<uint8_t> encode() const;
    static std::optional<PrivilegedActionRespMsg> decode(std::span<const uint8_t> data);
};

struct VramLeaseReqMsg {
    std::string runner_id;
    std::string model_id;
    uint64_t estimated_vram_mb = 0;
    uint64_t free_vram_mb = 0;
    std::string reason;

    std::vector<uint8_t> encode() const;
    static std::optional<VramLeaseReqMsg> decode(std::span<const uint8_t> data);
};

struct VramLeaseRespMsg {
    uint32_t decision = 0; // 1=ALLOW_ONCE, 2=ALLOW_SESSION, 3=DENY, 4=FALLBACK_API
    std::string lease_id;
    uint64_t granted_mb = 0;
    std::string message;

    std::vector<uint8_t> encode() const;
    static std::optional<VramLeaseRespMsg> decode(std::span<const uint8_t> data);
};

} // namespace aidu::ipc
