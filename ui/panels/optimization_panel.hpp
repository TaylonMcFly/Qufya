#pragma once

#include "core/config_sync/config_sync.hpp"
#include "ui/animation/animation_engine.hpp"

#include <QComboBox>
#include <QLabel>
#include <QList>
#include <QSpinBox>
#include <QVariantMap>
#include <QWidget>
#include <functional>

class QBoxLayout;
class QCheckBox;
class QFrame;
class QGridLayout;
class QLineEdit;
class QPushButton;
class QScrollArea;
class QStackedWidget;
class QTimer;

namespace aidu::ui {

class GgufPanel;
class ChatProviderPanel;

class OptimizationPanel final : public QWidget {
    Q_OBJECT
public:
    OptimizationPanel(config::ConfigSync& cfg, AnimationEngine& anim, QWidget* parent = nullptr);
    void reload_from_config(bool discard_edits = false);
    void focus_search();
    bool clear_search();
    void set_navigation_width(int width);
    void set_project_source(std::function<QString()> source) { project_source_ = std::move(source); }
    GgufPanel* gguf_panel() const { return gguf_; }
    QList<ChatProviderPanel*> chat_providers() const;

signals:
    void appearance_updated();
    void archived_chats_requested();
    void projects_changed();
    void back_requested();

protected:
    void resizeEvent(QResizeEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    struct PreferenceField {
        QLabel* label;
        QWidget* control;
        QFrame* divider;
    };

    struct PreferenceSection {
        QWidget* body;
        QPushButton* link;
        QList<PreferenceField> fields;
    };

    struct ModelSection {
        QPushButton* link;
        QString search_text;
    };

    QVariantMap form_values() const;
    void update_apply_state();
    void filter_preferences();
    void update_layout(int width);
    void select_section(qsizetype index);
    void update_subsections();

    config::ConfigSync& cfg_;
    AnimationEngine& anim_;
    QVariantMap saved_values_;
    bool loading_ = false;
    qsizetype active_section_ = 0;
    int navigation_width_ = 316;

    QSpinBox* poll_ms_ = nullptr;
    QLabel* status_ = nullptr;
    QPushButton* apply_ = nullptr;
    QBoxLayout* layout_ = nullptr;
    QGridLayout* links_layout_ = nullptr;
    QWidget* rail_ = nullptr;
    QWidget* footer_ = nullptr;
    QScrollArea* scroll_ = nullptr;
    QLineEdit* search_ = nullptr;
    QLabel* no_matches_ = nullptr;
    QList<PreferenceSection> sections_;
    struct Group {
        qsizetype index = 0;
        int active = 0;
        QWidget* navigation = nullptr;
        QBoxLayout* links = nullptr;
        QStackedWidget* pages = nullptr;
        QLabel* heading = nullptr;
        QList<ModelSection> entries;
        QTimer* timer = nullptr;
        bool hovered = false;
    };
    Group models_, integrations_;
    QCheckBox* git_enabled_ = nullptr;
    std::function<QString()> project_source_;
    std::function<void(QString)> reload_mcp_;
    bool compact_navigation_ = false;
    GgufPanel* gguf_ = nullptr;
    class ManualModelsPanel* api_ = nullptr;
    class ManualModelsPanel* weights_ = nullptr;

    QComboBox* theme_box_ = nullptr;
    QComboBox* density_box_ = nullptr;
    QComboBox* font_family_ = nullptr;
    QComboBox* mono_family_ = nullptr;
    QSpinBox* font_pt_ = nullptr;
    QSpinBox* spacing_px_ = nullptr;
    QCheckBox* reduce_motion_ = nullptr;
};

} // namespace aidu::ui
