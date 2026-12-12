#ifndef _WIN32

#include "ui/panels/taskbar/taskbar_backend.hpp"

#include <QProcess>
#include <QRegularExpression>

namespace aidu::ui {

class X11EwmhBackend final : public HostWindowBackend {
public:
    QString capability_badge() const override { return "X11 EWMH"; }
    bool supports_window_focus() const override { return true; }

    QVector<HostWindowEntry> list_windows() const override {
        QVector<HostWindowEntry> out;
        QProcess p;
        p.start("wmctrl", {"-l", "-p"});
        if (!p.waitForFinished(400)) return out;
        const QString text = QString::fromUtf8(p.readAllStandardOutput());
        for (const QString& line : text.split('\n', Qt::SkipEmptyParts)) {
            QStringList cols = line.split(QRegularExpression("\\s+"), Qt::SkipEmptyParts);
            if (cols.size() < 5) continue;
            HostWindowEntry e;
            e.handle = cols[0].toULongLong(nullptr, 16);
            e.pid = cols[2].toUInt();
            e.title = cols.mid(4).join(' ');
            out.push_back(std::move(e));
        }
        return out;
    }

    bool activate_window(uint64_t handle) const override {
        return QProcess::execute("wmctrl", {"-i", "-a", QString("0x%1").arg(handle, 0, 16)}) == 0;
    }

    bool close_window(uint64_t handle) const override {
        return QProcess::execute("wmctrl", {"-i", "-c", QString("0x%1").arg(handle, 0, 16)}) == 0;
    }
};

std::unique_ptr<HostWindowBackend> create_x11_backend() {
    return std::make_unique<X11EwmhBackend>();
}

} // namespace aidu::ui

#endif
