#pragma once

#include "core/crypto/crypto.hpp"
#include "core/ipc/proto_wire.hpp"

#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

namespace aidu::broker {

struct VerifyResult {
    bool ok = false;
    std::string reason;
};

class ScopeVerifier {
public:
    void add_trusted_key(const crypto::Ed25519PublicKey& pub);
    void set_deny_paths(std::vector<std::string> deny_paths);
    void set_replay_window_sec(uint64_t sec);
    void revoke_all_before(uint64_t timestamp_ms);

    // Signs a ScopeToken (used by test harness / trusted local issuer)
    static void sign_token(ipc::ScopeTokenMsg& tok, const crypto::Ed25519SecretKey& sec);

    VerifyResult verify(const ipc::ScopeTokenMsg& tok,
                        const std::string& required_scope,
                        const std::string& target_path,
                        uint64_t now_ms);

    bool is_path_denied(const std::string& target_path) const;

private:
    mutable std::mutex mu_;
    std::vector<crypto::Ed25519PublicKey> trusted_keys_;
    std::vector<std::string> deny_paths_;
    uint64_t replay_window_ms_ = 60000;
    uint64_t revoked_before_ms_ = 0;

    struct SeenEntry {
        std::string key;
        uint64_t expires_at_ms;
    };
    std::unordered_set<std::string> seen_set_;
    std::deque<SeenEntry> seen_queue_;
};

} // namespace aidu::broker
