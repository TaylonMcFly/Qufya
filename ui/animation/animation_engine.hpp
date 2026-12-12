#pragma once

#include "core/config_sync/toml_codec.hpp"

#include <QEasingCurve>
#include <QObject>
#include <QTimer>
#include <functional>

namespace aidu::ui {

struct AnimationSettings {
    bool enabled = true;
    bool instant_off = false;
    bool reduced_motion = false;
    double duration_scale = 1.0;
    int target_fps = 60;
    QString easing_name = "cubic_bezier(0.22, 1.0, 0.36, 1.0)";

    bool allows_motion() const noexcept { return enabled && !instant_off && !reduced_motion; }
    static AnimationSettings from_config(const config::TomlTable& cfg);
};

class AnimationEngine final : public QObject {
    Q_OBJECT
public:
    explicit AnimationEngine(QObject* parent = nullptr);

    void apply_settings(const AnimationSettings& s);
    const AnimationSettings& settings() const noexcept { return settings_; }

    QTimer* animate(int base_duration_ms, std::function<void(double)> on_progress,
                    std::function<void()> on_done = nullptr);

private:
    AnimationSettings settings_;
};

} // namespace aidu::ui
