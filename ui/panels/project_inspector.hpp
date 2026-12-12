#pragma once

#include <QHash>
#include <QJsonObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QWidget>
#include <functional>
#include <memory>

class QLabel;
class QComboBox;
class QLineEdit;
class QListWidget;
class QProcess;
class QTabWidget;
class QSyntaxHighlighter;
class QTimer;
class QFileSystemModel;
class QSortFilterProxyModel;
class QTreeView;
class QTreeWidget;
class QTreeWidgetItem;
class QPushButton;

namespace aidu::ui {

class ProjectCodeView;
bool mcp_text_suffix(const QString& suffix);
QString scoped_mcp_text_file(const QString& root, const QString& absolute);
bool permitted_mcp_entry(const QString& root, const QString& name);

struct DiffStat {
    int added = 0;
    int removed = 0;
};

class ProjectFileSearch final : public QObject {
    Q_OBJECT

public:
    struct Index;
    ProjectFileSearch(QLineEdit* input, QListWidget* results, QLabel* status, QObject* parent,
                      std::shared_ptr<Index> index = {});
    ~ProjectFileSearch() override;
    void set_project_root(const QString& root);
    void set_enabled(bool enabled);
    std::shared_ptr<Index> index() const { return index_; }

signals:
    void file_selected(const QString& path);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void reset_results();
    void refresh();
    void open_match();
    void cancel_scan();
    void collect_scan();
    struct Scan;
    QString root_;
    QString rendered_query_;
    QLineEdit* input_;
    QListWidget* results_;
    QLabel* status_;
    QTimer* scan_timer_;
    std::shared_ptr<Index> index_;
    std::shared_ptr<Scan> scan_;
    bool enabled_ = true;
};

class ProjectInspector final : public QWidget {
    Q_OBJECT

public:
    explicit ProjectInspector(QWidget* parent = nullptr, std::shared_ptr<ProjectFileSearch::Index> index = {});
    ~ProjectInspector() override;

    void set_project_root(const QString& root);
    void open_relative_path(const QString& relative_path, bool show_diff = false);
    void focus_file_line(int line);
    bool open_original_diff_line(const QString& relative_path, int line, bool against_index);
    void open_task_change(const QString& artifact_root, const QString& task_id, const QString& relative_path);
    void open_task_patch(const QString& artifact_root, const QString& task_id, const QStringList& changed_paths);
    QJsonObject task_review_state() const;
    bool restore_task_review(const QString& artifact_root, const QJsonObject& state);
    QJsonObject file_preview_state() const;
    bool restore_file_preview(const QJsonObject& state);
    void show_working_changes();
    bool has_review() const { return task_preview_ || working_changes_; }
    bool is_browsing() const;
    void show_browser();
    void hide_browser();
    void set_browse_action(std::function<void()> action);
    void focus_file_search(const QString& query = {});
    static QString reference_path(const QString& project_root, const QString& absolute_path);
    static QHash<QString, DiffStat> task_diff_stats(const QString& artifact_root, const QString& task_id);

signals:
    void diff_line_referenced(const QString& path, qint64 line, bool before, const QString& scope);
    void file_preview_changed();

protected:
    void changeEvent(QEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    void set_status(const QString& text);
    QString load_project_file(const QString& relative_path);
    void open_file_preview(const QString& relative_path, bool show_diff, int original_line = 0,
                           bool against_index = false);
    void stop_diff();
    void read_git(const QStringList& arguments, std::function<void(QByteArray, bool, bool)> completed);
    void show_git_diff(const QStringList& arguments, const QString& path, const QString& scope,
                       bool indexable = false, int original_line = 0);
    void show_change(QTreeWidgetItem* item);
    void refresh_review(const QJsonObject& restore = {});
    void load_review(const QString& selected_path = {}, const QString& selected_kind = {},
                     const QSet<QString>& selected_files = {}, bool show_file = false);
    struct IndexSelection {
        QStringList paths;
        bool unstage = false;
    };
    IndexSelection index_selection() const;
    void update_index_action();
    void change_index(bool hunk_only);
    void commit_staged();
    void review_commit(const QString& root, const QByteArray& prefix, const QByteArray& snapshot);
    void run_index_git(const QString& root, const QStringList& arguments, const QByteArray& input,
                       std::function<void(bool, const QByteArray&, const QString&)> finished);
    void load_branch_changes(const QString& base, const QString& selected_path);
    void add_change_group(QTreeWidgetItem* group);
    void update_change_list_height();
    void set_working_changes_visible(bool visible);
    void release_browser();
    void reset_browser();
    void update_browser_layout();
    QString root_;
    QString opened_file_;
    int original_line_ = 0;
    bool diff_against_index_ = false;
    bool task_preview_ = false;
    QJsonObject task_review_;
    QJsonObject pending_working_review_;
    bool working_changes_ = false;
    bool staged_files_available_ = false;
    QString commit_message_;
    QString branch_range_;
    quint64 generation_ = 0;
    QLineEdit* path_input_ = nullptr;
    QLabel* status_ = nullptr;
    QTabWidget* tabs_ = nullptr;
    ProjectCodeView* diff_ = nullptr;
    QSyntaxHighlighter* diff_highlighter_ = nullptr;
    ProjectCodeView* content_ = nullptr;
    QProcess* diff_process_ = nullptr;
    QProcess* index_process_ = nullptr;
    QByteArray index_diff_;
    QStringList index_diff_arguments_;
    QWidget* browser_ = nullptr;
    QPushButton* browse_button_ = nullptr;
    std::function<void()> browse_action_;
    QLineEdit* filter_input_ = nullptr;
    QTreeView* tree_ = nullptr;
    ProjectFileSearch* file_search_ = nullptr;
    QTreeWidget* changes_ = nullptr;
    QComboBox* review_scope_ = nullptr;
    QPushButton* refresh_changes_ = nullptr;
    QPushButton* index_action_ = nullptr;
    QPushButton* commit_action_ = nullptr;
    QPushButton* hunk_action_ = nullptr;
    QFileSystemModel* files_model_ = nullptr;
    QSortFilterProxyModel* files_filter_ = nullptr;
};

} // namespace aidu::ui
