#include "tests/cpp/test_harness.hpp"
#include "core/config_sync/config_sync.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>

using namespace aidu::config;

AIDU_TEST(config_sync_200_atomic_writes_and_watcher_dedup) {
    auto tmp_dir = std::filesystem::temp_directory_path() / "aidu_cfg_test";
    std::filesystem::create_directories(tmp_dir);
    auto cfg_path = tmp_dir / "config.toml";

    std::ifstream src(AIDU_TEST_CONFIG, std::ios::binary);
    AIDU_ASSERT(src.good());
    {
        std::ofstream dst(cfg_path, std::ios::binary | std::ios::trunc);
        dst << src.rdbuf();
    }

    ConfigSync cs(cfg_path);
    std::string err;
    AIDU_ASSERT(cs.load(err));

    std::atomic<int> watch_events{0};
    cs.start_watching([&](const TomlTable&, const std::string&, uint64_t) {
        watch_events.fetch_add(1);
    });

    for (int i = 0; i < 200; ++i) {
        std::string key = "ui.animation.target_fps";
        AIDU_ASSERT(cs.set_value(key, std::to_string(60 + (i % 60)), err));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    // SHA-256 dedup ensures self-originated atomic saves trigger zero spurious watcher loops
    AIDU_ASSERT(watch_events.load() == 0);

    // External modification must be picked up once by watcher
    ConfigSync external_writer(cfg_path);
    AIDU_ASSERT(external_writer.load(err));
    AIDU_ASSERT(external_writer.set_value("routing.single_model_override.enabled", "true", err));

    for (int i = 0; i < 20 && watch_events.load() == 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    AIDU_ASSERT(watch_events.load() == 1);
    auto val = cs.get_value("routing.single_model_override.enabled");
    AIDU_ASSERT(val && val->is_bool() && std::get<bool>(val->data) == true);

    cs.stop_watching();
    std::filesystem::remove_all(tmp_dir);
}

AIDU_TEST(desktop_ini_migration_restart_and_conflict) {
    auto root = std::filesystem::temp_directory_path() /
        ("aidu-settings-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())) /
        std::filesystem::path(u"Новый профиль");
    std::filesystem::create_directories(root);
    auto legacy = root / "config.toml";
    auto ini = root / "settings.ini";
    const auto read = [](const std::filesystem::path& p) {
        std::ifstream stream(p, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(stream), {});
    };
    {
        std::ofstream f(legacy, std::ios::binary);
        f << read(AIDU_TEST_CONFIG) << R"(
[ui.gguf.windows]
server = 'D:\Модели с пробелом\server.exe'
[[ui.gguf.windows.profiles]]
id = "first"
name = "Тест #1"
model = 'D:\Модели\моя.gguf'
context = 2048
tested_capabilities = "{\"vision\":\"supported\"}"
future_setting = 0.123456789123
[[ui.gguf.windows.profiles]]
id = "second"
name = "Другой"
model = "two.gguf"
[ui.api.windows]
profiles = [{id = 'api:local', name = 'A', model = 'test', key_variable = 'TEST_ONLY'}]
[ui.safetensors.windows]
profiles = [{id = 'weights:local', name = 'B', model = 'folder', protocol = 'reranker'}]
[ui.animation]
reduced_motion = false
)";
    }
    auto initial = read(legacy);
    ConfigSync desktop(legacy);
    std::string err;
    AIDU_ASSERT(desktop.load_desktop(err));
    AIDU_ASSERT(desktop.path() == ini && read(root / "config.toml.pre-ini.bak") == initial);
    AIDU_ASSERT(read(ini).starts_with("; AiDualOS") && read(ini).find("[ui.gguf.windows.profiles/2]") != std::string::npos);
    unsigned notified = 0;
    desktop.on_saved([&](const auto&, const auto& hash, uint64_t rev) {
        AIDU_ASSERT(desktop.current_sha256() == hash && desktop.current_rev() == rev);
        ++notified;
    });
    AIDU_ASSERT(desktop.set_value("ui.animation.reduced_motion", "true", err));
    AIDU_ASSERT(notified == 1 && read(legacy) == initial);
    AIDU_ASSERT(read(root / "settings.ini.bak").find("reduced_motion = false") != std::string::npos);
    auto changed = read(ini) + "\n; external\n[Custom]\npath = D:\\Разное\\папка\n";
    changed.replace(changed.find("2048"), 4, "4096");
    std::ofstream(ini, std::ios::binary) << changed;
    AIDU_ASSERT(!desktop.set_value("ui.animation.enabled", "false", err));
    AIDU_ASSERT(notified == 1 && read(ini) == changed);
    ConfigSync restart(legacy);
    AIDU_ASSERT(restart.load_desktop(err) && restart.path() == ini);
    AIDU_ASSERT(restart.get_value("Custom.path")->to_display_string() == "D:\\Разное\\папка");
    auto profiles = restart.get_value("ui.gguf.windows.profiles");
    AIDU_ASSERT(profiles && profiles->as_array()->size() == 2);
    auto first = profiles->as_array()->front().as_table();
    AIDU_ASSERT(first->at("name").to_display_string() == "Тест #1");
    AIDU_ASSERT(first->at("context").to_display_string() == "4096");
    AIDU_ASSERT(std::get<double>(first->at("future_setting").data) == 0.123456789123);
    AIDU_ASSERT(!restart.set_value("ui.api.windows.api_key", "invalid-inline-example", err));
    AIDU_ASSERT(!restart.set_value("ui.animation.reduced_motion", "sometimes", err));
    AIDU_ASSERT(read(ini) == changed);
    std::ofstream(ini, std::ios::app) << "\n[Custom]\npath = 0\n";
    ConfigSync invalid(ini);
    AIDU_ASSERT(!invalid.load(err));
    std::filesystem::remove_all(root.parent_path());
}
