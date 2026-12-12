#pragma once

#include "core/config_sync/toml_codec.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace aidu::config {

struct ValidationResult {
    bool valid = false;
    std::vector<std::string> errors;
};

ValidationResult validate_config(const TomlTable& root);

class ConfigSync {
public:
    using ChangeCallback = std::function<void(const TomlTable&, const std::string& sha256, uint64_t rev)>;

    explicit ConfigSync(std::filesystem::path config_path);
    ~ConfigSync();

    bool load(std::string& err_out);
    // Only UI startup / explicit migration may create settings.ini.
    bool load_desktop(std::string& error);
    void on_saved(ChangeCallback callback);
    bool save_atomic(const TomlTable& updated, std::string& err_out);
    bool set_value(std::string_view dotted_key, std::string_view literal_or_str, std::string& err_out);
    std::optional<TomlValue> get_value(std::string_view dotted_key) const;

    TomlTable snapshot() const;
    std::string current_sha256() const;
    uint64_t current_rev() const;
    const std::filesystem::path& path() const noexcept { return path_; }

    void start_watching(ChangeCallback cb);
    void stop_watching();

    static std::string active_os_key();

private:
    static bool write_atomic_file(const std::filesystem::path& path_, const std::string& serialized,
                                  std::string& err_out, bool replace = true);

    std::filesystem::path path_;
    mutable std::mutex mu_;
    TomlTable table_;
    std::string sha256_;
    uint64_t rev_ = 0;

    std::atomic<bool> watching_{false};
    std::thread watch_thread_;
    ChangeCallback on_change_;
    ChangeCallback on_saved_;
};

} // namespace aidu::config
