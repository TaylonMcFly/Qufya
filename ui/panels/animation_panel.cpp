#include "ui/panels/animation_panel.hpp"

#include <QFormLayout>
#include <QPushButton>
#include <QVBoxLayout>

namespace aidu::ui {

AnimationPanel::AnimationPanel(config::ConfigSync& cfg, AnimationEngine& engine, QWidget* parent)
    : QWidget(parent), cfg_(cfg), engine_(engine) {
    auto* root = new QVBoxLayout(this);
    auto* form = new QFormLayout();

    enabled_ = new QCheckBox("Enable Smooth Transitions", this);
    instant_off_ = new QCheckBox("Instant-Off (0ms Snap)", this);
    reduced_motion_ = new QCheckBox("Reduced Motion", this);
    duration_scale_ = new QDoubleSpinBox(this);
    duration_scale_->setRange(0.1, 3.0);
    duration_scale_->setSingleStep(0.1);
    target_fps_ = new QSpinBox(this);
    target_fps_->setRange(0, 240);
    easing_ = new QComboBox(this);
    easing_->addItems({
        "cubic_bezier(0.22, 1.0, 0.36, 1.0)",
        "cubic_bezier(0.16, 1.0, 0.30, 1.0)",
        "linear",
    });

    form->addRow(enabled_);
    form->addRow(instant_off_);
    form->addRow(reduced_motion_);
    form->addRow("Duration Scale:", duration_scale_);
    form->addRow("Target FPS (0=VSync):", target_fps_);
    form->addRow("Easing Curve:", easing_);
    root->addLayout(form);

    auto* apply_btn = new QPushButton("Apply Animation Settings", this);
    apply_btn->setObjectName("Accent");
    root->addWidget(apply_btn, 0, Qt::AlignLeft);
    root->addStretch();

    connect(apply_btn, &QPushButton::clicked, this, [this]() {
        auto tbl = cfg_.snapshot();
        config::set_by_dotted_key(tbl, "ui.animation.enabled", config::TomlValue(enabled_->isChecked()));
        config::set_by_dotted_key(tbl, "ui.animation.instant_off", config::TomlValue(instant_off_->isChecked()));
        config::set_by_dotted_key(tbl, "ui.animation.reduced_motion", config::TomlValue(reduced_motion_->isChecked()));
        config::set_by_dotted_key(tbl, "ui.animation.duration_scale", config::TomlValue(duration_scale_->value()));
        config::set_by_dotted_key(tbl, "ui.animation.target_fps", config::TomlValue(static_cast<int64_t>(target_fps_->value())));
        config::set_by_dotted_key(tbl, "ui.animation.easing_curve", config::TomlValue(easing_->currentText().toStdString()));
        std::string err;
        if (cfg_.save_atomic(tbl, err)) {
            engine_.apply_settings(AnimationSettings::from_config(tbl));
        }
    });

    reload_from_config();
}

void AnimationPanel::reload_from_config() {
    auto s = AnimationSettings::from_config(cfg_.snapshot());
    enabled_->setChecked(s.enabled);
    instant_off_->setChecked(s.instant_off);
    reduced_motion_->setChecked(s.reduced_motion);
    duration_scale_->setValue(s.duration_scale);
    target_fps_->setValue(s.target_fps);
    easing_->setCurrentText(s.easing_name);
    engine_.apply_settings(s);
}

} // namespace aidu::ui
