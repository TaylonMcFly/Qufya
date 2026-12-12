#pragma once

#include "core/config_sync/config_sync.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QPlainTextEdit>
#include <QSplitter>
#include <QTableWidget>
#include <QWidget>

namespace aidu::ui {

class SettingsRoutingPanel final : public QWidget {
    Q_OBJECT
public:
    explicit SettingsRoutingPanel(config::ConfigSync& cfg, QWidget* parent = nullptr);

    void reload_from_config();
    bool apply_atomic();
    void set_demo_pending_change(bool enable);

signals:
    void config_applied(const QString& sha256);

protected:
    void resizeEvent(QResizeEvent* ev) override;

private:
    void refresh_preview_and_diff();
    config::TomlTable build_updated_table() const;

    config::ConfigSync& cfg_;
    bool loading_ = false;
    QSplitter* splitter_ = nullptr;
    QComboBox* text_role_ = nullptr;
    QComboBox* mm_role_ = nullptr;
    QComboBox* parser_role_ = nullptr;
    QComboBox* asr_role_ = nullptr;
    QComboBox* tts_role_ = nullptr;
    QCheckBox* single_override_chk_ = nullptr;
    QComboBox* single_override_model_ = nullptr;
    QTableWidget* submodels_tbl_ = nullptr;
    QTableWidget* effort_tbl_ = nullptr;
    QTableWidget* exceptions_tbl_ = nullptr;
    QLabel* diff_status_pill_ = nullptr;
    QPlainTextEdit* toml_diff_view_ = nullptr;
};

} // namespace aidu::ui
