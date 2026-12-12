#pragma once

#include "broker/executors/fs_exec.hpp"

#include <string>

namespace aidu::broker {

ExecResult execute_gui_input_action(const std::string& target, const std::string& args_json);

} // namespace aidu::broker
