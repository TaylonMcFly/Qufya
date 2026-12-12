#pragma once

#include <cstdint>
#include <string>

namespace aidu::broker {

struct ExecResult {
    int32_t exit_code = 0;
    std::string output;
    std::string error;
};

ExecResult execute_fs_action(const std::string& action_type,
                             const std::string& target,
                             const std::string& args_json);

} // namespace aidu::broker
