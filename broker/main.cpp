#include "broker/audit_log.hpp"
#include "broker/executors/fs_exec.hpp"
#include "broker/executors/gui_input_exec.hpp"
#include "broker/executors/proc_exec.hpp"
#include "broker/executors/vbox_hook_exec.hpp"
#include "broker/kill_switch.hpp"
#include "broker/scope_verifier.hpp"
#include "broker/vram_arbiter.hpp"
#include "core/config_sync/config_sync.hpp"
#include "core/crypto/crypto.hpp"
#include "core/ipc/framed_transport.hpp"
#include "core/ipc/proto_wire.hpp"
#include "core/os_abstraction/os_governor.hpp"
#include "core/telemetry/telemetry.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include <csignal>
#endif

namespace {

std::atomic<bool> g_running{true};
std::unique_ptr<aidu::ipc::IpcServer> g_server;
std::filesystem::path g_service_config_path = "config.toml";

#ifdef _WIN32
SERVICE_STATUS_HANDLE g_svc_status_handle = nullptr;
SERVICE_STATUS g_svc_status{};

void set_service_state(DWORD state, DWORD exit_code = NO_ERROR, DWORD wait_hint = 0) {
    g_svc_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_svc_status.dwCurrentState = state;
    g_svc_status.dwControlsAccepted = (state == SERVICE_RUNNING)
        ? (SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN | SERVICE_ACCEPT_PRESHUTDOWN)
        : 0;
    g_svc_status.dwWin32ExitCode = exit_code;
    g_svc_status.dwWaitHint = wait_hint;
    if (g_svc_status_handle) SetServiceStatus(g_svc_status_handle, &g_svc_status);
}

DWORD WINAPI broker_service_ctrl_handler(DWORD ctrl, DWORD, LPVOID, LPVOID) {
    switch (ctrl) {
        case SERVICE_CONTROL_PRESHUTDOWN:
            set_service_state(SERVICE_STOP_PENDING, NO_ERROR, 60000);
            aidu::broker::execute_vbox_hook("pre_shutdown", "{}");
            g_running.store(false);
            if (g_server) g_server->stop();
            return NO_ERROR;
        case SERVICE_CONTROL_STOP:
        case SERVICE_CONTROL_SHUTDOWN:
            set_service_state(SERVICE_STOP_PENDING, NO_ERROR, 5000);
            g_running.store(false);
            if (g_server) g_server->stop();
            return NO_ERROR;
        case SERVICE_CONTROL_INTERROGATE:
            return NO_ERROR;
        default:
            return ERROR_CALL_NOT_IMPLEMENTED;
    }
}
#endif

uint64_t now_ms() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
}

#ifndef _WIN32
void on_signal(int) {
    g_running.store(false);
    if (g_server) g_server->stop();
}
#endif

struct BrokerRuntime {
    aidu::config::ConfigSync cfg;
    aidu::broker::ScopeVerifier verifier;
    aidu::broker::AuditLog audit;
    aidu::broker::VramArbiter vram;
    aidu::broker::KillSwitch kill_switch;
    std::unique_ptr<aidu::os::BudgetHandle> sandbox_budget;
    uint64_t session_epoch = 1;

    explicit BrokerRuntime(const std::filesystem::path& config_path)
        : cfg(config_path), audit(resolve_audit_path(config_path)) {}

    static std::filesystem::path resolve_audit_path(const std::filesystem::path& config_path) {
        aidu::config::ConfigSync tmp(config_path);
        std::string err;
        if (tmp.load(err)) {
            auto snap = tmp.snapshot();
            std::string key = "paths." + aidu::config::ConfigSync::active_os_key() + ".audit_db";
            if (const auto* v = aidu::config::get_by_dotted_key(snap, key); v && v->is_string()) {
                return std::filesystem::path(std::get<std::string>(v->data));
            }
        }
        return config_path.parent_path() / "var" / "state" / "audit.db";
    }

    bool init(std::string& err) {
        if (!cfg.load(err)) return false;
        apply_config(cfg.snapshot());
        cfg.start_watching([this](const aidu::config::TomlTable& tbl, const std::string&, uint64_t) {
            apply_config(tbl);
        });

        aidu::os::MemoryBudget b;
        b.unit_name = "full_access_sandbox";
        b.soft_ram_mb = 1024;
        b.hard_ram_mb = 2048;
        b.kill_on_close = true;
        sandbox_budget = aidu::os::create_budget_group(b, err);

        // Load or generate local broker Ed25519 issuer pubkey from state/broker_issuer.pub
        auto pub_path = cfg.path().parent_path() / "var" / "state" / "broker_issuer.pub";
        if (std::filesystem::exists(pub_path)) {
            std::ifstream ifs(pub_path);
            std::string hex;
            std::getline(ifs, hex);
            if (hex.size() == 64) {
                auto bytes = aidu::crypto::from_hex(hex);
                aidu::crypto::Ed25519PublicKey pk{};
                std::copy_n(bytes.begin(), 32, pk.begin());
                verifier.add_trusted_key(pk);
            }
        }

        kill_switch.start([this](const std::string& source, const std::string& reason) {
            if (sandbox_budget) sandbox_budget->terminate_all(9);
            verifier.revoke_all_before(now_ms());
            vram.revoke_all_leases();
            std::string h;
            audit.append("kill-switch", source, "KILL_SWITCH", "*", true, reason, h);
        });
        std::string startup_hash;
        audit.append("broker-boot", "system", "broker.startup",
                     aidu::config::ConfigSync::active_os_key(), true,
                     "broker initialized", startup_hash);
        return true;
    }

    void apply_config(const aidu::config::TomlTable& tbl) {
        if (const auto* dp = aidu::config::get_by_dotted_key(tbl, "mcp.servers.full_access.deny_paths");
            dp && dp->is_array()) {
            std::vector<std::string> paths;
            for (const auto& item : *dp->as_array()) {
                if (item.is_string()) paths.push_back(std::get<std::string>(item.data));
            }
            verifier.set_deny_paths(std::move(paths));
        }
        if (const auto* rw = aidu::config::get_by_dotted_key(tbl, "security.broker.replay_window_sec");
            rw && rw->is_int()) {
            verifier.set_replay_window_sec(static_cast<uint64_t>(std::get<int64_t>(rw->data)));
        }
        aidu::broker::VramPolicyConfig vc;
        if (const auto* v = aidu::config::get_by_dotted_key(tbl, "runners.global.vram_policy"); v && v->is_string()) {
            vc.policy = std::get<std::string>(v->data);
        }
        if (const auto* v = aidu::config::get_by_dotted_key(tbl, "runners.global.fallback_to_api_on_deny"); v && v->is_bool()) {
            vc.fallback_to_api_on_deny = std::get<bool>(v->data);
        }
        if (const auto* v = aidu::config::get_by_dotted_key(tbl, "runners.global.vram_safety_headroom_mb"); v && v->is_int()) {
            vc.safety_headroom_mb = static_cast<uint64_t>(std::get<int64_t>(v->data));
        }
        if (const auto* v = aidu::config::get_by_dotted_key(tbl, "runners.global.ask_timeout_sec"); v && v->is_int()) {
            vc.ask_timeout_ms = static_cast<uint64_t>(std::get<int64_t>(v->data)) * 1000ULL;
        }
        if (const auto* v = aidu::config::get_by_dotted_key(tbl, "memory_governance.budgets.runners_total.hard_vram_mb");
            v && v->is_int()) {
            vc.hard_vram_mb = static_cast<uint64_t>(std::get<int64_t>(v->data));
        }
        vram.configure(vc);
    }

    void handle_client(std::unique_ptr<aidu::ipc::FramedConnection> conn) {
        aidu::ipc::Frame frame;
        while (g_running.load() && conn->recv_frame(frame)) {
            auto env = aidu::ipc::EnvelopeMsg::decode(frame.payload);
            if (!env) break;

            aidu::ipc::EnvelopeMsg reply;
            reply.seq = env->seq;
            reply.idempotency_key = env->idempotency_key;
            reply.session_epoch = session_epoch;

            if (env->kind == aidu::ipc::EnvelopeMsg::BodyKind::Hello) {
                reply.kind = aidu::ipc::EnvelopeMsg::BodyKind::HelloAck;
                reply.hello_ack = {session_epoch, cfg.current_rev(), cfg.current_sha256(),
                                   aidu::config::ConfigSync::active_os_key()};
            } else if (env->kind == aidu::ipc::EnvelopeMsg::BodyKind::PingMs) {
                reply.kind = aidu::ipc::EnvelopeMsg::BodyKind::Pong;
                reply.pong_ms = env->ping_ms;
                reply.pong_epoch = session_epoch;
            } else if (env->action == "privileged_exec") {
                reply.kind = aidu::ipc::EnvelopeMsg::BodyKind::Payload;
                auto req = aidu::ipc::PrivilegedActionReqMsg::decode(env->payload);
                aidu::ipc::PrivilegedActionRespMsg resp;
                if (!req) {
                    resp.allowed = false;
                    resp.exit_code = 1;
                    resp.error = "malformed PrivilegedActionRequest";
                } else {
                    std::string req_scope = req->action_type;
                    auto vr = verifier.verify(req->token, req_scope, req->target, now_ms());
                    if (!vr.ok) {
                        resp.allowed = false;
                        resp.exit_code = 13;
                        resp.error = "ERR_UNAUTHORIZED: " + vr.reason;
                        audit.append(req->caller_trace_id, req->token.subject, req->action_type,
                                     req->target, false, vr.reason, resp.audit_hash);
                    } else {
                        aidu::broker::ExecResult er;
                        if (req->action_type.rfind("fs.", 0) == 0) {
                            er = aidu::broker::execute_fs_action(req->action_type, req->target, req->arguments_json);
                        } else if (req->action_type.rfind("proc.", 0) == 0) {
                            er = aidu::broker::execute_proc_action(req->action_type, req->target, req->arguments_json,
                                                                   sandbox_budget.get());
                        } else if (req->action_type == "gui.input") {
                            er = aidu::broker::execute_gui_input_action(req->target, req->arguments_json);
                        } else if (req->action_type == "vbox.hook") {
                            er = aidu::broker::execute_vbox_hook(req->target, req->arguments_json);
                        } else {
                            er = {1, "", "unsupported action_type: " + req->action_type};
                        }
                        resp.allowed = true;
                        resp.exit_code = er.exit_code;
                        resp.output = std::move(er.output);
                        resp.error = std::move(er.error);
                        audit.append(req->caller_trace_id, req->token.subject, req->action_type,
                                     req->target, true, "exit=" + std::to_string(resp.exit_code),
                                     resp.audit_hash);
                    }
                }
                reply.payload = resp.encode();
            } else if (env->action == "vram_lease") {
                reply.kind = aidu::ipc::EnvelopeMsg::BodyKind::Payload;
                auto req = aidu::ipc::VramLeaseReqMsg::decode(env->payload);
                if (req) {
                    auto resp = vram.request_lease(*req);
                    reply.payload = resp.encode();
                }
            } else if (env->action == "kill_switch") {
                kill_switch.trigger("ipc", env->raw_json.empty() ? "IPC trigger" : env->raw_json);
                reply.kind = aidu::ipc::EnvelopeMsg::BodyKind::Method;
                reply.raw_json = "{\"ok\":true,\"action\":\"kill_switch_triggered\"}";
            } else if (env->action == "verify_audit") {
                size_t count = 0;
                std::string aerr;
                bool ok = audit.verify_chain(count, aerr);
                reply.kind = aidu::ipc::EnvelopeMsg::BodyKind::Method;
                reply.raw_json = std::string("{\"valid\":") + (ok ? "true" : "false") +
                                 ",\"entries\":" + std::to_string(count) +
                                 ",\"error\":\"" + aerr + "\"}";
            } else {
                reply.kind = aidu::ipc::EnvelopeMsg::BodyKind::Error;
                reply.error = {"UNKNOWN_ACTION", env->action, false};
            }

            auto bytes = reply.encode();
            if (!conn->send_frame(frame.stream_id, aidu::ipc::kFlagResp, bytes)) break;
        }
    }
};

} // namespace

int run_broker_loop(const std::filesystem::path& config_path, bool is_windows_service) {
    BrokerRuntime rt(config_path);
    std::string err;
    if (!rt.init(err)) {
        std::cerr << "aidu-broker init failed: " << err << "\n";
        return 1;
    }

    std::string endpoint;
    auto snap = rt.cfg.snapshot();
    std::string ep_key = "paths." + aidu::config::ConfigSync::active_os_key() + ".ipc_broker";
    if (const auto* v = aidu::config::get_by_dotted_key(snap, ep_key); v && v->is_string()) {
        endpoint = std::get<std::string>(v->data);
    } else {
#ifdef _WIN32
        endpoint = "\\\\.\\pipe\\aidu-broker-v1";
#else
        endpoint = "/run/aidu/broker.sock";
#endif
    }

#ifndef _WIN32
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
#endif

    g_server = aidu::ipc::create_platform_server();
    if (!g_server->start(endpoint)) {
        std::cerr << "aidu-broker failed listening on " << endpoint << "\n";
        return 1;
    }
    std::cout << "aidu-broker listening on " << endpoint << " (epoch=" << rt.session_epoch << ")\n";
#ifdef _WIN32
    if (is_windows_service) set_service_state(SERVICE_RUNNING);
#else
    (void)is_windows_service;
#endif

    while (g_running.load()) {
        auto conn = g_server->accept_one();
        if (!conn) break;
        std::thread([&rt, c = std::move(conn)]() mutable {
            rt.handle_client(std::move(c));
        }).detach();
    }
    return 0;
}

#ifdef _WIN32
void WINAPI broker_service_main(DWORD, LPWSTR*) {
    g_svc_status_handle = RegisterServiceCtrlHandlerExW(
        L"AiDualOSBroker", broker_service_ctrl_handler, nullptr);
    if (!g_svc_status_handle) return;
    set_service_state(SERVICE_START_PENDING, NO_ERROR, 3000);
    int rc = run_broker_loop(g_service_config_path, true);
    set_service_state(SERVICE_STOPPED, rc == 0 ? NO_ERROR : ERROR_SERVICE_SPECIFIC_ERROR);
}
#endif

int main(int argc, char** argv) {
    std::filesystem::path config_path = "config.toml";
    bool run_as_service = false;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--config" && i + 1 < argc) {
            config_path = argv[++i];
        } else if (arg == "--service") {
            run_as_service = true;
        } else if (arg == "--verify-audit") {
            BrokerRuntime rt(config_path);
            size_t count = 0;
            std::string err;
            bool ok = rt.audit.verify_chain(count, err);
            std::cout << (ok ? "AUDIT_OK entries=" : "AUDIT_FAIL ") << (ok ? std::to_string(count) : err) << "\n";
            return ok ? 0 : 1;
        }
    }

#ifdef _WIN32
    if (run_as_service) {
        g_service_config_path = config_path;
        wchar_t svc_name[] = L"AiDualOSBroker";
        SERVICE_TABLE_ENTRYW table[] = {
            {svc_name, broker_service_main},
            {nullptr, nullptr}
        };
        if (!StartServiceCtrlDispatcherW(table)) {
            std::cerr << "StartServiceCtrlDispatcherW failed: " << GetLastError() << "\n";
            return 1;
        }
        return 0;
    }
#else
    (void)run_as_service;
#endif

    return run_broker_loop(config_path, false);
}
