#include "broker/executors/vbox_hook_exec.hpp"
#include "broker/executors/proc_exec.hpp"

namespace aidu::broker {

ExecResult execute_vbox_hook(const std::string& target, const std::string& args_json) {
    // Dispatches to os_integration/virtualbox/vbox_dualos_sync.py
    std::string op = target.empty() ? "status" : target;
    (void)args_json;
#ifdef _WIN32
    std::string cmd = "python D:/AI/projects/AiDualOS/os_integration/virtualbox/vbox_dualos_sync.py " + op;
#else
    std::string cmd = "python3 /mnt/shared/AI/projects/AiDualOS/os_integration/virtualbox/vbox_dualos_sync.py " + op;
#endif
    return execute_proc_action("proc.spawn", cmd, "{}", nullptr);
}

} // namespace aidu::broker
