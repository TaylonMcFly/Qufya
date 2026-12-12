#pragma once

#include "core/config_sync/toml_codec.hpp"

#include <QFrame>
#include <QLineEdit>
#include <QListWidget>
#include <QLabel>
#include <QList>
#include <QString>

namespace aidu::ui {

class ModelPickerPopup final : public QFrame {
    Q_OBJECT
public:
    explicit ModelPickerPopup(QWidget* parent = nullptr);

    void update_models(const config::TomlTable& config, const QString& current_model,
                       const QList<QPair<QString, QString>>& profile_models = {},
                       const QString& current_profile = {}, bool allow_api = true);
    int item_count() const;

signals:
    void model_selected(const QString& model_name);
    void profile_selected(const QString& profile_id);

private:
    void rebuild_list();
    void select_item(QListWidgetItem* item);

    QLineEdit* search_ = nullptr;
    QListWidget* list_ = nullptr;
    QLabel* empty_ = nullptr;
    QList<QString> models_;
    QList<QPair<QString, QString>> profile_models_;
    QString current_model_;
    QString current_profile_;
};

} // namespace aidu::ui
