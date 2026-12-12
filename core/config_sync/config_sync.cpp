#include "core/config_sync/config_sync.hpp"
#include "core/crypto/crypto.hpp"

#include <chrono>
#include <algorithm>
#include <cctype>
#include <set>
#include <fstream>
#include <sstream>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace aidu::config {

namespace {

bool read_file_text(const std::filesystem::path& p, std::string& out) {
    std::ifstream ifs(p, std::ios::binary);
    if (!ifs) return false;
    std::ostringstream oss;
    oss << ifs.rdbuf();
    out = oss.str();
    return true;
}

std::string checksum(const std::string& raw) {
    return crypto::sha256_hex(std::span<const uint8_t>(
        reinterpret_cast<const uint8_t*>(raw.data()), raw.size()));
}

bool contains_secret(const TomlValue& value) {
    if (const auto* array = value.as_array())
        return std::any_of(array->begin(), array->end(), contains_secret);
    if (const auto* table = value.as_table()) {
        for (auto& [name, item] : *table) {
            std::string key = name;
            std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return char(std::tolower(c)); });
            if ((key == "api_key" || key == "apikey" || key == "password" || key == "secret" ||
                 key == "access_token" || key == "refresh_token" || key == "token" ||
                 key == "private_key" || key == "authorization") &&
                item.is_string() && !std::get<std::string>(item.data).empty()) return true;
            if (contains_secret(item)) return true;
        }
    }
    return false;
}

bool desktop_valid(const TomlTable& root, std::string& error) {
    if (contains_secret(TomlValue(root))) {
        error = "Inline credentials cannot be stored in settings.ini. Use environment variable names.";
        return false;
    }
    for (const auto* kind : {"gguf", "api", "safetensors"}) {
        for (const auto* platform : {"windows", "linux"}) {
            const std::string path = std::string("ui.") + kind + "." + platform + ".profiles";
            auto* profiles = get_by_dotted_key(root, path);
            if (!profiles) continue;
            error = "Invalid or duplicate profile in " + path;
            if (!profiles->is_array()) return false;
            std::set<std::string> ids;
            for (const auto& item : *profiles->as_array()) {
                auto* t = item.as_table();
                if (!t) return false;
                for (auto field : {"id", "name", "model"}) {
                    auto* v = get_by_dotted_key(*t, field);
                    if (!v || !v->is_string() || std::get<std::string>(v->data).empty()) return false;
                }
                if (!ids.insert(std::get<std::string>(t->at("id").data)).second) return false;
                for (auto field : {"projector", "endpoint", "key_variable", "protocol", "advanced", "tested_capabilities"}) {
                    if (const auto* v = get_by_dotted_key(*t, field); v && !v->is_string()) return false;
                }
                auto range = [&](const char* field, int lo, int hi) {
                    const auto* v = get_by_dotted_key(*t, field);
                    return !v || (v->is_int() && std::get<int64_t>(v->data) >= lo &&
                                  std::get<int64_t>(v->data) <= hi);
                };
                if (!range("port", 1, 65535) || !range("context", 128, 2097152) ||
                    !range("gpu_layers", 0, 999)) return false;
            }
        }
    }
    const auto range = [&](const char* key, int low, int high) {
        const auto* v = get_by_dotted_key(root, key);
        if (!v || (v->is_int() && std::get<int64_t>(v->data) >= low &&
                   std::get<int64_t>(v->data) <= high)) return true;
        error = std::string(key) + " must be between " + std::to_string(low) + " and " + std::to_string(high);
        return false;
    };
    if (!range("ui.appearance.base_font_pt", 8, 18) || !range("ui.appearance.spacing_unit_px", 4, 16) ||
        !range("ui.optimization.telemetry_poll_ms", 350, 10000)) return false;
    for (auto key : {"ui.animation.enabled", "ui.animation.instant_off", "ui.animation.reduced_motion"}) {
        if (const auto* v = get_by_dotted_key(root, key); v && !v->is_bool()) {
            error = std::string(key) + " must be true or false";
            return false;
        }
    }
    error.clear();
    return true;
}

} // namespace

ValidationResult validate_config(const TomlTable& root) {
    ValidationResult res;
    auto require_table = [&](std::string_view key) {
        const auto* v = get_by_dotted_key(root, key);
        if (!v || !v->is_table()) res.errors.push_back("missing required table: " + std::string(key));
    };
    const auto* sv = get_by_dotted_key(root, "schema_version");
    if (!sv || !sv->is_int() || std::get<int64_t>(sv->data) != 1) {
        res.errors.push_back("schema_version must equal 1");
    }
    const auto* env = get_by_dotted_key(root, "environment");
    if (!env || !env->is_string()) {
        res.errors.push_back("missing environment");
    } else {
        const auto& e = std::get<std::string>(env->data);
        if (e != "production" && e != "staging" && e != "test") {
            res.errors.push_back("invalid environment: " + e);
        }
    }
    for (const char* req : {"paths.windows", "paths.linux", "services.gemini", "models",
                            "routing.roles", "routing.sub_models.api", "routing.sub_models.local",
                            "routing.effort", "routing.single_model_override",
                            "runners.global", "memory_governance.budgets",
                            "security.broker", "mcp.servers", "relay",
                            "media_acquisition", "virtualbox", "ui.appearance"}) {
        require_table(req);
    }

    const auto* vram_policy = get_by_dotted_key(root, "runners.global.vram_policy");
    if (vram_policy && vram_policy->is_string()) {
        const auto& vp = std::get<std::string>(vram_policy->data);
        if (vp != "ask_before_load" && vp != "auto_budget" && vp != "api_only") {
            res.errors.push_back("invalid runners.global.vram_policy: " + vp);
        }
    }
    res.valid = res.errors.empty();
    return res;
}

std::string ConfigSync::active_os_key() {
#ifdef _WIN32
    return "windows";
#else
    return "linux";
#endif
}

ConfigSync::ConfigSync(std::filesystem::path config_path)
    : path_(std::move(config_path)) {
    if (path_.filename() == "config.toml") {
        const auto ini = path_.parent_path() / "settings.ini";
        std::error_code ec;
        if (std::filesystem::exists(ini, ec)) path_ = ini;
    }
}

ConfigSync::~ConfigSync() { stop_watching(); }

bool ConfigSync::load(std::string& err_out) {
    std::string raw;
    if (!read_file_text(path_, raw)) {
        err_out = "failed to read configuration file";
        return false;
    }
    auto parsed = path_.extension() == ".ini" ? parse_ini(raw) : parse_toml(raw);
    if (!parsed.ok) {
        err_out = "Config parse error at line " + std::to_string(parsed.error_line);
        return false;
    }
    if (path_.extension() == ".ini" && !desktop_valid(parsed.root, err_out)) return false;
    auto val = validate_config(parsed.root);
    if (!val.valid) {
        err_out = "schema validation failed: " + val.errors.front();
        return false;
    }
    std::string digest = crypto::sha256_hex(
        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(raw.data()), raw.size()));
    std::lock_guard lk(mu_);
    table_ = std::move(parsed.root);
    sha256_ = std::move(digest);
    ++rev_;
    return true;
}

bool ConfigSync::load_desktop(std::string& error) {
    if (!load(error)) return false;
    if (path_.filename() != "config.toml") return true;
    if (!desktop_valid(table_, error)) return false;
    const auto dest = path_.parent_path() / "settings.ini";
    const auto backup = path_.parent_path() / "config.toml.pre-ini.bak";
    std::string source;
    if (!read_file_text(path_, source) || checksum(source) != sha256_) {
        error = "The original configuration changed during migration.";
        return false;
    }
    auto ini = serialize_ini(table_);
    auto check = parse_ini(ini);
    if (!check.ok || serialize_toml(check.root) != serialize_toml(table_)) {
        error = "The INI migration could not preserve every field.";
        return false;
    }
    std::error_code ec;
    if (!std::filesystem::exists(backup, ec) && !write_atomic_file(backup, source, error, false)) return false;
    if (!write_atomic_file(dest, ini, error, false) && !std::filesystem::exists(dest, ec)) return false;
    path_ = dest;
    return load(error);
}

void ConfigSync::on_saved(ChangeCallback callback) {
    std::lock_guard lock(mu_);
    on_saved_ = std::move(callback);
}

bool ConfigSync::write_atomic_file(const std::filesystem::path& path_, const std::string& serialized,
                                   std::string& err_out, bool replace) {
    auto parent = path_.parent_path();
    if (!parent.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(parent, ec);
    }
#ifdef _WIN32
    DWORD pid = GetCurrentProcessId();
    auto tmp = path_;
    tmp += L".tmp." + std::to_wstring(pid);

    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        err_out = "failed to create temp config file";
        return false;
    }
    DWORD written = 0;
    BOOL wok = WriteFile(h, serialized.data(), static_cast<DWORD>(serialized.size()), &written, nullptr);
    FlushFileBuffers(h);
    CloseHandle(h);
    if (!wok || written != serialized.size()) {
        DeleteFileW(tmp.c_str());
        err_out = "failed writing temp config file";
        return false;
    }
    for (int attempt = 0; attempt < 6; ++attempt) {
        if (MoveFileExW(tmp.c_str(), path_.c_str(),
                        (replace ? MOVEFILE_REPLACE_EXISTING : 0) | MOVEFILE_WRITE_THROUGH)) {
            return true;
        }
        DWORD err = GetLastError();
        if (err != ERROR_ACCESS_DENIED && err != ERROR_SHARING_VIOLATION) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    DeleteFileW(tmp.c_str());
    err_out = "Could not commit the settings file";
    return false;
#else
    auto tmp = path_;
    tmp += ".tmp." + std::to_string(::getpid());
    int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        err_out = "failed to create temp config file";
        return false;
    }
    size_t off = 0;
    while (off < serialized.size()) {
        ssize_t n = ::write(fd, serialized.data() + off, serialized.size() - off);
        if (n <= 0) {
            ::close(fd);
            ::unlink(tmp.c_str());
            err_out = "failed writing temp config file";
            return false;
        }
        off += static_cast<size_t>(n);
    }
    ::fsync(fd);
    ::close(fd);
    if ((replace ? ::rename(tmp.c_str(), path_.c_str()) : ::link(tmp.c_str(), path_.c_str())) != 0) {
        ::unlink(tmp.c_str());
        err_out = "Could not commit the settings file";
        return false;
    }
    if (!replace) ::unlink(tmp.c_str());
    return true;
#endif
}

bool ConfigSync::save_atomic(const TomlTable& updated, std::string& err_out) {
    auto val = validate_config(updated);
    if (!val.valid) {
        err_out = "schema validation failed: " + val.errors.front();
        return false;
    }
    const bool ini = path_.extension() == ".ini";
    if (ini && !desktop_valid(updated, err_out)) return false;
    std::string serialized = ini ? serialize_ini(updated) : serialize_toml(updated);
    std::string new_sha = crypto::sha256_hex(
        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(serialized.data()), serialized.size()));

    std::unique_lock lk(mu_);
    if (ini && !sha256_.empty()) {
        std::string previous;
        if (!read_file_text(path_, previous) || checksum(previous) != sha256_) {
            err_out = "Settings changed outside AiDualOS. Reopen the application before saving.";
            return false;
        }
        if (new_sha == sha256_) return true;
        auto backup = path_;
        backup += ".bak";
        if (!write_atomic_file(backup, previous, err_out)) return false;
    }
    if (!write_atomic_file(path_, serialized, err_out)) return false;
    table_ = updated;
    sha256_ = new_sha;
    auto revision = ++rev_;
    auto notify = on_saved_;
    lk.unlock();
    if (notify) notify(updated, new_sha, revision);
    return true;
}

bool ConfigSync::set_value(std::string_view dotted_key, std::string_view literal_or_str, std::string& err_out) {
    auto val = parse_toml_literal(literal_or_str);
    if (!val) {
        err_out = "empty value";
        return false;
    }
    TomlTable copy = snapshot();
    if (!set_by_dotted_key(copy, dotted_key, *val)) {
        err_out = "cannot set dotted key: " + std::string(dotted_key);
        return false;
    }
    return save_atomic(copy, err_out);
}

std::optional<TomlValue> ConfigSync::get_value(std::string_view dotted_key) const {
    std::lock_guard lk(mu_);
    const auto* v = get_by_dotted_key(table_, dotted_key);
    if (!v) return std::nullopt;
    return *v;
}

TomlTable ConfigSync::snapshot() const {
    std::lock_guard lk(mu_);
    return table_;
}

std::string ConfigSync::current_sha256() const {
    std::lock_guard lk(mu_);
    return sha256_;
}

uint64_t ConfigSync::current_rev() const {
    std::lock_guard lk(mu_);
    return rev_;
}

void ConfigSync::start_watching(ChangeCallback cb) {
    stop_watching();
    on_change_ = std::move(cb);
    watching_.store(true);
    watch_thread_ = std::thread([this]() {
        while (watching_.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            if (!watching_.load()) break;

            std::string disk_sha;
            TomlTable new_table;
            uint64_t new_rev = 0;
            bool changed = false;
            {
                std::lock_guard lk(mu_);
                std::string raw;
                if (!read_file_text(path_, raw)) continue;
                disk_sha = crypto::sha256_hex(
                    std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(raw.data()), raw.size()));
                if (disk_sha == sha256_) continue; // Atomic lock guarantees zero TOCTOU race

                auto parsed = path_.extension() == ".ini" ? parse_ini(raw) : parse_toml(raw);
                if (!parsed.ok) continue;
                if (!validate_config(parsed.root).valid) continue;

                table_ = std::move(parsed.root);
                sha256_ = disk_sha;
                new_rev = ++rev_;
                new_table = table_;
                changed = true;
            }
            if (changed && on_change_) on_change_(new_table, disk_sha, new_rev);
        }
    });
}

void ConfigSync::stop_watching() {
    watching_.store(false);
    if (watch_thread_.joinable()) watch_thread_.join();
}

} // namespace aidu::config
