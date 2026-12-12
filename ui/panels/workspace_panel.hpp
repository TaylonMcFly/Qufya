#pragma once
#include <QCache>

#include <QCache>
#include <QElapsedTimer>
#include <QHash>
#include <QList>
#include <QPointer>
#include <QTemporaryFile>
#include <memory>
#include <optional>

#include "core/config_sync/config_sync.hpp"
#include "ui/ipc/ui_ipc_client.hpp"
#include "ui/widgets/model_picker_popup.hpp"
#include "ui/panels/project_inspector.hpp"

#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTextBrowser>
#include <QTreeWidget>
#include <QSplitter>
#include <QTimer>
#include <QWidget>
#include <vector>

class QAction;
class QDialog;
class QHBoxLayout;
class QImage;
class QLineEdit;
class QScrollArea;
class QStackedWidget;
class QTabBar;
class QToolButton;
class QVBoxLayout;

namespace aidu::ui {

class VoiceAudio;
class ChatProviderPanel;
class ConversationTranscript;
class ConversationFindBar;
struct ThemeTokens;

struct ChatTurn {
    QString role; // "user" | "ai" | "error" | "vram"
    QString model;
    QString text;
    QString meta;
    QString task_id;
    QJsonArray changed_files;
    QHash<QString, DiffStat> diff_stats;
    QString test_summary{};
    QJsonObject usage{};
    QJsonArray attachments{};
};

class WorkspacePanel final : public QWidget {
    Q_OBJECT
public:
    WorkspacePanel(config::ConfigSync& cfg, UiIpcClient& ipc, QWidget* parent = nullptr,
                   const QString& workspace_root = {});

    void append_stream_line(const QString& tag, const QString& text);
    void append_turn(const QString& role, const QString& model, const QString& text, const QString& meta = {});
    void set_interim_status(const QString& text);
    void set_draft_text(const QString& text);
    void attach_terminal_output(const QString& text);
    QJsonObject composer_drafts(const QString& thread_id) const;
    void restore_composer_drafts(const QString& thread_id, const QJsonObject& drafts);
    QJsonObject saved_reading_position(const QString& thread_id) const;
    void load_reading_position(const QString& thread_id, const QJsonObject& position);
    QJsonObject saved_task_reviews(const QString& thread_id) const;
    void load_task_reviews(const QString& thread_id, const QJsonObject& reviews);
    QJsonObject saved_file_previews(const QString& thread_id) const;
    void load_file_previews(const QString& thread_id, const QJsonObject& previews);
    QJsonObject split_layout() const;
    void restore_split_layout(const QJsonObject& layout);
    void request_voice_draft(const QString& wav_path);
    void request_recorded_voice(std::shared_ptr<QTemporaryFile> recording);
    void set_active_project_cwd(const QString& path);
    void set_thread_context(const QString& thread_id, const QString& project_root);
    QString current_thread_id() const { return thread_id_; }
    void set_handoff_pending(const QString& thread_id, bool pending);
    bool is_streaming_thread(const QString& thread_id) const;
    void reload_from_config();
    void set_thread_title(const QString& title);
    void load_thread(const QString& title, const QJsonArray& turns, const QJsonArray& tasks = {});
    QJsonArray export_turns() const;
    void clear_for_new_thread(const QString& title);
    void focus_new_chat();
    void focus_find_in_chat();
    QString current_project_folder() const { return project_cwd_; }
    bool has_project_context() const { return !thread_id_.isEmpty() && !project_cwd_.isEmpty(); }
    void focus_project_search();
    bool is_file_browser_open() const;
    void toggle_file_browser();
    void move_to_chat_match(bool next);
    void attach_terminal(QWidget* panel, QAction* action);
    void attach_conversation_alert(QWidget* alert);
    void attach_chat_providers(const QList<ChatProviderPanel*>& panels);
    void restore_profile_thread(const QString& profile_id);
    void restore_coding_profile(const QString& profile_id);
    void set_runtime_online(bool online);
    bool uses_profile() const { return !chat_profile_id_.isEmpty(); }
    bool uses_project_tools() const;
    bool uses_gguf() const { return uses_profile() && !chat_profile_id_.contains(':'); }
    void show_terminal(bool visible);

    void open_model_picker();
    void close_model_picker();
    bool is_model_picker_open() const;
    ModelPickerPopup* model_picker() const { return picker_; }

    QWidget* conversation_header() const { return conversation_header_; }
    QPushButton* files_button() const { return files_button_; }
    QPushButton* dock_button() const { return dock_button_; }
    void set_dock_header_layout(QHBoxLayout* layout);
    QAction* activity_action() const { return activity_action_; }
    void show_working_changes();
    QString transcript_text() const;

signals:
    void terminal_inspection(const QString& action);
    void terminal_tool_event(const QString& thread, const QString& event);
    void prompt_submitted(const QString& prompt);
    void active_request_changed(const QString& thread_id);
    void composer_draft_changed();
    void file_preview_changed();
    void split_layout_changed();
    void dock_view_changed(QWidget* visible_area);
    void thread_updated();
    void background_thread_updated(const QString& thread_id, const QJsonArray& turns);
    void profile_thread_started(const QString& thread_id, const QString& profile_id);
    void coding_profile_changed(const QString& thread_id, const QString& profile_id);
    void chat_branch_requested(const QString& thread_id, const QString& profile_id, int turn_count, const QString& draft);
    void model_route_changed();

protected:
    void resizeEvent(QResizeEvent* ev) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    void changeEvent(QEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    struct FormattedReply {
        QString html;
        QHash<QString, QString> code_blocks;
    };

    struct ReadingPosition {
        int scroll_value;
        int viewport_width;
        int cursor_position;
        int cursor_y;
    };

    struct BackgroundStream {
        std::vector<ChatTurn> turns;
        int reply_index;
    };

    void render_transcript(bool preserve_scroll = false);
    bool has_streamed_reply() const;
    void render_streamed_reply(const ThemeTokens& theme);
    void remember_reading_position();
    std::optional<ReadingPosition> current_reading_position() const;
    void restore_transcript_position();
    FormattedReply render_reply(const QString& text, const ThemeTokens& theme, const QString& link_color,
                                bool cache = true);
    void update_thread_heading();
    void position_picker();
    void update_composer_height();
    void update_composer_actions();
    void open_composer_menu();
    void set_enabled_tools(const QStringList& tools);
    void choose_project_files();
    void choose_attachments();
    bool accepts_attachments() const;
    bool accepts_images() const;
    bool accepts_media() const;
    qsizetype prompt_limit() const;
    QHash<QString, QJsonObject> upload_files_;
    mutable QCache<QString, QByteArray> media_cache_{48 * 1024 * 1024};
    bool accepts_system_message() const;
    bool supports_project_tools() const;
    bool tools_available() const;
    void add_composer_files(const QStringList& files);
    void add_attachment_files(const QStringList& files);
    void add_composer_image(const QImage& image, const QString& name = {});
    void preview_attachment(const QJsonObject& attachment);
    void edit_system_message();
    QString attachments_blocker() const;
    QJsonArray coding_history() const;
    void add_project_references(const QStringList& files);
    void update_composer_files();
    void update_send_available();
    void refresh_send_button();
    void submit_current_prompt();
    QJsonArray profile_messages(const QString& prompt) const;
    void refresh_model_picker();
    void finish_profile_chat(const QString& model, const QJsonObject& usage, const QString& error);
    void append_chat_delta(const QString& model, const QString& text, const QString& task_id = {});
    void refresh_context();
    void measure_context(QJsonArray messages);
    void show_model_info();
    void set_streaming_ui(bool active);
    void set_task_progress(const QString& text);
    void refresh_workspace_notice();
    void cancel_change_preview();
    QString visible_task_progress() const;
    void request_voice(const QString& wav_path, std::shared_ptr<QTemporaryFile> recording = {});
    void stop_voice();
    void set_activity_pagination(bool newer, bool older);
    void build_side_dock(const ThemeTokens& theme);
    ProjectInspector* ensure_file_browser();
    void browse_project_files();
    void open_project_file(const QString& path, int line = 0);
    void position_dock_header();
    int add_dock_tab(const QString& title, QWidget* page);
    void close_dock_page(QWidget* page);
    void insert_diff_reference(const QString& checkout, const QString& path, qint64 line,
                               bool before, const QString& scope);
    void set_side_panel_visible(QWidget* panel, bool visible);
    qreal& side_panel_share();
    void apply_side_panel_split();
    void request_activity();
    void render_activity(const QJsonObject& activity);
    void request_task_events();
    void render_task_events(const QJsonObject& events);
    void select_inline_activity(const QString& task, bool follow = false);
    void request_inline_activity();
    QString inline_activity_html(const ThemeTokens& theme) const;
    QString active_model_label() const;

    config::ConfigSync& cfg_;
    UiIpcClient& ipc_;
    QCache<QString, FormattedReply> reply_html_cache_{300'000};
    QCache<QString, QHash<QString, DiffStat>> task_diff_stats_cache_{2048};
    QHash<QString, QString> displayed_code_blocks_;
    QHash<QString, QString> streamed_code_blocks_;

    QWidget* conversation_header_ = nullptr;
    QLabel* project_context_icon_ = nullptr;
    QLabel* thread_title_lbl_ = nullptr;
    ConversationTranscript* transcript_ = nullptr;
    ConversationFindBar* find_bar_ = nullptr;
    QSplitter* content_splitter_ = nullptr;
    qreal side_panel_width_share_ = 0.62;
    qreal side_panel_height_share_ = 0.4;
    QWidget* side_dock_ = nullptr;
    QWidget* dock_header_ = nullptr;
    QVBoxLayout* dock_layout_ = nullptr;
    QHBoxLayout* dock_header_layout_ = nullptr;
    QStackedWidget* side_panels_ = nullptr;
    QTabBar* dock_tabs_ = nullptr;
    QStackedWidget* dock_workspace_pages_ = nullptr;
    QWidget* dock_launcher_ = nullptr;
    QLineEdit* dock_file_search_ = nullptr;
    ProjectFileSearch* dock_project_search_ = nullptr;
    QList<QWidget*> dock_project_controls_;
    QWidget* terminal_panel_ = nullptr;
    QWidget* activity_panel_ = nullptr;
    QTreeWidget* activity_tree_ = nullptr;
    ProjectInspector* inspector_ = nullptr;
    ProjectInspector* file_browser_ = nullptr;
    QLabel* activity_status_ = nullptr;
    QPushButton* files_button_ = nullptr;
    QPushButton* dock_button_ = nullptr;
    QPushButton* dock_expand_button_ = nullptr;
    QAction* activity_action_ = nullptr;
    QAction* terminal_action_ = nullptr;
    QPushButton* activity_newer_ = nullptr;
    QPushButton* activity_older_ = nullptr;
    QPushButton* activity_back_ = nullptr;
    QTimer* activity_timer_ = nullptr;
    QStringList activity_cursors_{QString()};
    QString activity_next_cursor_;
    quint64 activity_generation_ = 0;
    quint64 activity_request_generation_ = 0;
    quint64 latest_activity_request_ = 0;
    bool activity_inflight_ = false;
    bool activity_dirty_ = false;
    QString event_task_id_;
    QString event_task_project_root_;
    QString inspector_project_root_;
    QList<qint64> event_cursors_{0};
    qint64 event_next_cursor_ = 0;
    quint64 event_generation_ = 0;
    quint64 event_request_generation_ = 0;
    quint64 latest_event_request_ = 0;
    bool event_inflight_ = false;
    bool event_dirty_ = false;
    QString inline_activity_task_;
    QString expanded_changes_task_;
    quint64 change_preview_request_ = 0;
    const QString task_artifact_directory_;
    QString change_preview_path_;
    QJsonObject inline_activity_;
    QList<qint64> inline_activity_cursors_{0};
    quint64 inline_activity_request_ = 0;
    bool inline_activity_dirty_ = false;
    bool follow_inline_activity_ = false;
    QString activity_candidate_task_;
    QLabel* interim_banner_ = nullptr;
    QString workspace_notice_;
    QString task_progress_;
    int expanded_reasoning_ = -1;
    bool attachment_failed_ = false;
    QPlainTextEdit* composer_ = nullptr;
    QScrollArea* composer_file_strip_ = nullptr;
    QHBoxLayout* composer_file_row_ = nullptr;
    QPushButton* composer_add_files_ = nullptr;
    QStringList composer_project_files_;
    QJsonArray composer_attachments_;
    QString system_message_;
    QStringList enabled_tools_;
    bool git_mcp_enabled() const;
    bool desktop_mcp_enabled() const;
    void request_mcp_tool(const QString& tool, bool desktop = false);
    void choose_terminal_inspection();
    void stop_mcp_tool();
    class ProjectMcp* mcp_request_ = nullptr;
    QPointer<ChatProviderPanel> mcp_selector_;
    quint64 mcp_revision_ = 0;
    bool mcp_busy_ = false;
    bool tools_configured_ = false;
    bool runtime_online_ = false;
    QTimer* composer_layout_timer_ = nullptr;
    QPushButton* model_btn_ = nullptr;
    QPushButton* send_btn_ = nullptr;
    ModelPickerPopup* picker_ = nullptr;

    std::vector<ChatTurn> turns_;
    QHash<QString, ReadingPosition> reading_positions_;
    bool restore_reading_position_ = false;
    QString thread_title_ = "New chat";
    QString active_effort_ = "high";
    QString override_model_name_;
    ChatProviderPanel* provider_for(const QString& id) const;
    QList<QPointer<ChatProviderPanel>> providers_;
    QPointer<ChatProviderPanel> selected_provider_;
    QPointer<ChatProviderPanel> running_provider_;
    QString chat_profile_id_;
    QString coding_profile_id_;
    bool profile_thread_ = false;
    bool profile_chat_inflight_ = false;
    QToolButton* context_button_ = nullptr;
    QTimer context_timer_;
    quint64 context_revision_ = 0;
    QJsonArray measured_messages_;
    int measured_tokens_ = -1;
    bool remote_measured_ = false;
    bool submit_when_measured_ = false;
    QString project_cwd_;
    QString thread_id_;
    QString streaming_thread_id_;
    quint64 voice_generation_ = 0;
    bool voice_pending_ = false;
    VoiceAudio* voice_audio_ = nullptr;
    QDialog* voice_draft_review_ = nullptr;
    QHash<quint64, std::shared_ptr<QTemporaryFile>> voice_recordings_;
    QHash<QString, QJsonObject> composer_drafts_;
    QHash<QString, QJsonObject> file_previews_;
    QHash<QString, QJsonObject> task_reviews_;
    bool restoring_draft_ = false;
    QString handoff_thread_id_;
    bool streaming_ = false;
    bool stop_pending_ = false;
    int streaming_turn_ = -1;
    std::optional<BackgroundStream> background_stream_;
    QTimer* stream_render_timer_ = nullptr;
    QElapsedTimer stream_snapshot_;
};

} // namespace aidu::ui
