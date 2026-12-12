#pragma once

#include "broker/executors/fs_exec.hpp"
#include "core/os_abstraction/os_governor.hpp"

#include <string>

namespace aidu::broker {

ExecResult execute_proc_action(const std::string& action_type,
                               const std::string& target,
                               const std::string& args_json,
                               os::BudgetHandle* sandbox_budget);

} // namespace aidu::broker
