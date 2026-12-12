#ifdef _WIN32

#include "core/ipc/framed_transport.hpp"

#include <windows.h>
#include <sddl.h>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

namespace aidu::ipc {

namespace {

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

class WinPipeStream final : public IpcStream {
public:
    explicit WinPipeStream(HANDLE h, PeerIdentity peer_info)
        : handle_(h), peer_(std::move(peer_info)) {}

    ~WinPipeStream() override { close(); }

    bool send_raw(std::span<const uint8_t> bytes) override {
        size_t sent = 0;
        while (sent < bytes.size()) {
            if (!open_.load()) return false;
            DWORD written = 0;
            DWORD chunk = static_cast<DWORD>(std::min<size_t>(bytes.size() - sent, 65536));
            if (!WriteFile(handle_, bytes.data() + sent, chunk, &written, nullptr)) {
                close();
                return false;
            }
            if (written == 0) {
                close();
                return false;
            }
            sent += written;
        }
        return true;
    }

    bool recv_raw(std::span<uint8_t> out) override {
        size_t got = 0;
        while (got < out.size()) {
            if (!open_.load()) return false;
            DWORD nread = 0;
            DWORD chunk = static_cast<DWORD>(std::min<size_t>(out.size() - got, 65536));
            if (!ReadFile(handle_, out.data() + got, chunk, &nread, nullptr)) {
                close();
                return false;
            }
            if (nread == 0) {
                close();
                return false;
            }
            got += nread;
        }
        return true;
    }

    void close() override {
        bool expected = true;
        if (open_.compare_exchange_strong(expected, false)) {
            if (handle_ != INVALID_HANDLE_VALUE) {
                FlushFileBuffers(handle_);
                DisconnectNamedPipe(handle_);
                CloseHandle(handle_);
                handle_ = INVALID_HANDLE_VALUE;
            }
        }
    }

    PeerIdentity peer() const override { return peer_; }
    bool is_open() const override { return open_.load() && handle_ != INVALID_HANDLE_VALUE; }

private:
    HANDLE handle_ = INVALID_HANDLE_VALUE;
    PeerIdentity peer_;
    std::atomic<bool> open_{true};
};

PeerIdentity query_pipe_peer(HANDLE pipe, bool is_server) {
    PeerIdentity id;
    ULONG pid = 0;
    BOOL ok = is_server ? GetNamedPipeClientProcessId(pipe, &pid)
                        : GetNamedPipeServerProcessId(pipe, &pid);
    if (ok) {
        id.pid = static_cast<uint32_t>(pid);
        id.authenticated = true;
    }
    HANDLE tok = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) {
        DWORD needed = 0;
        GetTokenInformation(tok, TokenUser, nullptr, 0, &needed);
        if (needed > 0) {
            std::vector<uint8_t> buf(needed);
            if (GetTokenInformation(tok, TokenUser, buf.data(), needed, &needed)) {
                auto* tu = reinterpret_cast<TOKEN_USER*>(buf.data());
                LPWSTR s = nullptr;
                if (ConvertSidToStringSidW(tu->User.Sid, &s)) {
                    int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, nullptr, 0, nullptr, nullptr);
                    if (n > 1) {
                        id.sid.resize(static_cast<size_t>(n - 1));
                        WideCharToMultiByte(CP_UTF8, 0, s, -1, id.sid.data(), n - 1, nullptr, nullptr);
                    }
                    LocalFree(s);
                }
            }
        }
        CloseHandle(tok);
    }
    return id;
}

class WinPipeServer final : public IpcServer {
public:
    ~WinPipeServer() override { stop(); }

    bool start(const std::string& endpoint) override {
        endpoint_w_ = utf8_to_wide(endpoint);
        running_.store(true);
        return !endpoint_w_.empty();
    }

    std::unique_ptr<FramedConnection> accept_one() override {
        if (!running_.load()) return nullptr;

        // Build DACL allowing SYSTEM, Administrators, and current authenticated user
        PSECURITY_DESCRIPTOR sd = nullptr;
        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = FALSE;
        // SDDL: SYSTEM=GA, Builtin Admins=GA, Interactive User=GA (or fallback to default if parse fails)
        if (ConvertStringSecurityDescriptorToSecurityDescriptorW(
                L"D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;AU)",
                SDDL_REVISION_1, &sd, nullptr)) {
            sa.lpSecurityDescriptor = sd;
        }

        HANDLE pipe = CreateNamedPipeW(
            endpoint_w_.c_str(),
            PIPE_ACCESS_DUPLEX,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            PIPE_UNLIMITED_INSTANCES,
            262144,
            262144,
            0,
            sd ? &sa : nullptr);

        if (sd) LocalFree(sd);
        if (pipe == INVALID_HANDLE_VALUE) return nullptr;

        BOOL connected = ConnectNamedPipe(pipe, nullptr)
                             ? TRUE
                             : (GetLastError() == ERROR_PIPE_CONNECTED);
        if (!connected || !running_.load()) {
            CloseHandle(pipe);
            return nullptr;
        }
        auto peer = query_pipe_peer(pipe, true);
        return std::make_unique<FramedConnection>(std::make_unique<WinPipeStream>(pipe, std::move(peer)));
    }

    void stop() override {
        if (!running_.exchange(false)) return;
        // Unblock pending ConnectNamedPipe by briefly dialing the pipe
        HANDLE h = CreateFileW(endpoint_w_.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                               OPEN_EXISTING, 0, nullptr);
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }

private:
    std::wstring endpoint_w_;
    std::atomic<bool> running_{false};
};

} // namespace

std::unique_ptr<IpcServer> create_platform_server() {
    return std::make_unique<WinPipeServer>();
}

std::unique_ptr<FramedConnection> connect_platform_client(const std::string& endpoint,
                                                          uint32_t timeout_ms) {
    std::wstring wpath = utf8_to_wide(endpoint);
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);

    while (true) {
        HANDLE h = CreateFileW(wpath.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                               OPEN_EXISTING, 0, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            DWORD mode = PIPE_READMODE_BYTE;
            SetNamedPipeHandleState(h, &mode, nullptr, nullptr);
            auto peer = query_pipe_peer(h, false);
            return std::make_unique<FramedConnection>(std::make_unique<WinPipeStream>(h, std::move(peer)));
        }
        DWORD err = GetLastError();
        if (std::chrono::steady_clock::now() >= deadline) return nullptr;
        if (err == ERROR_PIPE_BUSY) {
            WaitNamedPipeW(wpath.c_str(), 100);
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }
}

} // namespace aidu::ipc

#endif
