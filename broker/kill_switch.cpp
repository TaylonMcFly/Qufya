#include "broker/kill_switch.hpp"

#ifdef _WIN32
#include <windows.h>
#endif

namespace aidu::broker {

KillSwitch::~KillSwitch() { stop(); }

void KillSwitch::start(Callback on_trigger) {
    stop();
    {
        std::lock_guard lk(mu_);
        cb_ = std::move(on_trigger);
    }
    running_.store(true);

#ifdef _WIN32
    // Register Ctrl+Alt+Shift+Pause global kill-switch hotkey in dedicated message pump
    hotkey_thread_ = std::thread([this]() {
        constexpr int kHotkeyId = 0x4149;
        bool registered = RegisterHotKey(nullptr, kHotkeyId, MOD_CONTROL | MOD_ALT | MOD_SHIFT, VK_PAUSE) != FALSE;
        MSG msg{};
        while (running_.load()) {
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_HOTKEY && msg.wParam == kHotkeyId) {
                    trigger("hotkey", "Ctrl+Alt+Shift+Pause pressed");
                }
            }
            Sleep(50);
        }
        if (registered) UnregisterHotKey(nullptr, kHotkeyId);
    });
#endif
}

void KillSwitch::stop() {
    running_.store(false);
    if (hotkey_thread_.joinable()) hotkey_thread_.join();
}

void KillSwitch::trigger(const std::string& source, const std::string& reason) {
    triggers_.fetch_add(1);
    Callback cb_copy;
    {
        std::lock_guard lk(mu_);
        cb_copy = cb_;
    }
    if (cb_copy) cb_copy(source, reason);
}

} // namespace aidu::broker
