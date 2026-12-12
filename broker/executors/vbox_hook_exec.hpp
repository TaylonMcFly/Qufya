#pragma once

#include "broker/executors/fs_exec.hpp"

#include <string>

namespace aidu::broker {

ExecResult execute_vbox_hook(const std::string& target, const std::string& args_json);

} // namespace aidu::broker
