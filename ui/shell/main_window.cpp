#include "ui/shell/main_window.hpp"
#include "ui/shell/project_history.hpp"
#include "core/telemetry/telemetry.hpp"
#include "ui/theme/icon_library.hpp"
#include "ui/theme/theme_tokens.hpp"
#include "ui/widgets/vram_approval_dialog.hpp"

#include <QAction>
#include <QApplication>
#include <QDir>
#include <QEvent>
#include <QCheckBox>
#include <QCloseEvent>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPointer>
#include <QResizeEvent>
#include <QSaveFile>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStyle>
#include <QTimer>
#include <QTransform>
#include <QTreeWidget>
#include <QUuid>
#include <QVBoxLayout>
#include <algorithm>
#include <functional>

#ifdef _WIN32
#include <windows.h>
#include <dwmapi.h>
#endif

namespace aidu::ui {

class PanelShade final : public QFrame {
public:
    using QFrame::QFrame;

    void set_tint(QColor color, int opacity) {
        color.setAlpha(opacity);
        if (color == tint_) return;
        tint_ = color;
        update();
    }

protected:
    void paintEvent(QPaintEvent* event) override {
        QPainter painter(this);
        painter.fillRect(event->rect(), tint_);
    }

private:
    QColor tint_{0, 0, 0, 61};
};

namespace {

// Preserve pre-SQLite conversations until their contents are observed in the
// canonical thread. A failed or partial import must never erase local history.
QHash<QString, QJsonArray> pending_legacy_turns;

struct WorkspaceCommand {
    QString title;
    QString search_terms;
    QString shortcut;
    std::function<void()> invoke;
};

class CommandSearch final : public QLineEdit {
public:
    CommandSearch(QTreeWidget& results, QWidget* parent) : QLineEdit(parent), results_(results) {}

protected:
    void keyPressEvent(QKeyEvent* event) override {
        const bool previous = event->key() == Qt::Key_Up;
        if (event->modifiers() == Qt::NoModifier && (previous || event->key() == Qt::Key_Down) &&
            results_.topLevelItemCount() > 0) {
            const int row = results_.indexOfTopLevelItem(results_.currentItem());
            const int next = qBound(0, row + (previous ? -1 : 1), results_.topLevelItemCount() - 1);
            results_.setCurrentItem(results_.topLevelItem(next));
            event->accept();
            return;
        }
        QLineEdit::keyPressEvent(event);
    }

private:
    QTreeWidget& results_;
};

void open_command_menu(QWidget* parent, const QList<WorkspaceCommand>& commands) {
    const QPointer<QWidget> previous_focus(QApplication::focusWidget());
    QDialog dialog(parent);
    dialog.setObjectName("WorkspaceCommandMenu");
    dialog.setWindowTitle(QObject::tr("Commands"));
    dialog.resize(500, 330);
    auto* layout = new QVBoxLayout(&dialog);
    auto* results = new QTreeWidget(&dialog);
    auto* search = new CommandSearch(*results, &dialog);
    search->setObjectName("WorkspaceCommandSearch");
    search->setAccessibleName(QObject::tr("Search commands"));
    search->setPlaceholderText(QObject::tr("Search commands"));
    search->setClearButtonEnabled(true);
    search->addAction(IconLibrary::icon("search", parent->palette().color(QPalette::PlaceholderText), 14),
                      QLineEdit::LeadingPosition);
    layout->addWidget(search);
    results->setObjectName("WorkspaceCommandResults");
    results->setAccessibleName(QObject::tr("Matching commands"));
    results->setColumnCount(2);
    results->setHeaderHidden(true);
    results->setRootIsDecorated(false);
    results->setUniformRowHeights(true);
    results->header()->setStretchLastSection(false);
    results->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    results->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    layout->addWidget(results, 1);
    auto* empty = new QLabel(QObject::tr("No matching commands"), &dialog);
    empty->setObjectName("Muted");
    layout->insertWidget(1, empty);

    const auto filter = [&] {
        const auto terms = search->text().simplified().split(' ', Qt::SkipEmptyParts);
        results->clear();
        for (qsizetype i = 0; i < commands.size(); ++i) {
            const auto& command = commands.at(i);
            const QString keywords = command.title + ' ' + command.search_terms;
            if (!std::all_of(terms.cbegin(), terms.cend(), [&keywords](const QString& term) {
                    return keywords.contains(term, Qt::CaseInsensitive);
                })) continue;
            auto* item = new QTreeWidgetItem(results, {command.title, command.shortcut});
            item->setData(0, Qt::UserRole, i);
            item->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
        }
        results->setCurrentItem(results->topLevelItem(0));
        empty->setVisible(results->topLevelItemCount() == 0);
    };
    QObject::connect(search, &QLineEdit::textChanged, &dialog, filter);
    filter();
    const auto accept_current = [&] {
        if (results->currentItem()) dialog.accept();
    };
    QObject::connect(search, &QLineEdit::returnPressed, &dialog, accept_current);
    QObject::connect(results, &QTreeWidget::itemClicked, &dialog, accept_current);
    QObject::connect(results, &QTreeWidget::itemActivated, &dialog, accept_current);
    search->setFocus();
    if (dialog.exec() == QDialog::Accepted && results->currentItem()) {
        const auto index = results->currentItem()->data(0, Qt::UserRole).toLongLong();
        if (index >= 0 && index < commands.size()) commands.at(index).invoke();
    } else if (previous_focus && previous_focus->window() == parent && previous_focus->isVisible()) {
        previous_focus->setFocus(Qt::OtherFocusReason);
    }
}

bool same_project(const QString& a, const QString& b) {
    if (a.isEmpty() || b.isEmpty()) return a.isEmpty() && b.isEmpty();
    const auto normalize = [](const QString& path) {
        const QFileInfo info(path);
        const QString canonical = info.canonicalFilePath();
        return QDir::cleanPath(canonical.isEmpty() ? info.absoluteFilePath() : canonical);
    };
#ifdef _WIN32
    return normalize(a).compare(normalize(b), Qt::CaseInsensitive) == 0;
#else
    return normalize(a) == normalize(b);
#endif
}

bool legacy_turns_in_canonical(const QJsonArray& legacy, const QJsonArray& canonical) {
    int index = 0;
    for (const auto& value : legacy) {
        const auto old_turn = value.toObject();
        QString role = old_turn.value("role").toString();
        if (role == "ai") role = "assistant";
        const QString text = old_turn.value("text").toString();
        if (text.isEmpty() || (role != "user" && role != "assistant" && role != "error")) return false;
        bool found = false;
        while (index < canonical.size()) {
            const auto candidate = canonical.at(index++).toObject();
            if (candidate.value("role").toString() == role && candidate.value("text").toString() == text) {
                found = true;
                break;
            }
        }
        if (!found) return false;
    }
    return true;
}

const char* kViewTitles[6] = {
    "Workspace",
    "Merge worktrees",
    "Processes",
    "Integrations",
    "Model routing",
    "Settings…",
};

} // namespace

MainWindow::MainWindow(config::ConfigSync& cfg, UiIpcClient& ipc, AnimationEngine& anim, QWidget* parent)
    : QMainWindow(parent), cfg_(cfg), ipc_(ipc), anim_(anim) {
    setWindowTitle("AiDualOS Studio");
    resize(1440, 900);
    setMinimumSize(640, 600);
    default_project_root_ = configured_workspace_root();
    const auto config_dir = QFileInfo(QString::fromStdU16String(cfg_.path().u16string())).absoluteDir();
    workspace_root_ = default_project_root_.isEmpty()
        ? (config_dir.exists() ? config_dir.absolutePath() : QDir::currentPath()) : default_project_root_;

    auto* central = new QWidget(this);
    auto* shell = new QVBoxLayout(central);
    shell->setContentsMargins(0, 0, 0, 0);
    shell->setSpacing(0);
    auto* header = new QHBoxLayout();
    header->setContentsMargins(0, 0, 0, 0);
    header->setSpacing(0);
    shell->addLayout(header);
    shell_splitter_ = new QSplitter(Qt::Horizontal, central);
    shell_splitter_->setObjectName("WorkspaceShell");
    shell_splitter_->setHandleWidth(1);
    shell_splitter_->setChildrenCollapsible(false);
    shell->addWidget(shell_splitter_, 1);

    sidebar_backdrop_ = new PanelShade(central);
    sidebar_backdrop_->setObjectName("SidebarBackdrop");
    sidebar_backdrop_->hide();
    sidebar_backdrop_->installEventFilter(this);
    sidebar_ = new SidebarPanel(workspace_root_, shell_splitter_);

    auto* main_area = new QWidget(shell_splitter_);
    auto* ml = new QVBoxLayout(main_area);
    ml->setContentsMargins(0, 0, 0, 0);
    ml->setSpacing(0);

    const auto theme = ThemeTokens::from_config(cfg_.snapshot());
    auto* topbar = new QFrame(central);
    topbar->setObjectName("TopBar");
    topbar->setFixedHeight(52);
    auto* tbl = new QHBoxLayout(topbar);
    tbl->setContentsMargins(16, 4, 12, 4);
    tbl->setSpacing(5);

    sidebar_header_ = new QFrame(central);
    sidebar_header_->setObjectName("SidebarHeader");
    sidebar_header_->setFixedHeight(topbar->height());
    auto* sidebar_header_layout = new QHBoxLayout(sidebar_header_);
    sidebar_header_layout->setContentsMargins(10, 0, 8, 0);
    sidebar_header_layout->setSpacing(0);
    sidebar_toggle_btn_ = new QPushButton(sidebar_header_);
    sidebar_toggle_btn_->setObjectName("ProjectSidebarToggle");
    sidebar_toggle_btn_->setProperty("toolbarAction", true);
    sidebar_toggle_btn_->setCheckable(true);
    sidebar_toggle_btn_->setChecked(true);
    sidebar_toggle_btn_->setFixedSize(32, 30);
    sidebar_toggle_btn_->setIcon(IconLibrary::icon("sidebar", theme.text_muted, 16));
    sidebar_toggle_btn_->setAccessibleName("Project sidebar");
    sidebar_toggle_btn_->setToolTip("Toggle project sidebar (Ctrl+B)");
    breadcrumb_lbl_ = new QLabel("Workspace", topbar);
    breadcrumb_lbl_->setObjectName("CardTitle");

    auto* menu_button = new QPushButton(topbar);
    menu_button->setObjectName("WorkspaceMenu");
    menu_button->setProperty("toolbarAction", true);
    menu_button->setFixedSize(32, 30);
    menu_button->setIcon(IconLibrary::icon("more_horizontal", theme.text_muted, 16));
    menu_button->setAccessibleName("Menu");
    menu_button->setToolTip("Workspace menu");
    auto* menu = new QMenu(menu_button);
    auto* back_to_workspace = menu->addAction("Back to chat", this, [this] { set_active_view(0); });
    connect(menu, &QMenu::aboutToShow, this, [this, back_to_workspace] {
        back_to_workspace->setVisible(stack_->currentIndex() != 0);
    });
    terminal_action_ = new QAction(IconLibrary::icon("terminal", theme.text_muted, 16), tr("Terminal"), this);
    terminal_action_->setObjectName("WorkspaceTerminal");
    terminal_action_->setCheckable(true);
    terminal_action_->setShortcut(QKeySequence("Ctrl+`"));
    addAction(terminal_action_);
    auto* worktrees = menu->addMenu("Worktrees");
    worktrees->addAction(sidebar_->worktree_action());
    worktrees->addAction(kViewTitles[1], this, [this] { set_active_view(1); });
    worktrees->addAction("Refresh list", sidebar_, [this] { sidebar_->refresh_worktrees(); });
    const auto open_settings = [this] { set_active_view(5); };
    auto* menu_settings = menu->addAction(IconLibrary::icon("settings", theme.text_muted, 15),
                                          tr("Settings"), this, open_settings);
    menu_settings->setObjectName("WorkspaceMenuSettings");
    connect(sidebar_, &SidebarPanel::settings_requested, this, open_settings);
    connect(new QShortcut(QKeySequence("Ctrl+,"), this), &QShortcut::activated, this, open_settings);
    menu_button->setMenu(menu);

    sidebar_header_layout->addWidget(sidebar_toggle_btn_);
    sidebar_header_layout->addStretch(1);
    header->addWidget(sidebar_header_);
    tbl->addWidget(breadcrumb_lbl_, 1);
    tbl->addWidget(menu_button);
    header->addWidget(topbar, 1);

    // The alert belongs to the conversation column instead of the right-hand tools.
    alert_banner_ = new QFrame(main_area);
    alert_banner_->setObjectName("AlertBanner");
    auto* al = new QHBoxLayout(alert_banner_);
    al->setContentsMargins(8, 3, 5, 3);
    al->setSpacing(6);
    auto* a_ico = new QLabel(alert_banner_);
    a_ico->setPixmap(IconLibrary::pixmap("alert", QColor("#E59A3C"), 14));
    alert_lbl_ = new QLabel(alert_banner_);
    alert_lbl_->setTextFormat(Qt::PlainText);
    alert_lbl_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    alert_lbl_->setWordWrap(true);
    alert_fix_btn_ = new QPushButton("Fix in Routing", alert_banner_);
    alert_fix_btn_->setObjectName("PillBtn");
    auto* alert_close_btn = new QPushButton(QStringLiteral("×"), alert_banner_);
    alert_close_btn->setObjectName("DismissConversationAlert");
    alert_close_btn->setProperty("toolbarAction", true);
    alert_close_btn->setFixedSize(24, 24);
    alert_close_btn->setAccessibleName(tr("Dismiss alert"));
    alert_close_btn->setToolTip(tr("Dismiss alert"));
    al->addWidget(a_ico);
    al->addWidget(alert_lbl_, 1);
    al->addWidget(alert_fix_btn_);
    al->addWidget(alert_close_btn);
    alert_banner_->hide();

    stack_ = new QStackedWidget(main_area);

    workspace_ = new WorkspacePanel(cfg_, ipc_, stack_, workspace_root_);
    workspace_->attach_conversation_alert(alert_banner_);
    connect(workspace_, &WorkspacePanel::dock_view_changed, this, &MainWindow::update_dock_transition);
    ui_state_save_timer_ = new QTimer(this);
    ui_state_save_timer_->setSingleShot(true);
    ui_state_save_timer_->setInterval(400);
    connect(workspace_, &WorkspacePanel::composer_draft_changed, this, &MainWindow::schedule_ui_state_save);
    connect(workspace_, &WorkspacePanel::file_preview_changed, this, &MainWindow::schedule_ui_state_save);
    connect(workspace_, &WorkspacePanel::split_layout_changed, this, &MainWindow::schedule_ui_state_save);
    connect(ui_state_save_timer_, &QTimer::timeout, this, [this] {
        if (ui_state_save_pending_ && !persist_threads()) qWarning("Could not save local chat state.");
    });
    auto* working_changes = new QAction(tr("Working changes"), menu);
    working_changes->setObjectName("WorkspaceWorkingChanges");
    menu->insertAction(worktrees->menuAction(), working_changes);
    connect(working_changes, &QAction::triggered, this, [this] {
        set_active_view(0);
        workspace_->show_working_changes();
    });
    connect(menu, &QMenu::aboutToShow, this, [this, working_changes, menu_settings, worktrees] {
        const bool project_open = stack_->currentWidget() == workspace_ && workspace_->has_project_context();
        working_changes->setVisible(project_open);
        worktrees->menuAction()->setVisible(workspace_->has_project_context());
        menu_settings->setVisible(!sidebar_->isVisible());
    });
    tbl->insertWidget(1, workspace_->conversation_header(), 1);
    tbl->addWidget(workspace_->dock_button());
    workspace_->set_dock_header_layout(tbl);
    git_panel_ = new GitDiffPanel(QString{}, stack_);
    taskbar_ = new TaskbarWindow(cfg_, ipc_, stack_);
    hub_panel_ = new IntegrationsHubPanel(cfg_, ipc_, stack_);
    routing_ = new SettingsRoutingPanel(cfg_, stack_);
    opt_ = new OptimizationPanel(cfg_, anim_, stack_);
    workspace_->attach_chat_providers(opt_->chat_providers());
    connect(opt_, &OptimizationPanel::projects_changed, this, &MainWindow::refresh_project_chats);
    opt_->set_project_source([this] { return workspace_->current_project_folder(); });
    connect(opt_, &OptimizationPanel::archived_chats_requested, this, &MainWindow::manage_archived_chats);
    connect(sidebar_, &SidebarPanel::delete_sessions_requested, this, &MainWindow::delete_sessions);
    const auto close_settings = [this] {
        set_active_view(view_before_settings_);
        if (view_before_settings_ == 0) workspace_->setFocus(Qt::OtherFocusReason);
    };
    connect(opt_, &OptimizationPanel::back_requested, this, close_settings);
    auto* escape_settings = new QShortcut(QKeySequence(Qt::Key_Escape), this);
    escape_settings->setEnabled(false);
    connect(escape_settings, &QShortcut::activated, this, [this, close_settings] {
        if (!opt_->clear_search()) close_settings();
    });

    stack_->addWidget(workspace_);
    stack_->addWidget(git_panel_);
    stack_->addWidget(taskbar_);
    stack_->addWidget(hub_panel_);
    stack_->addWidget(routing_);
    stack_->addWidget(opt_);
    connect(stack_, &QStackedWidget::currentChanged, this, [this, topbar, escape_settings](int) {
        const bool settings = stack_->currentWidget() == opt_;
        if (stack_->currentWidget() != workspace_) update_dock_transition(nullptr);
        sidebar_header_->setVisible(!settings);
        topbar->setVisible(!settings);
        escape_settings->setEnabled(settings);
        if (settings || !compact_sidebar_) {
            stop_sidebar_animation();
            sidebar_backdrop_->hide();
            const bool show_sidebar = !settings && !user_hid_sidebar_;
            sidebar_->setVisible(show_sidebar);
            sidebar_toggle_btn_->setChecked(show_sidebar);
            if (show_sidebar) restore_sidebar_width();
        }
    });

    auto* terminal_drawer = new QFrame(workspace_);
    terminal_drawer->setObjectName("DrawerPane");
    terminal_drawer->setMinimumWidth(264);
    terminal_drawer->setMinimumHeight(132);
    terminal_drawer->hide();
    auto* td_l = new QVBoxLayout(terminal_drawer);
    td_l->setContentsMargins(0, 0, 0, 0);
    terminal_ = new TerminalPane(workspace_root_, terminal_drawer);
    td_l->addWidget(terminal_);
    terminal_drawer->setFocusProxy(terminal_);
    workspace_->attach_terminal(terminal_drawer, terminal_action_);
    connect(terminal_, &TerminalPane::attach_output, workspace_, &WorkspacePanel::attach_terminal_output);
    connect(workspace_, &WorkspacePanel::terminal_inspection, terminal_, &TerminalPane::propose_inspection);
    connect(workspace_, &WorkspacePanel::terminal_tool_event, terminal_, &TerminalPane::log_tool);
    ml->addWidget(stack_, 1);

    shell_splitter_->addWidget(sidebar_);
    shell_splitter_->addWidget(main_area);
    shell_splitter_->setStretchFactor(0, 0);
    shell_splitter_->setStretchFactor(1, 1);
    connect(shell_splitter_, &QSplitter::splitterMoved, this, [this] {
        if (!compact_sidebar_ && !sidebar_->isHidden()) {
            sidebar_width_ = sidebar_->width();
            update_sidebar_header();
            schedule_ui_state_save();
        }
    });
    sidebar_->installEventFilter(this);
    setCentralWidget(central);
    restore_sidebar_width();

    // Wire shell signals
    connect(sidebar_toggle_btn_, &QPushButton::clicked, this, &MainWindow::toggle_sidebar);
    connect(terminal_action_, &QAction::triggered, this, &MainWindow::toggle_terminal_drawer);
    connect(hub_panel_, &IntegrationsHubPanel::vram_gate_triggered, this,
            [this](const QString& runner, const QString& model, quint64 mb) {
                show_vram_dialog(runner, model, mb);
            });
    connect(workspace_, &WorkspacePanel::thread_updated, this, [this]() {
        if (active_thread_idx_ >= 0 && active_thread_idx_ < static_cast<int>(threads_.size()) &&
            threads_[active_thread_idx_].id == workspace_->current_thread_id()) {
            auto& thread = threads_[active_thread_idx_];
            thread.turns = workspace_->export_turns();
            if (thread.draft) return;
            if (workspace_->is_streaming_thread(thread.id)) {
                ui_state_save_pending_ = true;
                if (!ui_state_save_timer_->isActive()) ui_state_save_timer_->start();
            } else {
                persist_threads();
            }
        }
    });
    connect(workspace_, &WorkspacePanel::background_thread_updated, this,
            [this](const QString& thread_id, const QJsonArray& turns) {
        const auto thread = std::find_if(threads_.begin(), threads_.end(), [&thread_id](const SavedThread& saved) {
            return saved.id == thread_id;
        });
        if (thread != threads_.end()) {
            thread->turns = turns;
            if (!thread->chat_profile_id.isEmpty()) persist_threads();
        }
    });
    connect(workspace_, &WorkspacePanel::profile_thread_started, this, [this](const QString& id, const QString& profile) {
        if (active_thread_idx_ < 0 || active_thread_idx_ >= static_cast<int>(threads_.size())) return;
        auto& thread = threads_[active_thread_idx_];
        if (thread.id == id) thread.chat_profile_id = profile;
    });
    connect(workspace_, &WorkspacePanel::coding_profile_changed, this, [this](const QString& id, const QString& profile) {
        if (active_thread_idx_ < 0 || active_thread_idx_ >= int(threads_.size())) return;
        auto& thread = threads_[active_thread_idx_];
        if (thread.id != id) return;
        thread.coding_profile_id = profile;
        persist_threads();
    });
    connect(workspace_, &WorkspacePanel::chat_branch_requested, this,
            [this](const QString& id, const QString& profile, int count, const QString& draft) {
        if (profile.isEmpty() || active_thread_idx_ < 0 || active_thread_idx_ >= int(threads_.size())) return;
        const auto& source = threads_[active_thread_idx_];
        if (source.id != id || source.chat_profile_id.isEmpty() || count < 0 || count > source.turns.size()) return;
        SavedThread branch{QUuid::createUuid().toString(QUuid::WithoutBraces),
                           tr("Branch · %1").arg(source.display_title().left(95)), source.project_root, {}};
        branch.local_project_root = source.local_project_root;
        branch.chat_profile_id = profile;
        for (int i = 0; i < count; ++i) branch.turns.append(source.turns.at(i));
        threads_.push_back(std::move(branch));
        refresh_project_chats();
        switch_thread(int(threads_.size()) - 1);
        if (!draft.isEmpty()) {
            workspace_->set_draft_text(draft);
            persist_threads();
        }
    });
    connect(workspace_, &WorkspacePanel::model_route_changed, this, [this] { check_alert_conditions(orch_online_); });
    connect(workspace_, &WorkspacePanel::active_request_changed, sidebar_, &SidebarPanel::set_running_chat);
    connect(workspace_, &WorkspacePanel::active_request_changed, this, [this](const QString& running_chat) {
        if (running_chat.isEmpty() && ui_state_save_pending_ && !persist_threads())
            qWarning("Could not save local chat state after the request.");
    });

    connect(workspace_, &WorkspacePanel::prompt_submitted, this, [this](const QString& prompt) {
        if (active_thread_idx_ < 0 || active_thread_idx_ >= static_cast<int>(threads_.size())) return;
        auto& thread = threads_[active_thread_idx_];
        if (!thread.draft || thread.id != workspace_->current_thread_id()) return;
        thread.draft = false;
        thread.title = prompt.simplified().left(120);
        workspace_->set_thread_title(thread.title);
        refresh_project_chats();
        persist_threads();
    });

    connect(&ipc_, &UiIpcClient::thread_loaded, this,
            [this](const QString& thread_id, const QJsonObject& thread) {
                for (auto& saved : threads_) {
                    if (saved.id != thread_id) continue;
                    const bool mixed = !saved.chat_profile_id.isEmpty();
                    const QString remote_root = thread.value("project_root").toString(saved.project_root);
                    if (mixed && (saved.coding_profile_id.isEmpty() || !same_project(remote_root, saved.project_root)
                                  || workspace_->is_streaming_thread(thread_id))) return;
                    if (confirmed_project_revisions_.contains(thread_id)) {
                        const qint64 updated = thread.value("project_revision").toInteger(-1);
                        if (!same_project(remote_root, confirmed_rebind_roots_.value(thread_id)) &&
                            updated <= confirmed_project_revisions_.value(thread_id)) return;
                        confirmed_project_revisions_[thread_id] = qMax(updated, confirmed_project_revisions_.value(thread_id));
                        confirmed_rebind_roots_[thread_id] = remote_root;
                    }
                    QJsonArray turns;
                    for (const auto& value : thread.value("turns").toArray()) {
                        auto turn = value.toObject();
                        turns.append(QJsonObject{{"role", turn.value("role")}, {"model", turn.value("model")},
                                                 {"text", turn.value("text")}, {"task_id", turn.value("task_id")}});
                    }
                    if (mixed) turns = merge_project_history(saved.turns, turns);
                    if (pending_legacy_turns.contains(thread_id)) {
                        if (QFileInfo(remote_root).canonicalFilePath() != QFileInfo(saved.project_root).canonicalFilePath()) return;
                        if (!legacy_turns_in_canonical(pending_legacy_turns.value(thread_id), turns)) return;
                        pending_legacy_turns.remove(thread_id);
                    }
                    const bool navigation_changed = saved.draft || saved.title != thread.value("title").toString(saved.title) ||
                        !same_project(saved.project_root, remote_root);
                    saved.draft = false;
                    if (!mixed) saved.title = thread.value("title").toString(saved.title);
                    saved.project_root = remote_root;
                    saved.turns = turns;
                    saved.tasks = thread.value("tasks").toArray();
                    if (saved.coding_profile_id.isEmpty())
                        saved.coding_profile_id = thread.value("model_profile_id").toString();
                    const auto pair = thread.value("paired_checkout").toObject();
                    paired_checkouts_[thread_id] = pair;
                    const QString previous_group = saved.local_project_root;
                    if (pair.value("kind").toString() == "local") {
                        saved.local_project_root = pair.value("project_root").toString();
                    } else if (!pair.isEmpty()) {
                        saved.local_project_root.clear();
                    }
                    if (navigation_changed || previous_group != saved.local_project_root) refresh_project_chats();
                    if (active_thread_idx_ >= 0 && active_thread_idx_ < static_cast<int>(threads_.size()) &&
                        threads_[active_thread_idx_].id == thread_id && workspace_->current_thread_id() == thread_id) {
                        const auto visible = visible_root(saved.project_root);
                        sidebar_->select_worktree(visible);
                        sidebar_->set_paired_checkout_kind(paired_checkouts_.value(thread_id).value("kind").toString());
                        workspace_->set_thread_context(thread_id, visible);
                        terminal_->set_chat_context(thread_id, visible);
                        git_panel_->set_repo_root(visible);
                        if (!workspace_->is_streaming_thread(thread_id)) {
                            workspace_->restore_coding_profile(saved.coding_profile_id);
                            workspace_->load_thread(saved.display_title(), turns, saved.tasks);
                        }
                    }
                    persist_threads();
                    return;
                }
            });

    connect(&ipc_, &UiIpcClient::chat_chunk_received, this,
            [this](const QString&, const QString&, const QString&, bool is_final, int, const QString&, const QString& thread_id) {
                if (is_final && !thread_id.isEmpty()) ipc_.load_thread(thread_id);
            });
    connect(&ipc_, &UiIpcClient::chat_stop_finished, this,
            [this](const QString& thread_id, bool terminal_received) {
                if (terminal_received && !thread_id.isEmpty()) ipc_.load_thread(thread_id);
            });

    connect(&ipc_, &UiIpcClient::threads_received, this, [this](const QJsonArray& remote_threads) {
        for (const auto& value : remote_threads) {
            const auto remote = value.toObject();
            const QString id = remote.value("thread_id").toString();
            if (id.isEmpty() || removed_session_ids_.contains(id)) continue;
            if (confirmed_project_revisions_.contains(id)) {
                const qint64 updated = remote.value("project_revision").toInteger(-1);
                const QString root = remote.value("project_root").toString();
                if (!same_project(root, confirmed_rebind_roots_.value(id)) &&
                    updated <= confirmed_project_revisions_.value(id)) continue;
                confirmed_project_revisions_[id] = qMax(updated, confirmed_project_revisions_.value(id));
                confirmed_rebind_roots_[id] = root;
            }
            auto it = std::find_if(threads_.begin(), threads_.end(), [&id](const SavedThread& item) { return item.id == id; });
            if (it == threads_.end()) {
                threads_.push_back({id, remote.value("title").toString("Project session"),
                                    remote.value("project_root").toString(), {}});
                threads_.back().coding_profile_id = remote.value("model_profile_id").toString();
            } else if (it->chat_profile_id.isEmpty() && !pending_legacy_turns.contains(id)) {
                it->draft = false;
                const bool project_changed = !same_project(it->project_root, remote.value("project_root").toString(it->project_root));
                it->title = remote.value("title").toString(it->title);
                it->project_root = remote.value("project_root").toString(it->project_root);
                if (project_changed && active_thread_idx_ >= 0 && active_thread_idx_ < static_cast<int>(threads_.size()) &&
                    threads_[active_thread_idx_].id == id) ipc_.load_thread(id);
            }
        }
        refresh_project_chats();
        persist_threads();
    });

    connect(sidebar_, &SidebarPanel::new_thread_requested, this, &MainWindow::choose_new_thread);
    const auto open_project = [this](QString root) {
        if (root.isEmpty() || !QFileInfo(root).isDir()) {
            workspace_->set_interim_status(tr("Project folder is unavailable."));
            return;
        }
        for (int i = static_cast<int>(threads_.size()) - 1; i >= 0; --i) {
            if (!threads_[i].archived && same_project(threads_[i].project_root, root)) {
                switch_thread(i);
                return;
            }
        }
        create_new_thread_in_project(root);
    };
    const auto open_folder = [this, open_project] {
        const auto selected = QFileDialog::getExistingDirectory(this, tr("Open project"), sidebar_->current_worktree_path());
        if (!selected.isEmpty()) open_project(QFileInfo(selected).canonicalFilePath());
    };
    connect(sidebar_, &SidebarPanel::project_open_requested, this, open_project);
    connect(sidebar_, &SidebarPanel::project_chat_requested, this, [this](QString path) {
        if (QFileInfo(path).isDir()) create_new_thread_in_project(path);
        else workspace_->set_interim_status(tr("Project folder is unavailable."));
    });
    connect(sidebar_, &SidebarPanel::project_settings_requested, this, [this, open_project](QString root) {
        const auto saved = edit_project(this, cfg_, root, QFileInfo(sidebar_->current_worktree_path()).absolutePath());
        refresh_project_chats();
        if (root.isEmpty() && !saved.isEmpty()) open_project(saved);
    });
    connect(new QShortcut(QKeySequence::Open, this), &QShortcut::activated, this, open_folder);
    connect(sidebar_, &SidebarPanel::thread_selected, this, &MainWindow::switch_thread);
    connect(sidebar_, &SidebarPanel::chat_action_requested, this, &MainWindow::apply_chat_action);
    connect(sidebar_, &SidebarPanel::worktree_creation_requested, this, [this] {
        if (worktree_creation_pending_ || transfer_preview_pending_ || active_thread_idx_ < 0 || active_thread_idx_ >= static_cast<int>(threads_.size())) return;
        const QString id = threads_[active_thread_idx_].id;
        const QString source = threads_[active_thread_idx_].project_root;
        if (!threads_[active_thread_idx_].chat_profile_id.isEmpty()) {
            workspace_->set_interim_status(tr("Worktree handoff requires a coding chat."));
            return;
        }
        if (source.isEmpty() || !same_project(source, sidebar_->current_worktree_path())) {
            workspace_->set_interim_status("Select the conversation's project before creating a worktree."); return;
        }
        if (pending_legacy_turns.contains(id)) {
            workspace_->set_interim_status("Wait for this conversation's legacy history to finish syncing before handoff."); return;
        }
        if (workspace_->is_streaming_thread(id)) {
            workspace_->set_interim_status("Wait for this conversation's active task to finish before handoff."); return;
        }
        QDialog dialog(this);
        dialog.setObjectName("WorktreeCreateDialog");
        const auto pair = paired_checkouts_.value(id);
        const QString destination = pair.value("project_root").toString();
        const bool switching = !destination.isEmpty();
        const QString action = switching ? (pair.value("kind").toString() == "local" ? "Return to local" : "Resume worktree")
                                         : "Create worktree";
        dialog.setWindowTitle(action);
        auto* layout = new QVBoxLayout(&dialog);
        auto* description = new QLabel(switching ? "Continue this conversation in the associated checkout."
                                                 : "Continue this conversation in a new Git worktree.", &dialog);
        description->setWordWrap(true);
        layout->addWidget(description);
        auto* folder = new QLabel(switching ? destination : source, &dialog);
        folder->setTextFormat(Qt::PlainText);
        folder->setTextInteractionFlags(Qt::TextSelectableByMouse);
        folder->setWordWrap(true);
        layout->addWidget(folder);
        auto* carry = new QCheckBox("Copy staged, unstaged and untracked changes", &dialog);
        carry->setObjectName("CarryWorktreeChanges");
        carry->setChecked(true);
        layout->addWidget(carry);
        carry->setVisible(!switching);
        auto* note = new QLabel(switching ? "Files and commits stay in their respective checkouts."
                                         : "The original checkout keeps its changes. Git-ignored files stay there.", &dialog);
        note->setWordWrap(true);
        layout->addWidget(note);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
        buttons->setObjectName("WorktreeCreateButtons");
        buttons->button(QDialogButtonBox::Ok)->setText(action);
        connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        if (pair.value("kind").toString() == "local") {
            auto* review = buttons->addButton("Review changes for Local…", QDialogButtonBox::ActionRole);
            review->setObjectName("WorktreeReviewTransfer");
            connect(review, &QPushButton::clicked, &dialog, [&dialog] { dialog.done(2); });
        }
        layout->addWidget(buttons);
        const int decision = dialog.exec();
        if (decision == QDialog::Rejected) return;
        if (active_thread_idx_ < 0 || active_thread_idx_ >= static_cast<int>(threads_.size()) ||
            threads_[active_thread_idx_].id != id || !same_project(threads_[active_thread_idx_].project_root, source) ||
            workspace_->is_streaming_thread(id)) {
            workspace_->set_interim_status("The conversation changed; create the worktree again from its current project."); return;
        }
        if (decision == 2) {
            transfer_preview_pending_ = true;
            workspace_->set_interim_status("Checking which changes can be staged in Local…");
            ipc_.preview_worktree_transfer(id, source);
            return;
        }
        begin_worktree_operation(id, source, destination, carry->isChecked());
    });
    connect(&ipc_, &UiIpcClient::worktree_transfer_preview_received, this,
            [this](const QString& id, const QString& source, const QJsonObject& preview, const QString& error) {
        if (!transfer_preview_pending_) return;
        transfer_preview_pending_ = false;
        if (workspace_->current_thread_id() != id) return;
        if (!error.isEmpty()) { workspace_->set_interim_status("Transfer unavailable: " + error); return; }
        const QString destination = preview.value("destination_root").toString();
        const QString digest = preview.value("digest").toString();
        if (destination.isEmpty() || digest.size() != 64) {
            workspace_->set_interim_status("The transfer preview was incomplete."); return;
        }
        QDialog dialog(this);
        dialog.setObjectName("WorktreeTransferReview");
        dialog.setWindowTitle("Review changes for Local");
        auto* layout = new QVBoxLayout(&dialog);
        auto* summary = new QLabel(QString("Stage changes to %1 tracked file(s) in %2\n%3 untracked file(s) and this conversation stay in the worktree.")
            .arg(preview.value("changed_files").toArray().size()).arg(destination).arg(preview.value("untracked_count").toInt()), &dialog);
        summary->setTextFormat(Qt::PlainText);
        summary->setWordWrap(true);
        layout->addWidget(summary);
        auto* diff = new QPlainTextEdit(preview.value("diff_preview").toString(), &dialog);
        diff->setReadOnly(true);
        diff->setLineWrapMode(QPlainTextEdit::NoWrap);
        layout->addWidget(diff, 1);
        if (preview.value("preview_truncated").toBool()) layout->addWidget(new QLabel("Large patch. This preview shows its first 24 KB.", &dialog));
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
        buttons->setObjectName("WorktreeTransferButtons");
        buttons->button(QDialogButtonBox::Ok)->setText("Stage tracked changes in Local");
        buttons->button(QDialogButtonBox::Cancel)->setDefault(true);
        connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        layout->addWidget(buttons);
        dialog.resize(qMin(width(), 760), 440);
        if (dialog.exec() == QDialog::Accepted) begin_worktree_operation(id, source, destination, false, digest);
    });
    connect(&ipc_, &UiIpcClient::worktree_created, this,
            [this](const QString& id, const QString&, const QString& operation_id, const QJsonObject& result,
                   const QString& error, bool outcome_unknown) {
                if (operation_id != handoff_operation_id_ || id != handoff_thread_id_) return;
                if (!error.isEmpty() && !outcome_unknown) {
                    clear_handoff_pending("Worktree operation failed: " + error); return;
                }
                if (error.isEmpty() && apply_worktree_result(result)) return;
                workspace_->set_interim_status("Worktree outcome is being checked; this conversation remains paused.");
                schedule_handoff_check();
            });
    connect(&ipc_, &UiIpcClient::worktree_handoff_status_received, this,
            [this](const QString& operation_id, const QJsonObject& status, const QString& error) {
                if (operation_id != handoff_operation_id_ || !worktree_creation_pending_) return;
                const QString runtime_id = status.value("runtime_instance_id").toString();
                const QString state = status.value("status").toString();
                if (handoff_preflight_) {
                    if (!error.isEmpty() || runtime_id.isEmpty() || state != "not_found") {
                        clear_handoff_pending("Could not prepare the worktree request: " + (error.isEmpty() ? "runtime unavailable." : error));
                        return;
                    }
                    handoff_runtime_id_ = runtime_id;
                    handoff_preflight_ = false;
                    handoff_submitted_ = true;
                    if (!persist_threads()) {
                        clear_handoff_pending("Could not save handoff recovery metadata; no worktree request was sent.");
                        return;
                    }
                    workspace_->set_interim_status(handoff_transfer_digest_.isEmpty() ? "Updating the conversation's checkout…"
                                                                                   : "Staging the reviewed changes in Local…");
                    ipc_.handoff_worktree(handoff_operation_id_, handoff_thread_id_, handoff_source_root_,
                                          handoff_runtime_id_, handoff_title_, handoff_carry_changes_, handoff_destination_root_, handoff_transfer_digest_);
                    return;
                }
                if (error.isEmpty() && state == "completed" && apply_worktree_result(status.value("result").toObject())) return;
                if (error.isEmpty() && state == "abandoned") {
                    clear_handoff_pending("The worktree request did not reach the runtime. You can try again.");
                    return;
                }
                if (error.isEmpty() && (state == "failed" || state == "interrupted")) {
                    const QString reason = state == "interrupted" ? "The runtime stopped. Inspect both checkouts before retrying."
                                                                 : status.value("error").toString("The operation did not finish.");
                    const QString id = handoff_thread_id_;
                    clear_handoff_pending("Worktree operation did not complete: " + reason);
                    ipc_.load_thread(id);
                    return;
                }
                if (error.isEmpty() && state == "not_found" && !runtime_id.isEmpty() &&
                    !handoff_runtime_id_.isEmpty() && runtime_id != handoff_runtime_id_) {
                    const QString id = handoff_thread_id_;
                    clear_handoff_pending("The previous runtime ended before the worktree request was registered.");
                    ipc_.load_thread(id);
                    return;
                }
                workspace_->set_interim_status("Worktree outcome is being checked; this conversation remains paused.");
                schedule_handoff_check();
            });
    connect(sidebar_, &SidebarPanel::worktree_selected, this, [this](const QString& path, const QString& branch) {
        workspace_->set_active_project_cwd(path);
        if (active_thread_idx_ >= 0 && active_thread_idx_ < static_cast<int>(threads_.size()) &&
            !threads_[active_thread_idx_].project_root.isEmpty() &&
            QFileInfo(threads_[active_thread_idx_].project_root).absoluteFilePath() != QFileInfo(path).absoluteFilePath()) {
            create_new_thread_in_project(path);
        }
        terminal_->set_chat_context(workspace_->current_thread_id(), path);
        git_panel_->set_repo_root(path);
        const QString location = path + " [" + branch + "]";
        breadcrumb_lbl_->setToolTip(location);
        workspace_->conversation_header()->setToolTip(location);
    });

    connect(alert_fix_btn_, &QPushButton::clicked, this, [this]() {
        if (!orch_online_) {
            ipc_.ping_services();
        } else {
            set_active_view(4);
        }
    });
    connect(alert_close_btn, &QPushButton::clicked, this, [this]() { show_alert_banner({}, false); });

    connect(routing_, &SettingsRoutingPanel::config_applied, this, [this](const QString&) {
        workspace_->reload_from_config();
    });
    connect(opt_, &OptimizationPanel::appearance_updated, this, [this]() {
        emit appearance_changed();
    });

    connect(&ipc_, &UiIpcClient::service_status_received, this,
            [this](bool, bool orch_ok, const QString& detail) {
                runtime_restart_required_ = detail == "restart-required";
                const bool reconnected = orch_ok && !orch_online_;
                orch_online_ = orch_ok;
                workspace_->set_runtime_online(orch_ok);
                if (orch_ok && !pending_legacy_turns.isEmpty()) {
                    for (const auto& saved : threads_) {
                        if (pending_legacy_turns.contains(saved.id))
                            ipc_.restore_thread(saved.id, saved.title, saved.project_root,
                                                pending_legacy_turns.value(saved.id));
                    }
                }
                if (reconnected) {
                    ipc_.list_threads();
                    if (active_thread_idx_ >= 0 && active_thread_idx_ < int(threads_.size())) {
                        const auto& thread = threads_[active_thread_idx_];
                        if ((thread.chat_profile_id.isEmpty() || !thread.coding_profile_id.isEmpty()) && !workspace_->is_streaming_thread(thread.id))
                            ipc_.load_thread(thread.id);
                    }
                }
                check_alert_conditions(orch_ok);
            });

    // Keyboard Shortcuts
    for (const int i : {0, 1, 2, 5}) {
        auto* sc = new QShortcut(QKeySequence(QString("Ctrl+%1").arg(i + 1)), this);
        connect(sc, &QShortcut::activated, this, [this, i]() { set_active_view(i); });
    }
    connect(new QShortcut(QKeySequence("Ctrl+B"), this), &QShortcut::activated, this,
            [this]() { toggle_sidebar(!sidebar_->isVisible()); });
    const auto find_text = [this] {
        if (stack_->currentWidget() == workspace_) workspace_->focus_find_in_chat();
        else if (stack_->currentWidget() == opt_) opt_->focus_search();
    };
    connect(new QShortcut(QKeySequence(QKeySequence::Find), this), &QShortcut::activated, this, find_text);
    const auto search_files = [this] {
        if (stack_->currentWidget() == workspace_) workspace_->focus_project_search();
    };
    connect(new QShortcut(QKeySequence("Ctrl+P"), this), &QShortcut::activated, this, search_files);
    const auto find_match = [this](const QKeySequence& key, bool next) {
        connect(new QShortcut(key, this), &QShortcut::activated, this, [this, next] {
            if (stack_->currentWidget() == workspace_) workspace_->move_to_chat_match(next);
        });
    };
    find_match(QKeySequence("Ctrl+G"), true);
    find_match(QKeySequence("Shift+F3"), false);
    const auto search_chats = [this] {
        if (stack_->currentWidget() != workspace_ || !sidebar_->has_searchable_chats()) return;
        if (!sidebar_->isVisible()) toggle_sidebar(true);
        sidebar_->focus_chat_search();
    };
    connect(new QShortcut(QKeySequence("Ctrl+Alt+F"), this), &QShortcut::activated, this, search_chats);
    connect(new QShortcut(QKeySequence("Ctrl+N"), this), &QShortcut::activated, this,
            &MainWindow::choose_new_thread);
    const auto chat_shortcut = [this](const QKeySequence& key, ChatAction action) {
        connect(new QShortcut(key, this), &QShortcut::activated, this, [this, action] {
            if (stack_->currentWidget() == workspace_) apply_chat_action(workspace_->current_thread_id(), action);
        });
    };
    chat_shortcut(QKeySequence("Ctrl+Alt+R"), ChatAction::Rename);
    chat_shortcut(QKeySequence("Ctrl+Alt+P"), ChatAction::TogglePin);
    chat_shortcut(QKeySequence("Ctrl+Shift+A"), ChatAction::Archive);
    connect(new QShortcut(QKeySequence("Ctrl+M"), this), &QShortcut::activated, this, [this]() {
        set_active_view(0);
        if (workspace_->is_model_picker_open()) workspace_->close_model_picker();
        else workspace_->open_model_picker();
    });

    auto* commands_action = new QAction(tr("Commands…"), menu);
    commands_action->setObjectName("WorkspaceCommands");
    menu->insertAction(menu->actions().value(0), commands_action);
    connect(new QShortcut(QKeySequence("Ctrl+Shift+P"), this), &QShortcut::activated, commands_action, &QAction::trigger);
    connect(commands_action, &QAction::triggered, this,
            [this, open_folder, open_settings, close_settings, search_files, search_chats, find_text, working_changes] {
        QList<WorkspaceCommand> commands{
            {tr("New chat"), QStringLiteral("conversation новый чат"), QStringLiteral("Ctrl+N"), [this] { choose_new_thread(); }},
            {tr("Add project…"), QStringLiteral("create создать проект"), {}, [this] { emit sidebar_->project_settings_requested({}); }},
            {tr("Project settings && MCP…"), QStringLiteral("настройки проекта git"), {}, [this] { emit sidebar_->project_settings_requested(workspace_->current_project_folder()); }},
            {tr("Open folder…"), QStringLiteral("project папка проект"), QStringLiteral("Ctrl+O"), open_folder},
        };
        if (stack_->currentWidget() == workspace_) {
            if (workspace_->has_project_context()) {
                commands.append({tr("Search files"), QStringLiteral("project find файл файлы поиск"), QStringLiteral("Ctrl+P"), search_files});
                commands.append({workspace_->is_file_browser_open() ? tr("Hide files") : tr("Show files"),
                                 QStringLiteral("browse file tree файлы дерево"), {}, [this] { workspace_->toggle_file_browser(); }});
                commands.append({tr("Working changes"), QStringLiteral("git diff review stage изменения правки"), {},
                                 [working_changes] { working_changes->trigger(); }});
                commands.append({workspace_->activity_action()->isChecked() ? tr("Hide activity") : tr("Show activity"),
                                 QStringLiteral("events tasks действия задачи"), {},
                                 [this] { workspace_->activity_action()->trigger(); }});
            }
            commands.append({terminal_action_->isChecked() ? tr("Hide terminal") : tr("Show terminal"),
                             QStringLiteral("shell console терминал консоль"), QStringLiteral("Ctrl+`"),
                             [this] { terminal_action_->trigger(); }});
            commands.append({tr("Find in chat"), QStringLiteral("search text поиск в чате"), QStringLiteral("Ctrl+F"), find_text});
            if (sidebar_->has_searchable_chats())
                commands.append({tr("Search chats"), QStringLiteral("history поиск чатов"), QStringLiteral("Ctrl+Alt+F"), search_chats});
        } else if (stack_->currentWidget() == opt_) {
            commands.append({tr("Search settings"), QStringLiteral("preferences поиск настроек"), QStringLiteral("Ctrl+F"), find_text});
            commands.append({tr("Back from settings"), QStringLiteral("return chat назад чат"), {}, close_settings});
        } else {
            commands.append({tr("Back to chat"), QStringLiteral("workspace назад чат"), {}, [this] { set_active_view(0); }});
        }
        if (stack_->currentWidget() != taskbar_)
            commands.append({tr("Processes"), QStringLiteral("taskbar tasks процессы диспетчер задач"), QStringLiteral("Ctrl+3"),
                             [this] { set_active_view(2); }});
        if (stack_->currentWidget() != opt_)
            commands.append({tr("Settings"), QStringLiteral("preferences параметры настройки"), QStringLiteral("Ctrl+,"), open_settings});
        open_command_menu(this, commands);
    });
    connect(new QShortcut(QKeySequence("Ctrl+K"), this), &QShortcut::activated, this, [this, commands_action] {
        if (terminal_->isVisible() && terminal_->isAncestorOf(QApplication::focusWidget())) terminal_->clear_output();
        else commands_action->trigger();
    });

    load_threads();
    set_active_view(0);
    workspace_->setFocus(Qt::OtherFocusReason);
    ipc_.ping_services();
}

QString MainWindow::configured_workspace_root() const {
    auto snap = cfg_.snapshot();
    std::string key = "paths." + config::ConfigSync::active_os_key() + ".workspace_root";
    if (const auto* v = config::get_by_dotted_key(snap, key); v && v->is_string()) {
        QString p = QString::fromStdString(std::get<std::string>(v->data));
        if (!p.isEmpty() && QDir(p).exists()) return p;
    }
    return {};
}

void MainWindow::set_active_view(int index) {
    if (index < 0 || index >= stack_->count()) return;
    if (index == 1 && !workspace_->has_project_context()) return;
    const int previous = stack_->currentIndex();
    if (index == 5) {
        if (previous == 5) return;
        view_before_settings_ = previous;
        opt_->set_navigation_width(sidebar_width_);
        opt_->clear_search();
        opt_->reload_from_config(true);
    }
    stack_->setCurrentIndex(index);
    terminal_action_->setEnabled(index != 5);
    breadcrumb_lbl_->setVisible(index != 0);
    workspace_->conversation_header()->setVisible(index == 0);
    workspace_->dock_button()->setVisible(index == 0);
    workspace_->activity_action()->setVisible(index == 0);
    breadcrumb_lbl_->setText(index == 5 ? QStringLiteral("Settings") : QString::fromUtf8(kViewTitles[index]));
    if (index == 1) git_panel_->refresh();
    else if (index == 3) {
        hub_panel_->refresh_all();
    } else if (index == 4) {
        routing_->reload_from_config();
    } else if (index == 5) {
        opt_->setFocus(Qt::ShortcutFocusReason);
    }
}

void MainWindow::apply_native_window_colors() {
#ifdef _WIN32
    const auto theme = ThemeTokens::from_config(cfg_.snapshot());
    const COLORREF caption = RGB(theme.bg_surface.red(), theme.bg_surface.green(), theme.bg_surface.blue());
    const COLORREF text = RGB(theme.text_primary.red(), theme.text_primary.green(), theme.text_primary.blue());
    if (const auto native = reinterpret_cast<HWND>(internalWinId())) {
        DwmSetWindowAttribute(native, DWMWA_CAPTION_COLOR, &caption, sizeof(caption));
        DwmSetWindowAttribute(native, DWMWA_TEXT_COLOR, &text, sizeof(text));
    }
#endif
}

void MainWindow::toggle_sidebar(bool visible) {
    if (stack_->currentWidget() == opt_) return;
    stop_sidebar_animation();
    if (!compact_sidebar_) user_hid_sidebar_ = !visible;
    sidebar_->setVisible(visible);
    sidebar_toggle_btn_->setChecked(visible);
    sidebar_backdrop_->setVisible(compact_sidebar_ && visible);
    if (!compact_sidebar_ && visible) restore_sidebar_width();
    update_sidebar_header();
    if (!compact_sidebar_) {
        schedule_ui_state_save();
        return;
    }
    if (visible) {
        place_sidebar_overlay();
        sidebar_backdrop_->raise();
        sidebar_->raise();
        sidebar_->setFocus(Qt::ShortcutFocusReason);
        if (anim_.settings().allows_motion()) {
            sidebar_backdrop_->set_tint(Qt::black, 24);
            const QPointer<PanelShade> backdrop(sidebar_backdrop_);
            sidebar_animation_ = anim_.animate(110, [backdrop](double progress) {
                if (backdrop) backdrop->set_tint(Qt::black, qRound(24 + 37 * progress));
            });
        } else {
            sidebar_backdrop_->set_tint(Qt::black, 61);
        }
    } else {
        sidebar_toggle_btn_->setFocus(Qt::OtherFocusReason);
    }
}

void MainWindow::stop_sidebar_animation() {
    if (!sidebar_animation_) return;
    sidebar_animation_->stop();
    sidebar_animation_->deleteLater();
    sidebar_animation_.clear();
}

void MainWindow::update_dock_transition(QWidget* pane) {
    const bool animate = pane && pane->isVisible() && anim_.settings().allows_motion();
    if (animate && dock_animation_ && dock_animation_->isActive() &&
        dock_shade_ && dock_shade_->parentWidget() == pane && dock_shade_->isVisible()) {
        // A rapid second move within the pane uses the fade already in progress.
        dock_shade_->raise();
        return;
    }
    if (dock_animation_) {
        dock_animation_->stop();
        dock_animation_->deleteLater();
        dock_animation_.clear();
    }
    if (dock_shade_) dock_shade_->hide();
    if (!animate) return;
    if (!dock_shade_) {
        dock_shade_ = new PanelShade(pane);
        dock_shade_->setObjectName("WorkspaceTransitionShade");
        dock_shade_->setAttribute(Qt::WA_TransparentForMouseEvents);
        dock_shade_->setFocusPolicy(Qt::NoFocus);
    }
    const auto tint = pane->palette().color(QPalette::Window);
    dock_shade_->setGeometry(pane->rect());
    dock_shade_->set_tint(tint, 60);
    dock_shade_->show();
    dock_shade_->raise();
    const QPointer<PanelShade> shade(dock_shade_);
    dock_animation_ = anim_.animate(95, [shade, tint](double progress) {
        if (!shade) return;
        const auto bounds = shade->parentWidget()->rect();
        if (shade->geometry() != bounds) shade->setGeometry(bounds);
        shade->set_tint(tint, qRound(60 * (1 - progress)));
    }, [shade] {
        if (shade) shade->hide();
    });
}

void MainWindow::place_sidebar_overlay() {
    const QRect body = centralWidget()->rect().adjusted(0, sidebar_header_->height(), 0, 0);
    sidebar_->setGeometry(body.x(), body.y(), sidebar_width_, body.height());
    sidebar_backdrop_->setGeometry(body.adjusted(sidebar_->width(), 0, 0, 0));
}

void MainWindow::restore_sidebar_width() {
    if (compact_sidebar_ || sidebar_->isHidden()) return;
    const int available = shell_splitter_->contentsRect().width() - shell_splitter_->handleWidth();
    const QSignalBlocker blocker(shell_splitter_);
    shell_splitter_->setSizes({sidebar_width_, qMax(1, available - sidebar_width_)});
    update_sidebar_header();
}

void MainWindow::update_sidebar_header() {
    const bool docked = !compact_sidebar_ && !sidebar_->isHidden();
    const int width = docked ? sidebar_->width() + shell_splitter_->handleWidth()
                             : sidebar_header_->sizeHint().width();
    sidebar_header_->setFixedWidth(width);
    if (sidebar_header_->property("docked").toBool() != docked) {
        sidebar_header_->setProperty("docked", docked);
        sidebar_header_->style()->unpolish(sidebar_header_);
        sidebar_header_->style()->polish(sidebar_header_);
    }
}

bool MainWindow::eventFilter(QObject* watched, QEvent* event) {
    if (watched == sidebar_backdrop_ && event->type() == QEvent::MouseButtonPress) {
        toggle_sidebar(false);
        return true;
    }
    if (watched == sidebar_ && event->type() == QEvent::Resize && !compact_sidebar_) update_sidebar_header();
    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::toggle_terminal_drawer(bool visible) {
    if (visible && stack_->currentIndex() != 0) set_active_view(0);
    workspace_->show_terminal(visible);
}

void MainWindow::closeEvent(QCloseEvent* event) {
    QMainWindow::closeEvent(event);
    if (!event->isAccepted()) return;
    stop_sidebar_animation();
    update_dock_transition(nullptr);
    if (!persist_threads())
        qWarning("Could not save local chat state on close.");
}

void MainWindow::hideEvent(QHideEvent* event) {
    update_dock_transition(nullptr);
    QMainWindow::hideEvent(event);
}

void MainWindow::resizeEvent(QResizeEvent* ev) {
    QMainWindow::resizeEvent(ev);
    if (!centralWidget()) return;
    const bool narrow = ev->size().width() < 960;
    if (narrow != compact_sidebar_) {
        compact_sidebar_ = narrow;
        stop_sidebar_animation();
        sidebar_backdrop_->hide();
        if (narrow) {
            sidebar_->hide();
            sidebar_->setParent(centralWidget());
        } else {
            shell_splitter_->insertWidget(0, sidebar_);
            sidebar_->setVisible(stack_->currentWidget() != opt_ && !user_hid_sidebar_);
            restore_sidebar_width();
        }
        sidebar_toggle_btn_->setChecked(sidebar_->isVisible());
        update_sidebar_header();
    }
    if (compact_sidebar_) place_sidebar_overlay();
}

void MainWindow::show_vram_dialog(const QString& runner_id,
                                  const QString& model_id,
                                  quint64 est_mb,
                                  bool auto_close_smoke) {
    auto gpu = telemetry::query_gpu_readonly();
    VramApprovalDialog dlg(runner_id, model_id, est_mb, gpu.free_vram_mb, this);
    if (auto_close_smoke) {
        QTimer::singleShot(40, &dlg, &QDialog::accept);
    }
    dlg.exec();
    workspace_->append_stream_line(
        "VRAM_GATE",
        dlg.choice() == VramApprovalDialog::DenyFallbackApi
            ? "Denied -> Fallback to API route (0 MB GPU VRAM allocated)"
            : QString("Approved lease for %1").arg(model_id));
}

void MainWindow::show_alert_banner(const QString& msg, bool show, const QString& btn_text) {
    alert_lbl_->setText(msg);
    if (!btn_text.isEmpty()) alert_fix_btn_->setText(btn_text);
    alert_banner_->setVisible(show);
}

void MainWindow::check_alert_conditions(bool orch_ok) {
    const bool relevant = workspace_->has_project_context() && workspace_->uses_project_tools();
    show_alert_banner(runtime_restart_required_ ? tr("Restart the coding runtime to enable tool selection.")
                                                : tr("The coding runtime is offline."),
                      !orch_ok && relevant, tr("Reconnect"));
    const QFileInfo config(QString::fromStdU16String(cfg_.path().u16string()));
    const QString config_path = QDir::toNativeSeparators(config.absoluteFilePath());
    const QDir application(QCoreApplication::applicationDirPath());
#ifdef _WIN32
    const QString venv_python = QStringLiteral(".venv/Scripts/python.exe");
#else
    const QString venv_python = QStringLiteral(".venv/bin/python");
#endif
    const QString python = application.exists(venv_python) || config.absoluteDir().exists(venv_python)
        ? QDir::toNativeSeparators(QStringLiteral("./") + venv_python) : QStringLiteral("python");
    const QString command = tr("From the AiDualOS project directory, run:\n%1 -B -m orchestrator.main --config \"%2\"\nThen select Reconnect.")
                                .arg(python, config_path);
    alert_fix_btn_->setToolTip(command);
    alert_lbl_->setToolTip(command);
}

void MainWindow::load_threads() {
    threads_.clear();
    removed_session_ids_.clear();
    pending_legacy_turns.clear();
    const QString store_path = workspace_root_ + "/var/state/ui_threads.json";
    QFile f(store_path);
    QString active_id;
    if (f.open(QIODevice::ReadOnly)) {
        auto doc = QJsonDocument::fromJson(f.readAll());
        for (const auto& v : doc.array()) {
            auto o = v.toObject();
            QString id = o.value("id").toString();
            if (id.isEmpty()) {
                id = QUuid::createUuid().toString(QUuid::WithoutBraces);
            }
            const QString root = o.value("project_root").toString(default_project_root_);
            const QJsonArray turns = o.value("turns").toArray();
            threads_.push_back({id, o.value("title").toString("Session"), root, turns});
            auto& thread = threads_.back();
            thread.local_project_root = o.value("local_project_root").toString();
            thread.custom_title = o.value("custom_title").toString();
            thread.pinned = o.value("pinned").toBool();
            thread.archived = o.value("archived").toBool();
            thread.chat_profile_id = o.value("chat_profile_id").toString(o.value("gguf_profile_id").toString());
            thread.coding_profile_id = o.value("coding_profile_id").toString();
            auto drafts = o.value("composer_drafts").toObject();
            if (!root.isEmpty() && visible_root(root).isEmpty() && !drafts.contains("") && drafts.contains(project_key(root)))
                drafts.insert("", drafts.take(project_key(root)));
            workspace_->restore_composer_drafts(id, drafts);
            workspace_->load_reading_position(id, o.value("reading_position").toObject());
            workspace_->load_task_reviews(id, o.value("task_reviews").toObject());
            workspace_->load_file_previews(id, o.value("file_previews").toObject());
            if (active_id.isEmpty() && o.value("active").toBool()) {
                active_id = id;
                const auto layout = o.value("workspace_layout").toObject();
                for (const auto& removed : layout.value("removed_session_ids").toArray())
                    if (!removed.toString().isEmpty()) removed_session_ids_.insert(removed.toString());
                sidebar_width_ = qBound(sidebar_->minimumWidth(), layout.value("sidebar_width").toInt(sidebar_width_),
                                        sidebar_->maximumWidth());
                user_hid_sidebar_ = layout.value("sidebar_hidden").toBool(user_hid_sidebar_);
                const bool show_sidebar = !compact_sidebar_ && !user_hid_sidebar_;
                sidebar_->setVisible(show_sidebar);
                sidebar_toggle_btn_->setChecked(show_sidebar);
                if (show_sidebar) restore_sidebar_width();
                else update_sidebar_header();
                workspace_->restore_split_layout(layout.value("split").toObject());
            }
            const auto pending = o.value("pending_handoff").toObject();
            const bool old_empty_workspace = thread.title == "AiDualOS Live Workspace" && turns.isEmpty() && pending.isEmpty();
            thread.draft = o.value("draft").toBool() || old_empty_workspace;
            if (thread.draft) thread.title = "New chat";
            if (handoff_operation_id_.isEmpty() && !pending.value("operation_id").toString().isEmpty() &&
                !pending.value("source_root").toString().isEmpty() && !pending.value("runtime_instance_id").toString().isEmpty()) {
                handoff_operation_id_ = pending.value("operation_id").toString();
                handoff_thread_id_ = id;
                handoff_source_root_ = pending.value("source_root").toString();
                handoff_runtime_id_ = pending.value("runtime_instance_id").toString();
                handoff_submitted_ = true;
                worktree_creation_pending_ = true;
            }
            if (!turns.isEmpty() && thread.chat_profile_id.isEmpty()) {
                pending_legacy_turns.insert(id, turns);
                ipc_.restore_thread(id, threads_.back().title, root, turns);
            }
        }
        f.close();
    }
    auto remembered = std::find_if(threads_.begin(), threads_.end(), [&active_id](const SavedThread& thread) {
        return !thread.archived && thread.id == active_id;
    });
    if (remembered == threads_.end()) {
        remembered = std::find_if(threads_.begin(), threads_.end(), [](const SavedThread& thread) { return !thread.archived; });
    }
    if (remembered == threads_.end()) {
        create_new_thread();
    } else {
        active_thread_idx_ = static_cast<int>(remembered - threads_.begin());
        refresh_project_chats();
        switch_thread(active_thread_idx_);
    }
    if (worktree_creation_pending_) {
        sidebar_->set_worktree_creation_pending(true);
        workspace_->set_handoff_pending(handoff_thread_id_, true);
        workspace_->set_interim_status("Checking a worktree handoff after restart; its conversation remains paused.");
        schedule_handoff_check();
    }
    ipc_.list_threads();
}

QString MainWindow::visible_root(const QString& root) const {
    if (root.isEmpty()) return {};
    const auto key = project_key(root);
    // Old local chats inherited the application's state directory.
    if ((!default_project_root_.isEmpty() || key != project_key(workspace_root_)) &&
        key != project_key(QCoreApplication::applicationDirPath()) &&
        key != project_key(qEnvironmentVariable("LOCALAPPDATA") + "/AiDualOS/Desktop")) return root;
    for (const auto& p : project_profiles(cfg_.snapshot()))
        if (project_key(p.root) == key) return root;
    return {};
}

void MainWindow::refresh_project_chats() {
    QList<SidebarThread> items;
    items.reserve(static_cast<qsizetype>(threads_.size()));
    for (int index = 0; index < static_cast<int>(threads_.size()); ++index) {
        const auto& thread = threads_[index];
        if (!thread.draft && !thread.archived)
            items.append({index, thread.display_title(),
                          visible_root(thread.local_project_root.isEmpty() ? thread.project_root : thread.local_project_root),
                          thread.id, thread.pinned});
    }
    sidebar_->set_threads(items, active_thread_idx_, project_profiles(cfg_.snapshot()));
}

void MainWindow::apply_chat_action(QString id, ChatAction action) {
    const auto find_chat = [this, &id] {
        return std::find_if(threads_.begin(), threads_.end(), [&id](const SavedThread& thread) {
            return thread.id == id && !thread.draft && !thread.archived;
        });
    };
    QString rename;
    if (action == ChatAction::Rename) {
        const auto current = find_chat();
        if (current == threads_.end()) return;
        QInputDialog dialog(this);
        dialog.setObjectName("RenameChatDialog");
        dialog.setWindowTitle(tr("Rename chat"));
        dialog.setLabelText(tr("Chat name"));
        dialog.setTextValue(current->display_title());
        if (auto* field = dialog.findChild<QLineEdit*>()) field->setMaxLength(120);
        if (dialog.exec() != QDialog::Accepted) return;
        rename = dialog.textValue().simplified();
        if (rename.isEmpty()) return;
    }

    auto thread = find_chat();
    if (thread == threads_.end()) return;
    const auto previous_title = thread->custom_title;
    const bool was_pinned = thread->pinned;
    switch (action) {
    case ChatAction::Rename: thread->custom_title = rename == thread->title ? QString{} : rename; break;
    case ChatAction::TogglePin: thread->pinned = !thread->pinned; break;
    case ChatAction::Archive: thread->archived = true; break;
    }
    if (!persist_threads()) {
        thread->custom_title = previous_title;
        thread->pinned = was_pinned;
        thread->archived = false;
        workspace_->set_interim_status(tr("Could not save the chat list."));
        return;
    }
    refresh_project_chats();
    if (workspace_->current_thread_id() != id) return;
    if (action == ChatAction::Rename) workspace_->set_thread_title(thread->display_title());
    if (action != ChatAction::Archive) return;

    const auto next = std::find_if(threads_.begin(), threads_.end(), [&thread](const SavedThread& candidate) {
        return !candidate.archived && same_project(candidate.project_root, thread->project_root);
    });
    if (next != threads_.end()) switch_thread(static_cast<int>(next - threads_.begin()));
    else create_new_thread();
}

void MainWindow::delete_sessions(QSet<QString> ids, QSet<QString> roots) {
    QSet<QString> registered;
    for (const auto& p : project_profiles(cfg_.snapshot())) registered.insert(project_key(p.root));
    roots.intersect(registered);
    const auto busy = [this](const QString& id) {
        return id == handoff_thread_id_ || workspace_->is_streaming_thread(id);
    };
    if (ids.isEmpty() && roots.isEmpty()) return;
    if (QMessageBox::warning(this, tr("Confirm deletion"),
            tr("Delete the selection from AiDualOS?\n\nSelected chats  %1\nProject entries  %2\n\n"
               "This cannot be undone. Project files and separate CLI records will be kept.").arg(ids.size()).arg(roots.size()),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) return;
    for (const auto& t : threads_) {
        const auto key = project_key(t.local_project_root.isEmpty() ? t.project_root : t.local_project_root);
        if (busy(t.id) && (ids.contains(t.id) || roots.contains(key))) {
            workspace_->set_interim_status(tr("A selected session is running. Stop it or clear its project selection."));
            return;
        }
    }
    const auto oldSettings = cfg_.snapshot();
    if (!roots.isEmpty()) {
        auto updated = oldSettings;
        const auto* list = config::get_by_dotted_key(updated, project_list_key());
        if (!list || !list->is_array()) return;
        auto rows = *list->as_array();
        std::erase_if(rows, [&](const config::TomlValue& row) {
            const auto* path = row.is_table() ? config::get_by_dotted_key(*row.as_table(), "root") : nullptr;
            return path && path->is_string() && roots.contains(project_key(QString::fromStdString(std::get<std::string>(path->data))));
        });
        std::string error;
        if (!config::set_by_dotted_key(updated, project_list_key(), config::TomlValue(std::move(rows))) ||
            !cfg_.save_atomic(updated, error)) {
            workspace_->set_interim_status(tr("Could not update project settings. Chats kept."));
            return;
        }
    }
    const auto before = threads_;
    const auto previous = active_thread_idx_;
    const auto oldRemoved = removed_session_ids_;
    const auto active = workspace_->current_thread_id();
    std::erase_if(threads_, [&](const SavedThread& t) {
        if (!ids.contains(t.id)) return false;
        if (!t.draft && (t.chat_profile_id.isEmpty() || !t.coding_profile_id.isEmpty()))
            removed_session_ids_.insert(t.id);
        return true;
    });
    auto next = std::find_if(threads_.begin(), threads_.end(), [&](const auto& t) { return t.id == active; });
    if (next == threads_.end())
        next = std::find_if(threads_.begin(), threads_.end(), [](const auto& t) { return !t.archived; });
    if (next == threads_.end()) {
        threads_.push_back({QUuid::createUuid().toString(QUuid::WithoutBraces), tr("New chat"), QString{}, {}});
        threads_.back().draft = true;
        next = threads_.end() - 1;
    }
    active_thread_idx_ = int(next - threads_.begin());
    if (!persist_threads()) {
        threads_ = before;
        active_thread_idx_ = previous;
        removed_session_ids_ = oldRemoved;
        std::string error;
        workspace_->set_interim_status(!roots.isEmpty() && !cfg_.save_atomic(oldSettings, error) ?
            tr("Chats kept. Failed to restore project settings.") : tr("Could not save changes. Chats kept."));
        return;
    }
    for (const auto& id : ids) {
        pending_legacy_turns.remove(id);
        confirmed_project_revisions_.remove(id);
        confirmed_rebind_roots_.remove(id);
        paired_checkouts_.remove(id);
    }
    sidebar_->end_selection();
    refresh_project_chats();
    if (ids.contains(active)) switch_thread(active_thread_idx_);
}

void MainWindow::manage_archived_chats() {
    QDialog dialog(this);
    dialog.setObjectName("ArchivedChatsDialog");
    dialog.setWindowTitle(tr("Archived chats"));
    dialog.resize(480, 340);
    auto* layout = new QVBoxLayout(&dialog);
    auto* list = new QListWidget(&dialog);
    list->setObjectName("ArchivedChatsList");
    list->setAccessibleName(tr("Archived chats"));
    for (const auto& thread : threads_) {
        if (!thread.archived) continue;
        const auto root = visible_root(thread.local_project_root.isEmpty() ? thread.project_root : thread.local_project_root);
        const auto project = QFileInfo(root).fileName();
        const auto label = project.isEmpty() ? thread.display_title() : tr("%1 · %2").arg(thread.display_title(), project);
        auto* item = new QListWidgetItem(label, list);
        item->setData(Qt::UserRole, thread.id);
        item->setToolTip(QDir::toNativeSeparators(root));
    }
    auto* status = new QLabel(&dialog);
    status->setWordWrap(true);
    if (!list->count()) status->setText(tr("No archived chats."));
    layout->addWidget(list, 1);
    layout->addWidget(status);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    auto* restore = buttons->addButton(tr("Unarchive"), QDialogButtonBox::ActionRole);
    restore->setObjectName("UnarchiveChat");
    restore->setEnabled(false);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(list, &QListWidget::currentItemChanged, &dialog, [restore](const QListWidgetItem* item) {
        restore->setEnabled(item != nullptr);
    });
    connect(restore, &QPushButton::clicked, &dialog, [this, list, status] {
        const auto* item = list->currentItem();
        if (!item) return;
        const auto id = item->data(Qt::UserRole).toString();
        const auto thread = std::find_if(threads_.begin(), threads_.end(), [&id](const SavedThread& candidate) {
            return candidate.id == id && candidate.archived;
        });
        if (thread == threads_.end()) return;
        thread->archived = false;
        if (!persist_threads()) {
            thread->archived = true;
            status->setText(tr("Could not save the chat list."));
            return;
        }
        delete list->takeItem(list->currentRow());
        status->setText(list->count() ? QString{} : tr("No archived chats."));
        refresh_project_chats();
    });
    if (list->count()) list->setCurrentRow(0);
    dialog.exec();
}

void MainWindow::schedule_ui_state_save() {
    ui_state_save_pending_ = true;
    ui_state_save_timer_->start();
}

bool MainWindow::persist_threads() {
    QDir().mkpath(workspace_root_ + "/var/state");
    const bool active_valid = active_thread_idx_ >= 0 && active_thread_idx_ < static_cast<int>(threads_.size());
    const QString active_id = active_valid ? threads_[active_thread_idx_].id : QString();
    QJsonArray arr;
    for (const auto& t : threads_) {
        QJsonObject item{{"id", t.id}, {"title", t.title}, {"project_root", t.project_root}};
        if (t.id == active_id) {
            item["active"] = true;
            item["workspace_layout"] = QJsonObject{{"sidebar_width", sidebar_width_},
                                                    {"sidebar_hidden", user_hid_sidebar_},
                                                    {"removed_session_ids", QJsonArray::fromStringList(removed_session_ids_.values())},
                                                    {"split", workspace_->split_layout()}};
        }
        if (t.draft) item["draft"] = true;
        if (!t.custom_title.isEmpty()) item["custom_title"] = t.custom_title;
        if (t.pinned) item["pinned"] = true;
        if (t.archived) item["archived"] = true;
        const QJsonObject drafts = workspace_->composer_drafts(t.id);
        if (!drafts.isEmpty()) item["composer_drafts"] = drafts;
        const auto reading = workspace_->saved_reading_position(t.id);
        if (!reading.isEmpty()) item["reading_position"] = reading;
        const auto reviews = workspace_->saved_task_reviews(t.id);
        if (!reviews.isEmpty()) item["task_reviews"] = reviews;
        const auto previews = workspace_->saved_file_previews(t.id);
        if (!previews.isEmpty()) item["file_previews"] = previews;
        if (!t.local_project_root.isEmpty()) item["local_project_root"] = t.local_project_root;
        if (!t.coding_profile_id.isEmpty()) item["coding_profile_id"] = t.coding_profile_id;
        if (!t.chat_profile_id.isEmpty()) {
            item[t.chat_profile_id.contains(':') ? "chat_profile_id" : "gguf_profile_id"] = t.chat_profile_id;
            item["turns"] = t.turns;
        } else if (pending_legacy_turns.contains(t.id)) {
            item["turns"] = pending_legacy_turns.value(t.id);
        }
        if (handoff_submitted_ && t.id == handoff_thread_id_) {
            item["pending_handoff"] = QJsonObject{{"operation_id", handoff_operation_id_}, {"source_root", handoff_source_root_},
                                                   {"runtime_instance_id", handoff_runtime_id_}};
        }
        arr.append(item);
    }
    QSaveFile f(workspace_root_ + "/var/state/ui_threads.json");
    if (f.open(QIODevice::WriteOnly)) {
        const auto bytes = QJsonDocument(arr).toJson(QJsonDocument::Indented);
        if (f.write(bytes) == bytes.size() && f.commit()) {
            ui_state_save_pending_ = false;
            ui_state_save_timer_->stop();
            return true;
        }
    }
    return false;
}

void MainWindow::schedule_handoff_check() {
    const QString operation_id = handoff_operation_id_;
    QTimer::singleShot(2000, this, [this, operation_id] {
        if (worktree_creation_pending_ && operation_id == handoff_operation_id_)
            ipc_.check_worktree_handoff(operation_id, handoff_thread_id_, handoff_source_root_, handoff_runtime_id_);
    });
}

void MainWindow::begin_worktree_operation(const QString& id, const QString& source, const QString& destination,
                                           bool carry_changes, const QString& transfer_digest) {
    if (worktree_creation_pending_ || active_thread_idx_ < 0 || active_thread_idx_ >= static_cast<int>(threads_.size())) return;
    const auto& thread = threads_[active_thread_idx_];
    if (thread.id != id || !same_project(thread.project_root, source) || workspace_->is_streaming_thread(id)) {
        workspace_->set_interim_status("The conversation changed or has a running task. Open the worktree action again.");
        return;
    }
    worktree_creation_pending_ = true;
    handoff_preflight_ = true;
    handoff_submitted_ = false;
    handoff_operation_id_ = QUuid::createUuid().toString(QUuid::WithoutBraces).remove('-');
    handoff_thread_id_ = id;
    handoff_source_root_ = source;
    handoff_destination_root_ = destination;
    handoff_transfer_digest_ = transfer_digest;
    handoff_title_ = thread.title;
    handoff_carry_changes_ = carry_changes;
    sidebar_->set_worktree_creation_pending(true);
    workspace_->set_handoff_pending(id, true);
    workspace_->set_interim_status("Checking the worktree operation with the runtime…");
    ipc_.check_worktree_handoff(handoff_operation_id_, id, source);
}

void MainWindow::clear_handoff_pending(const QString& message) {
    const QString id = handoff_thread_id_;
    worktree_creation_pending_ = false;
    handoff_preflight_ = false;
    handoff_submitted_ = false;
    handoff_operation_id_.clear();
    handoff_thread_id_.clear();
    handoff_source_root_.clear();
    handoff_destination_root_.clear();
    handoff_transfer_digest_.clear();
    handoff_runtime_id_.clear();
    handoff_title_.clear();
    persist_threads();
    sidebar_->set_worktree_creation_pending(false);
    workspace_->set_handoff_pending(id, false);
    workspace_->set_interim_status(message);
}

bool MainWindow::apply_worktree_result(const QJsonObject& result) {
    const QString id = handoff_thread_id_;
    if (result.value("operation_id").toString() == handoff_operation_id_ && result.value("thread_id").toString() == id &&
        same_project(result.value("source_root").toString(), handoff_source_root_) && result.value("staged_in_local").toBool()) {
        clear_handoff_pending("Reviewed changes staged in Local. This conversation is still in the worktree.");
        return true;
    }
    const QString new_root = result.value("project_root").toString();
    const qint64 revision = result.value("project_revision").toInteger(-1);
    if (result.value("thread_id").toString() != id || result.value("source_root").toString().isEmpty() ||
        !same_project(result.value("source_root").toString(), handoff_source_root_) ||
        new_root.isEmpty() || same_project(new_root, handoff_source_root_) || revision < 1) return false;
    auto it = std::find_if(threads_.begin(), threads_.end(), [&id](const SavedThread& item) { return item.id == id; });
    if (it == threads_.end()) { ipc_.list_threads(); return false; }
    if (confirmed_project_revisions_.contains(id) && revision < confirmed_project_revisions_.value(id)) {
        clear_handoff_pending("Worktree created. Reloading the conversation's newer project binding.");
        ipc_.load_thread(id);
        return true;
    }
    confirmed_rebind_roots_[id] = new_root;
    confirmed_project_revisions_[id] = revision;
    it->project_root = new_root;
    it->draft = false;
    if (active_thread_idx_ >= 0 && active_thread_idx_ < static_cast<int>(threads_.size()) && threads_[active_thread_idx_].id == id) {
        sidebar_->select_worktree(new_root);
        workspace_->set_thread_context(id, new_root);
        terminal_->set_chat_context(id, new_root);
        git_panel_->set_repo_root(new_root);
    }
    const QString checkout_kind = result.value("checkout_kind").toString();
    it->local_project_root = checkout_kind == "local" ? QString() : handoff_source_root_;
    const QString kind = checkout_kind == "local" ? "worktree" : "local";
    paired_checkouts_[id] = QJsonObject{{"project_root", handoff_source_root_}, {"kind", kind}};
    refresh_project_chats();
    if (workspace_->current_thread_id() == id) sidebar_->set_paired_checkout_kind(kind);
    clear_handoff_pending(checkout_kind == "local" ? "Conversation resumed in the local checkout."
                           : "Conversation resumed in the managed worktree.");
    ipc_.load_thread(id);
    return true;
}

void MainWindow::choose_new_thread() {
    auto* menu = new QMenu(this);
    menu->setObjectName("NewChatDestination");
    menu->setAttribute(Qt::WA_DeleteOnClose);
    auto* plain = menu->addAction(tr("Without a project"), this, &MainWindow::create_new_thread);
    plain->setObjectName("NewPlainChat");
    menu->setDefaultAction(plain);
    const auto projects = project_profiles(cfg_.snapshot());
    QSet<QString> offered;
    const auto offer = [&](QString name, QString root) {
        if (root.isEmpty() || offered.contains(project_key(root))) return;
        if (offered.isEmpty()) menu->addSection(tr("Projects"));
        offered.insert(project_key(root));
        auto* choice = menu->addAction(name.replace("&", "&&"), this, [this, root] {
            emit sidebar_->project_chat_requested(root);
        });
        choice->setData(root);
        choice->setToolTip(QDir::toNativeSeparators(root));
    };
    for (const auto& project : projects) offer(project.name, project.root);
    const auto active = workspace_->current_project_folder();
    if (!active.isEmpty()) offer(QDir(active).dirName(), active);
    menu->addSeparator();
    menu->addAction(tr("Create or add project…"), this, [this] {
        const auto root = edit_project(this, cfg_, {}, QDir::homePath());
        if (root.isEmpty()) return;
        refresh_project_chats();
        create_new_thread_in_project(root);
    });
    auto* button = sidebar_->findChild<QPushButton*>("NewConversation");
    menu->popup(button && button->isVisible() ? button->mapToGlobal(QPoint(0,button->height()))
                                              : mapToGlobal(QPoint(32,64)));
}

void MainWindow::create_new_thread() {
    create_new_thread_in_project({});
}

void MainWindow::create_new_thread_in_project(QString project_root) {
    if (compact_sidebar_ && sidebar_->isVisible()) toggle_sidebar(false);
    const QString title = "New chat";
    const auto draft = std::find_if(threads_.begin(), threads_.end(), [this, &project_root](const SavedThread& thread) {
        return thread.draft && !thread.archived && thread.id != handoff_thread_id_ && same_project(thread.project_root, project_root);
    });
    if (draft != threads_.end()) {
        switch_thread(static_cast<int>(draft - threads_.begin()));
        workspace_->focus_new_chat();
        return;
    }
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto same_checkout = std::find_if(threads_.begin(), threads_.end(), [&project_root](const SavedThread& chat) {
        return !chat.local_project_root.isEmpty() && same_project(chat.project_root, project_root);
    });
    const QString project_group = same_checkout == threads_.end() ? QString() : same_checkout->local_project_root;
    threads_.push_back({id, title, project_root, {}});
    threads_.back().local_project_root = project_group;
    threads_.back().draft = true;
    active_thread_idx_ = static_cast<int>(threads_.size()) - 1;
    refresh_project_chats();
    sidebar_->set_paired_checkout_kind({});
    sidebar_->select_worktree(project_root);
    workspace_->set_thread_context(id, project_root);
    terminal_->set_chat_context(id, project_root);
    git_panel_->set_repo_root(project_root);
    workspace_->clear_for_new_thread(title);
    persist_threads();
    set_active_view(0);
    workspace_->focus_new_chat();
}

void MainWindow::switch_thread(int index) {
    if (index < 0 || index >= static_cast<int>(threads_.size()) || threads_[index].archived) return;
    if (compact_sidebar_ && sidebar_->isVisible()) toggle_sidebar(false);
    if (active_thread_idx_ == index && workspace_->current_thread_id() == threads_[index].id &&
        same_project(workspace_->current_project_folder(), visible_root(threads_[index].project_root))) {
        if ((threads_[index].chat_profile_id.isEmpty() || !threads_[index].coding_profile_id.isEmpty()) && !workspace_->is_streaming_thread(threads_[index].id))
            ipc_.load_thread(threads_[index].id);
        set_active_view(0);
        return;
    }
    active_thread_idx_ = index;
    sidebar_->select_thread(index);
    sidebar_->set_paired_checkout_kind(paired_checkouts_.value(threads_[index].id).value("kind").toString());
    const auto visible = visible_root(threads_[index].project_root);
    workspace_->set_thread_context(threads_[index].id, visible);
    workspace_->restore_profile_thread(threads_[index].chat_profile_id);
    workspace_->restore_coding_profile(threads_[index].coding_profile_id);
    terminal_->set_chat_context(threads_[index].id, visible);
    sidebar_->select_worktree(visible);
    git_panel_->set_repo_root(visible);
    workspace_->load_thread(threads_[index].display_title(), threads_[index].turns, threads_[index].tasks);
    if ((threads_[index].chat_profile_id.isEmpty() || !threads_[index].coding_profile_id.isEmpty()) && !workspace_->is_streaming_thread(threads_[index].id))
        ipc_.load_thread(threads_[index].id);
    persist_threads();
    set_active_view(0);
}

} // namespace aidu::ui
