#include "ui/animation/animation_engine.hpp"

#include <QElapsedTimer>
#include <QPointF>
#include <QtMath>
#include <memory>

namespace aidu::ui {

AnimationSettings AnimationSettings::from_config(const config::TomlTable& cfg) {
    AnimationSettings s;
    if (const auto* v = config::get_by_dotted_key(cfg, "ui.animation.enabled"); v && v->is_bool()) {
        s.enabled = std::get<bool>(v->data);
    }
    if (const auto* v = config::get_by_dotted_key(cfg, "ui.animation.instant_off"); v && v->is_bool()) {
        s.instant_off = std::get<bool>(v->data);
    }
    if (const auto* v = config::get_by_dotted_key(cfg, "ui.animation.reduced_motion"); v && v->is_bool()) {
        s.reduced_motion = std::get<bool>(v->data);
    }
    if (const auto* v = config::get_by_dotted_key(cfg, "ui.animation.duration_scale"); v && v->is_double()) {
        s.duration_scale = std::get<double>(v->data);
    }
    if (const auto* v = config::get_by_dotted_key(cfg, "ui.animation.target_fps"); v && v->is_int()) {
        s.target_fps = static_cast<int>(std::get<int64_t>(v->data));
    }
    if (const auto* v = config::get_by_dotted_key(cfg, "ui.animation.easing_curve"); v && v->is_string()) {
        s.easing_name = QString::fromStdString(std::get<std::string>(v->data));
    }
    return s;
}

AnimationEngine::AnimationEngine(QObject* parent) : QObject(parent) {}

void AnimationEngine::apply_settings(const AnimationSettings& s) {
    settings_ = s;
}

QTimer* AnimationEngine::animate(int base_duration_ms,
                                 std::function<void(double)> on_progress,
                                 std::function<void()> on_done) {
    if (!settings_.enabled || settings_.instant_off || base_duration_ms <= 0) {
        on_progress(1.0);
        if (on_done) on_done();
        return nullptr;
    }
    const double mult = settings_.reduced_motion ? 0.35 : qBound(0.1, settings_.duration_scale, 3.0);
    const int duration_ms = qMax(16, qRound(base_duration_ms * mult));
    const int fps = settings_.target_fps > 0 ? qBound(24, settings_.target_fps, 144) : 60;
    const int interval_ms = qMax(1, 1000 / fps);

    QEasingCurve curve(QEasingCurve::OutCubic);
    if (settings_.easing_name == "linear") {
        curve.setType(QEasingCurve::Linear);
    } else if (settings_.easing_name == "cubic_bezier(0.22, 1.0, 0.36, 1.0)") {
        curve.setType(QEasingCurve::BezierSpline);
        curve.addCubicBezierSegment(QPointF{0.22, 1.0}, QPointF{0.36, 1.0}, QPointF{1.0, 1.0});
    } else if (settings_.easing_name == "cubic_bezier(0.16, 1.0, 0.30, 1.0)") {
        curve.setType(QEasingCurve::BezierSpline);
        curve.addCubicBezierSegment(QPointF{0.16, 1.0}, QPointF{0.30, 1.0}, QPointF{1.0, 1.0});
    }
    auto* timer = new QTimer(this);
    auto clock = std::make_shared<QElapsedTimer>();
    clock->start();

    QObject::connect(timer, &QTimer::timeout, this, [timer, clock, duration_ms, curve, on_progress, on_done]() {
        double t = qMin(1.0, static_cast<double>(clock->elapsed()) / duration_ms);
        on_progress(curve.valueForProgress(t));
        if (t >= 1.0) {
            timer->stop();
            timer->deleteLater();
            if (on_done) on_done();
        }
    });
    timer->start(interval_ms);
    return timer;
}

} // namespace aidu::ui
