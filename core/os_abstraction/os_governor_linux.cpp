#ifndef _WIN32

#include "core/os_abstraction/os_governor.hpp"

#include <sched.h>
#include <signal.h>
#include <sys/resource.h>
#include <unistd.h>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace aidu::os {

namespace {

bool write_sysfs(const std::filesystem::path& p, const std::string& val) {
    std::ofstream ofs(p);
    if (!ofs) return false;
    ofs << val;
    return ofs.good();
}

std::string read_sysfs(const std::filesystem::path& p) {
    std::ifstream ifs(p);
    if (!ifs) return {};
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

class LinuxCgroupBudget final : public BudgetHandle {
public:
    LinuxCgroupBudget(std::filesystem::path cg_dir, MemoryBudget cfg)
        : cg_dir_(std::move(cg_dir)), cfg_(std::move(cfg)) {}

    bool assign_pid(uint32_t pid, std::string& err_out) override {
        if (cgroup_ready_) {
            if (!write_sysfs(cg_dir_ / "cgroup.procs", std::to_string(pid))) {
                err_out = "failed writing cgroup.procs";
                return false;
            }
        }
        if (cfg_.oom_score_adj != 0) {
            write_sysfs(std::filesystem::path("/proc") / std::to_string(pid) / "oom_score_adj",
                        std::to_string(cfg_.oom_score_adj));
        }
        tracked_pids_.push_back(pid);
        return true;
    }

    bool update_budget(const MemoryBudget& budget, std::string& err_out) override {
        cfg_ = budget;
        std::error_code ec;
        std::filesystem::create_directories(cg_dir_, ec);
        if (ec) {
            // Unprivileged fallback: record PIDs and apply rlimit when spawning
            cgroup_ready_ = false;
            return true;
        }
        cgroup_ready_ = true;
        uint64_t high_bytes = cfg_.soft_ram_mb * 1024ULL * 1024ULL;
        uint64_t max_bytes = cfg_.hard_ram_mb * 1024ULL * 1024ULL;
        write_sysfs(cg_dir_ / "memory.high", std::to_string(high_bytes));
        write_sysfs(cg_dir_ / "memory.max", std::to_string(max_bytes));
        if (cfg_.disable_swap) {
            write_sysfs(cg_dir_ / "memory.swap.max", "0");
        }
        if (cfg_.cpu_cap_percent > 0 && cfg_.cpu_cap_percent < 100) {
            uint64_t quota = static_cast<uint64_t>(cfg_.cpu_cap_percent) * 1000ULL;
            write_sysfs(cg_dir_ / "cpu.max", std::to_string(quota) + " 100000");
        } else {
            write_sysfs(cg_dir_ / "cpu.max", "max 100000");
        }
        (void)err_out;
        return true;
    }

    bool suspend_all() override {
        if (cgroup_ready_ && write_sysfs(cg_dir_ / "cgroup.freeze", "1")) return true;
        for (uint32_t pid : tracked_pids_) suspend_process(pid);
        return true;
    }

    bool resume_all() override {
        if (cgroup_ready_ && write_sysfs(cg_dir_ / "cgroup.freeze", "0")) return true;
        for (uint32_t pid : tracked_pids_) resume_process(pid);
        return true;
    }

    bool terminate_all(uint32_t) override {
        if (cgroup_ready_ && write_sysfs(cg_dir_ / "cgroup.kill", "1")) return true;
        for (uint32_t pid : tracked_pids_) kill_process(pid, 9);
        return true;
    }

    uint64_t current_memory_bytes() const override {
        if (!cgroup_ready_) return 0;
        auto raw = read_sysfs(cg_dir_ / "memory.current");
        if (raw.empty()) return 0;
        try { return std::stoull(raw); } catch (...) { return 0; }
    }

    bool soft_limit_tripped() const override {
        if (!cgroup_ready_) return false;
        auto ev = read_sysfs(cg_dir_ / "memory.events");
        auto pos = ev.find("high ");
        if (pos == std::string::npos) return false;
        try { return std::stoull(ev.substr(pos + 5)) > 0; } catch (...) { return false; }
    }

private:
    std::filesystem::path cg_dir_;
    MemoryBudget cfg_;
    bool cgroup_ready_ = false;
    std::vector<uint32_t> tracked_pids_;
};

} // namespace

std::unique_ptr<BudgetHandle> create_budget_group(const MemoryBudget& budget, std::string& err_out) {
    std::filesystem::path cg_dir = std::filesystem::path("/sys/fs/cgroup/aidu.slice") / budget.unit_name;
    auto h = std::make_unique<LinuxCgroupBudget>(std::move(cg_dir), budget);
    h->update_budget(budget, err_out);
    return h;
}

bool suspend_process(uint32_t pid) {
    return ::kill(static_cast<pid_t>(pid), SIGSTOP) == 0;
}

bool resume_process(uint32_t pid) {
    return ::kill(static_cast<pid_t>(pid), SIGCONT) == 0;
}

bool kill_process(uint32_t pid, uint32_t) {
    return ::kill(static_cast<pid_t>(pid), SIGKILL) == 0;
}

bool set_process_priority_low(uint32_t pid, bool low) {
    return ::setpriority(PRIO_PROCESS, static_cast<id_t>(pid), low ? 10 : 0) == 0;
}

bool set_process_affinity_mask(uint32_t pid, uint64_t mask) {
    cpu_set_t set;
    CPU_ZERO(&set);
    for (int i = 0; i < 64; ++i) {
        if ((mask >> i) & 1ULL) CPU_SET(i, &set);
    }
    return ::sched_setaffinity(static_cast<pid_t>(pid), sizeof(set), &set) == 0;
}

} // namespace aidu::os

#endif
