#pragma once

#include "core/ipc/proto_wire.hpp"

#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace aidu::broker {

struct VramPolicyConfig {
    std::string policy = "ask_before_load"; // "ask_before_load" | "auto_budget" | "api_only"
    bool fallback_to_api_on_deny = true;
    uint64_t safety_headroom_mb = 1536;
    uint64_t hard_vram_mb = 7168;
    uint64_t ask_timeout_ms = 45000;
};

struct PendingVramPrompt {
    std::string lease_id;
    std::string runner_id;
    std::string model_id;
    uint64_t requested_mb = 0;
    uint64_t free_vram_mb = 0;
    bool decided = false;
    uint32_t decision = 3; // DENY default
};

class VramArbiter {
public:
    void configure(const VramPolicyConfig& cfg);
    VramPolicyConfig config() const;

    // Requests a VRAM lease. Under "ask_before_load", blocks until UI/CLI approves/denies or times out.
    ipc::VramLeaseRespMsg request_lease(const ipc::VramLeaseReqMsg& req, bool non_blocking_for_test = false);

    // Called by UI/CLI/Android to approve or deny a pending request (or pre-authorize a model)
    bool resolve_prompt(const std::string& lease_id, uint32_t decision);
    void preapprove_session(const std::string& model_id);
    void revoke_all_leases();

    std::vector<PendingVramPrompt> list_pending() const;

private:
    mutable std::mutex mu_;
    std::condition_variable cv_;
    VramPolicyConfig cfg_;
    uint64_t lease_seq_ = 1;
    std::unordered_map<std::string, PendingVramPrompt> pending_;
    std::unordered_map<std::string, bool> session_approved_models_;
    std::unordered_map<std::string, uint64_t> active_leases_mb_;
};

} // namespace aidu::broker
