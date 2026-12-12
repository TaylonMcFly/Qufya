#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace aidu::os {

struct MemoryBudget {
    std::string unit_name;
    uint64_t soft_ram_mb = 512;
    uint64_t hard_ram_mb = 1024;
    uint32_t cpu_cap_percent = 100; // 1..100
    bool kill_on_close = true;
    bool disable_swap = false;
    int32_t oom_score_adj = 0;
};

struct BudgetHandle {
    virtual ~BudgetHandle() = default;
    virtual bool assign_pid(uint32_t pid, std::string& err_out) = 0;
    virtual bool update_budget(const MemoryBudget& budget, std::string& err_out) = 0;
    virtual bool suspend_all() = 0;
    virtual bool resume_all() = 0;
    virtual bool terminate_all(uint32_t exit_code = 1) = 0;
    virtual uint64_t current_memory_bytes() const = 0;
    virtual bool soft_limit_tripped() const = 0;
};

std::unique_ptr<BudgetHandle> create_budget_group(const MemoryBudget& budget, std::string& err_out);

bool suspend_process(uint32_t pid);
bool resume_process(uint32_t pid);
bool kill_process(uint32_t pid, uint32_t exit_code = 1);
bool set_process_priority_low(uint32_t pid, bool low);
bool set_process_affinity_mask(uint32_t pid, uint64_t mask);

} // namespace aidu::os
