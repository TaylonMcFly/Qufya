#include "ui/panels/optimization_panel.hpp"
#include "ui/ipc/git_mcp.hpp"
#include "ui/shell/project_profile.hpp"
#include <QSignalBlocker>
#include <QFileDialog>
#include <QPlainTextEdit>
#include "ui/panels/gguf_panel.hpp"
#include "ui/panels/manual_models_panel.hpp"
#include "ui/theme/icon_library.hpp"
#include "ui/widgets/preference_controls.hpp"
#include "ui/theme/theme_tokens.hpp"

#include <QCheckBox>
#include <QEvent>
#include <QGridLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QPainter>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QScrollBar>
#include <QStackedWidget>
#include <QStyleOption>
#include <QStylePainter>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>

namespace aidu::ui {

namespace {

void select_font(QComboBox* box, const QString& family) {
    const int existing_custom = box->findData(true);
    if (existing_custom >= 0) box->removeItem(existing_custom);
    if (box->findText(family) < 0) box->addItem(family, true);
    box->setCurrentText(family);
}

class PreferenceLink final : public QPushButton {
public:
    using QPushButton::QPushButton;

protected:
    void paintEvent(QPaintEvent*) override {
        QStyleOptionButton option;
        initStyleOption(&option);
        const bool keyboard_focus = hasFocus() && option.state.testFlag(QStyle::State_KeyboardFocusChange);
        option.state &= ~QStyle::State_HasFocus;
        QStylePainter painter(this);
        painter.drawControl(QStyle::CE_PushButton, option);
        if (keyboard_focus) {
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setPen(option.palette.color(QPalette::Highlight));
            painter.drawRoundedRect(QRectF(option.rect).adjusted(.5, .5, -.5, -.5), 6, 6);
        }
    }
};

} // namespace

OptimizationPanel::OptimizationPanel(config::ConfigSync& cfg, AnimationEngine& anim, QWidget* parent)
    : QWidget(parent), cfg_(cfg), anim_(anim) {
    setObjectName("WorkspaceSettings");
    setFocusPolicy(Qt::StrongFocus);
    layout_ = new QBoxLayout(QBoxLayout::LeftToRight, this);
    layout_->setContentsMargins(0, 0, 0, 0);
    layout_->setSpacing(0);

    rail_ = new QWidget(this);
    rail_->setObjectName("PreferencesNavigation");
    rail_->setAttribute(Qt::WA_StyledBackground);
    auto* rail_layout = new QVBoxLayout(rail_);
    rail_layout->setContentsMargins(16, 12, 16, 12);
    rail_layout->setSpacing(12);

    const auto theme = ThemeTokens::from_config(cfg_.snapshot());
    auto* nav_heading = new QHBoxLayout;
    auto* back = new QPushButton(rail_);
    back->setObjectName("SettingsBack");
    back->setProperty("toolbarAction", true);
    back->setFixedSize(32, 30);
    back->setIcon(IconLibrary::icon("arrow_left", theme.text_muted, 16));
    back->setAccessibleName(tr("Back from settings"));
    back->setToolTip(tr("Back (Esc)"));
    nav_heading->addWidget(back);
    auto* title = new QLabel(tr("Settings"), rail_);
    title->setObjectName("PreferencesTitle");
    nav_heading->addWidget(title, 1);
    rail_layout->addLayout(nav_heading);
    connect(back, &QPushButton::clicked, this, &OptimizationPanel::back_requested);

    search_ = new QLineEdit(rail_);
    search_->setObjectName("PreferencesSearch");
    search_->setAccessibleName(tr("Search settings"));
    search_->setPlaceholderText(tr("Search settings"));
    search_->setClearButtonEnabled(true);
    search_->addAction(IconLibrary::icon("search", theme.text_muted, 14), QLineEdit::LeadingPosition);
    rail_layout->addWidget(search_);

    links_layout_ = new QGridLayout;
    links_layout_->setSpacing(4);
    rail_layout->addLayout(links_layout_);
    rail_layout->setAlignment(Qt::AlignTop);
    layout_->addWidget(rail_);

    auto* area = new QWidget(this);
    auto* center = new QHBoxLayout(area);
    center->setContentsMargins(0, 0, 0, 0);
    auto* column = new QWidget(area);
    column->setMaximumWidth(796);
    auto* column_layout = new QVBoxLayout(column);
    column_layout->setContentsMargins(22, 28, 22, 16);
    column_layout->setSpacing(12);
    center->addStretch();
    center->addWidget(column, 1);
    center->addStretch();
    layout_->addWidget(area, 1);

    scroll_ = new QScrollArea(column);
    scroll_->setObjectName("PreferencesScroll");
    scroll_->setWidgetResizable(true);
    scroll_->setFrameShape(QFrame::NoFrame);
    scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* form_body = new QWidget;
    auto* form = new QVBoxLayout(form_body);
    form->setContentsMargins(0, 0, 0, 0);
    form->setSpacing(24);

    QGridLayout* section_form = nullptr;
    int row = 1;
    const auto section = [&](const QString& section_title, const QString& icon) {
        auto* body = new QWidget(form_body);
        section_form = new QGridLayout(body);
        section_form->setContentsMargins(0, 0, 0, 0);
        section_form->setHorizontalSpacing(18);
        section_form->setVerticalSpacing(6);
        section_form->setColumnStretch(0, 1);
        section_form->setColumnMinimumWidth(1, 168);
        row = 1;
        auto* heading = new QLabel(section_title, body);
        heading->setObjectName("PreferenceSection");
        heading->setIndent(0);
        section_form->addWidget(heading, 0, 0, 1, 2);
        form->addWidget(body);

        auto* link = new PreferenceLink(IconLibrary::icon(icon, theme.text_muted, 15), section_title, rail_);
        link->setObjectName("PreferencesSectionLink");
        link->setFocusPolicy(Qt::TabFocus);
        link->setCheckable(true);
        const auto index = sections_.size();
        sections_.append(PreferenceSection{body, link, {}});
        connect(link, &QPushButton::clicked, this, [this, index] { select_section(index); });
        return heading;
    };
    const auto field = [&](const QString& title, QWidget* control) {
        auto* body = sections_.last().body;
        auto* label = new QLabel(title, body);
        if (control->focusPolicy() != Qt::NoFocus) label->setBuddy(control);
        label->setWordWrap(true);
        control->setAccessibleName(title);
        section_form->addWidget(label, row, 0);
        section_form->addWidget(control, row++, 1);
        auto* divider = new QFrame(body);
        divider->setObjectName("PreferenceDivider");
        divider->setFixedHeight(1);
        section_form->addWidget(divider, row++, 0, 1, 2);
        sections_.last().fields.append(PreferenceField{label, control, divider});
    };

    section(tr("Appearance"), "sliders");
    theme_box_ = new PreferenceCombo(form_body);
    theme_box_->addItem("Obsidian dark", "obsidian_minimal");
    theme_box_->addItem("Graphite light", "graphite_light");
    density_box_ = new PreferenceCombo(form_body);
    density_box_->addItem("Compact", "compact");
    density_box_->addItem("Balanced", "balanced");
    density_box_->addItem("Spacious", "spacious");
    font_family_ = new PreferenceCombo(form_body);
    font_family_->addItems({"Inter", "Segoe UI", "JetBrains Mono"});
    mono_family_ = new PreferenceCombo(form_body);
    mono_family_->addItems({"JetBrains Mono", "Cascadia Mono", "Consolas"});
    for (auto* box : {font_family_, mono_family_}) {
        box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        box->setMinimumContentsLength(12);
    }
    font_pt_ = new PreferenceSpin(form_body);
    font_pt_->setRange(8, 18);
    font_pt_->setSuffix(" pt");
    spacing_px_ = new PreferenceSpin(form_body);
    spacing_px_->setRange(4, 16);
    spacing_px_->setSuffix(" px");
    field(tr("Theme"), theme_box_);
    field(tr("Density"), density_box_);
    field(tr("Interface font"), font_family_);
    field(tr("Monospace font"), mono_family_);
    field(tr("Font size"), font_pt_);
    field(tr("Spacing unit"), spacing_px_);
    reduce_motion_ = new QCheckBox(form_body);
    field(tr("Reduce motion"), reduce_motion_);

    const auto begin_group = [&](Group& group, const QString& title, const QString& icon, const QString& name) {
        group.index = sections_.size();
        group.heading = section(title, icon);
        section_form->setColumnMinimumWidth(1, 0);
        group.navigation = new QWidget(rail_);
        group.navigation->setObjectName(name);
        group.links = new QBoxLayout(QBoxLayout::TopToBottom, group.navigation);
        group.links->setContentsMargins(14, 0, 0, 0);
        group.links->setSpacing(2);
        group.timer = new QTimer(this);
        group.timer->setSingleShot(true);
        group.timer->setInterval(180);
        connect(group.timer, &QTimer::timeout, this, [this, &group] {
            group.hovered = false;
            update_subsections();
        });
        sections_.last().link->installEventFilter(this);
        group.navigation->installEventFilter(this);
        group.pages = new QStackedWidget(sections_.last().body);
        section_form->addWidget(group.pages, row, 0, 1, 2);
    };
    const auto page = [&](Group& group, const QString& title, const QString& search_text, QWidget* body) {
        const int index = group.pages->addWidget(body);
        auto* link = new PreferenceLink(title, group.navigation);
        link->setObjectName("PreferencesModelLink");
        link->setFocusPolicy(Qt::TabFocus);
        link->setCheckable(true);
        group.links->addWidget(link);
        group.entries.append({link, sections_[group.index].link->text() + ' ' + title + ' ' + search_text});
        connect(link, &QPushButton::clicked, this, [this, &group, index] {
            group.active = index;
            select_section(group.index);
        });
    };
    begin_group(models_, tr("Models"), "brand_mark", "ModelSubsections");
    gguf_ = new GgufPanel(cfg_, models_.pages);
    page(models_, tr("GGUF"), tr("local llama.cpp server connection test"), gguf_);
    api_ = new ManualModelsPanel(cfg_, ManualModelsPanel::Source::Api, models_.pages);
    weights_ = new ManualModelsPanel(cfg_, ManualModelsPanel::Source::Safetensors, models_.pages);
    page(models_, tr("API providers"), tr("remote endpoint Gemini OpenAI"), api_);
    page(models_, tr("Safetensors"), tr("local checkpoint Transformers Python CPU"), weights_);
    auto* availability = new QLabel(tr("Coming soon"), models_.pages);
    availability->setObjectName("PreferenceComingSoon");
    availability->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    page(models_, tr("Routing"), tr("role effort"), availability);

    begin_group(integrations_, tr("Integrations"), "git_branch", "IntegrationSubsections");
    auto* mcp = new QWidget(integrations_.pages);
    auto* options = new QVBoxLayout(mcp);
    options->setContentsMargins(0, 12, 0, 0);
    options->setSpacing(12);
    auto* targetRow = new QHBoxLayout;
    auto* target = new PreferenceCombo(mcp);
    target->setObjectName("McpProject");
    target->setAccessibleName(tr("Project"));
    target->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    auto* addProject = new QPushButton(tr("Add project…"), mcp);
    auto* pathLabel = new QLabel(mcp);
    pathLabel->setTextFormat(Qt::PlainText);
    pathLabel->setWordWrap(true);
    pathLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    targetRow->addWidget(target, 1);
    targetRow->addWidget(addProject);
    options->addLayout(targetRow);
    options->addWidget(pathLabel);
    auto* gitRow = new QHBoxLayout;
    git_enabled_ = new QCheckBox(tr("Git MCP by default"), mcp);
    git_enabled_->setObjectName("EnableGitMcp");
    auto* gitProject = new QCheckBox(tr("Git MCP"), mcp);
    gitProject->setObjectName("McpProjectGit");
    auto* test = new QPushButton(tr("Test"), mcp);
    test->setObjectName("TestGitMcp");
    gitRow->addWidget(git_enabled_);
    gitRow->addWidget(gitProject);
    gitRow->addStretch();
    gitRow->addWidget(test);
    options->addLayout(gitRow);
    auto* gitHint = new QLabel(tr("Status, staged and unstaged changes, recent commits."), mcp);
    gitHint->setWordWrap(true);
    options->addWidget(gitHint);
    auto* dcRow = new QHBoxLayout;
    auto* dc = new QCheckBox(tr("Desktop Commander"), mcp);
    dc->setObjectName("EnableDesktopCommander");
    auto* read = new QPushButton(tr("Read file…"), mcp);
    read->setObjectName("McpReadFile");
    auto* dcTest = new QPushButton(tr("Test"), mcp);
    dcTest->setObjectName("SettingsTestDesktopCommander");
    dcRow->addWidget(dc);
    dcRow->addStretch();
    dcRow->addWidget(read);
    dcRow->addWidget(dcTest);
    options->addLayout(dcRow);
    auto* dcHint = new QLabel(mcp);
    dcHint->setWordWrap(true);
    options->addWidget(dcHint);
    auto* report = new QLabel(mcp);
    report->setObjectName("GitMcpResult");
    report->setTextFormat(Qt::PlainText);
    report->setTextInteractionFlags(Qt::TextSelectableByMouse);
    report->setWordWrap(true);
    options->addWidget(report);
    auto* details = new QPlainTextEdit(mcp);
    details->setObjectName("GitMcpStatusPreview");
    details->setReadOnly(true);
    details->setMaximumHeight(215);
    details->hide();
    options->addWidget(details);
    options->addStretch();
    const auto refreshTarget = [=, this] {
        const auto root = target->currentData().toString();
        const bool saved = !root.isEmpty();
        const bool installed = ProjectMcp::desktop_installed();
        const auto settings = cfg_.snapshot();
        pathLabel->setText(saved ? QDir::toNativeSeparators(root) : tr("Add a project to enable tools for its chats. Test can use a temporary folder selection."));
        git_enabled_->setVisible(!saved);
        gitProject->setVisible(saved);
        gitProject->setChecked(saved && project_git_enabled(settings, root));
        gitProject->setEnabled(ProjectMcp::repository(root));
        test->setEnabled(!saved || ProjectMcp::repository(root));
        dc->setChecked(saved && project_desktop_enabled(settings, root));
        dc->setEnabled(saved && installed);
        dcTest->setEnabled(installed);
        read->setEnabled(saved && installed);
        dcHint->setText(!installed ? tr("Node.js or Desktop Commander is missing.") :
            tr("Installed · Local stdio · Read only\nList files, read UTF-8 text or ask a model to choose a file from +. Testing stays local."));
        report->clear();
        details->hide();
    };
    reload_mcp_ = [=, this](QString preferred) {
        if (preferred.isEmpty() && project_source_) preferred = project_source_();
        const QSignalBlocker block(target);
        target->clear();
        int index = 0;
        for (const auto& profile : project_profiles(cfg_.snapshot())) {
            target->addItem(profile.name, profile.root);
            if (project_key(preferred) == project_key(profile.root)) index = target->count() - 1;
        }
        if (!target->count()) target->addItem(tr("No saved projects"), QString{});
        target->setCurrentIndex(index);
        refreshTarget();
    };
    connect(target, &QComboBox::currentIndexChanged, mcp, refreshTarget);
    connect(addProject, &QPushButton::clicked, mcp, [this] {
        const auto path = edit_project(this, cfg_, {}, QDir::homePath());
        if (path.isEmpty()) return;
        reload_mcp_(path);
        emit projects_changed();
    });
    const auto commit = [=, this] {
        const auto path = target->currentData().toString();
        std::string error;
        if (!save_project_mcp(cfg_, path, gitProject->isChecked(), dc->isChecked(), error)) {
            refreshTarget();
            report->setText(tr("Could not save the project configuration. %1").arg(QString::fromStdString(error)));
            return;
        }
        details->hide();
        report->setText(tr("Saved for %1.").arg(target->currentText()));
        emit projects_changed();
    };
    connect(dc, &QCheckBox::clicked, mcp, commit);
    connect(gitProject, &QCheckBox::clicked, mcp, commit);
    const auto run = [=, this](QString tool) {
        auto path = target->currentData().toString();
        const bool git = tool == "git_status";
        if (path.isEmpty() && git && project_source_) path = project_source_();
        if (path.isEmpty() || (git && !ProjectMcp::repository(path)))
            path = QFileDialog::getExistingDirectory(this, tr("Select a trusted project folder"));
        if (path.isEmpty()) return;
        QString file;
        if (tool == "read_file") {
            file = QFileDialog::getOpenFileName(this, tr("Choose a project text file"), path);
            if (file.isEmpty()) return;
        }
        auto* request = new ProjectMcp(mcp);
        const auto lock = [=](bool busy) {
            for (auto* button : {test, dcTest, read, addProject}) button->setEnabled(!busy);
            target->setEnabled(!busy);
            gitProject->setEnabled(!busy);
            dc->setEnabled(!busy);
        };
        lock(true);
        details->hide();
        report->setText(git ? tr("Connecting to Git MCP…") : tr("Connecting to Desktop Commander…"));
        const auto previous = target->currentData().toString();
        const auto done = [=](QString text, QString error) {
            lock(false);
            refreshTarget();
            if (previous != target->currentData().toString()) return;
            report->setText(error.isEmpty() ?
                (git ? tr("Connected · 4 read-only tools · %1").arg(QDir(path).dirName()) :
                       tr("Desktop Commander · Connected · %1 · %2").arg(tool, QDir(path).dirName())) : error);
            report->setToolTip(QDir::toNativeSeparators(path));
            details->setPlainText(text);
            details->setVisible(error.isEmpty());
        };
        if (git) request->run(path, tool, done);
        else request->run_desktop(path, tool, file, done);
    };
    connect(test, &QPushButton::clicked, mcp, [run] { run("git_status"); });
    connect(dcTest, &QPushButton::clicked, mcp, [run] { run("list_directory"); });
    connect(read, &QPushButton::clicked, mcp, [run] { run("read_file"); });
    page(integrations_, tr("MCP"), tr("Git status diff log server Desktop Commander files"), mcp);
    auto* plugins = new QLabel(tr("No plugins installed."), integrations_.pages);
    plugins->setObjectName("PreferenceComingSoon");
    plugins->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    page(integrations_, tr("Plugins"), tr("extensions"), plugins);

    section(tr("Process monitor"), "activity");
    poll_ms_ = new PreferenceSpin(form_body);
    poll_ms_->setRange(350, 10000);
    poll_ms_->setSingleStep(250);
    poll_ms_->setSuffix(" ms");
    poll_ms_->setToolTip(tr("Refresh interval while the process panel is open."));
    field(tr("Refresh interval"), poll_ms_);

    section(tr("Chats"), "folder");
    auto* archived = new QPushButton(tr("Manage"), form_body);
    archived->setObjectName("ManageArchivedChats");
    field(tr("Archived chats"), archived);
    connect(archived, &QPushButton::clicked, this, &OptimizationPanel::archived_chats_requested);

    QWidget* previous = search_;
    for (qsizetype index = 0; index < sections_.size(); ++index) {
        QWidget::setTabOrder(previous, sections_[index].link);
        previous = sections_[index].link;
        for (auto* group : {&models_, &integrations_}) {
            if (index != group->index) continue;
            for (const auto& entry : group->entries) {
                QWidget::setTabOrder(previous, entry.link);
                previous = entry.link;
            }
        }
    }
    compact_navigation_ = width() >= 900; // Force the initial placement.
    no_matches_ = new QLabel(tr("No settings found"), form_body);
    no_matches_->setObjectName("PreferencesEmpty");
    no_matches_->hide();
    form->addWidget(no_matches_);

    footer_ = new QWidget(column);
    auto* footer = new QHBoxLayout(footer_);
    footer->setContentsMargins(0, 0, 0, 0);
    status_ = new QLabel(footer_);
    status_->setWordWrap(true);
    apply_ = new QPushButton(tr("Retry save"), footer_);
    apply_->setObjectName("ApplyPreferences");
    footer->addWidget(status_, 1);
    footer->addWidget(apply_);
    form->addStretch(1);

    scroll_->setWidget(form_body);
    column_layout->addWidget(scroll_, 1);
    column_layout->addWidget(footer_);
    connect(search_, &QLineEdit::textChanged, this, [this] {
        filter_preferences();
        scroll_->verticalScrollBar()->setValue(0);
    });
    update_layout(width());

    const auto edited = [this] {
        if (loading_) return;
        status_->clear();
        update_apply_state();
        if (apply_->isEnabled()) apply_->click();
    };
    for (auto* box : {theme_box_, density_box_, font_family_, mono_family_})
        connect(box, &QComboBox::currentIndexChanged, this, edited);
    for (auto* box : {font_pt_, spacing_px_, poll_ms_}) {
        box->setKeyboardTracking(false);
        connect(box, &QSpinBox::valueChanged, this, edited);
    }
    connect(reduce_motion_, &QCheckBox::toggled, this, edited);
    connect(git_enabled_, &QCheckBox::toggled, this, edited);

    connect(apply_, &QPushButton::clicked, this, [this]() {
        const auto draft = form_values();
        if (draft == saved_values_) return;
        auto tbl = cfg_.snapshot();
        for (auto it = draft.cbegin(); it != draft.cend(); ++it) {
            if (it.value() == saved_values_.value(it.key())) continue;
            auto value = config::TomlValue(it.value().toString().toStdString());
            if (it.value().typeId() == QMetaType::Bool) value = config::TomlValue(it.value().toBool());
            else if (it.value().typeId() == QMetaType::Int)
                value = config::TomlValue(static_cast<int64_t>(it.value().toInt()));
            config::set_by_dotted_key(tbl, it.key().toStdString(), value);
        }

        std::string err;
        if (cfg_.save_atomic(tbl, err)) {
            saved_values_ = draft;
            status_->clear();
            anim_.apply_settings(AnimationSettings::from_config(tbl));
            emit appearance_updated();
        } else {
            status_->setText("Could not save settings: " + QString::fromStdString(err));
        }
        update_apply_state();
    });

    reload_from_config();
}

void OptimizationPanel::focus_search() {
    search_->setFocus(Qt::ShortcutFocusReason);
    search_->selectAll();
}

bool OptimizationPanel::clear_search() {
    if (search_->text().isEmpty()) return false;
    search_->clear();
    return true;
}

void OptimizationPanel::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    update_layout(event->size().width());
}

bool OptimizationPanel::eventFilter(QObject* watched, QEvent* event) {
    for (auto* group : {&models_, &integrations_}) {
        if (!group->navigation || (watched != group->navigation && watched != sections_[group->index].link)) continue;
        if (event->type() == QEvent::Enter) {
            group->timer->stop();
            group->hovered = true;
            update_subsections();
        } else if (event->type() == QEvent::Leave) group->timer->start();
    }
    return QWidget::eventFilter(watched, event);
}

void OptimizationPanel::set_navigation_width(int width) {
    navigation_width_ = width;
    update_layout(this->width());
}

void OptimizationPanel::update_layout(int width) {
    const bool compact = width < 900;
    if (compact != compact_navigation_) {
        compact_navigation_ = compact;
        for (auto* group : {&models_, &integrations_}) links_layout_->removeWidget(group->navigation);
        int rail_row = 0, compact_row = 1;
        for (int index = 0; index < sections_.size(); ++index) {
            auto* link = sections_[index].link;
            links_layout_->removeWidget(link);
            links_layout_->addWidget(link, compact ? 0 : rail_row++, compact ? index : 0);
            links_layout_->setColumnStretch(index, compact ? 1 : 0);
            for (auto* group : {&models_, &integrations_}) {
                if (index != group->index) continue;
                links_layout_->addWidget(group->navigation, compact ? compact_row++ : rail_row++, 0, 1,
                                         compact ? static_cast<int>(sections_.size()) : 1);
                group->links->setDirection(compact ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);
                group->links->setContentsMargins(compact ? 0 : 14, 0, 0, 0);
            }
        }
    }
    rail_->setMinimumWidth(compact ? 0 : navigation_width_);
    rail_->setMaximumWidth(compact ? QWIDGETSIZE_MAX : navigation_width_);
    if (!compact) rail_->setMaximumHeight(QWIDGETSIZE_MAX);
    rail_->setSizePolicy(QSizePolicy::Preferred, compact ? QSizePolicy::Fixed : QSizePolicy::Preferred);
    layout_->setDirection(compact ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
    update_subsections();
}

void OptimizationPanel::select_section(qsizetype index) {
    active_section_ = index;
    if (!clear_search()) filter_preferences();
    scroll_->verticalScrollBar()->setValue(0);
}

void OptimizationPanel::update_subsections() {
    for (auto* group : {&models_, &integrations_}) {
        if (group->navigation) group->navigation->setVisible(!sections_[group->index].link->isHidden() &&
            (group->hovered || active_section_ == group->index || !search_->text().simplified().isEmpty()));
    }
    if (compact_navigation_) {
        rail_->layout()->invalidate();
        rail_->setMaximumHeight(rail_->sizeHint().height());
    }
}

void OptimizationPanel::filter_preferences() {
    const auto terms = search_->text().simplified().split(' ', Qt::SkipEmptyParts);
    const bool searching = !terms.isEmpty();
    const auto matches_terms = [&](const QString& keywords) {
        return std::all_of(terms.cbegin(), terms.cend(), [&](const QString& term) {
            return keywords.contains(term, Qt::CaseInsensitive);
        });
    };
    const auto filter_group = [&](Group& group) {
        int first_match = -1;
        for (int i = 0; i < group.entries.size(); ++i) {
            const auto& entry = group.entries[i];
            const bool matched = matches_terms(entry.search_text);
            entry.link->setVisible(matched);
            if (matched && first_match < 0) first_match = i;
        }
        int shown = group.active;
        if (searching && first_match >= 0 && group.entries[shown].link->isHidden()) shown = first_match;
        group.pages->setCurrentIndex(shown);
        group.heading->setText(group.entries[shown].link->text());
        for (int i = 0; i < group.entries.size(); ++i)
            group.entries[i].link->setChecked(i == shown && (searching || active_section_ == group.index));
        return first_match >= 0;
    };
    const bool model_match = filter_group(models_);
    const bool integration_match = filter_group(integrations_);
    bool any_match = false;
    for (qsizetype index = 0; index < sections_.size(); ++index) {
        const auto& section = sections_.at(index);
        bool section_matches = (index == models_.index && model_match) || (index == integrations_.index && integration_match);
        for (const auto& field : section.fields) {
            QString keywords = section.link->text() + ' ' + field.label->text();
            if (const auto* box = qobject_cast<QComboBox*>(field.control)) {
                for (int i = 0; i < box->count(); ++i) keywords += ' ' + box->itemText(i);
            }
            const bool matches = matches_terms(keywords);
            field.label->setVisible(matches);
            field.control->setVisible(matches);
            field.divider->setVisible(matches);
            section_matches |= matches;
        }
        section.body->setVisible(searching ? section_matches : index == active_section_);
        section.link->setVisible(!searching || section_matches);
        section.link->setChecked(!searching && index == active_section_ && index != models_.index && index != integrations_.index);
        any_match |= section_matches;
    }
    update_subsections();
    no_matches_->setVisible(!any_match);
}

QVariantMap OptimizationPanel::form_values() const {
    return {
        {"ui.optimization.telemetry_poll_ms", poll_ms_->value()},
        {"mcp.servers.git.enabled", git_enabled_->isChecked()},
        {"ui.appearance.theme", theme_box_->currentData()},
        {"ui.appearance.density", density_box_->currentData()},
        {"ui.appearance.font_family", font_family_->currentText()},
        {"ui.appearance.mono_font_family", mono_family_->currentText()},
        {"ui.appearance.base_font_pt", font_pt_->value()},
        {"ui.appearance.spacing_unit_px", spacing_px_->value()},
        {"ui.animation.reduced_motion", reduce_motion_->isChecked()},
    };
}

void OptimizationPanel::update_apply_state() {
    const bool pending = form_values() != saved_values_;
    apply_->setEnabled(pending);
    footer_->setVisible(pending || !status_->text().isEmpty());
}

QList<ChatProviderPanel*> OptimizationPanel::chat_providers() const {
    return {gguf_, api_, weights_};
}

void OptimizationPanel::reload_from_config(bool discard_edits) {
    const auto tbl = cfg_.snapshot();
    if (reload_mcp_) reload_mcp_({});
    gguf_->reload_from_config();
    api_->reload_from_config();
    weights_->reload_from_config();
    const auto motion = AnimationSettings::from_config(tbl);
    anim_.apply_settings(motion);
    if (!discard_edits && isVisible() && apply_->isEnabled()) return;

    loading_ = true;
    status_->clear();
    const auto* interval = config::get_by_dotted_key(tbl, "ui.optimization.telemetry_poll_ms");
    poll_ms_->setValue(interval && interval->is_int() ? static_cast<int>(std::get<int64_t>(interval->data)) : 1200);

    const auto theme = ThemeTokens::from_config(tbl);
    theme_box_->setCurrentIndex(qMax(0, theme_box_->findData(theme.name)));
    const auto density = config::get_by_dotted_key(tbl, "ui.appearance.density");
    const int density_index = density && density->is_string()
        ? density_box_->findData(QString::fromStdString(std::get<std::string>(density->data))) : -1;
    density_box_->setCurrentIndex(density_index < 0 ? 1 : density_index);
    select_font(font_family_, theme.font_family);
    select_font(mono_family_, theme.mono_font_family);
    font_pt_->setValue(theme.base_font_pt);
    spacing_px_->setValue(theme.spacing_unit_px);
    reduce_motion_->setChecked(motion.reduced_motion);
    const auto* git = config::get_by_dotted_key(tbl, "mcp.servers.git.enabled");
    git_enabled_->setChecked(git && git->is_bool() && std::get<bool>(git->data));
    saved_values_ = form_values();
    loading_ = false;
    update_apply_state();
    filter_preferences();
}

} // namespace aidu::ui
