#pragma once

#include "core/config_sync/config_sync.hpp"
#include "ui/animation/animation_engine.hpp"
#include "ui/ipc/ui_ipc_client.hpp"
#include "ui/panels/git_diff_panel.hpp"
#include "ui/panels/integrations_hub_panel.hpp"
#include "ui/panels/optimization_panel.hpp"
#include "ui/panels/settings_routing_panel.hpp"
#include "ui/panels/taskbar/taskbar_window.hpp"
#include "ui/panels/terminal_pane.hpp"
#include "ui/panels/workspace_panel.hpp"
#include "ui/shell/sidebar_panel.hpp"

#include <QFrame>
#include <QHash>
#include <QSet>
#include <QJsonArray>
#include <QLabel>
#include <QMainWindow>
#include <QPointer>
#include <QPushButton>
#include <QStackedWidget>
#include <vector>

class QAction;
class QCloseEvent;
class QHideEvent;
class QSplitter;
class QTimer;

namespace aidu::ui {

class PanelShade;

struct SavedThread {
    QString id;
    QString title;
    QString project_root;
    QJsonArray turns;
    QJsonArray tasks{};
    QString local_project_root{};
    bool draft = false;
    QString custom_title{};
    bool pinned = false;
    bool archived = false;
    QString chat_profile_id{};
    QString coding_profile_id{};

    const QString& display_title() const { return custom_title.isEmpty() ? title : custom_title; }
};

class MainWindow final : public QMainWindow {
    Q_OBJECT
public:
    MainWindow(config::ConfigSync& cfg, UiIpcClient& ipc, AnimationEngine& anim, QWidget* parent = nullptr);

    void set_active_view(int index); // 0..5
    void apply_native_window_colors();
    void toggle_sidebar(bool visible);
    void toggle_terminal_drawer(bool visible);
    void show_vram_dialog(const QString& runner_id,
                          const QString& model_id,
                          quint64 est_mb,
                          bool auto_close_smoke = false);
    void show_alert_banner(const QString& msg, bool show, const QString& btn_text = {});

    WorkspacePanel* workspace() const { return workspace_; }
    GitDiffPanel* git_panel() const { return git_panel_; }
    TaskbarWindow* taskbar() const { return taskbar_; }
    IntegrationsHubPanel* hub_panel() const { return hub_panel_; }
    SettingsRoutingPanel* routing_panel() const { return routing_; }
    OptimizationPanel* optimization_panel() const { return opt_; }
    TerminalPane* terminal_pane() const { return terminal_; }
    SidebarPanel* sidebar() const { return sidebar_; }

signals:
    void appearance_changed();

protected:
    void closeEvent(QCloseEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    void resizeEvent(QResizeEvent* ev) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void place_sidebar_overlay();
    void stop_sidebar_animation();
    void update_dock_transition(QWidget* pane);
    void restore_sidebar_width();
    void update_sidebar_header();
    void choose_new_thread();
    void create_new_thread();
    void create_new_thread_in_project(QString project_root);
    void switch_thread(int index);
    void refresh_project_chats();
    void apply_chat_action(QString id, ChatAction action);
    void manage_archived_chats();
    void delete_sessions(QSet<QString> ids, QSet<QString> roots);
    QString visible_root(const QString& root) const;
    bool persist_threads();
    void schedule_ui_state_save();
    void load_threads();
    void schedule_handoff_check();
    void clear_handoff_pending(const QString& message);
    bool apply_worktree_result(const QJsonObject& result);
    void begin_worktree_operation(const QString& id, const QString& source, const QString& destination,
                                   bool carry_changes, const QString& transfer_digest = {});
    void check_alert_conditions(bool orch_ok);
    QString configured_workspace_root() const;

    config::ConfigSync& cfg_;
    UiIpcClient& ipc_;
    AnimationEngine& anim_;

    QString workspace_root_;
    QString default_project_root_;
    QSplitter* shell_splitter_ = nullptr;
    SidebarPanel* sidebar_ = nullptr;
    PanelShade* sidebar_backdrop_ = nullptr;
    QPointer<QTimer> sidebar_animation_;
    QPointer<PanelShade> dock_shade_;
    QPointer<QTimer> dock_animation_;
    QFrame* sidebar_header_ = nullptr;
    QPushButton* sidebar_toggle_btn_ = nullptr;
    QAction* terminal_action_ = nullptr;
    QLabel* breadcrumb_lbl_ = nullptr;

    QFrame* alert_banner_ = nullptr;
    QLabel* alert_lbl_ = nullptr;
    QPushButton* alert_fix_btn_ = nullptr;

    QStackedWidget* stack_ = nullptr;
    QTimer* ui_state_save_timer_ = nullptr;
    bool ui_state_save_pending_ = false;

    WorkspacePanel* workspace_ = nullptr;
    GitDiffPanel* git_panel_ = nullptr;
    TaskbarWindow* taskbar_ = nullptr;
    IntegrationsHubPanel* hub_panel_ = nullptr;
    SettingsRoutingPanel* routing_ = nullptr;
    OptimizationPanel* opt_ = nullptr;
    TerminalPane* terminal_ = nullptr;

    std::vector<SavedThread> threads_;
    QSet<QString> removed_session_ids_;
    QHash<QString, QString> confirmed_rebind_roots_;
    QHash<QString, qint64> confirmed_project_revisions_;
    QHash<QString, QJsonObject> paired_checkouts_;
    bool worktree_creation_pending_ = false;
    bool handoff_preflight_ = false;
    bool handoff_submitted_ = false;
    bool handoff_carry_changes_ = true;
    QString handoff_operation_id_;
    QString handoff_thread_id_;
    QString handoff_source_root_;
    QString handoff_destination_root_;
    QString handoff_transfer_digest_;
    bool transfer_preview_pending_ = false;
    QString handoff_runtime_id_;
    QString handoff_title_;
    int active_thread_idx_ = 0;
    int view_before_settings_ = 0;
    bool user_hid_sidebar_ = false;
    bool compact_sidebar_ = false;
    int sidebar_width_ = 316;
    bool orch_online_ = false;
    bool runtime_restart_required_ = false;
};

} // namespace aidu::ui
