#ifdef _WIN32

#include "core/os_abstraction/os_governor.hpp"

#include <windows.h>
#include <psapi.h>
#include <atomic>
#include <thread>

namespace aidu::os {

namespace {

using NtSuspendResumeFn = LONG(NTAPI*)(HANDLE);

NtSuspendResumeFn load_nt_proc(const char* name) {
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (!ntdll) return nullptr;
    return reinterpret_cast<NtSuspendResumeFn>(GetProcAddress(ntdll, name));
}

class WinJobBudget final : public BudgetHandle {
public:
    WinJobBudget(HANDLE job, HANDLE iocp, MemoryBudget cfg)
        : job_(job), iocp_(iocp), cfg_(std::move(cfg)) {
        if (iocp_ != nullptr) {
            running_.store(true);
            iocp_thread_ = std::thread([this]() {
                DWORD bytes = 0;
                ULONG_PTR key = 0;
                LPOVERLAPPED ov = nullptr;
                while (running_.load()) {
                    BOOL ok = GetQueuedCompletionStatus(iocp_, &bytes, &key, &ov, 200);
                    if (!running_.load()) break;
                    if (ok && bytes == JOB_OBJECT_MSG_JOB_MEMORY_LIMIT) {
                        soft_tripped_.store(true);
                    }
                }
            });
        }
    }

    ~WinJobBudget() override {
        running_.store(false);
        if (iocp_ != nullptr) {
            PostQueuedCompletionStatus(iocp_, 0, 0, nullptr);
        }
        if (iocp_thread_.joinable()) iocp_thread_.join();
        if (iocp_ != nullptr) CloseHandle(iocp_);
        if (job_ != nullptr) CloseHandle(job_);
    }

    bool assign_pid(uint32_t pid, std::string& err_out) override {
        HANDLE proc = OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION,
                                  FALSE, static_cast<DWORD>(pid));
        if (!proc) {
            err_out = "OpenProcess failed for PID " + std::to_string(pid);
            return false;
        }
        BOOL ok = AssignProcessToJobObject(job_, proc);
        CloseHandle(proc);
        if (!ok) {
            err_out = "AssignProcessToJobObject failed (error " + std::to_string(GetLastError()) + ")";
            return false;
        }
        return true;
    }

    bool update_budget(const MemoryBudget& budget, std::string& err_out) override {
        cfg_ = budget;
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION ext{};
        ext.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_JOB_MEMORY;
        if (cfg_.kill_on_close) {
            ext.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        }
        ext.JobMemoryLimit = static_cast<SIZE_T>(cfg_.hard_ram_mb) * 1024ULL * 1024ULL;
        if (!SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &ext, sizeof(ext))) {
            err_out = "SetInformationJobObject(ExtendedLimit) failed: " + std::to_string(GetLastError());
            return false;
        }

        if (cfg_.soft_ram_mb > 0 && cfg_.soft_ram_mb <= cfg_.hard_ram_mb) {
            JOBOBJECT_NOTIFICATION_LIMIT_INFORMATION notif{};
            notif.LimitFlags = JOB_OBJECT_LIMIT_JOB_MEMORY;
            notif.JobMemoryLimit = static_cast<DWORD64>(cfg_.soft_ram_mb) * 1024ULL * 1024ULL;
            SetInformationJobObject(job_, JobObjectNotificationLimitInformation, &notif, sizeof(notif));
        }

        if (cfg_.cpu_cap_percent > 0 && cfg_.cpu_cap_percent < 100) {
            JOBOBJECT_CPU_RATE_CONTROL_INFORMATION cpu{};
            cpu.ControlFlags = JOB_OBJECT_CPU_RATE_CONTROL_ENABLE | JOB_OBJECT_CPU_RATE_CONTROL_HARD_CAP;
            cpu.CpuRate = static_cast<DWORD>(cfg_.cpu_cap_percent) * 100U; // 1..10000
            SetInformationJobObject(job_, JobObjectCpuRateControlInformation, &cpu, sizeof(cpu));
        }
        return true;
    }

    bool suspend_all() override {
        return for_each_pid([](uint32_t pid) { suspend_process(pid); });
    }

    bool resume_all() override {
        return for_each_pid([](uint32_t pid) { resume_process(pid); });
    }

    bool terminate_all(uint32_t exit_code) override {
        return TerminateJobObject(job_, static_cast<UINT>(exit_code)) != FALSE;
    }

    uint64_t current_memory_bytes() const override {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
        if (QueryInformationJobObject(job_, JobObjectExtendedLimitInformation, &info, sizeof(info), nullptr)) {
            return static_cast<uint64_t>(info.PeakJobMemoryUsed);
        }
        return 0;
    }

    bool soft_limit_tripped() const override { return soft_tripped_.load(); }

private:
    template <typename Fn>
    bool for_each_pid(Fn fn) {
        BYTE buf[4096]{};
        auto* list = reinterpret_cast<JOBOBJECT_BASIC_PROCESS_ID_LIST*>(buf);
        if (!QueryInformationJobObject(job_, JobObjectBasicProcessIdList, list, sizeof(buf), nullptr)) {
            return false;
        }
        for (DWORD i = 0; i < list->NumberOfProcessIdsInList; ++i) {
            fn(static_cast<uint32_t>(list->ProcessIdList[i]));
        }
        return true;
    }

    HANDLE job_ = nullptr;
    HANDLE iocp_ = nullptr;
    MemoryBudget cfg_;
    std::atomic<bool> running_{false};
    std::atomic<bool> soft_tripped_{false};
    std::thread iocp_thread_;
};

} // namespace

std::unique_ptr<BudgetHandle> create_budget_group(const MemoryBudget& budget, std::string& err_out) {
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (!job) {
        err_out = "CreateJobObjectW failed: " + std::to_string(GetLastError());
        return nullptr;
    }
    HANDLE iocp = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 1);
    if (iocp) {
        JOBOBJECT_ASSOCIATE_COMPLETION_PORT port{};
        port.CompletionKey = job;
        port.CompletionPort = iocp;
        SetInformationJobObject(job, JobObjectAssociateCompletionPortInformation, &port, sizeof(port));
    }
    auto handle = std::make_unique<WinJobBudget>(job, iocp, budget);
    if (!handle->update_budget(budget, err_out)) {
        return nullptr;
    }
    return handle;
}

bool suspend_process(uint32_t pid) {
    static auto fn = load_nt_proc("NtSuspendProcess");
    if (!fn) return false;
    HANDLE h = OpenProcess(PROCESS_SUSPEND_RESUME, FALSE, static_cast<DWORD>(pid));
    if (!h) return false;
    LONG st = fn(h);
    CloseHandle(h);
    return st >= 0;
}

bool resume_process(uint32_t pid) {
    static auto fn = load_nt_proc("NtResumeProcess");
    if (!fn) return false;
    HANDLE h = OpenProcess(PROCESS_SUSPEND_RESUME, FALSE, static_cast<DWORD>(pid));
    if (!h) return false;
    LONG st = fn(h);
    CloseHandle(h);
    return st >= 0;
}

bool kill_process(uint32_t pid, uint32_t exit_code) {
    HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid));
    if (!h) return false;
    BOOL ok = TerminateProcess(h, static_cast<UINT>(exit_code));
    CloseHandle(h);
    return ok != FALSE;
}

bool set_process_priority_low(uint32_t pid, bool low) {
    HANDLE h = OpenProcess(PROCESS_SET_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (!h) return false;
    BOOL ok = SetPriorityClass(h, low ? BELOW_NORMAL_PRIORITY_CLASS : NORMAL_PRIORITY_CLASS);
    CloseHandle(h);
    return ok != FALSE;
}

bool set_process_affinity_mask(uint32_t pid, uint64_t mask) {
    HANDLE h = OpenProcess(PROCESS_SET_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (!h) return false;
    BOOL ok = SetProcessAffinityMask(h, static_cast<DWORD_PTR>(mask));
    CloseHandle(h);
    return ok != FALSE;
}

} // namespace aidu::os

#endif
