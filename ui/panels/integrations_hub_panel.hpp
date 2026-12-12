#pragma once

#include "core/config_sync/config_sync.hpp"
#include "ui/ipc/ui_ipc_client.hpp"

#include <QComboBox>
#include <QGridLayout>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QWidget>

namespace aidu::ui {

class IntegrationsHubPanel final : public QWidget {
    Q_OBJECT
public:
    IntegrationsHubPanel(config::ConfigSync& cfg, UiIpcClient& ipc, QWidget* parent = nullptr);

    void refresh_all();
    void trigger_demo_kokoro_tts();
    void trigger_demo_news();
    QString last_tts_status() const;

signals:
    void vram_gate_triggered(const QString& runner_id, const QString& model_id, quint64 est_mb);

protected:
    void resizeEvent(QResizeEvent* ev) override;

private:
    config::ConfigSync& cfg_;
    UiIpcClient& ipc_;

    QGridLayout* grid_ = nullptr;
    QGridLayout* ck_grid_ = nullptr;
    QWidget* voice_card_ = nullptr;
    QWidget* mcp_card_ = nullptr;
    QWidget* oracle_card_ = nullptr;
    QWidget* vbox_card_ = nullptr;
    QWidget* media_card_ = nullptr;

    // Voice Studio
    QLabel* kokoro_en_pill_ = nullptr;
    QLabel* kokoro_ru_pill_ = nullptr;
    QLabel* asr_06b_pill_ = nullptr;
    QLabel* asr_17b_pill_ = nullptr;
    QLineEdit* custom_launcher_edit_ = nullptr;
    QComboBox* tts_lang_ = nullptr;
    QLineEdit* tts_input_ = nullptr;
    QLabel* tts_result_lbl_ = nullptr;

    // MCP + Audit + Oracle + VBox + Media/News
    QLabel* mcp_summary_lbl_ = nullptr;
    QLabel* audit_pill_ = nullptr;
    QLabel* oracle_pill_ = nullptr;
    QLabel* oracle_detail_lbl_ = nullptr;
    QLabel* vbox_pill_ = nullptr;
    QLabel* vbox_detail_lbl_ = nullptr;
    QLabel* media_detail_lbl_ = nullptr;
    QPlainTextEdit* news_output_ = nullptr;
};

} // namespace aidu::ui
