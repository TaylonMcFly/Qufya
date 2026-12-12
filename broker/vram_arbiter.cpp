#include "broker/vram_arbiter.hpp"
#include "core/telemetry/telemetry.hpp"

#include <chrono>

namespace aidu::broker {

void VramArbiter::configure(const VramPolicyConfig& cfg) {
    std::lock_guard lk(mu_);
    cfg_ = cfg;
}

VramPolicyConfig VramArbiter::config() const {
    std::lock_guard lk(mu_);
    return cfg_;
}

void VramArbiter::preapprove_session(const std::string& model_id) {
    std::lock_guard lk(mu_);
    session_approved_models_[model_id] = true;
}

void VramArbiter::revoke_all_leases() {
    std::lock_guard lk(mu_);
    session_approved_models_.clear();
    active_leases_mb_.clear();
    for (auto& [id, p] : pending_) {
        p.decided = true;
        p.decision = 3; // DENY
    }
    cv_.notify_all();
}

bool VramArbiter::resolve_prompt(const std::string& lease_id, uint32_t decision) {
    std::lock_guard lk(mu_);
    auto it = pending_.find(lease_id);
    if (it == pending_.end()) return false;
    it->second.decided = true;
    it->second.decision = decision;
    if (decision == 2) { // ALLOW_SESSION
        session_approved_models_[it->second.model_id] = true;
    }
    cv_.notify_all();
    return true;
}

std::vector<PendingVramPrompt> VramArbiter::list_pending() const {
    std::lock_guard lk(mu_);
    std::vector<PendingVramPrompt> out;
    for (const auto& [_, p] : pending_) {
        if (!p.decided) out.push_back(p);
    }
    return out;
}

ipc::VramLeaseRespMsg VramArbiter::request_lease(const ipc::VramLeaseReqMsg& req, bool non_blocking_for_test) {
    ipc::VramLeaseRespMsg resp;
    // 0 MB VRAM requests (CPU-only Kokoro / Reranker) never require GPU lease confirmation
    if (req.estimated_vram_mb == 0) {
        resp.decision = 2; // ALLOW_SESSION
        resp.lease_id = "cpu-0mb";
        resp.granted_mb = 0;
        resp.message = "cpu-only runner requires 0 MB VRAM";
        return resp;
    }

    auto gpu = telemetry::query_gpu_readonly();
    uint64_t live_free = gpu.available ? gpu.free_vram_mb : req.free_vram_mb;

    std::unique_lock lk(mu_);
    if (cfg_.policy == "api_only") {
        resp.decision = cfg_.fallback_to_api_on_deny ? 4 : 3;
        resp.message = "vram_policy=api_only: local GPU loading disabled";
        return resp;
    }

    uint64_t total_leased = 0;
    for (const auto& [_, mb] : active_leases_mb_) total_leased += mb;

    if (total_leased + req.estimated_vram_mb > cfg_.hard_vram_mb) {
        resp.decision = cfg_.fallback_to_api_on_deny ? 4 : 3;
        resp.message = "exceeds hard_vram_mb ceiling (" + std::to_string(cfg_.hard_vram_mb) + " MB)";
        return resp;
    }
    if (live_free > 0 && live_free < req.estimated_vram_mb + cfg_.safety_headroom_mb) {
        resp.decision = cfg_.fallback_to_api_on_deny ? 4 : 3;
        resp.message = "insufficient free VRAM after safety headroom";
        return resp;
    }

    std::string lid = "vram-" + std::to_string(lease_seq_++);
    if (cfg_.policy == "auto_budget" || session_approved_models_[req.model_id]) {
        active_leases_mb_[lid] = req.estimated_vram_mb;
        resp.decision = 2;
        resp.lease_id = lid;
        resp.granted_mb = req.estimated_vram_mb;
        resp.message = "approved by session/budget";
        return resp;
    }

    // ask_before_load gate
    PendingVramPrompt prompt;
    prompt.lease_id = lid;
    prompt.runner_id = req.runner_id;
    prompt.model_id = req.model_id;
    prompt.requested_mb = req.estimated_vram_mb;
    prompt.free_vram_mb = live_free;
    pending_[lid] = prompt;

    if (!non_blocking_for_test) {
        cv_.wait_for(lk, std::chrono::milliseconds(cfg_.ask_timeout_ms),
                     [&]() { return pending_[lid].decided; });
    }

    auto final_p = pending_[lid];
    pending_.erase(lid);
    if (!final_p.decided || final_p.decision == 3 || final_p.decision == 4) {
        resp.decision = cfg_.fallback_to_api_on_deny ? 4 : 3;
        resp.lease_id = lid;
        resp.granted_mb = 0;
        resp.message = final_p.decided ? "VRAM allocation denied by user -> fallback API"
                                         : "VRAM approval timed out -> fallback API";
        return resp;
    }

    active_leases_mb_[lid] = req.estimated_vram_mb;
    resp.decision = final_p.decision;
    resp.lease_id = lid;
    resp.granted_mb = req.estimated_vram_mb;
    resp.message = "VRAM allocation approved";
    return resp;
}

} // namespace aidu::broker
