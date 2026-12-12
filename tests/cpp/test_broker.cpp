#include "tests/cpp/test_harness.hpp"
#include "broker/audit_log.hpp"
#include "broker/kill_switch.hpp"
#include "broker/scope_verifier.hpp"
#include "broker/vram_arbiter.hpp"
#include "core/crypto/crypto.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>

using namespace aidu;

AIDU_TEST(broker_scope_token_replay_and_deny_path) {
    std::array<uint8_t, 32> seed{};
    AIDU_ASSERT(crypto::random_bytes(seed));
    crypto::Ed25519PublicKey pub{};
    crypto::Ed25519SecretKey sec{};
    crypto::ed25519_keypair_from_seed(seed, pub, sec);

    broker::ScopeVerifier v;
    v.add_trusted_key(pub);
    v.set_deny_paths({"C:/Windows/System32/config", "/etc/shadow"});

    ipc::ScopeTokenMsg tok;
    tok.token_id = "tok-1";
    tok.subject = "orchestrator";
    tok.scopes = {"fs.write", "proc.spawn"};
    tok.issued_at_ms = 10000;
    tok.expires_at_ms = 70000;
    tok.nonce = 1;
    broker::ScopeVerifier::sign_token(tok, sec);

    // Valid token succeeds
    auto r1 = v.verify(tok, "fs.write", "D:/AI/projects/AiDualOS/var/out.txt", 20000);
    AIDU_ASSERT(r1.ok);

    // Replay with identical token_id + nonce is rejected
    auto r_replay = v.verify(tok, "fs.write", "D:/AI/projects/AiDualOS/var/out.txt", 20001);
    AIDU_ASSERT(!r_replay.ok);

    // Deny-path blocked even with fresh nonce
    tok.nonce = 2;
    broker::ScopeVerifier::sign_token(tok, sec);
    auto r_deny = v.verify(tok, "fs.write", "C:\\Windows\\System32\\config\\SAM", 20002);
    AIDU_ASSERT(!r_deny.ok);

    // Kill-switch epoch revokes previously issued tokens
    v.revoke_all_before(15000);
    tok.nonce = 3;
    broker::ScopeVerifier::sign_token(tok, sec);
    auto r_revoked = v.verify(tok, "fs.write", "D:/AI/projects/AiDualOS/var/out.txt", 20003);
    AIDU_ASSERT(!r_revoked.ok);
}

AIDU_TEST(broker_audit_chain_tamper_detection) {
    auto log_p = std::filesystem::temp_directory_path() / "aidu_audit_test.db";
    std::filesystem::remove(log_p);

    broker::AuditLog log(log_p);
    std::string h1, h2;
    AIDU_ASSERT(log.append("tr1", "orch", "fs.write", "/tmp/a", true, "ok", h1));
    AIDU_ASSERT(log.append("tr2", "orch", "proc.spawn", "echo", false, "denied", h2));

    size_t count = 0;
    std::string err;
    AIDU_ASSERT(log.verify_chain(count, err));
    AIDU_ASSERT(count == 2);

    // Tamper first line and ensure verify_chain catches it
    std::string content;
    {
        std::ifstream ifs(log_p);
        content.assign((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    }
    auto pos = content.find("echo");
    AIDU_ASSERT(pos != std::string::npos);
    content.replace(pos, 4, "hack");
    {
        std::ofstream ofs(log_p, std::ios::trunc);
        ofs << content;
    }

    AIDU_ASSERT(!log.verify_chain(count, err));
    std::filesystem::remove(log_p);
}

AIDU_TEST(vram_arbiter_ask_before_load_never_allocates_vram) {
    broker::VramArbiter arb;
    broker::VramPolicyConfig cfg;
    cfg.policy = "ask_before_load";
    cfg.ask_timeout_ms = 50;
    cfg.fallback_to_api_on_deny = true;
    arb.configure(cfg);

    // CPU-only runner (0 MB) passes immediately
    ipc::VramLeaseReqMsg cpu_req{"tts_kokoro", "local_tts_kokoro_en", 0, 6000, "tts"};
    auto cpu_resp = arb.request_lease(cpu_req);
    AIDU_ASSERT(cpu_resp.decision == 2 && cpu_resp.granted_mb == 0);

    // Unapproved GPU model times out and falls back to API (decision=4, granted_mb=0)
    ipc::VramLeaseReqMsg gpu_req{"gguf_moe", "local_gguf_gpt_oss_20b", 4096, 6000, "test"};
    auto gpu_resp = arb.request_lease(gpu_req);
    AIDU_ASSERT(gpu_resp.decision == 4 && gpu_resp.granted_mb == 0);
}

AIDU_TEST(kill_switch_latency_under_250ms) {
    broker::KillSwitch ks;
    bool fired = false;
    auto t0 = std::chrono::steady_clock::now();
    ks.start([&](const std::string&, const std::string&) { fired = true; });
    ks.trigger("test", "emergency");
    auto dt = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();
    ks.stop();
    AIDU_ASSERT(fired && ks.trigger_count() == 1 && dt < 250);
}
