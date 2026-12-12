#pragma once

#include <QComboBox>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSplitter>
#include <QWidget>

namespace aidu::ui {

class GitDiffPanel final : public QWidget {
    Q_OBJECT
public:
    explicit GitDiffPanel(const QString& repo_root, QWidget* parent = nullptr);

    void set_repo_root(const QString& path);
    void refresh();
    void prepare_merge_preview();

protected:
    void resizeEvent(QResizeEvent* ev) override;

private:
    QString run_git(const QStringList& args, int* out_code = nullptr, int timeout_ms = 2500) const;
    void load_diff_for_selection();
    void evaluate_merge_safety();
    void execute_merge();

    QString repo_root_;
    QString expected_tip_sha_;
    QString expected_source_sha_;
    QString expected_source_branch_;
    QString expected_destination_branch_;
    bool expected_fast_forward_ = false;
    QSplitter* splitter_ = nullptr;
    QComboBox* source_branch_ = nullptr;
    QListWidget* files_list_ = nullptr;
    QListWidget* commits_list_ = nullptr;
    QPlainTextEdit* diff_view_ = nullptr;

    QLabel* merge_type_pill_ = nullptr;
    QLabel* safety_tree_pill_ = nullptr;
    QLabel* safety_conflict_pill_ = nullptr;
    QLabel* safety_tip_pill_ = nullptr;
    QLabel* merge_msg_lbl_ = nullptr;
    QPushButton* prepare_btn_ = nullptr;
    QPushButton* confirm_btn_ = nullptr;
    QPushButton* cancel_btn_ = nullptr;
    bool merge_safe_ = false;
};

} // namespace aidu::ui
