#include "broker/scope_verifier.hpp"

#include <algorithm>
#include <cctype>

namespace aidu::broker {

namespace {

std::string normalize_path(std::string s) {
    std::replace(s.begin(), s.end(), '\\', '/');
#ifdef _WIN32
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
#endif
    return s;
}

} // namespace

void ScopeVerifier::add_trusted_key(const crypto::Ed25519PublicKey& pub) {
    std::lock_guard lk(mu_);
    trusted_keys_.push_back(pub);
}

void ScopeVerifier::set_deny_paths(std::vector<std::string> deny_paths) {
    std::lock_guard lk(mu_);
    deny_paths_.clear();
    for (auto& p : deny_paths) {
        deny_paths_.push_back(normalize_path(std::move(p)));
    }
}

void ScopeVerifier::set_replay_window_sec(uint64_t sec) {
    std::lock_guard lk(mu_);
    replay_window_ms_ = sec * 1000ULL;
}

void ScopeVerifier::revoke_all_before(uint64_t timestamp_ms) {
    std::lock_guard lk(mu_);
    if (timestamp_ms > revoked_before_ms_) revoked_before_ms_ = timestamp_ms;
}

void ScopeVerifier::sign_token(ipc::ScopeTokenMsg& tok, const crypto::Ed25519SecretKey& sec) {
    auto bytes = tok.canonical_signing_bytes();
    auto sig = crypto::ed25519_sign(bytes, sec);
    tok.signature.assign(sig.begin(), sig.end());
}

bool ScopeVerifier::is_path_denied(const std::string& target_path) const {
    if (target_path.empty()) return false;
    std::string norm = normalize_path(target_path);
    std::lock_guard lk(mu_);
    for (const auto& denied : deny_paths_) {
        if (denied.empty()) continue;
        if (norm == denied || norm.rfind(denied + "/", 0) == 0 || norm.find(denied) != std::string::npos) {
            return true;
        }
    }
    return false;
}

VerifyResult ScopeVerifier::verify(const ipc::ScopeTokenMsg& tok,
                                   const std::string& required_scope,
                                   const std::string& target_path,
                                   uint64_t now_ms) {
    if (tok.token_id.empty()) return {false, "missing token_id"};
    if (tok.signature.size() != 64) return {false, "invalid Ed25519 signature size"};

    {
        std::lock_guard lk(mu_);
        if (tok.issued_at_ms <= revoked_before_ms_) {
            return {false, "token revoked by kill-switch epoch"};
        }
        if (now_ms > tok.expires_at_ms || tok.issued_at_ms > now_ms + 30000ULL) {
            return {false, "token expired or clock skew exceeded"};
        }
        if (tok.expires_at_ms - tok.issued_at_ms > 3600000ULL) {
            return {false, "token TTL exceeds maximum allowed window"};
        }
    }

    bool scope_ok = false;
    for (const auto& s : tok.scopes) {
        if (s == required_scope || s == "*") {
            scope_ok = true;
            break;
        }
    }
    if (!scope_ok) return {false, "missing required scope: " + required_scope};

    if (is_path_denied(target_path)) {
        return {false, "target path blocked by security deny_paths"};
    }

    auto signing_bytes = tok.canonical_signing_bytes();
    crypto::Ed25519Signature sig{};
    std::copy_n(tok.signature.begin(), 64, sig.begin());

    bool sig_valid = false;
    {
        std::lock_guard lk(mu_);
        for (const auto& pk : trusted_keys_) {
            if (crypto::ed25519_verify(signing_bytes, sig, pk)) {
                sig_valid = true;
                break;
            }
        }
    }
    if (!sig_valid) return {false, "Ed25519 signature verification failed"};

    // Replay protection: reject duplicate (token_id, nonce)
    std::lock_guard lk(mu_);
    while (!seen_queue_.empty() && seen_queue_.front().expires_at_ms < now_ms) {
        seen_set_.erase(seen_queue_.front().key);
        seen_queue_.pop_front();
    }
    std::string replay_key = tok.token_id + ":" + std::to_string(tok.nonce);
    if (seen_set_.contains(replay_key)) {
        return {false, "replay detected for token_id/nonce"};
    }
    uint64_t keep_until = std::max(tok.expires_at_ms, now_ms + replay_window_ms_);
    seen_set_.insert(replay_key);
    seen_queue_.push_back(SeenEntry{std::move(replay_key), keep_until});
    return {true, "ok"};
}

} // namespace aidu::broker
