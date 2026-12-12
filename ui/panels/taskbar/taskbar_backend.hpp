#pragma once

#include <QString>
#include <QVector>
#include <cstdint>
#include <memory>

namespace aidu::ui {

struct HostWindowEntry {
    uint64_t handle = 0;
    uint32_t pid = 0;
    QString title;
    QString app_name;
    bool active = false;
    bool minimized = false;
};

class HostWindowBackend {
public:
    virtual ~HostWindowBackend() = default;
    virtual QString capability_badge() const = 0;
    virtual bool supports_window_focus() const = 0;
    virtual QVector<HostWindowEntry> list_windows() const = 0;
    virtual bool activate_window(uint64_t handle) const = 0;
    virtual bool close_window(uint64_t handle) const = 0;
};

std::unique_ptr<HostWindowBackend> create_host_window_backend(const QString& wayland_pref);

} // namespace aidu::ui
