#include "ui/shell/sidebar_panel.hpp"
#include "ui/theme/icon_library.hpp"

#include <QAction>
#include <QHBoxLayout>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QProcess>
#include <QPushButton>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>

namespace aidu::ui {

namespace {

constexpr int ChatIdRole = Qt::UserRole + 1;
constexpr int RunningChatRole = Qt::UserRole + 2;
constexpr int PinnedChatRole = Qt::UserRole + 3;
constexpr int ChatProjectRole = Qt::UserRole + 4;
const QString pinned_section_key = QStringLiteral(":pinned");

class ProjectChatDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        if (!index.data(RunningChatRole).toBool()) {
            QStyledItemDelegate::paint(painter, option, index);
            return;
        }

        auto text = option;
        text.rect = QStyle::visualRect(option.direction, option.rect, option.rect.adjusted(0, 0, -18, 0));
        QStyledItemDelegate::paint(painter, text, index);

        const QRect dot(option.rect.right() - 13, option.rect.center().y() - 3, 7, 7);
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setPen(Qt::NoPen);
        painter->setBrush(option.palette.brush(QPalette::Text));
        painter->drawEllipse(QStyle::visualRect(option.direction, option.rect, dot));
        painter->restore();
    }
};

class ProjectChatTree final : public QTreeWidget {
public:
    using QTreeWidget::QTreeWidget;

protected:
    void mousePressEvent(QMouseEvent* event) override {
        // Opening a background chat's menu should preserve the active chat.
        if (event->button() == Qt::RightButton) {
            event->accept();
            return;
        }
        QTreeWidget::mousePressEvent(event);
    }

    void drawRow(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        if (selectionModel()->isSelected(index)) {
            painter->save();
            painter->setRenderHint(QPainter::Antialiasing);
            painter->setPen(Qt::NoPen);
            painter->setBrush(palette().brush(QPalette::AlternateBase));
            painter->drawRoundedRect(option.rect.adjusted(1, 1, -4, -1), 7, 7);
            painter->restore();
        }
        QTreeWidget::drawRow(painter, option, index);
    }
};

bool same_path(const QString& a, const QString& b) {
    auto normalized = [](const QString& path) {
        const QFileInfo info(path);
        const auto canonical = info.canonicalFilePath();
        return QDir::cleanPath(canonical.isEmpty() ? info.absoluteFilePath() : canonical);
    };
#ifdef _WIN32
    return normalized(a).compare(normalized(b), Qt::CaseInsensitive) == 0;
#else
    return normalized(a) == normalized(b);
#endif
}
}

SidebarPanel::SidebarPanel(const QString& workspace_root, QWidget* parent)
    : QFrame(parent), workspace_root_(workspace_root), desired_worktree_path_(workspace_root) {
    setObjectName("Sidebar");
    setMinimumWidth(220);
    setMaximumWidth(360);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(12, 8, 12, 12);
    root->setSpacing(8);

    auto* new_btn = new QPushButton("New chat", this);
    new_btn->setObjectName("NewConversation");
    new_btn->setIcon(IconLibrary::icon("plus", QColor("#A3A6B0"), 15));
    auto* navigation = new QHBoxLayout();
    navigation->setSpacing(4);
    navigation->addWidget(new_btn, 1);
    search_button_ = new QPushButton(this);
    search_button_->setObjectName("SidebarChatSearch");
    search_button_->setAccessibleName("Search chats");
    search_button_->setToolTip(tr("Search chats (%1)").arg(QKeySequence("Ctrl+Alt+F").toString(QKeySequence::NativeText)));
    search_button_->setProperty("toolbarAction", true);
    search_button_->setIcon(IconLibrary::icon("search", QColor("#A3A6B0"), 15));
    search_button_->setFixedSize(30, 30);
    search_button_->setCheckable(true);
    search_button_->hide();
    navigation->addWidget(search_button_);
    root->addLayout(navigation);

    chat_search_ = new QLineEdit(this);
    chat_search_->setObjectName("SidebarChatQuery");
    chat_search_->setAccessibleName("Search chats");
    chat_search_->setPlaceholderText("Search chats");
    chat_search_->setClearButtonEnabled(true);
    chat_search_->installEventFilter(this);
    chat_search_->hide();
    root->addWidget(chat_search_);
    search_status_ = new QLabel("No matching chats", this);
    search_status_->setObjectName("Muted");
    search_status_->hide();

    checkout_label_ = new QLabel("Checkouts", this);
    checkout_label_->setObjectName("Muted");
    checkout_label_->hide();
    root->addWidget(checkout_label_);
    worktree_action_ = new QAction("Create worktree…", this);
    worktree_action_->setObjectName("CreateWorktree");
    set_paired_checkout_kind({});

    worktrees_list_ = new QListWidget(this);
    worktrees_list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    worktrees_list_->setTextElideMode(Qt::ElideRight);
    worktrees_list_->setMaximumHeight(160);
    worktrees_list_->hide();
    root->addWidget(worktrees_list_);
    refresh_timeout_ = new QTimer(this);
    refresh_timeout_->setSingleShot(true);
    connect(refresh_timeout_, &QTimer::timeout, this, [this] {
        if (!refresh_process_) return;
        auto* timed_out = refresh_process_;
        const auto generation = refresh_generation_;
        timed_out->kill();
        // Normally QProcess emits finished immediately after kill. Keep the
        // loading state until then so its destructor never waits on the UI thread.
        // Retain a short fallback for a process stuck while starting.
        QTimer::singleShot(500, this, [this, timed_out, generation] {
            if (refresh_generation_ != generation || refresh_process_ != timed_out) return;
            auto finish = refresh_finish_;
            if (finish) finish(false);
        });
    });

    projects_label_ = new QLabel("Projects", this);
    projects_label_->setObjectName("ProjectSectionLabel");
    auto* heading = new QHBoxLayout;
    heading->addWidget(projects_label_, 1);
    select_btn_ = new QPushButton(tr("Select"), this);
    select_btn_->setObjectName("SelectSessions");
    select_btn_->setFlat(true);
    select_btn_->setCursor(Qt::PointingHandCursor);
    delete_btn_ = new QPushButton(this);
    delete_btn_->setObjectName("DeleteSelected");
    delete_btn_->hide();
    heading->addWidget(delete_btn_);
    heading->addWidget(select_btn_);
    connect(select_btn_, &QPushButton::clicked, this, [this] {
        if (selecting_) end_selection();
        else begin_selection();
    });
    connect(delete_btn_, &QPushButton::clicked, this, [this] {
        emit delete_sessions_requested(selected_chats_, selected_projects_);
    });
    auto* addProject = add_project_ = new QPushButton(this);
    addProject->setObjectName("AddProject");
    addProject->setProperty("toolbarAction", true);
    addProject->setIcon(IconLibrary::icon("plus", QColor("#A3A6B0"), 15));
    addProject->setFixedSize(30, 28);
    addProject->setToolTip(tr("Create project or add folder"));
    addProject->setAccessibleName(addProject->toolTip());
    connect(addProject, &QPushButton::clicked, this, [this] { emit project_settings_requested({}); });
    heading->addWidget(addProject);
    root->addLayout(heading);
    root->addWidget(search_status_);

    threads_list_ = new ProjectChatTree(this);
    threads_list_->setObjectName("ProjectChats");
    threads_list_->installEventFilter(this);
    threads_list_->viewport()->installEventFilter(this);
    threads_list_->setItemDelegate(new ProjectChatDelegate(threads_list_));
    threads_list_->setHeaderHidden(true);
    threads_list_->setUniformRowHeights(true);
    threads_list_->setIndentation(16);
    threads_list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    threads_list_->setTextElideMode(Qt::ElideRight);
    root->addWidget(threads_list_, 1);
    setFocusProxy(threads_list_);

    auto* settings_btn = new QPushButton("Settings", this);
    settings_btn->setObjectName("SidebarSettings");
    settings_btn->setIcon(IconLibrary::icon("settings", QColor("#A3A6B0"), 15));
    settings_btn->setToolTip("Settings (Ctrl+,)");
    root->addWidget(settings_btn);

    connect(new_btn, &QPushButton::clicked, this, &SidebarPanel::new_thread_requested);
    connect(settings_btn, &QPushButton::clicked, this, &SidebarPanel::settings_requested);
    connect(search_button_, &QPushButton::toggled, this, [this](bool open) {
        chat_search_->setVisible(open);
        if (open) chat_search_->setFocus(Qt::ShortcutFocusReason);
        else chat_search_->clear();
    });
    connect(chat_search_, &QLineEdit::textChanged, this, &SidebarPanel::filter_chats);
    connect(chat_search_, &QLineEdit::returnPressed, this, [this] {
        if (chat_search_->text().trimmed().isEmpty()) return;
        const auto matches = visible_chat_matches();
        auto* item = threads_list_->currentItem();
        if (!matches.contains(item)) item = matches.value(0);
        if (item) emit thread_selected(item->data(0, Qt::UserRole).toInt());
    });
    connect(worktree_action_, &QAction::triggered, this, &SidebarPanel::worktree_creation_requested);
    connect(worktrees_list_, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        if (!item) return;
        desired_worktree_path_ = item->data(Qt::UserRole).toString();
        emit worktree_selected(desired_worktree_path_, item->data(Qt::UserRole + 1).toString());
    });
    const auto select_chat = [this](QTreeWidgetItem* item) {
        if (!selecting_ && item && item->parent()) emit thread_selected(item->data(0, Qt::UserRole).toInt());
    };
    connect(threads_list_, &QTreeWidget::currentItemChanged, this, select_chat);
    connect(threads_list_, &QTreeWidget::itemClicked, this, select_chat);
    threads_list_->setExpandsOnDoubleClick(false);
    connect(threads_list_, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* item) {
        if (selecting_ || !item || item->parent()) return;
        const auto root = item->data(0, ChatProjectRole).toString();
        if (!root.isEmpty()) emit project_open_requested(root);
    });
    threads_list_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(threads_list_, &QTreeWidget::customContextMenuRequested, this, [this](const QPoint& point) {
        if (selecting_) return;
        const auto* item = threads_list_->itemAt(point);
        if (!item) return;
        if (!item->parent()) {
            const auto path = item->data(0, ChatProjectRole).toString();
            if (path.isEmpty()) return;
            auto* menu = new QMenu(threads_list_);
            menu->setObjectName("ProjectMenu");
            connect(menu, &QMenu::aboutToHide, menu, &QObject::deleteLater);
            menu->addAction(tr("New chat"), this, [this, path] { emit project_chat_requested(path); });
            menu->addAction(tr("Project settings && MCP…"), this, [this, path] { emit project_settings_requested(path); });
            menu->addSeparator();
            menu->addAction(tr("Select"), this, [this, path] { begin_selection({}, path); });
            menu->popup(threads_list_->viewport()->mapToGlobal(point));
            return;
        }
        const auto id = item->data(0, ChatIdRole).toString();
        if (id.isEmpty()) return;
        auto* menu = new QMenu(threads_list_);
        menu->setObjectName("ChatContextMenu");
        connect(menu, &QMenu::aboutToHide, menu, &QObject::deleteLater);
        const auto add = [this, menu, id](const QString& label, ChatAction action) {
            menu->addAction(label, this, [this, id, action] { emit chat_action_requested(id, action); });
        };
        add(tr("Rename"), ChatAction::Rename);
        add(item->data(0, PinnedChatRole).toBool() ? tr("Unpin") : tr("Pin"), ChatAction::TogglePin);
        menu->addSeparator();
        add(tr("Archive"), ChatAction::Archive);
        menu->addAction(tr("Select"), this, [this, id] { begin_selection(id); });
        menu->popup(threads_list_->viewport()->mapToGlobal(point));
    });

    refresh_worktrees();
}

void SidebarPanel::begin_selection(QString id, QString root) {
    selected_chats_.clear();
    selected_projects_.clear();
    selecting_ = true;
    search_button_->setChecked(false);
    chat_search_->clear();
    if (!id.isEmpty() && id != running_chat_id_) selected_chats_.insert(id);
    if (!root.isEmpty()) toggle_project(root);
    render_selection();
    threads_list_->setFocus();
}

void SidebarPanel::end_selection() {
    selecting_ = false;
    selected_chats_.clear();
    selected_projects_.clear();
    render_selection();
    select_thread(active_chat_index_);
    if (auto* active = thread_rows_.value(active_chat_index_)) {
        const QSignalBlocker blocked(threads_list_);
        active->setSelected(true);
    }
}

void SidebarPanel::toggle_project(const QString& root) {
    const auto key = project_key(root);
    const bool add = !selected_projects_.contains(key);
    if (add) selected_projects_.insert(key);
    else selected_projects_.remove(key);
    for (auto* item : thread_rows_) {
        if (project_key(item->data(0, ChatProjectRole).toString()) != key) continue;
        const auto id = item->data(0, ChatIdRole).toString();
        if (add && id != running_chat_id_) selected_chats_.insert(id);
        else selected_chats_.remove(id);
    }
}

void SidebarPanel::toggle_selection(QTreeWidgetItem* item) {
    if (!item || !selecting_) return;
    const auto root = item->data(0, ChatProjectRole).toString();
    if (item->parent()) {
        const auto id = item->data(0, ChatIdRole).toString();
        if (id == running_chat_id_ || id.isEmpty()) return;
        if (selected_chats_.remove(id)) selected_projects_.remove(project_key(root));
        else selected_chats_.insert(id);
    } else if (!root.isEmpty()) toggle_project(root);
    else {
        bool all = true;
        for (int i = 0; i < item->childCount(); ++i) {
            auto* child = item->child(i);
            const auto id = child->data(0, ChatIdRole).toString();
            if (!child->isHidden() && id != running_chat_id_ && !selected_chats_.contains(id)) all = false;
        }
        for (int i = 0; i < item->childCount(); ++i) {
            auto* child = item->child(i);
            const auto id = child->data(0, ChatIdRole).toString();
            if (child->isHidden() || id == running_chat_id_) continue;
            if (all) {
                selected_chats_.remove(id);
                selected_projects_.remove(project_key(child->data(0, ChatProjectRole).toString()));
            } else selected_chats_.insert(id);
        }
    }
    render_selection();
}

void SidebarPanel::render_selection() {
    const QSignalBlocker blocked(threads_list_);
    selected_chats_.remove(running_chat_id_);
    select_btn_->setText(selecting_ ? tr("Cancel") : tr("Select"));
    select_btn_->setVisible(selecting_ || threads_list_->topLevelItemCount() > 0);
    add_project_->setVisible(!selecting_);
    delete_btn_->setVisible(selecting_);
    search_button_->setEnabled(!selecting_);
    chat_search_->setEnabled(!selecting_);
    projects_label_->setVisible(!selecting_);
    if (selecting_) threads_list_->clearSelection();
    QSet<QString> visibleIds, visibleRoots;
    for (int row = 0; row < threads_list_->topLevelItemCount(); ++row) {
        auto* parent = threads_list_->topLevelItem(row);
        const auto root = project_key(parent->data(0, ChatProjectRole).toString());
        if (!root.isEmpty()) visibleRoots.insert(root);
        int selected = 0;
        for (int i = 0; i < parent->childCount(); ++i) {
            auto* child = parent->child(i);
            const auto id = child->data(0, ChatIdRole).toString();
            visibleIds.insert(id);
            const bool checked = selected_chats_.contains(id);
            if (checked) ++selected;
            child->setData(0, Qt::CheckStateRole, selecting_ && id != running_chat_id_ ?
                QVariant(int(checked ? Qt::Checked : Qt::Unchecked)) : QVariant{});
        }
        const bool checked = root.isEmpty() ? selected && selected == parent->childCount() : selected_projects_.contains(root);
        parent->setData(0, Qt::CheckStateRole, selecting_ ?
            QVariant(int(checked ? Qt::Checked : selected ? Qt::PartiallyChecked : Qt::Unchecked)) : QVariant{});
    }
    selected_chats_.intersect(visibleIds);
    selected_projects_.intersect(visibleRoots);
    const auto count = selected_chats_.size() + selected_projects_.size();
    delete_btn_->setEnabled(count > 0);
    delete_btn_->setText(tr("Delete (%1)").arg(count));
    delete_btn_->setToolTip(tr("Selected chats  %1 · Projects  %2").arg(selected_chats_.size()).arg(selected_projects_.size()));
}

void SidebarPanel::focus_chat_search() {
    if (selecting_) return;
    if (!has_searchable_chats()) return;
    search_button_->setChecked(true);
    chat_search_->setFocus(Qt::ShortcutFocusReason);
    chat_search_->selectAll();
}

bool SidebarPanel::eventFilter(QObject* watched, QEvent* event) {
    if (selecting_ && watched == threads_list_->viewport()) {
        if (event->type() == QEvent::MouseButtonPress) {
            auto* mouse = static_cast<QMouseEvent*>(event);
            if (mouse->button() == Qt::LeftButton) {
                const auto pos = mouse->position().toPoint();
                auto* item = threads_list_->itemAt(pos);
                if (item && !item->parent() && !threads_list_->visualItemRect(item).contains(pos))
                    item->setExpanded(!item->isExpanded());
                else toggle_selection(item);
            }
            return true;
        }
        if (event->type() == QEvent::MouseButtonRelease || event->type() == QEvent::MouseButtonDblClick) return true;
    }
    if (selecting_ && watched == threads_list_ && event->type() == QEvent::KeyPress) {
        const auto key = static_cast<QKeyEvent*>(event)->key();
        if (key == Qt::Key_Escape) { end_selection(); return true; }
        if (key == Qt::Key_Space || key == Qt::Key_Return) { toggle_selection(threads_list_->currentItem()); return true; }
    }
    if (watched != chat_search_ || event->type() != QEvent::KeyPress)
        return QFrame::eventFilter(watched, event);
    const auto* key = static_cast<QKeyEvent*>(event);
    if (key->key() == Qt::Key_Escape && key->modifiers() == Qt::NoModifier) {
        search_button_->setChecked(false);
        search_button_->setFocus(Qt::ShortcutFocusReason);
        return true;
    }
    const bool up = key->key() == Qt::Key_Up;
    if ((!up && key->key() != Qt::Key_Down) || (key->modifiers() & ~Qt::KeypadModifier) ||
        chat_search_->text().trimmed().isEmpty())
        return QFrame::eventFilter(watched, event);

    const auto matches = visible_chat_matches();
    if (matches.isEmpty()) return true;
    const qsizetype current = matches.indexOf(threads_list_->currentItem());
    const qsizetype next = qBound(qsizetype{0}, current < 0 ? 0 : current + (up ? -1 : 1), matches.size() - 1);
    const QSignalBlocker blocker(threads_list_);
    threads_list_->setCurrentItem(matches.at(next));
    threads_list_->scrollToItem(matches.at(next));
    return true;
}

QList<QTreeWidgetItem*> SidebarPanel::visible_chat_matches() const {
    QList<QTreeWidgetItem*> matches;
    for (int row = 0; row < threads_list_->topLevelItemCount(); ++row) {
        const auto* project = threads_list_->topLevelItem(row);
        if (project->isHidden() || !project->isExpanded()) continue;
        for (int child = 0; child < project->childCount(); ++child) {
            auto* item = project->child(child);
            if (!item->isHidden()) matches.append(item);
        }
    }
    return matches;
}

SidebarPanel::~SidebarPanel() {
    refresh_timeout_->stop();
    refresh_finish_ = {};
    for (auto* process : findChildren<QProcess*>(QString(), Qt::FindDirectChildrenOnly)) {
        process->disconnect(this);
        if (process->state() == QProcess::NotRunning) continue;
        process->kill();
        process->waitForFinished(500);
    }
}

void SidebarPanel::set_worktree_creation_pending(bool pending) {
    worktree_action_->setEnabled(!pending);
    set_paired_checkout_kind(checkout_kind_);
}

void SidebarPanel::set_paired_checkout_kind(const QString& kind) {
    checkout_kind_ = kind;
    const QString label = kind == "local" ? "Return to local…" : kind == "worktree" ? "Resume worktree…" : "Create worktree…";
    worktree_action_->setText(worktree_action_->isEnabled() ? label : "Checking worktree…");
}

void SidebarPanel::refresh_worktrees(const QString& repo_path) {
    const QString root = repo_path.isEmpty() ? current_worktree_path() : repo_path;
    desired_worktree_path_ = root;
    loading_root_ = root;
    const quint64 generation = ++refresh_generation_;
    refresh_timeout_->stop();
    if (refresh_process_) {
        auto* old = refresh_process_;
        refresh_process_ = nullptr;
        refresh_finish_ = {};
        old->kill();
    }
    worktrees_list_->setEnabled(false);
    // Preserve a project's path relative to the worktree root when the open
    // project is a subdirectory of a larger repository.
    start_git_query(root, {"rev-parse", "--show-prefix"}, generation,
                    [this, root, generation](bool ok, const QByteArray& output) {
        if (!ok) { finish_worktree_refresh(root, {}, {}, false); return; }
        QString prefix = QString::fromUtf8(output);
        if (prefix.endsWith('\n')) prefix.chop(1);
        if (prefix.endsWith('\r')) prefix.chop(1);
        start_git_query(root, {"worktree", "list", "--porcelain", "-z"}, generation,
                        [this, root, prefix](bool list_ok, const QByteArray& outputBytes) {
            finish_worktree_refresh(root, prefix, outputBytes, list_ok);
        });
    });
}

void SidebarPanel::start_git_query(const QString& root, const QStringList& args, quint64 generation,
                                   std::function<void(bool, const QByteArray&)> done) {
    auto* process = new QProcess(this);
    refresh_process_ = process;
    process->setWorkingDirectory(root);
    auto finish = [this, process, generation, done = std::move(done)](bool ok) {
        if (generation != refresh_generation_ || refresh_process_ != process) return;
        refresh_timeout_->stop();
        refresh_process_ = nullptr;
        refresh_finish_ = {};
        const QByteArray output = process->readAllStandardOutput();
        if (process->state() == QProcess::NotRunning) process->deleteLater();
        done(ok, output);
    };
    refresh_finish_ = finish;
    connect(process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), process, &QObject::deleteLater);
    connect(process, &QProcess::errorOccurred, process, [process](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) process->deleteLater();
    });
    connect(process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [finish](int code, QProcess::ExitStatus status) { finish(status == QProcess::NormalExit && code == 0); });
    connect(process, &QProcess::errorOccurred, this, [finish](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) finish(false);
    });
    refresh_timeout_->start(1500);
    process->start("git", args);
}

void SidebarPanel::finish_worktree_refresh(const QString& root, const QString& project_prefix,
                                           const QByteArray& output, bool ok) {
    loading_root_.clear();
    worktrees_list_->clear();
    if (ok) {
        const QString out = QString::fromUtf8(output);
        QString cur_path, cur_branch = "detached";
        auto flush = [&]() {
            if (cur_path.isEmpty()) return;
            const QString project_path = QDir::cleanPath(QDir(cur_path).filePath(project_prefix));
            if (!QFileInfo(project_path).isDir()) return;
            const QString suffix = project_prefix.isEmpty() ? QString() : "/" + QDir::cleanPath(project_prefix);
            const QString label = QString("%1%2  [%3]")
                                      .arg(QFileInfo(cur_path).fileName(), suffix, cur_branch);
            auto* it = new QListWidgetItem(IconLibrary::icon("folder", QColor("#E59A3C"), 14), label, worktrees_list_);
            it->setData(Qt::UserRole, project_path);
            it->setData(Qt::UserRole + 1, cur_branch);
            it->setToolTip(project_path);
        };
        for (const QString& t : out.split(QChar::Null)) {
            if (t.isEmpty()) {
                flush();
                cur_path.clear();
                cur_branch = "detached";
            } else if (t.startsWith("worktree ")) {
                cur_path = t.mid(9);
            } else if (t.startsWith("branch refs/heads/")) {
                cur_branch = t.mid(18);
            }
        }
        flush();
    }
    bool selected = false;
    for (int row = 0; row < worktrees_list_->count(); ++row) {
        if (same_path(worktrees_list_->item(row)->data(Qt::UserRole).toString(), desired_worktree_path_)) {
            worktrees_list_->setCurrentRow(row);
            selected = true;
            break;
        }
    }
    if (!selected) {
        auto* it = new QListWidgetItem(IconLibrary::icon("folder", QColor("#E59A3C"), 14), QFileInfo(root).fileName() + " [local]", worktrees_list_);
        it->setData(Qt::UserRole, desired_worktree_path_);
        it->setData(Qt::UserRole + 1, "local");
        it->setToolTip(desired_worktree_path_);
        worktrees_list_->setCurrentItem(it);
    }
    const int row_height = qMax(25, worktrees_list_->sizeHintForRow(0));
    worktrees_list_->setFixedHeight(qMin(160, row_height * worktrees_list_->count() + 4));
    const bool multiple_checkouts = worktrees_list_->count() > 1;
    checkout_label_->setVisible(multiple_checkouts);
    worktrees_list_->setVisible(multiple_checkouts);
    worktrees_list_->setEnabled(true);
}

void SidebarPanel::set_threads(const QList<SidebarThread>& threads, int active_idx, const QList<ProjectProfile>& profiles) {
    const QSignalBlocker blocked(threads_list_);
    const auto* current = threads_list_->currentItem();
    const QString search_selection = chat_search_->text().trimmed().isEmpty() || !current || !current->parent()
        ? QString{} : current->data(0, ChatIdRole).toString();
    QTreeWidgetItem* restored_result = nullptr;
    QHash<QString, bool> expanded = project_expansion_before_search_;
    for (int row = 0; row < threads_list_->topLevelItemCount(); ++row) {
        auto* project = threads_list_->topLevelItem(row);
        const QString key = project->data(0, Qt::UserRole).toString();
        if (!expanded.contains(key)) expanded.insert(key, project->isExpanded());
    }
    const int scroll = threads_list_->verticalScrollBar()->value();
    threads_list_->clear();
    thread_rows_.clear();
    QHash<QString, QTreeWidgetItem*> projects;
    QHash<QString, int> project_names;
    const auto folder_icon = IconLibrary::icon("folder", QColor("#909BB0"), 14);
    QTreeWidgetItem* pinned = nullptr;
    if (std::any_of(threads.cbegin(), threads.cend(), [](const SidebarThread& chat) { return chat.pinned; })) {
        pinned = new QTreeWidgetItem(threads_list_, {tr("Pinned")});
        pinned->setFlags(pinned->flags() & ~Qt::ItemIsSelectable);
        pinned->setData(0, Qt::UserRole, pinned_section_key);
        pinned->setExpanded(expanded.value(pinned_section_key, true));
    }
    const auto folder = [&](const QString& path, QString name) {
        const auto key = project_key(path);
        auto* project = projects.value(key);
        if (!project) {
            const QString basename = QFileInfo(path).fileName();
            const QString title = !name.isEmpty() ? name : path.isEmpty() ? tr("Chats") : basename.isEmpty() ? QDir::toNativeSeparators(path) : basename;
            project = new QTreeWidgetItem(threads_list_, {title});
            project->setFlags(project->flags() & ~Qt::ItemIsSelectable);
            project->setData(0, Qt::UserRole, key);
            if (!path.isEmpty()) project->setIcon(0, folder_icon);
            project->setData(0, ChatProjectRole, path);
            project->setToolTip(0, QDir::toNativeSeparators(path));
            projects.insert(key, project);
            ++project_names[title];
        }
        return project;
    };
    for (const auto& profile : profiles) folder(profile.root, profile.name);
    for (const auto& chat : threads)
        if (!chat.pinned && !chat.project_root.isEmpty()) folder(QDir::fromNativeSeparators(chat.project_root), {});
    projects_label_->setText(projects.isEmpty() ? tr("New project") : tr("Projects"));
    for (const auto& chat : threads) {
        const auto path = QDir::fromNativeSeparators(chat.project_root);
        auto* project = chat.pinned ? pinned : folder(path, {});
        auto* item = new QTreeWidgetItem(project, {chat.title});
        item->setData(0, Qt::UserRole, chat.index);
        item->setData(0, ChatIdRole, chat.id);
        item->setData(0, PinnedChatRole, chat.pinned);
        item->setData(0, ChatProjectRole, QDir::toNativeSeparators(path));
        item->setToolTip(0, chat.pinned && !path.isEmpty() ? chat.title + '\n' + QDir::toNativeSeparators(path) : chat.title);
        thread_rows_.insert(chat.index, item);
        if (!search_selection.isEmpty() && chat.id == search_selection) restored_result = item;
    }
    for (auto it = projects.cbegin(); it != projects.cend(); ++it) {
        const QString title = it.value()->text(0);
        if (project_names.value(title) > 1 && !it.key().isEmpty()) {
            const auto parent = QDir(QFileInfo(it.value()->data(0, ChatProjectRole).toString()).absolutePath()).dirName();
            if (!parent.isEmpty()) it.value()->setText(0, QString("%1 · %2").arg(title, parent));
        }
        it.value()->setExpanded(expanded.value(it.key(), true));
    }
    mark_active_project();
    set_running_chat(running_chat_id_);
    select_thread(active_idx);
    search_button_->setVisible(!threads.isEmpty());
    if (threads.isEmpty()) search_button_->setChecked(false);
    filter_chats();
    if (restored_result && !restored_result->isHidden() && restored_result->parent()->isExpanded())
        threads_list_->setCurrentItem(restored_result);
    threads_list_->verticalScrollBar()->setValue(scroll);
    render_selection();
}

void SidebarPanel::set_running_chat(const QString& id) {
    running_chat_id_ = id;
    if (selecting_) render_selection();
    const QString running_label = tr("Request in progress");
    for (auto* item : thread_rows_) {
        const bool running = !id.isEmpty() && item->data(0, ChatIdRole).toString() == id;
        if (running == item->data(0, RunningChatRole).toBool()) continue;
        item->setData(0, RunningChatRole, running);
        item->setData(0, Qt::AccessibleDescriptionRole, running ? QVariant(running_label) : QVariant{});
        QString tooltip = item->text(0);
        const auto project = item->data(0, ChatProjectRole).toString();
        if (item->data(0, PinnedChatRole).toBool() && !project.isEmpty()) tooltip += '\n' + project;
        if (running) tooltip += '\n' + running_label;
        item->setToolTip(0, tooltip);
    }
}

void SidebarPanel::filter_chats() {
    const QSignalBlocker blocked(threads_list_);
    const QString query = chat_search_->text().trimmed();
    bool has_matches = false;
    for (int row = 0; row < threads_list_->topLevelItemCount(); ++row) {
        auto* project = threads_list_->topLevelItem(row);
        const QString key = project->data(0, Qt::UserRole).toString();
        const bool match_project = project->text(0).contains(query, Qt::CaseInsensitive) ||
                                   project->data(0, ChatProjectRole).toString().contains(query, Qt::CaseInsensitive);
        bool match_any_chat = match_project && !project->data(0, ChatProjectRole).toString().isEmpty();
        for (int child = 0; child < project->childCount(); ++child) {
            auto* item = project->child(child);
            const bool matches = match_project || item->text(0).contains(query, Qt::CaseInsensitive) ||
                                 item->data(0, ChatProjectRole).toString().contains(query, Qt::CaseInsensitive);
            item->setHidden(!matches);
            match_any_chat |= matches;
        }
        project->setHidden(!match_any_chat);
        has_matches |= match_any_chat;
        if (query.isEmpty()) {
            if (project_expansion_before_search_.contains(key))
                project->setExpanded(project_expansion_before_search_.value(key));
        } else {
            if (!project_expansion_before_search_.contains(key))
                project_expansion_before_search_.insert(key, project->isExpanded());
            if (match_any_chat) project->setExpanded(true);
        }
    }
    if (query.isEmpty()) {
        project_expansion_before_search_.clear();
        threads_list_->setCurrentItem(thread_rows_.value(active_chat_index_));
    } else {
        threads_list_->setCurrentItem(visible_chat_matches().value(0));
    }
    projects_label_->setVisible(!selecting_);
    search_status_->setVisible(!query.isEmpty() && !has_matches);
}

void SidebarPanel::select_thread(int index) {
    active_chat_index_ = index;
    const QSignalBlocker blocked(threads_list_);
    auto* item = thread_rows_.value(index);
    if (item != threads_list_->currentItem()) {
        if (item) {
            auto* project = item->parent();
            project->setExpanded(true);
            const QString key = project->data(0, Qt::UserRole).toString();
            if (project_expansion_before_search_.contains(key))
                project_expansion_before_search_.insert(key, true);
        } else {
            threads_list_->clearSelection();
        }
        threads_list_->setCurrentItem(item);
    }
}

QString SidebarPanel::current_worktree_path() const {
    return desired_worktree_path_.isEmpty() ? workspace_root_ : desired_worktree_path_;
}

void SidebarPanel::mark_active_project() {
    const auto key = project_key(desired_worktree_path_);
    for (int i = 0; i < threads_list_->topLevelItemCount(); ++i) {
        auto* row = threads_list_->topLevelItem(i);
        const auto path = row->data(0, ChatProjectRole).toString();
        if (path.isEmpty()) continue;
        const bool active = project_key(path) == key;
        auto font = row->font(0);
        font.setBold(active);
        row->setFont(0, font);
        row->setIcon(0, IconLibrary::icon("folder", active ? QColor("#E59A3C") : QColor("#909BB0"), 14));
        row->setToolTip(0, QDir::toNativeSeparators(path) + tr("\nRight-click for project settings and MCP"));
    }
}

void SidebarPanel::select_worktree(const QString& path) {
    desired_worktree_path_ = path;
    mark_active_project();
    if (path.isEmpty()) {
        ++refresh_generation_;
        refresh_timeout_->stop();
        refresh_finish_ = {};
        if (refresh_process_) { refresh_process_->kill(); refresh_process_ = nullptr; }
        worktrees_list_->clear();
        worktrees_list_->hide();
        checkout_label_->hide();
        return;
    }
    if (refresh_process_) {
        if (!same_path(loading_root_, path)) refresh_worktrees(path);
        return;
    }
    auto select = [this, &path]() {
        for (int row = 0; row < worktrees_list_->count(); ++row) {
            auto* item = worktrees_list_->item(row);
            if (same_path(item->data(Qt::UserRole).toString(), path)) {
                worktrees_list_->setCurrentRow(row);
                return true;
            }
        }
        return false;
    };
    if (!select()) refresh_worktrees(path);
}

} // namespace aidu::ui
