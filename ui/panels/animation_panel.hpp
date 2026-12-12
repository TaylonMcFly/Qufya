#pragma once

#include "core/config_sync/config_sync.hpp"
#include "ui/animation/animation_engine.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QSpinBox>
#include <QWidget>

namespace aidu::ui {

class AnimationPanel final : public QWidget {
    Q_OBJECT
public:
    explicit AnimationPanel(config::ConfigSync& cfg, AnimationEngine& engine, QWidget* parent = nullptr);
    void reload_from_config();

private:
    config::ConfigSync& cfg_;
    AnimationEngine& engine_;
    QCheckBox* enabled_ = nullptr;
    QCheckBox* instant_off_ = nullptr;
    QCheckBox* reduced_motion_ = nullptr;
    QDoubleSpinBox* duration_scale_ = nullptr;
    QSpinBox* target_fps_ = nullptr;
    QComboBox* easing_ = nullptr;
};

} // namespace aidu::ui
