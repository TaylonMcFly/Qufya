#pragma once

#include "core/config_sync/config_sync.hpp"
#include "ui/ipc/ui_ipc_client.hpp"
#include "ui/panels/taskbar/ecosystem_section.hpp"
#include "ui/panels/taskbar/host_os_section.hpp"

#include <QLabel>
#include <QPushButton>
#include <QStackedWidget>
#include <QTimer>
#include <QWidget>

namespace aidu::ui {

class TaskbarWindow final : public QWidget {
    Q_OBJECT
public:
    TaskbarWindow(config::ConfigSync& cfg, UiIpcClient& ipc, QWidget* parent = nullptr);

    void apply_settings(const config::TomlTable& snapshot);
    void show_section(int idx); // 0 = Ecosystem, 1 = Host OS
    EcosystemSection* ecosystem() const { return eco_; }
    HostOsSection* host_os() const { return host_; }

protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    void refresh();
    void update_telemetry_strip();

    QPushButton* sec_a_btn_ = nullptr;
    QPushButton* sec_b_btn_ = nullptr;
    QLabel* ram_pill_ = nullptr;
    QLabel* vram_pill_ = nullptr;
    QLabel* count_pill_ = nullptr;
    QStackedWidget* stack_ = nullptr;
    EcosystemSection* eco_ = nullptr;
    HostOsSection* host_ = nullptr;
    QTimer* timer_ = nullptr;
};

} // namespace aidu::ui
