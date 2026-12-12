#pragma once

#include <QFrame>
#include "ui/shell/project_profile.hpp"
#include <QHash>
#include <QSet>
#include <QByteArray>
#include <QListWidget>
#include <QString>
#include <functional>

class QProcess;
class QTimer;
class QAction;
class QLabel;
class QLineEdit;
class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;

namespace aidu::ui {

struct SidebarThread {
    int index;
    QString title;
    QString project_root;
    QString id{};
    bool pinned = false;
};

enum class ChatAction { Rename, TogglePin, Archive };

class SidebarPanel final : public QFrame {
    Q_OBJECT
public:
    explicit SidebarPanel(const QString& workspace_root, QWidget* parent = nullptr);
    ~SidebarPanel() override;

    void refresh_worktrees(const QString& repo_path = {});
    void set_worktree_creation_pending(bool pending);
    void set_paired_checkout_kind(const QString& kind);
    void set_threads(const QList<SidebarThread>& threads, int active_idx,
                     const QList<ProjectProfile>& profiles = {});
    void set_running_chat(const QString& id);
    void select_thread(int index);
    bool has_searchable_chats() const { return !thread_rows_.isEmpty(); }
    void focus_chat_search();
    void begin_selection(QString id = {}, QString root = {});
    void end_selection();
    QString current_worktree_path() const;
    QAction* worktree_action() const { return worktree_action_; }
    void select_worktree(const QString& path);

signals:
    void new_thread_requested();
    void project_settings_requested(QString root);
    void delete_sessions_requested(QSet<QString> ids, QSet<QString> roots);
    void project_open_requested(QString root);
    void project_chat_requested(QString root);
    void settings_requested();
    void thread_selected(int index);
    void chat_action_requested(const QString& id, ChatAction action);
    void worktree_selected(const QString& path, const QString& branch);
    void worktree_creation_requested();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void start_git_query(const QString& root, const QStringList& args, quint64 generation,
                         std::function<void(bool, const QByteArray&)> done);
    void finish_worktree_refresh(const QString& root, const QString& prefix, const QByteArray& output, bool ok);
    void filter_chats();
    void mark_active_project();
    void toggle_selection(QTreeWidgetItem* item);
    void toggle_project(const QString& root);
    void render_selection();
    bool selecting_ = false;
    QSet<QString> selected_chats_, selected_projects_;
    QPushButton *select_btn_ = nullptr, *delete_btn_ = nullptr, *add_project_ = nullptr;
    QList<QTreeWidgetItem*> visible_chat_matches() const;
    QString workspace_root_;
    QString desired_worktree_path_;
    QString loading_root_;
    quint64 refresh_generation_ = 0;
    QProcess* refresh_process_ = nullptr;
    QTimer* refresh_timeout_ = nullptr;
    std::function<void(bool)> refresh_finish_;
    QLabel* checkout_label_ = nullptr;
    QLabel* projects_label_ = nullptr;
    QLabel* search_status_ = nullptr;
    QLineEdit* chat_search_ = nullptr;
    QPushButton* search_button_ = nullptr;
    QListWidget* worktrees_list_ = nullptr;
    QTreeWidget* threads_list_ = nullptr;
    QHash<int, QTreeWidgetItem*> thread_rows_;
    int active_chat_index_ = -1;
    QString running_chat_id_;
    QHash<QString, bool> project_expansion_before_search_;
    QAction* worktree_action_ = nullptr;
    QString checkout_kind_;
};

} // namespace aidu::ui
