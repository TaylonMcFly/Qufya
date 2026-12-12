#include "core/config_sync/config_sync.hpp"
#include "core/ipc/framed_transport.hpp"
#include "core/ipc/proto_wire.hpp"
#include "core/telemetry/telemetry.hpp"

#include <chrono>
#include <charconv>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <optional>
#include <random>
#include <regex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {

uint64_t now_ms() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
}

void print_usage() {
    std::cout << "aidu - AiDualOS Native CLI (settings.ini, legacy config.toml)\n"
              << "Usage:\n"
              << "  aidu [--config PATH] config get <dotted.key>\n"
              << "  aidu [--config PATH] config set <dotted.key> <value>\n"
              << "  aidu [--config PATH] config validate|migrate\n"
              << "  aidu [--config PATH] route <show|resolve> [role] [task_kind] [module] [effort]\n"
              << "  aidu [--config PATH] telemetry\n"
              << "  aidu [--config PATH] status\n"
              << "  aidu [--config PATH] ping [broker|orchestrator]\n"
              << "  aidu [--config PATH] kill-switch [reason]\n"
              << "  aidu [--config PATH] audit verify\n"
              << "  aidu [--config PATH] chat [--cwd PATH] [--thread-id ID] [--model ID]\n"
              << "      [--allow-write] [--allow-test] <prompt>\n"
              << "      ID is a local GGUF profile ID. An existing thread can reuse its model.\n"
              << "      Project prompts: /news [topic], /extract URL [URL ...]\n"
              << "  aidu [--config PATH] threads [list|show ID] [--cwd PATH]\n"
              << "  aidu [--config PATH] tasks [list [--cwd PATH]|show ID|cancel ID]\n"
              << "  aidu [--config PATH] tasks events ID --thread-id ID [--cwd PATH] [--before-index N]\n"
              << "  aidu [--config PATH] worktree create --thread-id ID [--cwd PATH] [--without-changes]\n"
              << "  aidu [--config PATH] worktree switch --thread-id ID --to PATH [--cwd PATH]\n"
              << "  aidu [--config PATH] worktree transfer-preview --thread-id ID [--cwd PATH]\n"
              << "  aidu [--config PATH] worktree transfer-apply --thread-id ID --to PATH --digest HASH [--cwd PATH]\n"
              << "  aidu [--config PATH] voice transcribe WAV --thread-id ID [--cwd PATH] [--language NAME] [--accuracy]\n"
              << "  aidu [--config PATH] voice read-reply --thread-id ID [--cwd PATH] [--language auto|en|ru]\n"
              << "  aidu [--config PATH] worktree handoffs --thread-id ID [--cwd PATH]\n"
              << "  aidu [--config PATH] worktree status --thread-id ID --operation-id ID [--cwd PATH]\n"
              << "  aidu [--config PATH] mcp <list|call> [server] [tool] [args_json]\n"
              << "  aidu [--config PATH] runner <status|unload> [runner_id]\n"
              << "  aidu [--config PATH] vm <status|sync|pre_shutdown|post_boot>\n";
}

std::string resolve_ipc_endpoint(const aidu::config::TomlTable& tbl, const std::string& which) {
    std::string key = "paths." + aidu::config::ConfigSync::active_os_key() + ".ipc_" + which;
    if (const auto* v = aidu::config::get_by_dotted_key(tbl, key); v && v->is_string()) {
        return std::get<std::string>(v->data);
    }
#ifdef _WIN32
    return which == "broker" ? "\\\\.\\pipe\\aidu-broker-v1" : "\\\\.\\pipe\\aidu-orch-v1";
#else
    return which == "broker" ? "/run/aidu/broker.sock" : "/run/aidu/orch.sock";
#endif
}

std::string json_escape(const std::string& s) {
    constexpr char hex[] = "0123456789abcdef";
    std::string out = "\"";
    for (unsigned char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c < 0x20) {
            out += "\\u00";
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 15]);
        } else out.push_back(static_cast<char>(c));
    }
    out.push_back('"');
    return out;
}

std::filesystem::path utf8_path(std::string_view text) {
    return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

std::string path_text(const std::filesystem::path& path) {
    const auto utf8 = path.u8string();
    return {utf8.begin(), utf8.end()};
}

std::atomic<bool> g_cancel_requested{false};
std::mutex g_task_mu;
std::string g_active_task_id;

void on_interrupt(int) { g_cancel_requested.store(true); }

std::string stable_project_thread(const std::filesystem::path& root) {
    const auto text = root.generic_u8string();
    uint64_t hash = 1469598103934665603ull;
    for (unsigned char ch : text) {
        hash ^= static_cast<uint64_t>(std::tolower(ch));
        hash *= 1099511628211ull;
    }
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(hash));
    return std::string("project-") + buf;
}

std::string unique_request_id() {
    std::random_device random;
    char buf[33]{};
    std::snprintf(buf, sizeof(buf), "%08x%08x%08x%08x",
                  static_cast<unsigned int>(random()), static_cast<unsigned int>(random()),
                  static_cast<unsigned int>(random()), static_cast<unsigned int>(random()));
    return buf;
}

bool read_json_code_unit(std::string_view& input, uint32_t& code) {
    if (input.size() < 4) return false;
    const auto parsed = std::from_chars(input.data(), input.data() + 4, code, 16);
    if (parsed.ec != std::errc{} || parsed.ptr != input.data() + 4) return false;
    input.remove_prefix(4);
    return true;
}

void append_utf8(std::string& out, uint32_t code) {
    if (code <= 0x7f) {
        out.push_back(static_cast<char>(code));
    } else {
        const int width = code <= 0x7ff ? 2 : code <= 0xffff ? 3 : 4;
        const auto lead = width == 2 ? 0xc0u : width == 3 ? 0xe0u : 0xf0u;
        out.push_back(static_cast<char>(lead | (code >> (6 * (width - 1)))));
        for (int shift = 6 * (width - 2); shift >= 0; shift -= 6) {
            out.push_back(static_cast<char>(0x80u | ((code >> shift) & 0x3fu)));
        }
    }
}

std::optional<std::string> read_json_string(std::string_view& input) {
    if (!input.starts_with('"')) return std::nullopt;
    input.remove_prefix(1);
    std::string out;
    while (!input.empty()) {
        const char ch = input.front();
        input.remove_prefix(1);
        if (ch == '"') return out;
        if (ch != '\\') {
            out.push_back(ch);
            continue;
        }
        if (input.empty()) return std::nullopt;
        const char escape = input.front();
        input.remove_prefix(1);
        switch (escape) {
        case '"': case '\\': case '/': out.push_back(escape); break;
        case 'n': out.push_back('\n'); break;
        case 'r': out.push_back('\r'); break;
        case 't': out.push_back('\t'); break;
        case 'b': out.push_back('\b'); break;
        case 'f': out.push_back('\f'); break;
        case 'u': {
            uint32_t code = 0;
            if (!read_json_code_unit(input, code)) return std::nullopt;
            if (code >= 0xd800 && code <= 0xdbff) {
                uint32_t low = 0;
                if (!input.starts_with("\\u")) return std::nullopt;
                input.remove_prefix(2);
                if (!read_json_code_unit(input, low) || low < 0xdc00 || low > 0xdfff) return std::nullopt;
                code = 0x10000 + ((code - 0xd800) << 10) + (low - 0xdc00);
            } else if (code >= 0xdc00 && code <= 0xdfff) {
                return std::nullopt;
            }
            append_utf8(out, code);
            break;
        }
        default: return std::nullopt;
        }
    }
    return std::nullopt;
}

std::string_view json_member(std::string_view input, std::string_view key) {
    // Scan top-level object members. Tool output can contain quoted field names.
    const auto first = input.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos || input[first] != '{') return {};
    int depth = 0;
    while (!input.empty()) {
        if (input.starts_with('"')) {
            auto word = read_json_string(input);
            if (!word) return {};
            const auto next = input.find_first_not_of(" \t\r\n");
            if (depth == 1 && *word == key && next != std::string_view::npos && input[next] == ':') {
                input.remove_prefix(next + 1);
                const auto value = input.find_first_not_of(" \t\r\n");
                return value == std::string_view::npos ? std::string_view{} : input.substr(value);
            }
        } else {
            const char ch = input.front();
            if (ch == '{' || ch == '[') ++depth;
            if ((ch == '}' || ch == ']') && --depth == 0) return {};
            input.remove_prefix(1);
        }
    }
    return {};
}

std::string json_string(std::string_view object, std::string_view key) {
    auto value = json_member(object, key);
    return read_json_string(value).value_or("");
}

std::optional<std::string> ipc_action_json(const std::string& endpoint, const std::string& action,
                                           const std::string& body, std::string* service_error = nullptr) {
    auto conn = aidu::ipc::connect_platform_client(endpoint, 1200);
    if (!conn) return std::nullopt;
    aidu::ipc::EnvelopeMsg env;
    env.seq = now_ms();
    env.action = action;
    env.raw_json = body;
    if (!conn->send_frame(0, aidu::ipc::kFlagReq, env.encode())) return std::nullopt;
    aidu::ipc::Frame response;
    if (!conn->recv_frame(response)) return std::nullopt;
    auto decoded = aidu::ipc::EnvelopeMsg::decode(response.payload);
    if (!decoded) return std::nullopt;
    if (decoded->kind == aidu::ipc::EnvelopeMsg::BodyKind::Error) {
        if (service_error) *service_error = decoded->error.code + ": " + decoded->error.message;
        return std::nullopt;
    }
    return decoded->raw_json;
}

#ifdef _WIN32
std::wstring widen_utf8(const std::string& text) {
    if (text.empty()) return {};
    const auto length = static_cast<int>(text.size());
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), length, nullptr, 0);
    if (!size) return {};
    std::wstring result(size, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), length, result.data(), size);
    return result;
}

std::string narrow_utf8(const wchar_t* text) {
    const int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (!size) return {};
    std::string result(size, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, result.data(), size, nullptr, nullptr);
    result.pop_back();
    return result;
}

class ConsoleOutputCodePage {
public:
    ConsoleOutputCodePage() {
        DWORD mode = 0;
        if (GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &mode) ||
            GetConsoleMode(GetStdHandle(STD_ERROR_HANDLE), &mode)) {
            previous_ = GetConsoleOutputCP();
            if (previous_ != CP_UTF8) SetConsoleOutputCP(CP_UTF8);
        }
    }

    ~ConsoleOutputCodePage() {
        if (previous_ && previous_ != CP_UTF8) {
            std::cout.flush();
            std::cerr.flush();
            SetConsoleOutputCP(previous_);
        }
    }

private:
    UINT previous_ = 0;
};

std::string quote_win_arg(const std::string& arg) {
    if (!arg.empty() && arg.find_first_of(" \t\n\v\"") == std::string::npos) {
        return arg;
    }
    std::string out = "\"";
    for (auto it = arg.begin();; ++it) {
        size_t backslashes = 0;
        while (it != arg.end() && *it == '\\') {
            ++backslashes;
            ++it;
        }
        if (it == arg.end()) {
            out.append(backslashes * 2, '\\');
            break;
        }
        if (*it == '"') {
            out.append(backslashes * 2 + 1, '\\');
            out.push_back('"');
        } else {
            out.append(backslashes, '\\');
            out.push_back(*it);
        }
    }
    out.push_back('"');
    return out;
}

std::filesystem::path find_venv_python_win(const std::filesystem::path& root, std::filesystem::path& out_repo_root) {
    std::vector<std::filesystem::path> bases = {root, std::filesystem::current_path()};
    wchar_t exe_buf[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(nullptr, exe_buf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        std::filesystem::path p = std::filesystem::path(exe_buf).parent_path();
        for (int i = 0; i < 4 && !p.empty(); ++i) {
            bases.push_back(p);
            p = p.parent_path();
        }
    }
    std::error_code ec;
    for (const auto& base : bases) {
        auto candidate = base / ".venv" / "Scripts" / "python.exe";
        if (std::filesystem::is_regular_file(candidate, ec)) {
            out_repo_root = base;
            return candidate;
        }
    }
    out_repo_root = std::filesystem::is_directory(root / "orchestrator", ec) ? root : std::filesystem::current_path();
    return "python.exe";
}
#endif

int run_python_bridge(const std::filesystem::path& root, const std::vector<std::string>& args) {
#ifdef _WIN32
    std::filesystem::path repo_root;
    std::filesystem::path py_exe = find_venv_python_win(root, repo_root);
    std::vector<std::string> argv_full = {path_text(py_exe), "-m", "orchestrator.cli"};
    argv_full.insert(argv_full.end(), args.begin(), args.end());

    std::string cmdline;
    for (size_t i = 0; i < argv_full.size(); ++i) {
        if (i > 0) cmdline.push_back(' ');
        cmdline += quote_win_arg(argv_full[i]);
    }

    auto wide_cmdline = widen_utf8(cmdline);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::error_code ec;
    auto wd = std::filesystem::is_directory(repo_root / "orchestrator", ec)
                  ? repo_root
                  : std::filesystem::current_path();

    if (!CreateProcessW(nullptr, wide_cmdline.data(), nullptr, nullptr, TRUE, 0, nullptr, wd.c_str(), &si, &pi)) {
        std::cerr << "Failed to spawn Python CLI bridge (" << path_text(py_exe) << "): err=" << GetLastError() << "\n";
        return 1;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return static_cast<int>(exit_code);
#else
    std::filesystem::path py = root / ".venv" / "bin" / "python";
    std::string exe = std::filesystem::exists(py) ? py.string() : "python3";
    pid_t pid = fork();
    if (pid == 0) {
        std::vector<std::string> argv_full = {exe, "-m", "orchestrator.cli"};
        argv_full.insert(argv_full.end(), args.begin(), args.end());
        std::vector<char*> c_argv;
        c_argv.reserve(argv_full.size() + 1);
        for (auto& s : argv_full) c_argv.push_back(s.data());
        c_argv.push_back(nullptr);
        execvp(exe.c_str(), c_argv.data());
        _exit(127);
    }
    if (pid < 0) return 1;
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) return 1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
#endif
}

} // namespace

int run_cli(int argc, char** argv) {
    std::filesystem::path config_path = "config.toml";
    int idx = 1;
    if (idx + 1 < argc && std::string(argv[idx]) == "--config") {
        config_path = utf8_path(argv[idx + 1]);
        idx += 2;
    }
    if (idx >= argc) {
        print_usage();
        return 1;
    }

    std::string cmd = argv[idx++];
    aidu::config::ConfigSync cfg(config_path);
    std::string err;

    if (cmd == "config") {
        if (idx >= argc) { print_usage(); return 1; }
        std::string sub = argv[idx++];
        if (!(sub == "migrate" ? cfg.load_desktop(err) : cfg.load(err))) {
            std::cerr << "Error loading " << path_text(config_path) << ": " << err << "\n";
            return 1;
        }
        if (sub == "migrate") {
            std::cout << "Active settings: " << path_text(cfg.path()) << "\n";
            return 0;
        }
        if (sub == "validate") {
            std::cout << "VALID sha256=" << cfg.current_sha256() << "\n";
            return 0;
        }
        if (sub == "get" && idx < argc) {
            auto val = cfg.get_value(argv[idx]);
            if (!val) {
                std::cerr << "Key not found: " << argv[idx] << "\n";
                return 2;
            }
            std::cout << val->to_display_string() << "\n";
            return 0;
        }
        if (sub == "set" && idx + 1 < argc) {
            if (!cfg.set_value(argv[idx], argv[idx + 1], err)) {
                std::cerr << "Set failed: " << err << "\n";
                return 1;
            }
            std::cout << "UPDATED " << argv[idx] << " sha256=" << cfg.current_sha256() << "\n";
            return 0;
        }
        print_usage();
        return 1;
    }

    if (cmd == "telemetry") {
        auto mem = aidu::telemetry::query_system_memory();
        auto gpu = aidu::telemetry::query_gpu_readonly();
        std::cout << "RAM: " << mem.used_ram_mb << " / " << mem.total_ram_mb << " MB (avail "
                  << mem.available_ram_mb << " MB)\n";
        if (gpu.available) {
            std::cout << "GPU [" << gpu.backend << "]: " << gpu.name << " | VRAM "
                      << gpu.used_vram_mb << " / " << gpu.total_vram_mb << " MB (free "
                      << gpu.free_vram_mb << " MB) | Temp " << gpu.temperature_c << " C\n";
        } else {
            std::cout << "GPU: unavailable\n";
        }
        return 0;
    }

    if (cmd == "status") {
        if (!cfg.load(err)) { std::cerr << err << "\n"; return 1; }
        for (const std::string& svc : {"broker", "orchestrator"}) {
            std::string ep = resolve_ipc_endpoint(cfg.snapshot(), svc);
            auto conn = aidu::ipc::connect_platform_client(ep, 600);
            if (!conn) {
                std::cout << svc << ": OFFLINE (" << ep << ")\n";
                continue;
            }
            aidu::ipc::EnvelopeMsg env;
            env.seq = 1;
            env.kind = aidu::ipc::EnvelopeMsg::BodyKind::PingMs;
            env.ping_ms = now_ms();
            auto bytes = env.encode();
            if (conn->send_frame(0, aidu::ipc::kFlagReq, bytes)) {
                aidu::ipc::Frame resp;
                if (conn->recv_frame(resp)) {
                    auto dec = aidu::ipc::EnvelopeMsg::decode(resp.payload);
                    if (dec && dec->kind == aidu::ipc::EnvelopeMsg::BodyKind::Pong) {
                        std::cout << svc << ": ONLINE (epoch=" << dec->pong_epoch
                                  << ", rtt_ms=" << (now_ms() - dec->pong_ms) << ")\n";
                        continue;
                    }
                }
            }
            std::cout << svc << ": UNRESPONSIVE\n";
        }
        return 0;
    }

    if (cmd == "ping" || cmd == "kill-switch" || cmd == "audit") {
        if (!cfg.load(err)) {
            std::cerr << "Config load failed: " << err << "\n";
            return 1;
        }
        std::string target = "broker";
        if (cmd == "ping" && idx < argc) target = argv[idx];
        std::string ep = resolve_ipc_endpoint(cfg.snapshot(), target);
        auto conn = aidu::ipc::connect_platform_client(ep, 2500);
        if (!conn) {
            std::cerr << "Cannot connect to " << target << " at " << ep << "\n";
            return 2;
        }
        aidu::ipc::EnvelopeMsg env;
        env.seq = 1;
        if (cmd == "ping") {
            env.kind = aidu::ipc::EnvelopeMsg::BodyKind::PingMs;
            env.ping_ms = now_ms();
        } else if (cmd == "kill-switch") {
            env.action = "kill_switch";
            env.raw_json = idx < argc ? argv[idx] : "cli kill-switch";
        } else {
            env.action = "verify_audit";
        }
        auto bytes = env.encode();
        if (!conn->send_frame(0, aidu::ipc::kFlagReq, bytes)) return 1;
        aidu::ipc::Frame resp;
        if (!conn->recv_frame(resp)) return 1;
        auto dec = aidu::ipc::EnvelopeMsg::decode(resp.payload);
        if (!dec) return 1;
        if (dec->kind == aidu::ipc::EnvelopeMsg::BodyKind::Pong) {
            std::cout << "PONG from " << target << " epoch=" << dec->pong_epoch
                      << " rtt_ms=" << (now_ms() - dec->pong_ms) << "\n";
            return 0;
        }
        std::cout << dec->raw_json << "\n";
        return 0;
    }

    if (cmd == "mcp" || cmd == "runner") {
        if (!cfg.load(err)) { std::cerr << err << "\n"; return 1; }
        std::string ep = resolve_ipc_endpoint(cfg.snapshot(), "orchestrator");
        auto conn = aidu::ipc::connect_platform_client(ep, 2500);
        if (!conn) { std::cerr << "Orchestrator offline at " << ep << "\n"; return 2; }
        aidu::ipc::EnvelopeMsg env;
        env.seq = 1;
        std::string sub = idx < argc ? argv[idx++] : "status";
        if (cmd == "mcp") {
            if (sub == "list") {
                env.action = "mcp_list";
            } else if (sub == "call" && idx + 1 < argc) {
                env.action = "mcp_call";
                std::string srv = argv[idx++];
                std::string tool = argv[idx++];
                std::string args = idx < argc ? argv[idx++] : "{}";
                env.raw_json = "{\"server\":" + json_escape(srv) + ",\"tool\":" + json_escape(tool) + ",\"arguments\":" + args + "}";
            } else {
                print_usage();
                return 1;
            }
        } else {
            if (sub == "status") env.action = "runner_status";
            else if (sub == "unload") {
                env.action = "runner_unload";
                std::string rid = idx < argc ? argv[idx++] : "all";
                env.raw_json = "{\"runner_id\":" + json_escape(rid) + "}";
            } else {
                print_usage();
                return 1;
            }
        }
        auto bytes = env.encode();
        if (!conn->send_frame(0, aidu::ipc::kFlagReq, bytes)) return 1;
        aidu::ipc::Frame resp;
        if (!conn->recv_frame(resp)) return 1;
        auto dec = aidu::ipc::EnvelopeMsg::decode(resp.payload);
        if (!dec) return 1;
        if (dec->kind == aidu::ipc::EnvelopeMsg::BodyKind::Error) {
            std::cerr << dec->error.code << ": " << dec->error.message << "\n";
            return 1;
        }
        std::cout << dec->raw_json << "\n";
        return 0;
    }

    if (cmd == "threads" && cfg.load(err)) {
        std::string op = idx < argc ? argv[idx++] : "list";
        std::filesystem::path cwd = std::filesystem::current_path();
        std::string thread_id;
        if (op == "show" && idx < argc) thread_id = argv[idx++];
        while (idx < argc) {
            const std::string arg = argv[idx++];
            if ((arg == "--cwd" || arg == "-C") && idx < argc) cwd = utf8_path(argv[idx++]);
            else if (arg == "show" && idx < argc) thread_id = argv[idx++];
            else if (thread_id.empty() && op != "list" && op != "show") thread_id = op;
        }
        std::error_code ec;
        cwd = std::filesystem::weakly_canonical(cwd, ec);
        if (ec) cwd = std::filesystem::absolute(cwd);
        const std::string ep = resolve_ipc_endpoint(cfg.snapshot(), "orchestrator");
        std::optional<std::string> response;
        if (op == "show" || !thread_id.empty()) {
            if (thread_id.empty()) { std::cerr << "Usage: aidu threads show <thread-id>\n"; return 2; }
            response = ipc_action_json(ep, "thread_load", "{\"thread_id\":" + json_escape(thread_id) + "}");
        } else {
            response = ipc_action_json(ep, "thread_list", "{\"project_root\":" + json_escape(path_text(cwd)) + "}");
        }
        if (!response) { std::cerr << "Cannot reach the canonical AiDualOS orchestrator.\n"; return 2; }
        std::cout << *response << "\n";
        return 0;
    }

    if (cmd == "tasks" && cfg.load(err)) {
        std::string op = idx < argc ? argv[idx++] : "list";
        std::string task_id;
        if ((op == "show" || op == "cancel" || op == "events") && idx < argc) task_id = argv[idx++];
        std::filesystem::path cwd = std::filesystem::current_path();
        std::string thread_id, before_index;
        while (idx < argc) {
            const std::string arg = argv[idx++];
            if ((arg == "--cwd" || arg == "-C") && idx < argc) cwd = utf8_path(argv[idx++]);
            else if (op == "events" && arg == "--thread-id" && idx < argc) thread_id = argv[idx++];
            else if (op == "events" && arg == "--before-index" && idx < argc) before_index = argv[idx++];
            else if (task_id.empty() && op != "list") task_id = arg;
            else if (op == "events") { std::cerr << "Unknown or incomplete events option: " << arg << "\n"; return 2; }
        }
        std::error_code ec;
        cwd = std::filesystem::weakly_canonical(cwd, ec);
        if (ec) cwd = std::filesystem::absolute(cwd);
        const std::string ep = resolve_ipc_endpoint(cfg.snapshot(), "orchestrator");
        std::optional<std::string> response;
        std::string service_error;
        if (op == "show") {
            if (task_id.empty()) { std::cerr << "Usage: aidu tasks show <task-id>\n"; return 2; }
            response = ipc_action_json(ep, "task_load", "{\"task_id\":" + json_escape(task_id) + "}");
        } else if (op == "cancel") {
            if (task_id.empty()) { std::cerr << "Usage: aidu tasks cancel <task-id>\n"; return 2; }
            response = ipc_action_json(ep, "agent_cancel", "{\"task_id\":" + json_escape(task_id) + "}");
        } else if (op == "list") {
            response = ipc_action_json(ep, "task_list", "{\"project_root\":" + json_escape(path_text(cwd)) + "}");
        } else if (op == "events") {
            if (task_id.empty() || thread_id.empty()) {
                std::cerr << "Usage: aidu tasks events <task-id> --thread-id <thread-id> [--cwd PATH] [--before-index N]\n";
                return 2;
            }
            if (!before_index.empty()) {
                std::int64_t parsed = 0;
                const auto parsed_result = std::from_chars(before_index.data(), before_index.data() + before_index.size(), parsed);
                if (parsed_result.ec != std::errc{} || parsed_result.ptr != before_index.data() + before_index.size() || parsed < 1) {
                    std::cerr << "The event cursor must be a positive integer.\n"; return 2;
                }
                before_index = std::to_string(parsed);
            }
            const auto body = "{\"thread_id\":" + json_escape(thread_id) + ",\"project_root\":" + json_escape(path_text(cwd)) +
                              ",\"task_id\":" + json_escape(task_id) + ",\"event_limit\":25" +
                              (before_index.empty() ? "" : ",\"before_index\":" + before_index) + "}";
            response = ipc_action_json(ep, "task_activity_events", body, &service_error);
        } else {
            std::cerr << "Usage: aidu tasks [list|show ID|cancel ID] [--cwd PATH]\n";
            return 2;
        }
        if (!response) { std::cerr << (service_error.empty() ? "Cannot reach the canonical AiDualOS orchestrator." : service_error) << "\n"; return 2; }
        std::cout << *response << "\n";
        return 0;
    }

    if (cmd == "voice" && cfg.load(err)) {
        const std::string op = idx < argc ? argv[idx++] : "";
        const bool transcribe = op == "transcribe";
        const std::filesystem::path audio = transcribe && idx < argc ? utf8_path(argv[idx++]) : std::filesystem::path{};
        std::filesystem::path cwd = std::filesystem::current_path();
        std::string thread_id, language = "auto";
        bool accuracy = false;
        while (idx < argc) {
            const std::string arg = argv[idx++];
            if ((arg == "--cwd" || arg == "-C") && idx < argc) cwd = utf8_path(argv[idx++]);
            else if (arg == "--thread-id" && idx < argc) thread_id = argv[idx++];
            else if (arg == "--language" && idx < argc) language = argv[idx++];
            else if (arg == "--accuracy" && transcribe) accuracy = true;
            else { std::cerr << "Unknown or incomplete voice option: " << arg << "\n"; return 2; }
        }
        if ((!transcribe && op != "read-reply") || thread_id.empty() || (transcribe && audio.empty())) {
            std::cerr << "Usage: aidu voice [transcribe WAV|read-reply] --thread-id ID [--cwd PATH]\n";
            return 2;
        }
        std::error_code ec;
        cwd = std::filesystem::weakly_canonical(cwd, ec);
        if (ec || cwd.empty()) { std::cerr << "Cannot resolve the project folder.\n"; return 2; }
        auto body = "{\"thread_id\":" + json_escape(thread_id) + ",\"project_root\":" + json_escape(path_text(cwd)) +
                    ",\"language\":" + json_escape(language);
        if (transcribe) {
            const auto selected = std::filesystem::absolute(audio, ec);
            if (ec) { std::cerr << "Cannot resolve the WAV file.\n"; return 2; }
            body += ",\"audio_path\":" + json_escape(path_text(selected));
            body += accuracy ? ",\"mode\":\"batch_subtitles\"" : ",\"mode\":\"live_voice\"";
        }
        std::string service_error;
        const auto response = ipc_action_json(resolve_ipc_endpoint(cfg.snapshot(), "orchestrator"),
                                              transcribe ? "voice_transcribe" : "voice_speak_reply", body + "}", &service_error);
        if (!response) { std::cerr << (service_error.empty() ? "Cannot reach the AiDualOS runtime." : service_error) << "\n"; return 2; }
        std::cout << *response << "\n";
        return 0;
    }

    if (cmd == "worktree" && cfg.load(err)) {
        const std::string op = idx < argc ? argv[idx++] : "";
        const bool transfer = op == "transfer-apply";
        const bool mutating = op == "create" || op == "switch" || transfer;
        std::filesystem::path cwd = std::filesystem::current_path();
        std::filesystem::path destination;
        std::string thread_id, operation_id, digest;
        bool carry_changes = true;
        while (idx < argc) {
            const std::string arg = argv[idx++];
            if ((arg == "--cwd" || arg == "-C") && idx < argc) cwd = utf8_path(argv[idx++]);
            else if (arg == "--thread-id" && idx < argc) thread_id = argv[idx++];
            else if (arg == "--operation-id" && idx < argc && (mutating || op == "status")) operation_id = argv[idx++];
            else if (arg == "--to" && idx < argc && (op == "switch" || transfer)) destination = utf8_path(argv[idx++]);
            else if (arg == "--digest" && idx < argc && transfer) digest = argv[idx++];
            else if (arg == "--without-changes" && op == "create") carry_changes = false;
            else { std::cerr << "Unknown or incomplete worktree option: " << arg << "\n"; return 2; }
        }
        if ((!mutating && op != "handoffs" && op != "status" && op != "transfer-preview") || thread_id.empty() ||
            (op == "status" && operation_id.empty()) || ((op == "switch" || transfer) && destination.empty()) ||
            (transfer && (digest.size() != 64 || digest.find_first_not_of("0123456789abcdef") != std::string::npos))) {
            std::cerr << "Usage: aidu worktree [create|switch|handoffs|status|transfer-preview|transfer-apply] --thread-id ID\n";
            return 2;
        }
        if (mutating && operation_id.empty()) operation_id = unique_request_id();
        if (!operation_id.empty() && (operation_id.size() != 32 ||
            operation_id.find_first_not_of("0123456789abcdef") != std::string::npos)) {
            std::cerr << "The worktree operation ID must contain 32 lowercase hexadecimal characters.\n"; return 2;
        }
        std::error_code ec;
        cwd = std::filesystem::weakly_canonical(cwd, ec);
        if (ec) cwd = std::filesystem::absolute(cwd);
        const auto endpoint = resolve_ipc_endpoint(cfg.snapshot(), "orchestrator");
        auto fields = "{\"thread_id\":" + json_escape(thread_id) + ",\"project_root\":" + json_escape(path_text(cwd)) +
                      (operation_id.empty() ? "" : ",\"operation_id\":" + json_escape(operation_id));
        std::string service_error;
        if (mutating) {
            const auto status = ipc_action_json(endpoint, "worktree_handoff_status", fields + "}", &service_error);
            if (!status) {
                std::cerr << (service_error.empty() ? "Cannot check the worktree operation with the runtime." : service_error) << "\n";
                return 2;
            }
            aidu::ipc::EnvelopeMsg preflight;
            preflight.raw_json = *status;
            const auto instance = json_string(preflight.raw_json, "runtime_instance_id");
            if (instance.empty() || json_string(preflight.raw_json, "status") != "not_found") {
                std::cerr << "Cannot start worktree operation " << operation_id << ". Inspect it with worktree status.\n";
                return 2;
            }
            fields += ",\"runtime_instance_id\":" + json_escape(instance);
            if (op == "create") {
                fields += carry_changes ? ",\"carry_changes\":true" : ",\"carry_changes\":false";
            } else {
                destination = std::filesystem::weakly_canonical(destination, ec);
                if (ec || destination.empty()) { std::cerr << "Cannot resolve the destination checkout.\n"; return 2; }
                fields += ",\"destination_root\":" + json_escape(path_text(destination));
                if (transfer) fields += ",\"digest\":" + json_escape(digest);
            }
            std::cerr << "Worktree operation " << operation_id << ". If the connection is lost, inspect it with worktree status.\n";
        }
        std::string action = "worktree_" + op;
        if (op == "status") action = "worktree_handoff_status";
        else if (op == "handoffs") action = "worktree_handoff_list";
        else if (transfer) action = "worktree_transfer_apply";
        else if (op == "transfer-preview") action = "worktree_transfer_preview";
        const auto response = ipc_action_json(endpoint, action, fields + "}", &service_error);
        if (!response) { std::cerr << (service_error.empty() ? "Cannot reach the canonical AiDualOS orchestrator." : service_error) << "\n"; return 2; }
        std::cout << *response << "\n";
        return 0;
    }

    if (cmd == "chat") {
        std::filesystem::path project_root = std::filesystem::current_path();
        std::string thread_id;
        std::string model_id;
        std::string effort = "high";
        bool new_thread = false;
        bool allow_write = false;
        bool allow_test = false;
        bool parse_options = true;
        std::string prompt;
        for (; idx < argc; ++idx) {
            const std::string arg = argv[idx];
            if (parse_options && (arg == "--cwd" || arg == "-C" || arg == "--thread-id" ||
                                  arg == "--thread" || arg == "--effort" || arg == "--model")) {
                if (idx + 1 == argc || std::string_view(argv[idx + 1]).empty() ||
                    std::string_view(argv[idx + 1]).starts_with("--")) {
                    std::cerr << arg << " requires a value.\n";
                    return 2;
                }
                const std::string value = argv[++idx];
                if (arg == "--cwd" || arg == "-C") project_root = utf8_path(value);
                else if (arg == "--thread-id" || arg == "--thread") thread_id = value;
                else if (arg == "--effort") effort = value;
                else model_id = value;
            } else if (parse_options && arg == "--new-thread") new_thread = true;
            else if (parse_options && arg == "--allow-write") allow_write = true;
            else if (parse_options && arg == "--allow-test") allow_test = true;
            else if (parse_options && arg == "--") parse_options = false;
            else {
                if (!prompt.empty()) prompt.push_back(' ');
                prompt += arg;
            }
        }
        if (prompt.empty()) { std::cerr << "A coding request is required.\n"; return 2; }
        std::error_code ec;
        if (!std::filesystem::is_regular_file(config_path, ec)) {
            std::cerr << "Cannot read config file " << path_text(config_path) << ".\n";
            return 1;
        }
        if (!cfg.load(err)) { std::cerr << "Config load failed: " << err << "\n"; return 1; }
        const std::string ep = resolve_ipc_endpoint(cfg.snapshot(), "orchestrator");
        project_root = std::filesystem::weakly_canonical(project_root, ec);
        if (ec) project_root = std::filesystem::absolute(project_root);
        if (!std::filesystem::is_directory(project_root)) { std::cerr << "Project folder does not exist.\n"; return 2; }
        const std::string project_path = path_text(project_root);
        if (thread_id.empty() && !new_thread) {
            if (auto threads = ipc_action_json(ep, "thread_list", "{\"project_root\":" + json_escape(project_path) + "}")) {
                const std::regex first_id(R"(\"thread_id\"\s*:\s*\"([^\"]+)\")");
                std::smatch match;
                if (std::regex_search(*threads, match, first_id)) thread_id = match[1].str();
            }
        }
        if (thread_id.empty()) {
            thread_id = stable_project_thread(project_root);
            if (new_thread) thread_id += "-" + std::to_string(now_ms());
        }
        auto conn = aidu::ipc::connect_platform_client(ep, 1500);
        if (!conn) {
            std::cerr << "Cannot connect to the AiDualOS orchestrator at " << ep
                      << ". Start it with:\n  python -m orchestrator.main --config \""
                      << path_text(std::filesystem::absolute(config_path)) << "\"\n";
            return 2;
        }
        const std::string request_id = unique_request_id();
        aidu::ipc::EnvelopeMsg env;
        env.seq = now_ms();
        env.action = "agent_chat";
        env.raw_json = "{\"prompt\":" + json_escape(prompt) + ",\"task_kind\":\"heavy_coding\",\"effort\":" + json_escape(effort) +
                       ",\"project_root\":" + json_escape(project_path) + ",\"thread_id\":" + json_escape(thread_id) +
                       ",\"request_id\":" + json_escape(request_id) +
                       ",\"allow_write\":" + (allow_write ? "true" : "false") +
                       ",\"allow_test\":" + (allow_test ? "true" : "false");
        if (!model_id.empty()) env.raw_json += ",\"model_override\":" + json_escape(model_id);
        env.raw_json += "}";
        if (!conn->send_frame(1, aidu::ipc::kFlagReq, env.encode())) { std::cerr << "Failed sending chat request.\n"; return 1; }
        std::signal(SIGINT, on_interrupt);
        std::atomic<bool> stream_done{false};
        std::thread cancel_worker([&]() {
            while (!stream_done.load()) {
                if (g_cancel_requested.load()) {
                    std::string task;
                    { std::lock_guard lk(g_task_mu); task = g_active_task_id; }
                    if (!task.empty()) {
                        ipc_action_json(ep, "agent_cancel", "{\"task_id\":" + json_escape(task) + "}");
                        return;
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(60));
            }
        });
        int exit_code = 1;
        bool reported_error = false;
        aidu::ipc::Frame f;
        uint32_t consumed_credit = 0;
        while (conn->recv_frame(f)) {
            if (f.flags & aidu::ipc::kFlagStreamData) {
                consumed_credit += static_cast<uint32_t>(f.payload.size());
                if (consumed_credit >= 32768) {
                    if (!conn->send_window_update(f.stream_id, consumed_credit)) break;
                    consumed_credit = 0;
                }
            }
            auto dec = aidu::ipc::EnvelopeMsg::decode(f.payload);
            if (!dec) break;
            if (dec->kind == aidu::ipc::EnvelopeMsg::BodyKind::Error) {
                std::cerr << dec->error.code << ": " << dec->error.message << "\n";
                reported_error = true;
                break;
            }
            const std::string kind = json_string(dec->raw_json, "kind");
            const std::string text = json_string(dec->raw_json, "text");
            const std::string model = json_string(dec->raw_json, "model_used");
            const std::string task_id = json_string(dec->raw_json, "task_id");
            if (kind == "task_started") {
                std::lock_guard lk(g_task_mu);
                g_active_task_id = task_id;
                std::cerr << "Project: " << project_path << "\nThread: " << thread_id << "\nTask: " << task_id << "\n";
            } else if (kind == "interim_status") {
                std::cerr << "[" << model << "] " << text << "\n";
            } else if (kind == "tool_call") {
                std::cerr << "[tool] " << text << "\n";
            } else if (kind == "tool_result") {
                std::cerr << "[result] " << text << "\n";
            } else if (kind == "delta") {
                std::cout << text << std::flush;
            } else if (kind == "done") {
                std::cout << text;
                if (text.empty() || text.back() != '\n') std::cout << "\n";
                if (f.flags & aidu::ipc::kFlagStreamEnd && !reported_error) {
                    const auto status = json_string(json_member(dec->raw_json, "data"), "status");
                    exit_code = status == "verification_failed" ? 1 : 0;
                    reported_error = exit_code != 0;
                }
            } else if (kind == "error") {
                std::cerr << "[error] " << text << "\n";
                reported_error = true;
                const auto status = json_string(json_member(dec->raw_json, "data"), "status");
                if (status == "cancelled" || status == "cancelled_after_apply") exit_code = 130;
            }
            if (f.flags & aidu::ipc::kFlagStreamEnd) break;
        }
        stream_done.store(true);
        if (cancel_worker.joinable()) cancel_worker.join();
        if (g_cancel_requested.load() && exit_code != 0) return 130;
        if (exit_code != 0 && !reported_error) std::cerr << "Chat connection ended before a successful final result.\n";
        return exit_code;
    }

    if (cmd == "route" || cmd == "vm") {
        std::error_code ec;
        auto abs_cfg = std::filesystem::exists(config_path, ec) ? std::filesystem::absolute(config_path, ec) : config_path;
        std::vector<std::string> pass_args;
        pass_args.push_back("--config");
        pass_args.push_back(path_text(abs_cfg));
        pass_args.push_back(cmd);
        for (int i = idx; i < argc; ++i) pass_args.emplace_back(argv[i]);
        auto root = abs_cfg.has_parent_path() ? abs_cfg.parent_path() : std::filesystem::current_path();
        return run_python_bridge(root, pass_args);
    }

    print_usage();
    return 1;
}

#ifdef _WIN32
int main() {
    ConsoleOutputCodePage console_output;
    int count = 0;
    auto* wide_args = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!wide_args) {
        std::cerr << "Cannot parse the Windows command line.\n";
        return 1;
    }
    std::vector<std::string> utf8_args;
    utf8_args.reserve(count);
    for (int i = 0; i < count; ++i) utf8_args.push_back(narrow_utf8(wide_args[i]));
    LocalFree(wide_args);

    std::vector<char*> args;
    args.reserve(utf8_args.size());
    for (auto& arg : utf8_args) args.push_back(arg.data());
    return run_cli(count, args.data());
}
#else
int main(int argc, char** argv) {
    return run_cli(argc, argv);
}
#endif
