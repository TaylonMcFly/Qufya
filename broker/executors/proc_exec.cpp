#include "broker/executors/proc_exec.hpp"

#include <cstdlib>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace aidu::broker {

ExecResult execute_proc_action(const std::string& action_type,
                               const std::string& target,
                               const std::string& args_json,
                               os::BudgetHandle* sandbox_budget) {
    if (action_type == "proc.control") {
        uint32_t pid = 0;
        try { pid = static_cast<uint32_t>(std::stoul(target)); }
        catch (...) { return {1, "", "invalid PID"}; }
        if (args_json.find("suspend") != std::string::npos) {
            return os::suspend_process(pid) ? ExecResult{0, "suspended", ""} : ExecResult{1, "", "suspend failed"};
        }
        if (args_json.find("resume") != std::string::npos) {
            return os::resume_process(pid) ? ExecResult{0, "resumed", ""} : ExecResult{1, "", "resume failed"};
        }
        if (args_json.find("throttle") != std::string::npos) {
            return os::set_process_priority_low(pid, true) ? ExecResult{0, "throttled", ""} : ExecResult{1, "", "throttle failed"};
        }
        if (args_json.find("kill") != std::string::npos) {
            return os::kill_process(pid, 1) ? ExecResult{0, "killed", ""} : ExecResult{1, "", "kill failed"};
        }
        return {1, "", "unknown proc.control op"};
    }

    if (action_type != "proc.spawn") {
        return {1, "", "unknown proc action: " + action_type};
    }

#ifdef _WIN32
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE read_pipe = nullptr, write_pipe = nullptr;
    if (!CreatePipe(&read_pipe, &write_pipe, &sa, 0)) {
        return {1, "", "CreatePipe failed"};
    }
    SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOA si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = write_pipe;
    si.hStdError = write_pipe;

    PROCESS_INFORMATION pi{};
    std::string cmd = "cmd.exe /c " + target;
    BOOL ok = CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &si, &pi);
    CloseHandle(write_pipe);
    if (!ok) {
        CloseHandle(read_pipe);
        return {1, "", "CreateProcessA failed: " + std::to_string(GetLastError())};
    }
    if (sandbox_budget) {
        std::string err;
        sandbox_budget->assign_pid(static_cast<uint32_t>(pi.dwProcessId), err);
    }
    ResumeThread(pi.hThread);

    std::string output;
    char buf[4096];
    DWORD nread = 0;
    while (ReadFile(read_pipe, buf, sizeof(buf), &nread, nullptr) && nread > 0) {
        output.append(buf, nread);
        if (output.size() > 262144) break;
    }
    WaitForSingleObject(pi.hProcess, 30000);
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(read_pipe);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return {static_cast<int32_t>(exit_code), output, ""};
#else
    int pipefd[2];
    if (::pipe(pipefd) != 0) return {1, "", "pipe failed"};
    pid_t pid = ::fork();
    if (pid == 0) {
        ::close(pipefd[0]);
        ::dup2(pipefd[1], STDOUT_FILENO);
        ::dup2(pipefd[1], STDERR_FILENO);
        ::close(pipefd[1]);
        ::execl("/bin/sh", "sh", "-c", target.c_str(), nullptr);
        _exit(127);
    }
    ::close(pipefd[1]);
    if (pid > 0 && sandbox_budget) {
        std::string err;
        sandbox_budget->assign_pid(static_cast<uint32_t>(pid), err);
    }
    std::string output;
    char buf[4096];
    ssize_t n = 0;
    while ((n = ::read(pipefd[0], buf, sizeof(buf))) > 0) {
        output.append(buf, static_cast<size_t>(n));
        if (output.size() > 262144) break;
    }
    ::close(pipefd[0]);
    int status = 0;
    ::waitpid(pid, &status, 0);
    int32_t code = WIFEXITED(status) ? WEXITSTATUS(status) : 1;
    return {code, output, ""};
#endif
}

} // namespace aidu::broker
