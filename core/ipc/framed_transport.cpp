#include "core/ipc/framed_transport.hpp"
#include "core/ipc/proto_wire.hpp"

#include <cstring>

namespace aidu::ipc {

namespace {

inline void put_u32_le(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xffU);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xffU);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xffU);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xffU);
}

inline void put_u16_le(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v & 0xffU);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xffU);
}

inline uint32_t get_u32_le(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline uint16_t get_u16_le(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

} // namespace

FramedConnection::FramedConnection(std::unique_ptr<IpcStream> stream)
    : stream_(std::move(stream)) {}

FramedConnection::~FramedConnection() { close(); }

bool FramedConnection::send_frame(uint16_t stream_id, uint16_t flags, std::span<const uint8_t> payload) {
    if (!stream_ || !stream_->is_open()) return false;
    if (payload.size() > kMaxFramePayloadBytes) return false;

    // Enforce credit-based backpressure on data streams (stream_id > 0, non-control frames)
    if (stream_id > 0 && (flags & kFlagStreamData)) {
        std::lock_guard lk(credit_mu_);
        auto it = send_credits_.find(stream_id);
        int64_t avail = (it == send_credits_.end()) ? static_cast<int64_t>(kDefaultStreamWindowBytes) : it->second;
        if (avail < static_cast<int64_t>(payload.size())) {
            return false; // Caller must await WINDOW_UPDATE
        }
        send_credits_[stream_id] = avail - static_cast<int64_t>(payload.size());
    }

    uint8_t hdr[12];
    put_u32_le(hdr + 0, kFrameMagic);
    put_u32_le(hdr + 4, static_cast<uint32_t>(payload.size()));
    put_u16_le(hdr + 8, stream_id);
    put_u16_le(hdr + 10, flags);

    std::lock_guard lk(send_mu_);
    if (!stream_->send_raw(hdr)) return false;
    if (!payload.empty() && !stream_->send_raw(payload)) return false;
    return true;
}

bool FramedConnection::recv_frame(Frame& out_frame) {
    if (!stream_ || !stream_->is_open()) return false;
    std::lock_guard lk(recv_mu_);

    uint8_t hdr[12];
    if (!stream_->recv_raw(hdr)) return false;
    uint32_t magic = get_u32_le(hdr + 0);
    uint32_t length = get_u32_le(hdr + 4);
    uint16_t stream_id = get_u16_le(hdr + 8);
    uint16_t flags = get_u16_le(hdr + 10);

    if (magic != kFrameMagic || length > kMaxFramePayloadBytes) {
        return false;
    }

    out_frame.stream_id = stream_id;
    out_frame.flags = flags;
    out_frame.payload.resize(length);
    if (length > 0 && !stream_->recv_raw(out_frame.payload)) {
        return false;
    }

    if ((flags & kFlagWindowUpdate) != 0) {
        auto env = EnvelopeMsg::decode(out_frame.payload);
        if (env && env->kind == EnvelopeMsg::BodyKind::WindowUpdate) {
            credit_remote_window(static_cast<uint16_t>(env->window_update.stream_id),
                                 env->window_update.credit_delta_bytes);
        }
    }
    return true;
}

bool FramedConnection::send_window_update(uint16_t stream_id, uint32_t credit_delta) {
    EnvelopeMsg env;
    env.kind = EnvelopeMsg::BodyKind::WindowUpdate;
    env.window_update.stream_id = stream_id;
    env.window_update.credit_delta_bytes = credit_delta;
    auto bytes = env.encode();
    return send_frame(0, kFlagWindowUpdate, bytes);
}

void FramedConnection::credit_remote_window(uint16_t stream_id, uint32_t credit_delta) {
    std::lock_guard lk(credit_mu_);
    auto it = send_credits_.find(stream_id);
    int64_t current = (it == send_credits_.end()) ? static_cast<int64_t>(kDefaultStreamWindowBytes) : it->second;
    send_credits_[stream_id] = current + static_cast<int64_t>(credit_delta);
}

uint32_t FramedConnection::available_send_window(uint16_t stream_id) const {
    std::lock_guard lk(credit_mu_);
    auto it = send_credits_.find(stream_id);
    int64_t current = (it == send_credits_.end()) ? static_cast<int64_t>(kDefaultStreamWindowBytes) : it->second;
    return current > 0 ? static_cast<uint32_t>(current) : 0U;
}

void FramedConnection::close() {
    if (stream_) stream_->close();
}

bool FramedConnection::is_open() const {
    return stream_ && stream_->is_open();
}

PeerIdentity FramedConnection::peer() const {
    return stream_ ? stream_->peer() : PeerIdentity{};
}

} // namespace aidu::ipc
