#pragma once

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace aidu::broker {

class KillSwitch {
public:
    using Callback = std::function<void(const std::string& source, const std::string& reason)>;

    ~KillSwitch();

    void start(Callback on_trigger);
    void stop();
    void trigger(const std::string& source, const std::string& reason);

    uint64_t trigger_count() const noexcept { return triggers_.load(); }

private:
    std::atomic<bool> running_{false};
    std::atomic<uint64_t> triggers_{0};
    std::mutex mu_;
    Callback cb_;
    std::thread hotkey_thread_;
};

} // namespace aidu::broker
