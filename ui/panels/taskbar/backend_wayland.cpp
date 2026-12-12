#ifndef _WIN32

#include "ui/panels/taskbar/taskbar_backend.hpp"

#include <QProcess>
#include <cstdlib>

namespace aidu::ui {

std::unique_ptr<HostWindowBackend> create_x11_backend();

namespace {

// Wayland gracefully degrades to proc_only when compositor forbids global window control
class WaylandBackend final : public HostWindowBackend {
public:
    explicit WaylandBackend(QString mode) : mode_(std::move(mode)) {}

    QString capability_badge() const override {
        if (mode_ == "wlr") return "Wayland (wlroots)";
        if (mode_ == "kwin") return "Wayland (KWin D-Bus)";
        return "Wayland (proc_only — compositor restricts global window control)";
    }

    bool supports_window_focus() const override {
        return mode_ == "wlr" || mode_ == "kwin";
    }

    QVector<HostWindowEntry> list_windows() const override {
        QVector<HostWindowEntry> out;
        if (mode_ == "wlr") {
            QProcess p;
            p.start("wlrctl", {"toplevel", "list"});
            if (p.waitForFinished(400)) {
                for (const QString& line : QString::fromUtf8(p.readAllStandardOutput()).split('\n', Qt::SkipEmptyParts)) {
                    HostWindowEntry e;
                    e.title = line;
                    out.push_back(std::move(e));
                }
            }
        }
        return out;
    }

    bool activate_window(uint64_t) const override { return false; }
    bool close_window(uint64_t) const override { return false; }

private:
    QString mode_;
};

} // namespace

std::unique_ptr<HostWindowBackend> create_host_window_backend(const QString& wayland_pref) {
    const char* wayland_disp = std::getenv("WAYLAND_DISPLAY");
    if (!wayland_disp || wayland_disp[0] == '\0') {
        return create_x11_backend();
    }
    if (wayland_pref == "proc_only") return std::make_unique<WaylandBackend>("proc_only");
    const char* xdg = std::getenv("XDG_CURRENT_DESKTOP");
    QString desk = xdg ? QString::fromUtf8(xdg).toLower() : QString();
    if (wayland_pref == "kwin" || desk.contains("kde")) {
        return std::make_unique<WaylandBackend>("kwin");
    }
    if (wayland_pref == "wlr" || desk.contains("hyprland") || desk.contains("sway")) {
        return std::make_unique<WaylandBackend>("wlr");
    }
    return std::make_unique<WaylandBackend>("proc_only");
}

} // namespace aidu::ui

#endif
