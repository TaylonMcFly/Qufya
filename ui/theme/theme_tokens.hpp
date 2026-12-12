#pragma once

#include "core/config_sync/config_sync.hpp"

#include <QColor>
#include <QFont>
#include <QString>
#include <QtMath>

namespace aidu::ui {

struct ThemeTokens {
    QString name = "obsidian_minimal";
    QColor bg_canvas{"#17181B"};
    QColor bg_surface{"#1D1F23"};
    QColor bg_elevated{"#292C32"};
    QColor bg_hover{"#33363D"};
    QColor border_hairline{"#373A42"};
    QColor text_primary{"#ECECF0"};
    QColor text_muted{"#A3A6B0"};
    QColor accent{"#E59A3C"};
    QColor accent_text{"#110D06"};
    QColor cyan{"#38BDF8"};
    QColor warning{"#E5A93C"};
    QColor danger{"#F45B69"};
    QColor success{"#34D399"};

    int spacing_unit_px = 8;
    int base_font_pt = 10;
    QString font_family = "Inter";
    QString mono_font_family = "JetBrains Mono";
    double density_scale = 1.0;

    int step(int multiplier) const noexcept {
        return qMax(2, qRound(spacing_unit_px * multiplier * density_scale));
    }

    static int snap_dpi(double dip, double dpr) noexcept {
        if (dpr <= 0.0) return qRound(dip);
        return qRound(dip * dpr) / qRound(dpr);
    }

    static ThemeTokens from_config(const config::TomlTable& cfg);
    QString to_stylesheet() const;
};

} // namespace aidu::ui
