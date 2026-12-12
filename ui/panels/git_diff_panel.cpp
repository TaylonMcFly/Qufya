#include "ui/panels/git_diff_panel.hpp"
#include "ui/theme/icon_library.hpp"

#include <QFrame>
#include <QHBoxLayout>
#include <QProcess>
#include <QResizeEvent>
#include <QStyle>
#include <QSyntaxHighlighter>
#include <QTextCharFormat>
#include <QVBoxLayout>

namespace aidu::ui {

namespace {

class DiffHighlighter final : public QSyntaxHighlighter {
public:
    explicit DiffHighlighter(QTextDocument* doc) : QSyntaxHighlighter(doc) {
        add_fmt_.setForeground(QColor("#34D399"));
        del_fmt_.setForeground(QColor("#F45B69"));
        hunk_fmt_.setForeground(QColor("#38BDF8"));
        hdr_fmt_.setForeground(QColor("#E59A3C"));
        hdr_fmt_.setFontWeight(QFont::Bold);
    }

protected:
    void highlightBlock(const QString& text) override {
        if (text.startsWith("+++") || text.startsWith("---") || text.startsWith("diff ") || text.startsWith("index ")) {
            setFormat(0, text.size(), hdr_fmt_);
        } else if (text.startsWith("@@")) {
            setFormat(0, text.size(), hunk_fmt_);
        } else if (text.startsWith('+')) {
            setFormat(0, text.size(), add_fmt_);
        } else if (text.startsWith('-')) {
            setFormat(0, text.size(), del_fmt_);
        }
    }

private:
    QTextCharFormat add_fmt_, del_fmt_, hunk_fmt_, hdr_fmt_;
};

void set_pill(QLabel* lbl, const QString& text, const QString& obj_name) {
    lbl->setText(text);
    lbl->setObjectName(obj_name);
    lbl->style()->unpolish(lbl);
    lbl->style()->polish(lbl);
}

} // namespace

GitDiffPanel::GitDiffPanel(const QString& repo_root, QWidget* parent)
    : QWidget(parent), repo_root_(repo_root) {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(16, 12, 16, 12);
    root->setSpacing(10);

    // Header + branch compare selector
    auto* hdr = new QHBoxLayout();
    hdr->setSpacing(8);
    auto* title = new QLabel("Git Changes & Worktree Merge", this);
    title->setObjectName("CardTitle");
    auto* lbl_cmp = new QLabel("Source Branch:", this);
    lbl_cmp->setObjectName("Muted");
    source_branch_ = new QComboBox(this);
    source_branch_->setMinimumWidth(180);
    auto* btn_ref = new QPushButton("Refresh", this);
    btn_ref->setIcon(IconLibrary::icon("refresh", QColor("#EEF2F7"), 14));
    hdr->addWidget(title);
    hdr->addStretch();
    hdr->addWidget(lbl_cmp);
    hdr->addWidget(source_branch_);
    hdr->addWidget(btn_ref);
    root->addLayout(hdr);

    splitter_ = new QSplitter(Qt::Horizontal, this);

    // Left card: Changed files + Incoming Commits
    auto* left_card = new QFrame(splitter_);
    left_card->setObjectName("Card");
    auto* ll = new QVBoxLayout(left_card);
    ll->setContentsMargins(10, 10, 10, 10);
    ll->setSpacing(8);

    auto* f_lbl = new QLabel("CHANGED FILES & BRANCH DELTA", left_card);
    f_lbl->setObjectName("Muted");
    files_list_ = new QListWidget(left_card);
    ll->addWidget(f_lbl);
    ll->addWidget(files_list_, 1);

    auto* c_lbl = new QLabel("INCOMING COMMITS", left_card);
    c_lbl->setObjectName("Muted");
    commits_list_ = new QListWidget(left_card);
    commits_list_->setMaximumHeight(160);
    ll->addWidget(c_lbl);
    ll->addWidget(commits_list_);

    // Right card: Inline Diff Viewer
    auto* right_card = new QFrame(splitter_);
    right_card->setObjectName("Card");
    auto* rl = new QVBoxLayout(right_card);
    rl->setContentsMargins(10, 10, 10, 10);
    rl->setSpacing(8);
    auto* d_lbl = new QLabel("UNIFIED DIFF PREVIEW", right_card);
    d_lbl->setObjectName("Muted");
    diff_view_ = new QPlainTextEdit(right_card);
    diff_view_->setReadOnly(true);
    diff_view_->setStyleSheet("QPlainTextEdit { font-family: 'JetBrains Mono', Consolas; font-size: 9pt; }");
    new DiffHighlighter(diff_view_->document());
    rl->addWidget(d_lbl);
    rl->addWidget(diff_view_, 1);

    splitter_->addWidget(left_card);
    splitter_->addWidget(right_card);
    splitter_->setSizes({340, 760});
    root->addWidget(splitter_, 1);

    // Bottom single-flow Worktree Merge Bar (zero modal clutter)
    auto* merge_card = new QFrame(this);
    merge_card->setObjectName("Card");
    auto* ml = new QVBoxLayout(merge_card);
    ml->setContentsMargins(12, 10, 12, 10);
    ml->setSpacing(8);

    auto* badges = new QHBoxLayout();
    badges->setSpacing(8);
    merge_type_pill_ = new QLabel("MERGE TYPE: --", merge_card);
    merge_type_pill_->setObjectName("PillCyan");
    safety_tree_pill_ = new QLabel("TREE: --", merge_card);
    safety_tree_pill_->setObjectName("PillMuted");
    safety_conflict_pill_ = new QLabel("CONFLICTS: --", merge_card);
    safety_conflict_pill_->setObjectName("PillMuted");
    safety_tip_pill_ = new QLabel("TIP: --", merge_card);
    safety_tip_pill_->setObjectName("PillMuted");
    badges->addWidget(merge_type_pill_);
    badges->addWidget(safety_tree_pill_);
    badges->addWidget(safety_conflict_pill_);
    badges->addWidget(safety_tip_pill_);
    badges->addStretch();
    ml->addLayout(badges);

    auto* actions = new QHBoxLayout();
    actions->setSpacing(8);
    merge_msg_lbl_ = new QLabel("Select a worktree branch to inspect incoming commits and safety checks.", merge_card);
    merge_msg_lbl_->setObjectName("Muted");
    merge_msg_lbl_->setWordWrap(true);
    prepare_btn_ = new QPushButton("Prepare Worktree Merge", merge_card);
    prepare_btn_->setObjectName("Accent");
    confirm_btn_ = new QPushButton("Confirm Merge", merge_card);
    confirm_btn_->setObjectName("Accent");
    confirm_btn_->hide();
    cancel_btn_ = new QPushButton("Cancel", merge_card);
    cancel_btn_->hide();
    actions->addWidget(merge_msg_lbl_, 1);
    actions->addWidget(prepare_btn_);
    actions->addWidget(confirm_btn_);
    actions->addWidget(cancel_btn_);
    ml->addLayout(actions);
    root->addWidget(merge_card);

    connect(btn_ref, &QPushButton::clicked, this, &GitDiffPanel::refresh);
    connect(source_branch_, &QComboBox::currentTextChanged, this, [this]() {
        confirm_btn_->hide();
        cancel_btn_->hide();
        prepare_btn_->show();
        load_diff_for_selection();
        evaluate_merge_safety();
    });
    connect(files_list_, &QListWidget::currentRowChanged, this, [this]() { load_diff_for_selection(); });
    connect(prepare_btn_, &QPushButton::clicked, this, &GitDiffPanel::prepare_merge_preview);
    connect(cancel_btn_, &QPushButton::clicked, this, [this]() {
        confirm_btn_->hide();
        cancel_btn_->hide();
        prepare_btn_->show();
        merge_msg_lbl_->setText("Merge confirmation cancelled.");
    });
    connect(confirm_btn_, &QPushButton::clicked, this, &GitDiffPanel::execute_merge);

    refresh();
}

void GitDiffPanel::set_repo_root(const QString& path) {
    confirm_btn_->hide();
    cancel_btn_->hide();
    prepare_btn_->show();
    merge_msg_lbl_->clear();
    repo_root_ = path;
    refresh();
}

void GitDiffPanel::resizeEvent(QResizeEvent* ev) {
    QWidget::resizeEvent(ev);
    splitter_->setOrientation(ev->size().width() < 820 ? Qt::Vertical : Qt::Horizontal);
}

QString GitDiffPanel::run_git(const QStringList& args, int* out_code, int timeout_ms) const {
    if (repo_root_.isEmpty()) {
        if (out_code) *out_code = -1;
        return {};
    }
    QProcess p;
    p.setWorkingDirectory(repo_root_);
    p.start("git", args);
    if (!p.waitForFinished(timeout_ms)) {
        if (out_code) *out_code = -1;
        return {};
    }
    if (out_code) *out_code = p.exitStatus() == QProcess::NormalExit ? p.exitCode() : -1;
    const QString out = QString::fromUtf8(p.readAllStandardOutput());
    const QString err = QString::fromUtf8(p.readAllStandardError());
    return out.isEmpty() ? err : out;
}

void GitDiffPanel::refresh() {
    const QString prev_branch = source_branch_->currentText();
    source_branch_->blockSignals(true);
    source_branch_->clear();
    commits_list_->clear();
    if (repo_root_.isEmpty()) {
        source_branch_->blockSignals(false);
        files_list_->clear();
        diff_view_->clear();
        merge_safe_ = false;
        prepare_btn_->setEnabled(false);
        for (auto* pill : {merge_type_pill_, safety_tree_pill_, safety_conflict_pill_, safety_tip_pill_})
            set_pill(pill, "—", "PillMuted");
        merge_msg_lbl_->setText(tr("Open a project to view Git changes."));
        return;
    }
    int rc = 0;
    const QString br_raw = run_git({"for-each-ref", "--format=%(refname:short)", "refs/heads/"}, &rc);
    QStringList branches;
    for (const QString& b : br_raw.split('\n', Qt::SkipEmptyParts)) {
        branches.append(b.trimmed());
    }
    const QString current_br = run_git({"rev-parse", "--abbrev-ref", "HEAD"}).trimmed();
    QString preferred;
    for (const QString& b : branches) {
        if (b != current_br) {
            source_branch_->addItem(b);
            if (b.contains("feat/") || b.contains("benchmark")) preferred = b;
        }
    }
    if (source_branch_->count() == 0 && !current_br.isEmpty()) {
        source_branch_->addItem(current_br);
    }
    if (!prev_branch.isEmpty() && source_branch_->findText(prev_branch) >= 0) {
        source_branch_->setCurrentText(prev_branch);
    } else if (!preferred.isEmpty()) {
        source_branch_->setCurrentText(preferred);
    }
    source_branch_->blockSignals(false);

    // List working tree changes + branch delta files
    files_list_->clear();
    const QString st = run_git({"status", "--short"});
    for (const QString& line : st.split('\n', Qt::SkipEmptyParts)) {
        auto* it = new QListWidgetItem("[WT] " + line.trimmed(), files_list_);
        it->setData(Qt::UserRole, "wt:" + line.mid(3).trimmed());
    }

    const QString src = source_branch_->currentText();
    if (!src.isEmpty() && src != current_br) {
        const QString bfiles = run_git({"diff", "--name-status", current_br + ".." + src});
        for (const QString& line : bfiles.split('\n', Qt::SkipEmptyParts)) {
            auto* it = new QListWidgetItem("[IN] " + line.trimmed(), files_list_);
            it->setData(Qt::UserRole, "br:" + line.section('\t', 1).trimmed());
        }
        commits_list_->clear();
        const QString logs = run_git({"log", "--oneline", "-n", "12", current_br + ".." + src});
        for (const QString& l : logs.split('\n', Qt::SkipEmptyParts)) {
            commits_list_->addItem(l.trimmed());
        }
        if (commits_list_->count() == 0) {
            commits_list_->addItem("(No incoming commits ahead of " + current_br + ")");
        }
    }

    load_diff_for_selection();
    evaluate_merge_safety();
}

void GitDiffPanel::load_diff_for_selection() {
    const QString current_br = run_git({"rev-parse", "--abbrev-ref", "HEAD"}).trimmed();
    const QString src = source_branch_->currentText();
    auto* it = files_list_->currentItem();
    QString diff_txt;
    if (it) {
        const QString tag = it->data(Qt::UserRole).toString();
        if (tag.startsWith("wt:")) {
            diff_txt = run_git({"diff", "--", tag.mid(3)});
        } else if (tag.startsWith("br:") && !src.isEmpty()) {
            diff_txt = run_git({"diff", current_br + ".." + src, "--", tag.mid(3)});
        }
    }
    if (diff_txt.isEmpty() && !src.isEmpty() && src != current_br) {
        diff_txt = run_git({"diff", current_br + ".." + src});
    }
    if (diff_txt.isEmpty()) {
        diff_txt = run_git({"diff"});
    }
    if (diff_txt.isEmpty()) {
        diff_txt = "# Working tree & selected branch range are clean.\n" + run_git({"show", "--stat", "-n", "1"});
    }
    diff_view_->setPlainText(diff_txt);
}

void GitDiffPanel::evaluate_merge_safety() {
    const QString src = source_branch_->currentText();
    int cur_rc = 0, status_rc = 0, head_rc = 0, source_rc = 0;
    const QString cur = run_git({"branch", "--show-current"}, &cur_rc).trimmed();
    const QString st = run_git({"--no-optional-locks", "status", "--porcelain", "--untracked-files=normal", "--ignore-submodules=none"}, &status_rc).trimmed();
    const bool tree_clean = status_rc == 0 && st.isEmpty();

    const QString head = run_git({"rev-parse", "--verify", "HEAD^{commit}"}, &head_rc).trimmed();
    const QString source = src.isEmpty() ? QString() : run_git({"rev-parse", "--verify", "refs/heads/" + src + "^{commit}"}, &source_rc).trimmed();
    bool has_conflict = true;
    bool can_ff = false;

    if (cur_rc == 0 && head_rc == 0 && source_rc == 0 && !cur.isEmpty() && !src.isEmpty() && src != cur) {
        int ff_rc = 0;
        run_git({"merge-base", "--is-ancestor", head, source}, &ff_rc);
        can_ff = (ff_rc == 0);
        int merge_rc = 0;
        if (!can_ff) run_git({"merge-tree", "--write-tree", head, source}, &merge_rc);
        has_conflict = !can_ff && merge_rc != 0;
    }

    set_pill(safety_tree_pill_, tree_clean ? "TREE: CLEAN" : "BLOCK: DIRTY TREE",
             tree_clean ? "PillOk" : "PillWarn");
    set_pill(safety_conflict_pill_, has_conflict ? "BLOCK: CONFLICTS" : "CONFLICTS: 0",
             has_conflict ? "PillDanger" : "PillOk");
    set_pill(safety_tip_pill_, "TIP: " + (head.isEmpty() ? "--" : head.left(12)), "PillMuted");

    if (src.isEmpty() || src == cur) {
        set_pill(merge_type_pill_, "NO SOURCE BRANCH", "PillMuted");
        merge_safe_ = false;
        prepare_btn_->setEnabled(false);
        return;
    }

    set_pill(merge_type_pill_, can_ff ? "MERGE: FAST-FORWARD" : "MERGE: 3-WAY", "PillCyan");
    merge_safe_ = cur_rc == 0 && head_rc == 0 && source_rc == 0 && tree_clean && !has_conflict;
    prepare_btn_->setEnabled(merge_safe_);
    if (!tree_clean) {
        merge_msg_lbl_->setText("Safety Block: Working tree has uncommitted modifications. Stash or commit before merging.");
    } else if (has_conflict) {
        merge_msg_lbl_->setText("Safety Block: Potential merge conflict detected against " + src + ".");
    } else {
        merge_msg_lbl_->setText(QString("Ready to merge '%1' into '%2' (%3).").arg(src, cur, can_ff ? "Fast-Forward" : "3-Way"));
    }
}

void GitDiffPanel::prepare_merge_preview() {
    evaluate_merge_safety();
    if (!merge_safe_) return;
    int head_rc = 0, source_rc = 0, branch_rc = 0, ff_rc = 0;
    expected_source_branch_ = source_branch_->currentText();
    expected_destination_branch_ = run_git({"branch", "--show-current"}, &branch_rc).trimmed();
    expected_tip_sha_ = run_git({"rev-parse", "--verify", "HEAD^{commit}"}, &head_rc).trimmed();
    expected_source_sha_ = run_git({"rev-parse", "--verify", "refs/heads/" + expected_source_branch_ + "^{commit}"}, &source_rc).trimmed();
    run_git({"merge-base", "--is-ancestor", expected_tip_sha_, expected_source_sha_}, &ff_rc);
    expected_fast_forward_ = ff_rc == 0;
    int merge_rc = 0;
    if (!expected_fast_forward_) run_git({"merge-tree", "--write-tree", expected_tip_sha_, expected_source_sha_}, &merge_rc, 30000);
    if (branch_rc != 0 || head_rc != 0 || source_rc != 0 || expected_destination_branch_.isEmpty() || ff_rc < 0 || ff_rc > 1 || merge_rc != 0) {
        merge_msg_lbl_->setText("Unable to verify both branches. Refresh before merging.");
        return;
    }
    prepare_btn_->hide();
    confirm_btn_->show();
    cancel_btn_->show();
    merge_msg_lbl_->setText(QString("Confirm inline merge of '%1' (tip lock %2) — click Confirm Merge to apply.")
                                .arg(source_branch_->currentText(), expected_tip_sha_));
}

void GitDiffPanel::execute_merge() {
    int head_rc = 0, source_rc = 0, branch_rc = 0, status_rc = 0;
    const QString now_tip = run_git({"rev-parse", "--verify", "HEAD^{commit}"}, &head_rc).trimmed();
    const QString now_source = run_git({"rev-parse", "--verify", "refs/heads/" + expected_source_branch_ + "^{commit}"}, &source_rc).trimmed();
    const QString now_branch = run_git({"branch", "--show-current"}, &branch_rc).trimmed();
    const QString status = run_git({"--no-optional-locks", "status", "--porcelain", "--untracked-files=normal", "--ignore-submodules=none"}, &status_rc).trimmed();
    if (head_rc != 0 || source_rc != 0 || branch_rc != 0 || status_rc != 0 || !status.isEmpty() ||
        now_tip != expected_tip_sha_ || now_source != expected_source_sha_ || now_branch != expected_destination_branch_ ||
        source_branch_->currentText() != expected_source_branch_) {
        set_pill(safety_tip_pill_, "BLOCK: TIP MOVED", "PillDanger");
        merge_msg_lbl_->setText("Branches or working tree changed since preview. Review the merge again.");
        confirm_btn_->hide();
        cancel_btn_->hide();
        prepare_btn_->show();
        return;
    }
    int rc = 0;
    const QString out = run_git({"merge", "--no-edit", "--no-autostash", "--no-overwrite-ignore",
                                 expected_fast_forward_ ? "--ff-only" : "--no-ff", expected_source_sha_}, &rc, 120000);
    confirm_btn_->hide();
    cancel_btn_->hide();
    prepare_btn_->show();
    merge_msg_lbl_->setText(rc == 0 ? ("Merged cleanly: " + out.trimmed()) : ("Merge failed: " + out.trimmed()));
    refresh();
}

} // namespace aidu::ui
