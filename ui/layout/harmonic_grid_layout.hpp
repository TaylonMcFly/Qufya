#pragma once

#include <QLayout>
#include <QList>
#include <QRect>

namespace aidu::ui {

// Mathematical proportional grid layout snapping every rect to physical pixels
class HarmonicGridLayout final : public QLayout {
public:
    explicit HarmonicGridLayout(QWidget* parent = nullptr, int base_unit_px = 8);
    ~HarmonicGridLayout() override;

    void addWidgetProportional(QWidget* w, double weight);
    void setBaseUnit(int px);

    void addItem(QLayoutItem* item) override;
    int count() const override;
    QLayoutItem* itemAt(int index) const override;
    QLayoutItem* takeAt(int index) override;
    QSize sizeHint() const override;
    QSize minimumSize() const override;
    void setGeometry(const QRect& rect) override;

private:
    struct Entry {
        QLayoutItem* item = nullptr;
        double weight = 1.0;
    };
    QList<Entry> items_;
    int unit_px_ = 8;
};

} // namespace aidu::ui
