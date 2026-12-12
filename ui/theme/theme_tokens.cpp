#include "ui/theme/theme_tokens.hpp"

namespace aidu::ui {

ThemeTokens ThemeTokens::from_config(const config::TomlTable& cfg) {
    ThemeTokens t;
    if (const auto* v = config::get_by_dotted_key(cfg, "ui.appearance.theme"); v && v->is_string()) {
        t.name = QString::fromStdString(std::get<std::string>(v->data));
        if (t.name == "graphite_light") {
            t.bg_canvas = QColor("#F3F5F8");
            t.bg_surface = QColor("#FFFFFF");
            t.bg_elevated = QColor("#E9EEF5");
            t.bg_hover = QColor("#DCE4F0");
            t.border_hairline = QColor("#CFD7E3");
            t.text_primary = QColor("#151922");
            t.text_muted = QColor("#535D70");
            t.accent = QColor("#C97A16");
            t.accent_text = QColor("#FFFFFF");
            t.cyan = QColor("#0284C7");
            t.success = QColor("#059669");
            t.danger = QColor("#DC2626");
        }
    }
    if (const auto* v = config::get_by_dotted_key(cfg, "ui.appearance.spacing_unit_px"); v && v->is_int()) {
        t.spacing_unit_px = static_cast<int>(std::get<int64_t>(v->data));
    }
    if (const auto* v = config::get_by_dotted_key(cfg, "ui.appearance.base_font_pt"); v && v->is_int()) {
        t.base_font_pt = static_cast<int>(std::get<int64_t>(v->data));
    }
    if (const auto* v = config::get_by_dotted_key(cfg, "ui.appearance.font_family"); v && v->is_string()) {
        t.font_family = QString::fromStdString(std::get<std::string>(v->data));
    }
    if (const auto* v = config::get_by_dotted_key(cfg, "ui.appearance.mono_font_family"); v && v->is_string()) {
        t.mono_font_family = QString::fromStdString(std::get<std::string>(v->data));
    }
    if (const auto* v = config::get_by_dotted_key(cfg, "ui.appearance.density"); v && v->is_string()) {
        const auto& d = std::get<std::string>(v->data);
        t.density_scale = (d == "compact") ? 0.88 : (d == "spacious" ? 1.2 : 1.0);
    }
    return t;
}

QString ThemeTokens::to_stylesheet() const {
    const int pv = qMax(4, step(1) / 2 + 2);
    const int ph = qMax(8, step(2) - 2);
    return QString(
        "QWidget { background-color: %1; color: %2; font-family: '%3', 'Segoe UI'; font-size: %4pt; }"
        "QMainWindow, QDialog { background-color: %1; }"
        "QWidget#WorkspaceSettings QLabel { background: transparent; }"
        "QWidget#WorkspaceSettings QLabel#PreferenceSection { font-size: 17pt; font-weight: 600; padding-bottom: 12px; }"
        "QWidget#WorkspaceSettings QLabel#PreferenceComingSoon { color: %8; }"
        "QListWidget#GgufProfiles { background-color: %5; border: 1px solid %7; border-radius: 6px; }"
        "QListWidget#GgufProfiles::item { padding: 6px 8px; }"
        "QListWidget#GgufProfiles::item:selected { background-color: %17; color: %2; }"
        "QToolButton#GgufActions { padding: 4px 8px; border: 1px solid %7; border-radius: 6px; background: %5; }"
        "QToolButton#GgufActions:hover { background: %6; }"
        "QToolButton#GgufActions::menu-indicator { image: none; }"
        "QWidget#GgufSettings QPushButton:disabled { color: %8; }"
        "QWidget#PreferencesNavigation, QWidget#ModelSubsections, QWidget#IntegrationSubsections { background-color: %5; }"
        "QLabel#PreferencesTitle { font-size: 13pt; font-weight: 600; }"
        "QLineEdit#PreferencesSearch { border-radius: 7px; }"
        "QDialog#WorkspaceCommandMenu { background-color: %5; }"
        "QTreeWidget#WorkspaceCommandResults { background: transparent; border: none; outline: none; }"
        "QTreeWidget#WorkspaceCommandResults::item { padding: 5px 8px; border: 1px solid transparent; border-radius: 6px; }"
        "QTreeWidget#WorkspaceCommandResults::item:selected { background-color: %17; color: %2; }"
        "QPushButton#PreferencesSectionLink, QPushButton#PreferencesModelLink { text-align: left; border-color: transparent; background: transparent; color: %8; padding-left: 10px; }"
        "QPushButton#PreferencesSectionLink:hover, QPushButton#PreferencesModelLink:hover { color: %2; }"
        "QPushButton#PreferencesSectionLink:checked, QPushButton#PreferencesModelLink:checked { font-weight: 600; color: %2; background: %17; }"
        "QLabel#PreferencesEmpty { color: %8; }"
        "QFrame#PreferenceDivider { background-color: %7; border: none; }"
        "QWidget#WorkspaceSettings QPushButton#ApplyPreferences { background-color: %9; color: %10; border-color: %9; font-weight: 600; }"
        "QWidget#WorkspaceSettings QPushButton#ApplyPreferences:enabled:hover { border-color: %2; }"
        "QWidget#WorkspaceSettings QPushButton#ApplyPreferences:disabled { background-color: %5; color: %8; border-color: %7; }"
        "QWidget#WorkspaceSettings QComboBox::down-arrow, QWidget#WorkspaceSettings QSpinBox::up-arrow, QWidget#WorkspaceSettings QSpinBox::down-arrow { image: none; }"
        "QWidget#WorkspaceSettings QComboBox, QWidget#WorkspaceSettings QSpinBox { background-color: %5; }"
        "QWidget#WorkspaceSettings QCheckBox::indicator { width: 14px; height: 14px; border: 1px solid %8; border-radius: 4px; background-color: %5; }"
        "QWidget#WorkspaceSettings QCheckBox:focus::indicator { border-color: %2; }"
        "QWidget#WorkspaceSettings QCheckBox::indicator:checked { background-color: %9; border-color: %9; }"
        "QToolTip { background-color: %6; color: %2; border: 1px solid %7; padding: 4px 8px; border-radius: 4px; }"
        "QFrame#NavRail { background-color: %5; border-right: 1px solid %7; }"
        "QFrame#Sidebar { background-color: %5; border-right: 1px solid %7; }"
        "QFrame#SidebarHeader[docked='true'] { background-color: %5; border-right: 1px solid %7; }"
        "QFrame#SidebarBackdrop, QFrame#WorkspaceTransitionShade { background-color: transparent; }"
        "QSplitter#WorkspaceShell::handle { background-color: %1; }"
        "QSplitter#WorkspaceShell::handle:hover { background-color: %8; }"
        "QFrame#TopBar, QWidget#ConversationHeader { background-color: %1; }"
        "QFrame#TopBar { border-bottom: 1px solid %7; }"
        "QLabel#ConversationHeading { background: transparent; font-weight: 600; }"
        "QFrame#DrawerPane { background-color: %1; border: none; }"
        "QSplitter#WorkspaceContentSplit::handle { background-color: %7; }"
        "QSplitter#WorkspaceContentSplit::handle:hover { background-color: %8; }"
        "QFrame#WorkspaceDockBar { background-color: %1; border-bottom: 1px solid %7; }"
        "QFrame#WorkspaceDockBar[inlineHeader='true'] { border: none; border-left: 1px solid %7; }"
        "QTabBar#WorkspaceDockTabs::tab { background: transparent; color: %8; border-radius: 6px; padding: 5px 9px; margin-right: 3px; }"
        "QTabBar#WorkspaceDockTabs::tab:selected { background-color: %17; color: %2; }"
        "QTabBar#WorkspaceDockTabs::tab:hover:!selected { background-color: %5; color: %2; }"
        "QToolButton#WorkspaceDockTabClose { color: %8; border: none; border-radius: 4px; background: transparent; }"
        "QToolButton#WorkspaceDockTabClose:hover, QToolButton#WorkspaceDockTabClose:focus { color: %2; background-color: %6; }"
        "QLineEdit#WorkspaceDockSearch { background-color: %6; border: 1px solid %7; border-radius: 9px; padding: 8px 10px; }"
        "QLineEdit#WorkspaceDockSearch:focus { border-color: %9; }"
        "QFrame#WorkspaceDockActions { background: %5; border: 1px solid %7; border-radius: 9px; }"
        "QPushButton#WorkspaceDockTool { background: transparent; border: 1px solid transparent; border-radius: 6px; text-align: left; padding: 5px 10px; }"
        "QPushButton#WorkspaceDockTool:hover { background: %17; }"
        "QPushButton#WorkspaceDockTool:focus { background: %17; border-color: %9; }"
        "QFrame#Card, QFrame#Surface, QFrame#ModalCard { background-color: %5; border: 1px solid %7; border-radius: 8px; }"
        "QFrame#ComposerCard { background-color: %6; border: 1px solid %7; border-radius: 18px; }"
        "QFrame#ComposerCard[editing='true'] { border-color: %8; }"
        "QFrame#ComposerCard[fileHover='true'] { border-color: %9; }"
        "QFrame#StatusStrip { background-color: %6; border: 1px solid %7; border-radius: 6px; }"
        "QFrame#AlertBanner { background-color: rgba(229,154,60,0.12); border: 1px solid %9; border-radius: 6px; }"
        "QFrame#AlertBanner QLabel { background: transparent; }"
        "QFrame#MsgUser { background-color: %6; border: 1px solid %7; border-radius: 8px; }"
        "QFrame#MsgAi { background-color: %5; border: 1px solid %7; border-radius: 8px; }"
        "QFrame#PopupCard { background-color: %5; border: 1px solid %9; border-radius: 10px; }"
        "QLabel#Muted { color: %8; background: transparent; }"
        "QLabel#CardTitle { font-weight: 600; font-size: 11pt; background: transparent; }"
        "QLabel#MonoLabel { font-family: '%14', Consolas; background: transparent; }"
        "QLabel#PillOk, QLabel#PillWarn, QLabel#PillDanger, QLabel#PillAccent, QLabel#PillMuted, QLabel#PillCyan { "
        "  border-radius: 10px; padding: 2px 8px; font-size: 8.5pt; font-weight: 600; font-family: '%14', Consolas; }"
        "QLabel#PillOk { background-color: rgba(52,211,153,0.14); color: %12; border: 1px solid rgba(52,211,153,0.45); }"
        "QLabel#PillWarn { background-color: rgba(229,154,60,0.16); color: %9; border: 1px solid rgba(229,154,60,0.45); }"
        "QLabel#PillDanger { background-color: rgba(244,91,105,0.16); color: %13; border: 1px solid rgba(244,91,105,0.45); }"
        "QLabel#PillAccent { background-color: rgba(229,154,60,0.16); color: %9; border: 1px solid %9; }"
        "QLabel#PillCyan { background-color: rgba(56,189,248,0.14); color: %11; border: 1px solid rgba(56,189,248,0.45); }"
        "QLabel#PillMuted { background-color: %6; color: %8; border: 1px solid %7; }"
        "QPushButton { background-color: %6; color: %2; border: 1px solid %7; border-radius: 6px; padding: %15px %16px; font-weight: 500; }"
        "QPushButton:hover { background-color: %17; border-color: %9; }"
        "QPushButton:disabled { opacity: 0.45; }"
        "QPushButton#Accent { background-color: %9; color: %10; border: 1px solid %9; font-weight: 700; }"
        "QPushButton#Accent:hover { background-color: #F0AA4E; }"
        "QPushButton#DangerBtn { background-color: %13; color: #FFFFFF; border: 1px solid %13; font-weight: 700; }"
        "QPushButton#GhostBtn { background-color: transparent; border: 1px solid transparent; padding: 4px 8px; }"
        "QPushButton#GhostBtn:hover { background-color: %6; border-color: %7; }"
        "QPushButton[toolbarAction='true'] { color: %8; background: transparent; border: 1px solid transparent; padding: 2px 5px; }"
        "QPushButton[toolbarAction='true']:hover { color: %2; background: %17; }"
        "QPushButton[toolbarAction='true']:checked { background: %17; border-color: %7; }"
        "QPushButton[toolbarAction='true']:focus { border-color: %9; }"
        "QScrollArea#ComposerFileReferences { background: transparent; border: none; }"
        "QWidget#ComposerFileViewport, QWidget#ComposerFileContent { background: transparent; }"
        "QFrame#ComposerFileChip { background: %5; border: 1px solid %7; border-radius: 6px; }"
        "QPushButton#ComposerFileReference, QToolButton#ComposerRemoveFileReference { background: transparent; border: 1px solid transparent; border-radius: 4px; }"
        "QPushButton#ComposerFileReference { padding: 2px 5px; }"
        "QPushButton#ComposerFileReference:hover, QToolButton#ComposerRemoveFileReference:hover { background: %17; }"
        "QPushButton#ComposerFileReference:focus, QToolButton#ComposerRemoveFileReference:focus { border-color: %9; }"
        "QPushButton#WorkspaceMenu { font-size: 16pt; padding: 0px; }"
        "QPushButton#WorkspaceMenu::menu-indicator, QPushButton#ConversationAudio::menu-indicator, "
        "QPushButton#TerminalMenu::menu-indicator { image: none; width: 0px; }"
        "QPlainTextEdit#TerminalOutput, QLineEdit#TerminalInput { font-family: '%14', Consolas; }"
        "QPlainTextEdit#TerminalOutput { background: transparent; border: none; }"
        "QLabel#TerminalHeading { font-weight: 600; background: transparent; }"
        "QLineEdit#TerminalInput { background: transparent; border: none; border-bottom: 1px solid transparent; padding: 3px 1px; }"
        "QLineEdit#TerminalInput:focus { border-bottom-color: %7; }"
        "QPushButton#ConversationSend { color: %10; background: %9; border: 1px solid %9; border-radius: 12px; padding: 0px; }"
        "QPushButton#ConversationSend:hover { border-color: %2; }"
        "QPushButton#ConversationSend:focus { border-color: %2; }"
        "QPushButton#ConversationSend[stopping='true'] { color: white; background: %13; border-color: %13; }"
        "QPushButton#ConversationSend:disabled { background: %7; border-color: %7; }"
        "QPushButton#ConversationLatest { background-color: %6; border: 1px solid %7; border-radius: 16px; padding: 0px; }"
        "QPushButton#ConversationLatest:hover, QPushButton#ConversationLatest:focus { border-color: %8; }"
        "QPushButton#NewConversation, QPushButton#SidebarSettings { text-align: left; padding-left: 10px; border-color: transparent; background: transparent; }"
        "QPushButton#NewConversation:hover, QPushButton#SidebarSettings:hover { background: %6; }"
        "QPushButton#NewConversation:focus, QPushButton#SidebarSettings:focus { border-color: %9; }"
        "QPushButton#RailBtn { background-color: transparent; border: 1px solid transparent; border-radius: 8px; padding: 8px; }"
        "QPushButton#RailBtn:hover { background-color: %6; }"
        "QPushButton#RailBtn:checked { background-color: rgba(229,154,60,0.16); border: 1px solid %9; }"
        "QPushButton#SegBtn { background-color: %5; color: %8; border: 1px solid %7; border-radius: 6px; padding: 5px 14px; }"
        "QPushButton#SegBtn:checked { background-color: %9; color: %10; border: 1px solid %9; font-weight: 700; }"
        "QPushButton#PillBtn { background-color: %6; color: %2; border: 1px solid %7; border-radius: 14px; padding: 4px 10px; font-size: 9pt; }"
        "QPushButton#PillBtn:hover { border-color: %9; }"
        "QLineEdit, QPlainTextEdit, QTextBrowser, QComboBox, QSpinBox, QDoubleSpinBox { "
        "  background-color: %1; color: %2; border: 1px solid %7; border-radius: 6px; padding: 5px 8px; }"
        "QLineEdit:focus, QPlainTextEdit:focus, QComboBox:focus, QSpinBox:focus, QDoubleSpinBox:focus { border-color: %9; }"
        "QPlainTextEdit#ComposerInput { background-color: transparent; border: none; padding: 4px 2px; }"
        "QTextBrowser#ConversationTranscript { background: transparent; border: none; padding: 0; }"
        "QLabel#PromptPreview { background: %6; border: 1px solid %7; border-radius: 10px; padding: 10px; color: %2; }"
        "QToolButton#ChatContext { background: transparent; color: %8; border: none; padding: 3px; border-radius: 6px; }"
        "QToolButton#ChatContext:hover { background: %6; color: %2; }"
        "QLineEdit#projectInspectorPath[readOnly='true'] { background-color: transparent; border-color: transparent; font-weight: 600; padding-left: 2px; }"
        "QLabel#projectInspectorStatus { background-color: transparent; color: %8; }"
        "QFrame#ProjectReviewBar { background-color: %5; border-bottom: 1px solid %7; }"
        "QTreeWidget#projectChanges { background-color: transparent; border: none; border-bottom: 1px solid %7; outline: none; }"
        "QTreeWidget#projectChanges::item { padding: 3px 5px; }"
        "QTreeWidget#projectChanges::item:hover { background-color: %5; }"
        "QTreeWidget#projectChanges::item:selected { background-color: %17; color: %2; }"
        "QTabWidget#projectInspectorTabs::pane { border: none; border-top: 1px solid %7; }"
        "QTabWidget#projectInspectorTabs QTabBar::tab { color: %8; background: transparent; margin: 1px 2px 3px; padding: 4px 10px; border-radius: 5px; }"
        "QTabWidget#projectInspectorTabs QTabBar::tab:selected { color: %2; background-color: %17; }"
        "QTabWidget#projectInspectorTabs QTabBar::tab:hover { color: %2; background: %5; }"
        "QPlainTextEdit#projectInspectorDiff, QPlainTextEdit#projectInspectorFile { font-family: '%14', 'Consolas', monospace; background-color: %1; border: none; padding: 7px 7px 5px; }"
        "QSpinBox::up-button, QSpinBox::down-button, QDoubleSpinBox::up-button, QDoubleSpinBox::down-button { "
        "  width: 18px; background: %6; border-left: 1px solid %7; }"
        "QComboBox::drop-down { border: none; width: 20px; }"
        "QComboBox#projectReviewScope { background: transparent; border-color: transparent; padding: 4px 6px; }"
        "QComboBox#projectReviewScope:hover, QComboBox#projectReviewScope:focus { background-color: %17; }"
        "QComboBox#projectReviewScope::down-arrow { image: none; }"
        "QListWidget { background-color: transparent; border: none; outline: none; }"
        "QListWidget::item { padding: 6px 8px; border-radius: 6px; margin: 1px 0px; }"
        "QListWidget::item:hover { background-color: %6; }"
        "QListWidget::item:selected { background-color: rgba(229,154,60,0.18); color: %2; border: 1px solid rgba(229,154,60,0.45); }"
        "QLabel#ProjectSectionLabel { background: transparent; color: %8; font-size: 9pt; font-weight: 600; padding-left: 5px; }"
        "QTreeWidget#ProjectChats { background-color: transparent; border: none; outline: none; alternate-background-color: %17; selection-background-color: transparent; }"
        "QTreeWidget#ProjectChats::item { padding: 3px 7px; min-height: 21px; margin: 1px 3px 1px 0; border: 1px solid transparent; border-radius: 6px; }"
        "QTreeWidget#ProjectChats::item:has-children { color: %8; }"
        "QTreeWidget#ProjectChats::item:hover { background-color: %6; }"
        "QTreeWidget#ProjectChats::item:selected { background: transparent; color: %2; }"
        "QTableWidget { background-color: %5; alternate-background-color: %6; gridline-color: %7; border: 1px solid %7; border-radius: 6px; outline: none; }"
        "QTableWidget::item { padding: 4px 8px; }"
        "QTableWidget::item:selected { background-color: rgba(229,154,60,0.22); color: %2; }"
        "QHeaderView::section { background-color: %6; color: %8; border: none; border-bottom: 1px solid %7; border-right: 1px solid %7; padding: 6px 8px; font-weight: 600; font-size: 8.5pt; }"
        "QSplitter::handle { background-color: %7; }"
        "QProgressBar { background-color: %6; border: 1px solid %7; border-radius: 4px; }"
        "QProgressBar::chunk { background-color: %9; border-radius: 3px; }"
        "QScrollArea { border: none; background: transparent; }"
        "QScrollBar:vertical { background: transparent; width: 8px; margin: 2px; }"
        "QScrollBar::handle:vertical { background: %7; border-radius: 4px; min-height: 24px; }"
        "QScrollBar::handle:vertical:hover { background: %8; }"
        "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0px; }"
        "QScrollBar:horizontal { background: transparent; height: 8px; margin: 2px; }"
        "QScrollBar::handle:horizontal { background: %7; border-radius: 4px; min-width: 24px; }"
        "QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width: 0px; }"
    )
        .arg(bg_canvas.name())        // %1
        .arg(text_primary.name())     // %2
        .arg(font_family)             // %3
        .arg(base_font_pt)            // %4
        .arg(bg_surface.name())       // %5
        .arg(bg_elevated.name())      // %6
        .arg(border_hairline.name())  // %7
        .arg(text_muted.name())       // %8
        .arg(accent.name())           // %9
        .arg(accent_text.name())      // %10
        .arg(cyan.name())             // %11
        .arg(success.name())          // %12
        .arg(danger.name())           // %13
        .arg(mono_font_family)        // %14
        .arg(pv)                      // %15
        .arg(ph)                      // %16
        .arg(bg_hover.name());        // %17
}

} // namespace aidu::ui
