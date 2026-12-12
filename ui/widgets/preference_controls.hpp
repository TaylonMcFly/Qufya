#pragma once

#include <QComboBox>
#include <QLineEdit>
#include <QIntValidator>
#include <QPainter>
#include <QSpinBox>
#include <QStyleOption>

namespace aidu::ui {

// An empty field leaves the provider in control. Only explicit numbers are persisted.
class ContextEdit final : public QLineEdit {
public:
    ContextEdit(int value, int low, int high, QWidget* parent) : QLineEdit(parent) {
        auto* numbers = new QIntValidator(low, high, this);
        QLocale locale = QLocale::c();
        locale.setNumberOptions(QLocale::RejectGroupSeparator);
        numbers->setLocale(locale);
        setValidator(numbers);
        setClearButtonEnabled(true);
        setPlaceholderText(tr("Auto"));
        setToolTip(tr("Leave blank to use the provider default, or enter %1–%2 tokens.").arg(low).arg(high));
        if (value > 0) setText(QString::number(value));
    }
    bool valid() const { return text().isEmpty() || (hasAcceptableInput() && text().toInt() > 0); }
    int value() const { return text().toInt(); }
};

inline void paint_preference_arrow(QPainter& painter, const QRect& rect, bool up, const QColor& color) {
    if (rect.isEmpty()) return;
    const QPointF center = QRectF(rect).center();
    const qreal direction = up ? -1 : 1;
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(color, 1.3, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    const QPointF points[] = {center + QPointF(-3, -1.5 * direction),
                             center + QPointF(0, 1.5 * direction),
                             center + QPointF(3, -1.5 * direction)};
    painter.drawPolyline(points, 3);
}

class PreferenceCombo final : public QComboBox {
public:
    using QComboBox::QComboBox;

protected:
    void paintEvent(QPaintEvent* event) override {
        QComboBox::paintEvent(event);
        QStyleOptionComboBox option;
        initStyleOption(&option);
        QPainter painter(this);
        paint_preference_arrow(painter, style()->subControlRect(QStyle::CC_ComboBox, &option, QStyle::SC_ComboBoxArrow, this),
                    false, palette().color(QPalette::Text));
    }
};

class PreferenceSpin final : public QSpinBox {
public:
    using QSpinBox::QSpinBox;

protected:
    void paintEvent(QPaintEvent* event) override {
        QSpinBox::paintEvent(event);
        QStyleOptionSpinBox option;
        initStyleOption(&option);
        QPainter painter(this);
        paint_preference_arrow(painter, style()->subControlRect(QStyle::CC_SpinBox, &option, QStyle::SC_SpinBoxUp, this),
                    true, palette().color(QPalette::Text));
        paint_preference_arrow(painter, style()->subControlRect(QStyle::CC_SpinBox, &option, QStyle::SC_SpinBoxDown, this),
                    false, palette().color(QPalette::Text));
    }
};

} // namespace aidu::ui
