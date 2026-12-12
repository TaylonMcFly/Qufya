#include "ui/theme/icon_library.hpp"

#include <QByteArray>
#include <QPainter>
#include <QSvgRenderer>

namespace aidu::ui {

namespace {

QString svg_body(const QString& name, const QString& stroke) {
    if (name == "brand_mark") {
        return QString(
            "<svg viewBox='0 0 24 24' fill='none' xmlns='http://www.w3.org/2000/svg'>"
            "<polygon points='12,2 21,7 21,17 12,22 3,17 3,7' stroke='%1' stroke-width='2' stroke-linejoin='round'/>"
            "<path d='M12 2v20M3 7l9 5 9-5' stroke='%1' stroke-width='1.75' stroke-linejoin='round'/>"
            "<circle cx='12' cy='12' r='2.5' fill='%1'/></svg>")
            .arg(stroke);
    }
    const char* inner = nullptr;
    if (name == "workspace") {
        inner = "<rect x='3' y='4' width='18' height='15' rx='2'/><path d='M7 9l3 3-3 3M12 15h5'/>";
    } else if (name == "terminal") {
        inner = "<polyline points='4 17 10 11 4 5'/><line x1='12' y1='19' x2='20' y2='19'/>";
    } else if (name == "git_branch") {
        inner = "<line x1='6' y1='3' x2='6' y2='15'/><circle cx='18' cy='6' r='3'/><circle cx='6' cy='18' r='3'/><path d='M18 9a9 9 0 0 1-9 9'/>";
    } else if (name == "activity") {
        inner = "<polyline points='22 12 18 12 15 21 9 3 6 12 2 12'/>";
    } else if (name == "mic_hub") {
        inner = "<path d='M12 2a3 3 0 0 0-3 3v7a3 3 0 0 0 6 0V5a3 3 0 0 0-3-3Z'/><path d='M19 10v2a7 7 0 0 1-14 0v-2'/><line x1='12' y1='19' x2='12' y2='22'/>";
    } else if (name == "sliders") {
        inner = "<line x1='4' y1='21' x2='4' y2='14'/><line x1='4' y1='10' x2='4' y2='3'/><line x1='12' y1='21' x2='12' y2='12'/><line x1='12' y1='8' x2='12' y2='3'/><line x1='20' y1='21' x2='20' y2='16'/><line x1='20' y1='12' x2='20' y2='3'/><line x1='1' y1='14' x2='7' y2='14'/><line x1='9' y1='8' x2='15' y2='8'/><line x1='17' y1='16' x2='23' y2='16'/>";
    } else if (name == "gauge") {
        inner = "<path d='M12 14l4-4'/><path d='M3.34 19a10 10 0 1 1 17.32 0'/>";
    } else if (name == "shield_vram") {
        inner = "<path d='M12 22s8-4 8-10V5l-8-3-8 3v7c0 6 8 10 8 10z'/><line x1='12' y1='8' x2='12' y2='12'/><line x1='12' y1='16' x2='12.01' y2='16'/>";
    } else if (name == "send") {
        inner = "<line x1='22' y1='2' x2='11' y2='13'/><polygon points='22 2 15 22 11 13 2 9 22 2'/>";
    } else if (name == "stop") {
        inner = "<rect x='6' y='6' width='12' height='12' rx='2'/>";
    } else if (name == "plus") {
        inner = "<line x1='12' y1='5' x2='12' y2='19'/><line x1='5' y1='12' x2='19' y2='12'/>";
    } else if (name == "search") {
        inner = "<circle cx='11' cy='11' r='8'/><line x1='21' y1='21' x2='16.65' y2='16.65'/>";
    } else if (name == "refresh") {
        inner = "<polyline points='23 4 23 10 17 10'/><path d='M20.49 15a9 9 0 1 1-2.12-9.36L23 10'/>";
    } else if (name == "chevron_down") {
        inner = "<polyline points='6 9 12 15 18 9'/>";
    } else if (name == "arrow_left") {
        inner = "<path d='M19 12H5m0 0 6-6m-6 6 6 6'/>";
    } else if (name == "more_horizontal") {
        inner = "<circle cx='5' cy='12' r='0.8'/><circle cx='12' cy='12' r='0.8'/><circle cx='19' cy='12' r='0.8'/>";
    } else if (name == "sidebar") {
        inner = "<rect x='3' y='3' width='18' height='18' rx='2'/><line x1='9' y1='3' x2='9' y2='21'/>";
    } else if (name == "panel_right") {
        inner = "<rect x='3' y='3' width='18' height='18' rx='2'/><line x1='15' y1='3' x2='15' y2='21'/>";
    } else if (name == "expand") {
        inner = "<path d='M9 4H4v5m11-5h5v5M4 15v5h5m11-5v5h-5'/>";
    } else if (name == "restore") {
        inner = "<path d='M4 9h5V4m11 5h-5V4m-6 16v-5H4m11 5v-5h5'/>";
    } else if (name == "folder") {
        inner = "<path d='M22 19a2 2 0 0 1-2 2H4a2 2 0 0 1-2-2V5a2 2 0 0 1 2-2h5l2 3h9a2 2 0 0 1 2 2z'/>";
    } else if (name == "file") {
        inner = "<path d='M7 3h7l4 4v13H7zM14 3v5h4'/>";
    } else if (name == "settings") {
        inner = "<circle cx='12' cy='12' r='3'/><path d='M9.5 3h5l.7 2.5 2.2 1.3 2.5-.7 2.5 4.3-1.8 1.9v2.4l1.8 1.9-2.5 4.3-2.5-.7-2.2 1.3-.7 2.5h-5l-.7-2.5-2.2-1.3-2.5.7-2.5-4.3 1.8-1.9v-2.4l-1.8-1.9 2.5-4.3 2.5.7 2.2-1.3Z' transform='translate(2 1) scale(.83)'/>";
    } else if (name == "alert") {
        inner = "<path d='M10.29 3.86L1.82 18a2 2 0 0 0 1.71 3h16.94a2 2 0 0 0 1.71-3L13.71 3.86a2 2 0 0 0-3.42 0z'/><line x1='12' y1='9' x2='12' y2='13'/><line x1='12' y1='17' x2='12.01' y2='17'/>";
    } else {
        inner = "<circle cx='12' cy='12' r='8'/>";
    }
    return QString(
        "<svg viewBox='0 0 24 24' fill='none' stroke='%1' stroke-width='2' "
        "stroke-linecap='round' stroke-linejoin='round' xmlns='http://www.w3.org/2000/svg'>%2</svg>")
        .arg(stroke, inner);
}

} // namespace

QPixmap IconLibrary::pixmap(const QString& name, const QColor& color, int size_px) {
    QPixmap pm(size_px, size_px);
    pm.fill(Qt::transparent);
    QSvgRenderer renderer(svg_body(name, color.name()).toUtf8());
    QPainter painter(&pm);
    renderer.render(&painter);
    return pm;
}

QIcon IconLibrary::icon(const QString& name, const QColor& color, int size_px) {
    return QIcon(pixmap(name, color, size_px));
}

} // namespace aidu::ui
