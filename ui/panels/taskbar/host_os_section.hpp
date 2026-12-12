#pragma once

#include "core/config_sync/config_sync.hpp"
#include "ui/panels/taskbar/taskbar_backend.hpp"

#include <QLabel>
#include <QLineEdit>
#include <QTableWidget>
#include <QWidget>
#include <memory>

namespace aidu::ui {

// Primary Section B: Global Host OS Taskbar (Windows + Processes)
class HostOsSection final : public QWidget {
    Q_OBJECT
public:
    explicit HostOsSection(config::ConfigSync& cfg, QWidget* parent = nullptr);
    void refresh();
    int row_count() const;
    QString backend_badge() const;

private:
    std::unique_ptr<HostWindowBackend> backend_;
    QLabel* badge_ = nullptr;
    QLineEdit* search_ = nullptr;
    QTableWidget* table_ = nullptr;
};

} // namespace aidu::ui
