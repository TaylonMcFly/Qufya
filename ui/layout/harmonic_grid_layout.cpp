#include "ui/layout/harmonic_grid_layout.hpp"

#include <QWidget>
#include <QtMath>

namespace aidu::ui {

HarmonicGridLayout::HarmonicGridLayout(QWidget* parent, int base_unit_px)
    : QLayout(parent), unit_px_(qMax(4, base_unit_px)) {}

HarmonicGridLayout::~HarmonicGridLayout() {
    while (auto* it = takeAt(0)) delete it;
}

void HarmonicGridLayout::addWidgetProportional(QWidget* w, double weight) {
    addChildWidget(w);
    items_.append({new QWidgetItem(w), qMax(0.05, weight)});
}

void HarmonicGridLayout::setBaseUnit(int px) {
    unit_px_ = qMax(4, px);
    invalidate();
}

void HarmonicGridLayout::addItem(QLayoutItem* item) {
    items_.append({item, 1.0});
}

int HarmonicGridLayout::count() const { return items_.size(); }

QLayoutItem* HarmonicGridLayout::itemAt(int index) const {
    return (index >= 0 && index < items_.size()) ? items_[index].item : nullptr;
}

QLayoutItem* HarmonicGridLayout::takeAt(int index) {
    if (index < 0 || index >= items_.size()) return nullptr;
    auto e = items_.takeAt(index);
    return e.item;
}

QSize HarmonicGridLayout::sizeHint() const { return QSize(unit_px_ * 80, unit_px_ * 50); }
QSize HarmonicGridLayout::minimumSize() const { return QSize(unit_px_ * 40, unit_px_ * 25); }

void HarmonicGridLayout::setGeometry(const QRect& rect) {
    QLayout::setGeometry(rect);
    if (items_.isEmpty()) return;

    const int gap = unit_px_;
    const bool landscape = rect.width() >= rect.height();
    const int n = items_.size();
    const int total_gaps = (n - 1) * gap;
    const int usable = (landscape ? rect.width() : rect.height()) - total_gaps;

    double sum_w = 0.0;
    for (const auto& e : items_) sum_w += e.weight;
    if (sum_w <= 0.0) sum_w = 1.0;

    int cursor = landscape ? rect.left() : rect.top();
    for (int i = 0; i < n; ++i) {
        int span = (i == n - 1)
            ? ((landscape ? rect.right() + 1 : rect.bottom() + 1) - cursor)
            : qRound((usable * items_[i].weight) / sum_w);
        QRect child_rect = landscape
            ? QRect(cursor, rect.top(), qMax(0, span), rect.height())
            : QRect(rect.left(), cursor, rect.width(), qMax(0, span));
        items_[i].item->setGeometry(child_rect);
        cursor += span + gap;
    }
}

} // namespace aidu::ui
