#pragma once

#include "core/config_sync/config_sync.hpp"
#include "ui/ipc/ui_ipc_client.hpp"

#include <QPushButton>
#include <QTableWidget>
#include <QVector>
#include <QWidget>

namespace aidu::ui {

// Primary Section A: Application Ecosystem Processes (Online | Internal | System-Heavy)
class EcosystemSection final : public QWidget {
    Q_OBJECT
public:
    EcosystemSection(config::ConfigSync& cfg, UiIpcClient& ipc, QWidget* parent = nullptr);
    void refresh();
    void set_filter(const QString& group);
    int row_count() const;

private:
    void render_rows();
    void act_on_selected(const QString& op);

    config::ConfigSync& cfg_;
    UiIpcClient& ipc_;
    QString current_filter_ = "All";
    QPushButton* f_all_ = nullptr;
    QPushButton* f_online_ = nullptr;
    QPushButton* f_internal_ = nullptr;
    QPushButton* f_heavy_ = nullptr;
    QTableWidget* table_ = nullptr;
    QVector<EcosystemItem> cached_items_;
};

} // namespace aidu::ui
