#include "core/ipc/proto_wire.hpp"

#include <cstring>

namespace aidu::ipc {

void ProtoWriter::write_varint(uint64_t value) {
    while (value >= 0x80ULL) {
        buf_.push_back(static_cast<uint8_t>((value & 0x7fULL) | 0x80ULL));
        value >>= 7;
    }
    buf_.push_back(static_cast<uint8_t>(value));
}

void ProtoWriter::write_tag(uint32_t field_number, WireType wire_type) {
    write_varint((static_cast<uint64_t>(field_number) << 3) | static_cast<uint64_t>(wire_type));
}

void ProtoWriter::write_uint64(uint32_t field_number, uint64_t value) {
    if (value == 0) return;
    write_tag(field_number, WireType::Varint);
    write_varint(value);
}

void ProtoWriter::write_uint32(uint32_t field_number, uint32_t value) {
    if (value == 0) return;
    write_tag(field_number, WireType::Varint);
    write_varint(value);
}

void ProtoWriter::write_int32(uint32_t field_number, int32_t value) {
    if (value == 0) return;
    write_tag(field_number, WireType::Varint);
    write_varint(static_cast<uint64_t>(static_cast<int64_t>(value)));
}

void ProtoWriter::write_bool(uint32_t field_number, bool value) {
    if (!value) return;
    write_tag(field_number, WireType::Varint);
    buf_.push_back(1);
}

void ProtoWriter::write_double(uint32_t field_number, double value) {
    uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    if (bits == 0) return;
    write_tag(field_number, WireType::Fixed64);
    for (int i = 0; i < 8; ++i) {
        buf_.push_back(static_cast<uint8_t>((bits >> (i * 8)) & 0xffU));
    }
}

void ProtoWriter::write_string(uint32_t field_number, std::string_view value) {
    if (value.empty()) return;
    write_tag(field_number, WireType::LengthDelimited);
    write_varint(value.size());
    buf_.insert(buf_.end(), value.begin(), value.end());
}

void ProtoWriter::write_bytes(uint32_t field_number, std::span<const uint8_t> value) {
    if (value.empty()) return;
    write_tag(field_number, WireType::LengthDelimited);
    write_varint(value.size());
    buf_.insert(buf_.end(), value.begin(), value.end());
}

void ProtoWriter::write_submessage(uint32_t field_number, const ProtoWriter& sub) {
    write_tag(field_number, WireType::LengthDelimited);
    write_varint(sub.buf_.size());
    buf_.insert(buf_.end(), sub.buf_.begin(), sub.buf_.end());
}

bool ProtoReader::read_varint(uint64_t& value) {
    value = 0;
    int shift = 0;
    while (pos_ < data_.size() && shift < 64) {
        uint8_t b = data_[pos_++];
        value |= static_cast<uint64_t>(b & 0x7fU) << shift;
        if ((b & 0x80U) == 0) return true;
        shift += 7;
    }
    return false;
}

bool ProtoReader::next_field(uint32_t& field_number, WireType& wire_type) {
    if (empty()) return false;
    uint64_t tag = 0;
    if (!read_varint(tag)) return false;
    field_number = static_cast<uint32_t>(tag >> 3);
    wire_type = static_cast<WireType>(tag & 0x7ULL);
    return field_number != 0;
}

bool ProtoReader::read_fixed64(uint64_t& value) {
    if (pos_ + 8 > data_.size()) return false;
    value = 0;
    for (int i = 0; i < 8; ++i) {
        value |= static_cast<uint64_t>(data_[pos_++]) << (i * 8);
    }
    return true;
}

bool ProtoReader::read_fixed32(uint32_t& value) {
    if (pos_ + 4 > data_.size()) return false;
    value = 0;
    for (int i = 0; i < 4; ++i) {
        value |= static_cast<uint32_t>(data_[pos_++]) << (i * 8);
    }
    return true;
}

bool ProtoReader::read_double(double& value) {
    uint64_t bits = 0;
    if (!read_fixed64(bits)) return false;
    std::memcpy(&value, &bits, sizeof(value));
    return true;
}

bool ProtoReader::read_bytes(std::span<const uint8_t>& out) {
    uint64_t len = 0;
    if (!read_varint(len)) return false;
    if (pos_ + len > data_.size()) return false;
    out = data_.subspan(pos_, static_cast<size_t>(len));
    pos_ += static_cast<size_t>(len);
    return true;
}

bool ProtoReader::read_string(std::string& out) {
    std::span<const uint8_t> sp;
    if (!read_bytes(sp)) return false;
    out.assign(reinterpret_cast<const char*>(sp.data()), sp.size());
    return true;
}

bool ProtoReader::skip_field(WireType wire_type) {
    uint64_t v = 0;
    uint32_t v32 = 0;
    std::span<const uint8_t> sp;
    switch (wire_type) {
        case WireType::Varint: return read_varint(v);
        case WireType::Fixed64: return read_fixed64(v);
        case WireType::LengthDelimited: return read_bytes(sp);
        case WireType::Fixed32: return read_fixed32(v32);
        default: return false;
    }
}

std::vector<uint8_t> EnvelopeMsg::encode() const {
    ProtoWriter w;
    w.write_uint64(1, seq);
    w.write_string(2, idempotency_key);
    w.write_uint64(3, session_epoch);
    switch (kind) {
        case BodyKind::Hello: {
            ProtoWriter sub;
            sub.write_string(1, hello.client_name);
            sub.write_uint64(2, hello.last_epoch);
            sub.write_uint64(3, hello.last_config_rev);
            sub.write_uint32(4, hello.initial_window_bytes);
            w.write_submessage(10, sub);
            break;
        }
        case BodyKind::HelloAck: {
            ProtoWriter sub;
            sub.write_uint64(1, hello_ack.session_epoch);
            sub.write_uint64(2, hello_ack.config_rev);
            sub.write_string(3, hello_ack.config_sha256);
            sub.write_string(4, hello_ack.os_platform);
            w.write_submessage(11, sub);
            break;
        }
        case BodyKind::PingMs: {
            ProtoWriter sub;
            sub.write_uint64(1, ping_ms);
            w.write_submessage(12, sub);
            break;
        }
        case BodyKind::Pong: {
            ProtoWriter sub;
            sub.write_uint64(1, pong_ms);
            sub.write_uint64(2, pong_epoch);
            w.write_submessage(13, sub);
            break;
        }
        case BodyKind::WindowUpdate: {
            ProtoWriter sub;
            sub.write_uint32(1, window_update.stream_id);
            sub.write_uint32(2, window_update.credit_delta_bytes);
            w.write_submessage(14, sub);
            break;
        }
        case BodyKind::Error: {
            ProtoWriter sub;
            sub.write_string(1, error.code);
            sub.write_string(2, error.message);
            sub.write_bool(3, error.retryable);
            w.write_submessage(15, sub);
            break;
        }
        case BodyKind::ConfigSync: {
            ProtoWriter sub;
            sub.write_uint64(1, config_sync.config_rev);
            sub.write_string(2, config_sync.sha256);
            for (const auto& s : config_sync.changed_sections) sub.write_string(3, s);
            sub.write_string(4, config_sync.source);
            w.write_submessage(16, sub);
            break;
        }
        case BodyKind::Payload: {
            w.write_bytes(20, payload);
            break;
        }
        case BodyKind::Method: {
            w.write_string(21, method);
            break;
        }
        case BodyKind::None:
            break;
    }
    w.write_string(30, action);
    if (!raw_json.empty()) {
        w.write_bytes(31, std::span<const uint8_t>(
            reinterpret_cast<const uint8_t*>(raw_json.data()), raw_json.size()));
    }
    return w.take();
}

std::optional<EnvelopeMsg> EnvelopeMsg::decode(std::span<const uint8_t> data) {
    EnvelopeMsg msg;
    ProtoReader r(data);
    uint32_t f = 0;
    WireType wt{};
    while (r.next_field(f, wt)) {
        switch (f) {
            case 1:
                if (!r.read_varint(msg.seq)) return std::nullopt;
                break;
            case 2:
                if (!r.read_string(msg.idempotency_key)) return std::nullopt;
                break;
            case 3:
                if (!r.read_varint(msg.session_epoch)) return std::nullopt;
                break;
            case 10: {
                std::span<const uint8_t> sp;
                if (!r.read_bytes(sp)) return std::nullopt;
                msg.kind = BodyKind::Hello;
                ProtoReader sr(sp);
                uint32_t sf = 0; WireType swt{};
                while (sr.next_field(sf, swt)) {
                    if (sf == 1) { if (!sr.read_string(msg.hello.client_name)) return std::nullopt; }
                    else if (sf == 2) { if (!sr.read_varint(msg.hello.last_epoch)) return std::nullopt; }
                    else if (sf == 3) { if (!sr.read_varint(msg.hello.last_config_rev)) return std::nullopt; }
                    else if (sf == 4) {
                        uint64_t v = 0;
                        if (!sr.read_varint(v)) return std::nullopt;
                        msg.hello.initial_window_bytes = static_cast<uint32_t>(v);
                    } else if (!sr.skip_field(swt)) return std::nullopt;
                }
                break;
            }
            case 11: {
                std::span<const uint8_t> sp;
                if (!r.read_bytes(sp)) return std::nullopt;
                msg.kind = BodyKind::HelloAck;
                ProtoReader sr(sp);
                uint32_t sf = 0; WireType swt{};
                while (sr.next_field(sf, swt)) {
                    if (sf == 1) { if (!sr.read_varint(msg.hello_ack.session_epoch)) return std::nullopt; }
                    else if (sf == 2) { if (!sr.read_varint(msg.hello_ack.config_rev)) return std::nullopt; }
                    else if (sf == 3) { if (!sr.read_string(msg.hello_ack.config_sha256)) return std::nullopt; }
                    else if (sf == 4) { if (!sr.read_string(msg.hello_ack.os_platform)) return std::nullopt; }
                    else if (!sr.skip_field(swt)) return std::nullopt;
                }
                break;
            }
            case 12: {
                std::span<const uint8_t> sp;
                if (!r.read_bytes(sp)) return std::nullopt;
                msg.kind = BodyKind::PingMs;
                ProtoReader sr(sp);
                uint32_t sf = 0; WireType swt{};
                while (sr.next_field(sf, swt)) {
                    if (sf == 1) { if (!sr.read_varint(msg.ping_ms)) return std::nullopt; }
                    else if (!sr.skip_field(swt)) return std::nullopt;
                }
                break;
            }
            case 13: {
                std::span<const uint8_t> sp;
                if (!r.read_bytes(sp)) return std::nullopt;
                msg.kind = BodyKind::Pong;
                ProtoReader sr(sp);
                uint32_t sf = 0; WireType swt{};
                while (sr.next_field(sf, swt)) {
                    if (sf == 1) { if (!sr.read_varint(msg.pong_ms)) return std::nullopt; }
                    else if (sf == 2) { if (!sr.read_varint(msg.pong_epoch)) return std::nullopt; }
                    else if (!sr.skip_field(swt)) return std::nullopt;
                }
                break;
            }
            case 14: {
                std::span<const uint8_t> sp;
                if (!r.read_bytes(sp)) return std::nullopt;
                msg.kind = BodyKind::WindowUpdate;
                ProtoReader sr(sp);
                uint32_t sf = 0; WireType swt{};
                while (sr.next_field(sf, swt)) {
                    if (sf == 1) {
                        uint64_t v = 0; if (!sr.read_varint(v)) return std::nullopt;
                        msg.window_update.stream_id = static_cast<uint32_t>(v);
                    } else if (sf == 2) {
                        uint64_t v = 0; if (!sr.read_varint(v)) return std::nullopt;
                        msg.window_update.credit_delta_bytes = static_cast<uint32_t>(v);
                    } else if (!sr.skip_field(swt)) return std::nullopt;
                }
                break;
            }
            case 15: {
                std::span<const uint8_t> sp;
                if (!r.read_bytes(sp)) return std::nullopt;
                msg.kind = BodyKind::Error;
                ProtoReader sr(sp);
                uint32_t sf = 0; WireType swt{};
                while (sr.next_field(sf, swt)) {
                    if (sf == 1) { if (!sr.read_string(msg.error.code)) return std::nullopt; }
                    else if (sf == 2) { if (!sr.read_string(msg.error.message)) return std::nullopt; }
                    else if (sf == 3) {
                        uint64_t v = 0; if (!sr.read_varint(v)) return std::nullopt;
                        msg.error.retryable = (v != 0);
                    } else if (!sr.skip_field(swt)) return std::nullopt;
                }
                break;
            }
            case 16: {
                std::span<const uint8_t> sp;
                if (!r.read_bytes(sp)) return std::nullopt;
                msg.kind = BodyKind::ConfigSync;
                ProtoReader sr(sp);
                uint32_t sf = 0; WireType swt{};
                while (sr.next_field(sf, swt)) {
                    if (sf == 1) { if (!sr.read_varint(msg.config_sync.config_rev)) return std::nullopt; }
                    else if (sf == 2) { if (!sr.read_string(msg.config_sync.sha256)) return std::nullopt; }
                    else if (sf == 3) {
                        std::string s; if (!sr.read_string(s)) return std::nullopt;
                        msg.config_sync.changed_sections.push_back(std::move(s));
                    } else if (sf == 4) {
                        if (!sr.read_string(msg.config_sync.source)) return std::nullopt;
                    } else if (!sr.skip_field(swt)) return std::nullopt;
                }
                break;
            }
            case 20: {
                std::span<const uint8_t> sp;
                if (!r.read_bytes(sp)) return std::nullopt;
                msg.kind = BodyKind::Payload;
                msg.payload.assign(sp.begin(), sp.end());
                break;
            }
            case 21: {
                msg.kind = BodyKind::Method;
                if (!r.read_string(msg.method)) return std::nullopt;
                break;
            }
            case 30:
                if (!r.read_string(msg.action)) return std::nullopt;
                break;
            case 31:
                if (!r.read_string(msg.raw_json)) return std::nullopt;
                break;
            default:
                if (!r.skip_field(wt)) return std::nullopt;
                break;
        }
    }
    return msg;
}

std::vector<uint8_t> ScopeTokenMsg::canonical_signing_bytes() const {
    ProtoWriter w;
    w.write_string(1, token_id);
    w.write_string(2, subject);
    for (const auto& sc : scopes) w.write_string(3, sc);
    w.write_uint64(4, issued_at_ms);
    w.write_uint64(5, expires_at_ms);
    w.write_uint64(6, nonce);
    return w.take();
}

std::vector<uint8_t> ScopeTokenMsg::encode() const {
    ProtoWriter w;
    w.write_string(1, token_id);
    w.write_string(2, subject);
    for (const auto& sc : scopes) w.write_string(3, sc);
    w.write_uint64(4, issued_at_ms);
    w.write_uint64(5, expires_at_ms);
    w.write_uint64(6, nonce);
    w.write_bytes(7, signature);
    return w.take();
}

std::optional<ScopeTokenMsg> ScopeTokenMsg::decode(std::span<const uint8_t> data) {
    ScopeTokenMsg t;
    ProtoReader r(data);
    uint32_t f = 0; WireType wt{};
    while (r.next_field(f, wt)) {
        switch (f) {
            case 1: if (!r.read_string(t.token_id)) return std::nullopt; break;
            case 2: if (!r.read_string(t.subject)) return std::nullopt; break;
            case 3: {
                std::string s; if (!r.read_string(s)) return std::nullopt;
                t.scopes.push_back(std::move(s));
                break;
            }
            case 4: if (!r.read_varint(t.issued_at_ms)) return std::nullopt; break;
            case 5: if (!r.read_varint(t.expires_at_ms)) return std::nullopt; break;
            case 6: if (!r.read_varint(t.nonce)) return std::nullopt; break;
            case 7: {
                std::span<const uint8_t> sp; if (!r.read_bytes(sp)) return std::nullopt;
                t.signature.assign(sp.begin(), sp.end());
                break;
            }
            default: if (!r.skip_field(wt)) return std::nullopt; break;
        }
    }
    return t;
}

std::vector<uint8_t> PrivilegedActionReqMsg::encode() const {
    ProtoWriter w;
    auto tb = token.encode();
    w.write_bytes(1, tb);
    w.write_string(2, action_type);
    w.write_string(3, target);
    w.write_string(4, arguments_json);
    w.write_string(5, caller_trace_id);
    return w.take();
}

std::optional<PrivilegedActionReqMsg> PrivilegedActionReqMsg::decode(std::span<const uint8_t> data) {
    PrivilegedActionReqMsg req;
    ProtoReader r(data);
    uint32_t f = 0; WireType wt{};
    while (r.next_field(f, wt)) {
        switch (f) {
            case 1: {
                std::span<const uint8_t> sp; if (!r.read_bytes(sp)) return std::nullopt;
                auto tok = ScopeTokenMsg::decode(sp);
                if (!tok) return std::nullopt;
                req.token = std::move(*tok);
                break;
            }
            case 2: if (!r.read_string(req.action_type)) return std::nullopt; break;
            case 3: if (!r.read_string(req.target)) return std::nullopt; break;
            case 4: if (!r.read_string(req.arguments_json)) return std::nullopt; break;
            case 5: if (!r.read_string(req.caller_trace_id)) return std::nullopt; break;
            default: if (!r.skip_field(wt)) return std::nullopt; break;
        }
    }
    return req;
}

std::vector<uint8_t> PrivilegedActionRespMsg::encode() const {
    ProtoWriter w;
    w.write_bool(1, allowed);
    w.write_int32(2, exit_code);
    w.write_string(3, output);
    w.write_string(4, error);
    w.write_string(5, audit_hash);
    return w.take();
}

std::optional<PrivilegedActionRespMsg> PrivilegedActionRespMsg::decode(std::span<const uint8_t> data) {
    PrivilegedActionRespMsg resp;
    ProtoReader r(data);
    uint32_t f = 0; WireType wt{};
    while (r.next_field(f, wt)) {
        switch (f) {
            case 1: {
                uint64_t v = 0; if (!r.read_varint(v)) return std::nullopt;
                resp.allowed = (v != 0);
                break;
            }
            case 2: {
                uint64_t v = 0; if (!r.read_varint(v)) return std::nullopt;
                resp.exit_code = static_cast<int32_t>(v);
                break;
            }
            case 3: if (!r.read_string(resp.output)) return std::nullopt; break;
            case 4: if (!r.read_string(resp.error)) return std::nullopt; break;
            case 5: if (!r.read_string(resp.audit_hash)) return std::nullopt; break;
            default: if (!r.skip_field(wt)) return std::nullopt; break;
        }
    }
    return resp;
}

std::vector<uint8_t> VramLeaseReqMsg::encode() const {
    ProtoWriter w;
    w.write_string(1, runner_id);
    w.write_string(2, model_id);
    w.write_uint64(3, estimated_vram_mb);
    w.write_uint64(4, free_vram_mb);
    w.write_string(5, reason);
    return w.take();
}

std::optional<VramLeaseReqMsg> VramLeaseReqMsg::decode(std::span<const uint8_t> data) {
    VramLeaseReqMsg m;
    ProtoReader r(data);
    uint32_t f = 0; WireType wt{};
    while (r.next_field(f, wt)) {
        switch (f) {
            case 1: if (!r.read_string(m.runner_id)) return std::nullopt; break;
            case 2: if (!r.read_string(m.model_id)) return std::nullopt; break;
            case 3: if (!r.read_varint(m.estimated_vram_mb)) return std::nullopt; break;
            case 4: if (!r.read_varint(m.free_vram_mb)) return std::nullopt; break;
            case 5: if (!r.read_string(m.reason)) return std::nullopt; break;
            default: if (!r.skip_field(wt)) return std::nullopt; break;
        }
    }
    return m;
}

std::vector<uint8_t> VramLeaseRespMsg::encode() const {
    ProtoWriter w;
    w.write_uint32(1, decision);
    w.write_string(2, lease_id);
    w.write_uint64(3, granted_mb);
    w.write_string(4, message);
    return w.take();
}

std::optional<VramLeaseRespMsg> VramLeaseRespMsg::decode(std::span<const uint8_t> data) {
    VramLeaseRespMsg m;
    ProtoReader r(data);
    uint32_t f = 0; WireType wt{};
    while (r.next_field(f, wt)) {
        switch (f) {
            case 1: {
                uint64_t v = 0; if (!r.read_varint(v)) return std::nullopt;
                m.decision = static_cast<uint32_t>(v);
                break;
            }
            case 2: if (!r.read_string(m.lease_id)) return std::nullopt; break;
            case 3: if (!r.read_varint(m.granted_mb)) return std::nullopt; break;
            case 4: if (!r.read_string(m.message)) return std::nullopt; break;
            default: if (!r.skip_field(wt)) return std::nullopt; break;
        }
    }
    return m;
}

} // namespace aidu::ipc
