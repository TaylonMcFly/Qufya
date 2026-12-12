#pragma once

#include <QColor>
#include <QIcon>
#include <QPixmap>
#include <QString>

namespace aidu::ui {

class IconLibrary {
public:
    static QPixmap pixmap(const QString& name, const QColor& color, int size_px = 18);
    static QIcon icon(const QString& name, const QColor& color, int size_px = 18);
};

} // namespace aidu::ui
