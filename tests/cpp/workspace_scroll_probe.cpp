#include "core/config_sync/config_sync.hpp"
#include "ui/ipc/ui_ipc_client.hpp"
#include "ui/ipc/chat_stream.hpp"
#include "ui/panels/chat_provider_panel.hpp"
#include "ui/panels/workspace_panel.hpp"
#include "ui/theme/theme_tokens.hpp"

#include <QAbstractTextDocumentLayout>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCommandLineParser>
#include <QDialog>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QEventLoop>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QMouseEvent>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMimeData>
#include <QPixmap>
#include <QScrollBar>
#include <QSlider>
#include <QSplitter>
#include <QStackedWidget>
#include <QTabBar>
#include <QTemporaryDir>
#include <QToolButton>
#include <QTextBlock>
#include <QTextBrowser>
#include <QTextTable>
#include <QTimer>
#include <QUrl>
#include <algorithm>
#include <filesystem>
#include <iostream>

namespace {

class ReadyGgufProfile final : public aidu::ui::ChatProviderPanel {
public:
    explicit ReadyGgufProfile(const QString& id, bool project_only = true) : id_(id), project_only_(project_only) {}
    QList<QPair<QString, QString>> chat_models() const override {
        if (project_only_) return {{id_, id_}};
        return {{id_, id_}, {"api:text-only", "Text-only API"}, {"weights:ranker", "Ranker"}};
    }
    QJsonObject capabilities(const QString& id) const override {
        if (id == "api:text-only") return {{"text", "supported"}};
        if (id == "weights:ranker") return {{"reranking", "supported"}};
        return {{"text", "supported"}, {"vision", "supported"}, {"system", "supported"}, {"structured", "supported"}};
    }
    QString chat_blocker(const QString&) const override { return {}; }
    int chat_context(const QString&) const override { return 4096; }
    QJsonObject model_info(const QString&) const override { return {}; }
    bool cancel_chat() override { return false; }
    void send_chat(const QString& id, const QJsonArray& input, int, ChatDelta delta, ChatCompletion done) override {
        if (project_only_) qFatal("Project task was sent to the direct GGUF chat provider");
        messages = input;
        sent_model = id;
        delta("Direct response", false);
        done({}, {});
    }

    QString sent_model;
    QJsonArray messages;

private:
    QString id_;
    bool project_only_;
};

QMenu* open_composer_options(QPushButton* options) {
    options->click();
    return qobject_cast<QMenu*>(QApplication::activePopupWidget());
}

bool set_project_tools(QPushButton* options, const QStringList& names) {
    for (const auto& name : names) {
        auto* menu = open_composer_options(options);
        if (!menu) return false;
        auto* tools = menu->findChild<QMenu*>("ComposerTools");
        auto* toggle = tools ? tools->findChild<QAction*>(name) : nullptr;
        const bool available = toggle && toggle->isCheckable() && toggle->isEnabled();
        if (available && !toggle->isChecked()) toggle->trigger();
        menu->close();
        if (!available) return false;
    }
    return true;
}

int project_task_smoke(QApplication& app) {
    QCommandLineParser parser;
    const auto help = parser.addHelpOption();
    parser.addOptions({{"project-task-smoke", "Run the project task UI probe."},
                       {"prompt", "Project task to send. Omit to read a saved session.", "text"},
                       {"allow-write", "Approve project edits for this request."},
                       {"allow-test", "Approve project tests for this request."},
                       {"resume", "Load the existing session before sending a prompt."},
                       {"stop", "Click Stop on task_started and wait for the runtime acknowledgement."},
                       {"expect", "Require the rendered transcript to contain this text. Repeatable.", "text"},
                       {"screenshot", "Save the rendered window after loading the session.", "path"}});
    parser.addPositionalArgument("config", "Temporary configuration used by the running orchestrator.");
    parser.addPositionalArgument("project", "Path to the temporary project.");
    parser.addPositionalArgument("thread", "Shared session ID.");
    parser.addPositionalArgument("profile", "Configured GGUF profile ID.");
    if (!parser.parse(app.arguments())) {
        std::cerr << parser.errorText().toStdString() << '\n';
        return 2;
    }
    const auto args = parser.positionalArguments();
    if (parser.isSet(help) || args.size() != 4) {
        std::cout << parser.helpText().toStdString();
        return parser.isSet(help) ? 0 : 2;
    }
    if (args[3].contains(':')) return 2;
    const QString thread = args[2];
    const QString profile = args[3];
    const QString project = QDir(args[1]).canonicalPath();
    const QString prompt = parser.value("prompt");
    const bool stop = parser.isSet("stop");
    if (project.isEmpty() || thread.isEmpty() || profile.isEmpty() || (stop && prompt.isEmpty())) return 2;

    aidu::config::ConfigSync cfg{std::filesystem::path(args[0].toStdString())};
    std::string error;
    if (!cfg.load(error)) { std::cerr << error << '\n'; return 3; }
    app.setStyleSheet(aidu::ui::ThemeTokens::from_config(cfg.snapshot()).to_stylesheet());
    aidu::ui::UiIpcClient ipc(cfg);
    ReadyGgufProfile model(profile);
    aidu::ui::WorkspacePanel panel(cfg, ipc, nullptr, QFileInfo(args[0]).absolutePath());
    panel.attach_chat_providers({&model});
    panel.set_thread_context(thread, project);
    panel.set_runtime_online(true);
    panel.resize(1080, 760);
    panel.show();

    auto* send = panel.findChild<QPushButton*>("ConversationSend");
    auto* choices = panel.findChild<QListWidget*>("ChatModelChoices");
    auto* options = panel.findChild<QPushButton*>("ComposerAddFiles");
    if (!send || !choices || !options) return 4;
    bool requested = false;
    bool cancel_confirmed = false;
    bool click_stop_pending = false;
    auto submit = [&]() {
        panel.open_model_picker();
        for (int index = 0; index < choices->count(); ++index) {
            auto* item = choices->item(index);
            if (item->data(Qt::UserRole).toString() == profile) {
                choices->itemClicked(item);
                if (!set_project_tools(options, {"list_files", "search_text", "read_file", "create_file", "edit_file", "run_tests"}) ||
                    options->text() != "6") { app.exit(4); return; }
                panel.set_draft_text(prompt);
                QTimer::singleShot(0, &panel, [&] {
                    auto* dialog = panel.findChild<QDialog*>("ProjectTaskPermissions");
                    if (!dialog) { app.exit(5); return; }
                    auto* write = dialog->findChild<QCheckBox*>("ProjectTaskAllowWrite");
                    auto* test = dialog->findChild<QCheckBox*>("ProjectTaskAllowTest");
                    if (!write || !test || write->isChecked() || test->isChecked()) {
                        dialog->reject();
                        app.exit(5);
                        return;
                    }
                    write->setChecked(parser.isSet("allow-write"));
                    test->setChecked(parser.isSet("allow-test"));
                    dialog->accept();
                });
                send->click();
                requested = panel.is_streaming_thread(thread);
                if (!requested) app.exit(6);
                return;
            }
        }
        app.exit(4);
    };
    QObject::connect(&ipc, &aidu::ui::UiIpcClient::chat_chunk_received, &panel,
                     [&](const QString& kind, const QString&, const QString& text, bool final, int, const QString&,
                         const QString& source_thread, const QString&) {
        if (source_thread != thread) return;
        std::cout << kind.toStdString() << ' ' << text.left(180).toStdString() << std::endl;
        if (stop && kind == "task_started" && !click_stop_pending) {
            click_stop_pending = true;
            if (send->accessibleName() != "Stop") { app.exit(7); return; }
            send->click();
        }
        if (final) {
            if (kind == "error" || stop) { app.exit(7); return; }
            ipc.load_thread(thread);
        }
    });
    QObject::connect(&ipc, &aidu::ui::UiIpcClient::chat_stop_finished, &panel,
                     [&](const QString& source_thread, bool terminal_received) {
        if (source_thread != thread) return;
        if (!terminal_received) { app.exit(7); return; }
        cancel_confirmed = true;
        std::cout << "Stop acknowledged" << std::endl;
        ipc.load_thread(thread);
    });
    QObject::connect(&ipc, &aidu::ui::UiIpcClient::thread_loaded, &panel,
                     [&](const QString& source_thread, const QJsonObject& saved) {
        if (source_thread != thread) return;
        if (QDir(saved.value("project_root").toString()).canonicalPath() != project) { app.exit(8); return; }
        panel.restore_coding_profile(saved.value("model_profile_id").toString());
        panel.load_thread(saved.value("title").toString(), saved.value("turns").toArray(), saved.value("tasks").toArray());
        if (!prompt.isEmpty() && !requested) { QTimer::singleShot(0, &panel, submit); return; }
        const QString transcript = panel.transcript_text();
        std::cout << transcript.toStdString() << std::endl;
        for (const auto& expected : parser.values("expect")) {
            if (!transcript.contains(expected)) {
                std::cerr << "Missing transcript text: " << expected.toStdString() << '\n';
                app.exit(9);
                return;
            }
        }
        if (parser.isSet("screenshot") && !panel.grab().save(parser.value("screenshot"))) { app.exit(10); return; }
        app.exit(!stop || cancel_confirmed ? 0 : 7);
    });
    QTimer::singleShot(0, &panel, [&] {
        if (parser.isSet("resume") || prompt.isEmpty()) ipc.load_thread(thread);
        else submit();
    });
    QTimer::singleShot(120000, &panel, [&] {
        ipc.cancel_chat();
        std::cerr << "Timed out waiting for the project runtime" << std::endl;
        app.exit(11);
    });
    return app.exec();
}

} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    if (app.arguments().contains("--project-task-smoke")) return project_task_smoke(app);
    if (argc != 2 && argc != 3) return 2;
    QTemporaryDir temp;
    if (!temp.isValid()) return 2;
    const QString config_path = temp.path() + "/config.toml";
    if (!QFile::copy(QString::fromLocal8Bit(argv[1]), config_path)) return 2;
    aidu::config::ConfigSync cfg{std::filesystem::path(config_path.toStdString())};
    std::string error;
    if (!cfg.load(error)) return 3;
    auto config = cfg.snapshot();
    const std::string endpoint_key = "paths." + aidu::config::ConfigSync::active_os_key() + ".ipc_orchestrator";
#ifdef _WIN32
    const std::string endpoint = "\\\\.\\pipe\\aidu-scroll-probe-" + std::to_string(QCoreApplication::applicationPid());
#else
    const std::string endpoint = (temp.path() + "/absent.sock").toStdString();
#endif
    aidu::config::set_by_dotted_key(config, endpoint_key, aidu::config::TomlValue(endpoint));
    if (!cfg.save_atomic(config, error)) return 3;
    app.setStyleSheet(aidu::ui::ThemeTokens::from_config(config).to_stylesheet());
    aidu::ui::UiIpcClient ipc(cfg);
    aidu::ui::WorkspacePanel panel(cfg, ipc);
    panel.resize(650, 500);
    panel.set_thread_title("Project review");
    panel.show();
    for (int i = 0; i < 50; ++i) {
        panel.append_turn("ai", {}, QString("Review note %1\nThe saved patch applies to the selected checkout. "
                                            "The file review is available beside the conversation.").arg(i + 1));
    }
    app.processEvents();
    auto* browser = panel.findChild<QTextBrowser*>();
    if (!browser) return 4;
    auto* latest = panel.findChild<QPushButton*>("ConversationLatest");
    auto* composer = panel.findChild<QPlainTextEdit*>("ComposerInput");
    if (!latest || !composer || latest->isVisible()) return 22;
    const auto composer_position = composer->mapTo(&panel, QPoint{});
    const auto composer_size = composer->size();
    auto* bar = browser->verticalScrollBar();
    if (bar->maximum() < 100) return 5;
    bar->setValue(bar->maximum() / 3);
    const int prior = bar->value();
    panel.append_turn("ai", "fixture", QString(300, QChar('z')));
    app.processEvents();
    if (bar->value() != prior) {
        std::cerr << "Scroll jumped from " << prior << " to " << bar->value() << std::endl;
        return 6;
    }
    if (!latest->isVisible() || composer->mapTo(&panel, QPoint{}) != composer_position ||
        composer->size() != composer_size) return 23;
    if (argc == 3 && !panel.grab().save(QString::fromLocal8Bit(argv[2]))) return 24;
    latest->click();
    if (bar->value() != bar->maximum() || latest->isVisible()) return 25;
    panel.append_turn("ai", "fixture", QString(300, QChar('w')));
    app.processEvents();
    if (bar->value() != bar->maximum()) return 7;
    panel.resize(510, 380);
    app.processEvents();
    if (bar->value() != bar->maximum() || latest->isVisible()) return 92;
    panel.resize(650, 500);
    app.processEvents();
    if (bar->value() != bar->maximum()) return 93;
    int document_changes = 0;
    const auto observe_burst = QObject::connect(browser->document(), &QTextDocument::contentsChanged, &panel,
                                                [&]() { ++document_changes; });
    ipc.chat_chunk_received("delta", "fixture", "start", false, 0, "high");
    for (int i = 0; i < 100; ++i)
        ipc.chat_chunk_received("delta", "fixture", "x", false, 0, "high");
    ipc.chat_chunk_received("done", "fixture", {}, true, 0, "high");
    app.processEvents();
    if (!browser->toPlainText().contains("start" + QString(100, QChar('x')))) return 8;
    QObject::disconnect(observe_burst);
    if (document_changes > 10) {
        std::cerr << "Too many document updates for a burst: " << document_changes << std::endl;
        return 9;
    }

    const QString markdown = QStringLiteral(
        "## Review\n\n- **Changed** `message.py`\n- [Manual](https://example.test/manual)\n\n"
        "```python\ndef prepare():\n    print('ready')\n\n    return True\n```\n"
        "```python\nprint('other block')\n```\n\n"
        "![Image description](file:///sample.png)\n\n"
        "[Untrusted route](aidu-activity:/sample)\n\n"
        "[Untrusted copy](aidu-copy-code:/sample)\n\n<b>Literal HTML</b>");
    panel.clear_for_new_thread("Review");
    panel.append_turn("ai", {}, markdown);
    const auto* document = browser->document();
    const QString rendered = browser->toPlainText();
    const auto list_item = document->find("Changed");
    const auto link = document->find("Manual");
    const auto untrusted = document->find("Untrusted route");
    const auto untrusted_copy = document->find("Untrusted copy");
    const QString html = document->toHtml();
    if (!rendered.contains("Changed message.py") || !rendered.contains("Image description") ||
        !rendered.contains("<b>Literal HTML</b>") || rendered.contains("**") ||
        !list_item.block().textList() || link.charFormat().anchorHref() != "https://example.test/manual" ||
        untrusted.charFormat().isAnchor() || untrusted_copy.charFormat().isAnchor() ||
        html.contains("<img") || !html.contains("<pre") ||
        panel.export_turns().last().toObject().value("text") != markdown) {
        std::cerr << "Markdown formatting or transcript safety regression" << std::endl;
        return 10;
    }
    const auto first_copy = document->find("Copy code");
    const auto second_copy = document->find("Copy code", first_copy.selectionEnd());
    if (first_copy.isNull() || second_copy.isNull() ||
        !document->find("Copy code", second_copy.selectionEnd()).isNull() ||
        first_copy.charFormat().anchorHref() == second_copy.charFormat().anchorHref()) return 26;
    const auto click_copy = [browser](QTextCursor link) {
        link.setPosition(link.selectionStart() + 2);
        browser->setTextCursor(link);
        browser->ensureCursorVisible();
        const QPoint local = browser->cursorRect(link).center();
        const QPoint global = browser->viewport()->mapToGlobal(local);
        QMouseEvent press(QEvent::MouseButtonPress, local, global, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QMouseEvent release(QEvent::MouseButtonRelease, local, global, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(browser->viewport(), &press);
        QCoreApplication::sendEvent(browser->viewport(), &release);
    };
    click_copy(first_copy);
    if (QApplication::clipboard()->text() != "def prepare():\n    print('ready')\n\n    return True\n") return 27;
    click_copy(second_copy);
    if (QApplication::clipboard()->text() != "print('other block')\n") return 28;
    if (argc == 3) {
        panel.set_interim_status({});
        app.processEvents();
        if (!panel.grab().save(QString::fromLocal8Bit(argv[2]) + ".code.png")) return 29;
    }

    QAction terminal_action("Terminal", &panel);
    terminal_action.setCheckable(true);
    auto* terminal = new QWidget(&panel);
    panel.attach_terminal(terminal, &terminal_action);
    auto* files = panel.findChild<QPushButton*>("WorkspaceFiles");
    auto* side = panel.findChild<QStackedWidget*>("WorkspaceSidePanels");
    auto* dock = panel.findChild<QPushButton*>("WorkspaceDockToggle");
    if (!files || !side || !dock || side->isVisible() || terminal->isVisible()) return 11;
    files->setChecked(true);
    if (!side->isVisible() || terminal->isVisible()) return 12;
    panel.show_terminal(true);
    if (!terminal->isVisible() || !files->isChecked() || !terminal_action.isChecked()) return 13;
    panel.activity_action()->setChecked(true);
    if (terminal->isVisible() || !terminal_action.isChecked() || !side->isVisible()) return 14;
    panel.show_terminal(true);
    if (!terminal->isVisible() || !panel.activity_action()->isChecked()) return 15;
    files->setChecked(true);
    if (terminal->isVisible() || !terminal_action.isChecked() || !side->isVisible()) return 16;
    panel.show_terminal(false);
    files->setChecked(false);
    const auto* launcher = panel.findChild<QWidget*>("WorkspaceDockLauncher");
    if (!side->isVisible() || terminal->isVisible() || !launcher || !launcher->isVisible()) return 17;
    dock->setChecked(false);
    if (side->isVisible()) return 55;

    auto* splitter = panel.findChild<QSplitter*>("WorkspaceContentSplit");
    if (!splitter) return 47;
    const auto drag_splitter = [&](const QPoint& delta) {
        auto* handle = splitter->handle(1);
        const QPoint center = handle->rect().center();
        const QPoint start = handle->mapToGlobal(center);
        const QPoint finish = start + delta;
        QMouseEvent press(QEvent::MouseButtonPress, center, start, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(handle, &press);
        QMouseEvent move(QEvent::MouseMove, handle->mapFromGlobal(finish), finish,
                         Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(handle, &move);
        QMouseEvent release(QEvent::MouseButtonRelease, handle->mapFromGlobal(finish), finish,
                            Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(handle, &release);
        app.processEvents();
    };

    const QSize original_panel_size = panel.size();
    panel.set_draft_text("Keep this layout draft");
    panel.resize(1050, 750);
    files->setChecked(true);
    app.processEvents();
    const int default_width = side->width();
    drag_splitter({-130, 0});
    const int chosen_width = side->width();
    if (chosen_width < default_width + 70) return 48;
    panel.show_terminal(true);
    app.processEvents();
    if (!terminal->isVisible() || qAbs(side->width() - chosen_width) > 2) return 49;
    panel.show_terminal(false);
    files->setChecked(true);
    app.processEvents();
    if (qAbs(side->width() - chosen_width) > 2) return 50;
    auto* expand = panel.findChild<QPushButton*>("WorkspaceDockExpand");
    if (!expand) return 61;
    expand->click();
    app.processEvents();
    if (composer->isVisible() || !side->isVisible() || qAbs(side->width() - splitter->width()) > 2) return 62;
    expand->click();
    app.processEvents();
    if (!composer->isVisible() || qAbs(side->width() - chosen_width) > 2) return 63;

    panel.resize(650, 750);
    app.processEvents();
    const int default_height = side->height();
    drag_splitter({0, -90});
    const int chosen_height = side->height();
    if (splitter->orientation() != Qt::Vertical || chosen_height < default_height + 60) return 51;
    files->setChecked(false);
    dock->setChecked(false);
    files->setChecked(true);
    app.processEvents();
    if (qAbs(side->height() - chosen_height) > 2) return 52;
    panel.resize(1050, 750);
    app.processEvents();
    if (splitter->orientation() != Qt::Horizontal || qAbs(side->width() - chosen_width) > 2) return 53;
    panel.resize(650, 750);
    app.processEvents();
    if (qAbs(side->height() - chosen_height) > 2 || composer->toPlainText() != "Keep this layout draft") return 54;

    files->setChecked(false);
    dock->setChecked(false);
    panel.set_draft_text({});
    panel.resize(original_panel_size);
    app.processEvents();

    const auto history = [](const QString& title, int count) {
        QJsonArray items;
        for (int index = 0; index < count; ++index) {
            items.append(QJsonObject{{"role", "ai"}, {"text", QString("%1 %2 ").arg(title).arg(index) +
                            QString(300, QChar('x'))}});
        }
        return items;
    };
    const auto first = history("First project", 35);
    const auto second = history("Second project", 70);
    panel.set_thread_context("first", temp.path());
    panel.load_thread("First", first);
    app.processEvents();
    bar->setValue(bar->maximum() / 3);
    const int first_position = bar->value();
    panel.set_thread_context("second", temp.path() + "/second");
    panel.load_thread("Second", second);
    app.processEvents();
    if (bar->value() != bar->maximum()) return 18;
    bar->setValue(bar->maximum() / 2);
    const int second_position = bar->value();
    panel.set_thread_context("first", temp.path());
    panel.load_thread("First", {});
    panel.load_thread("First", first);
    app.processEvents();
    if (bar->value() != first_position) return 19;

    const auto cursor = browser->cursorForPosition(QPoint(browser->document()->documentMargin(), 0));
    const int cursor_position = cursor.position();
    panel.set_thread_context("second", temp.path() + "/second");
    panel.load_thread("Second", second);
    app.processEvents();
    if (bar->value() != second_position) return 20;
    panel.resize(930, 500);
    app.processEvents();
    panel.set_thread_context("first", temp.path());
    panel.load_thread("First", first);
    app.processEvents();
    QTextCursor restored(browser->document());
    restored.setPosition(cursor_position);
    if (qAbs(browser->cursorRect(restored).top()) > 32 || bar->value() == bar->maximum()) return 21;

    const QString local_root = temp.path();
    const QString worktree_root = local_root + "/worktree";
    const QString draft = QStringLiteral("Unsent local draft\n    preserve indentation");
    panel.restore_composer_drafts("saved", {{local_root, draft}, {worktree_root, "Unsent worktree draft"}});
    int draft_edits = 0;
    QObject::connect(&panel, &aidu::ui::WorkspacePanel::composer_draft_changed, &panel, [&] { ++draft_edits; });
    panel.set_thread_context("saved", local_root + "/.");
    if (composer->toPlainText() != draft || draft_edits != 0) return 30;
    panel.set_thread_context("saved", worktree_root);
    if (composer->toPlainText() != "Unsent worktree draft" || draft_edits != 0) return 31;
    composer->clear();
    const auto drafts = panel.composer_drafts("saved");
    if (draft_edits != 1 || drafts.size() != 1 || drafts.constBegin().value().toString() != draft) return 32;
    panel.set_thread_context("different-chat", worktree_root);
    if (!composer->document()->isEmpty() || draft_edits != 1) return 33;

    ipc.shutdown();
    panel.set_thread_context("working", local_root);
    panel.load_thread("Working", {});
    panel.set_draft_text("Check the project");
    auto* send = panel.findChild<QPushButton*>("ConversationSend");
    if (!send || !send->isEnabled()) return 34;
    QStringList active_requests;
    QObject::connect(&panel, &aidu::ui::WorkspacePanel::active_request_changed, &panel,
                     [&active_requests](const QString& id) { active_requests.append(id); });
    send->click();
    if (send->accessibleName() != "Stop" || !panel.is_streaming_thread("working") ||
        active_requests != QStringList{"working"}) return 35;
    const auto working_turns = panel.export_turns();
    const QString progress = "Inspecting the project";
    ipc.chat_chunk_received("interim_status", "fixture", progress, false, 0, {}, "working", "task-demo");
    ipc.chat_chunk_received("tool_result", "fixture", R"({"raw":"stdout"})", false, 0, {}, "working", "task-demo");
    if (browser->document()->lastBlock().text() != progress || panel.export_turns() != working_turns ||
        browser->toPlainText().contains("stdout")) return 36;
    app.processEvents();
    if (argc == 3 && !panel.grab().save(QString::fromLocal8Bit(argv[2]) + ".progress.png")) return 37;
    auto long_chat = first;
    long_chat.append(working_turns.last());
    panel.load_thread("Working", long_chat);
    app.processEvents();
    const auto selection = browser->document()->find("First project");
    browser->setTextCursor(selection);
    bar->setValue(bar->maximum() / 3);
    const int reading_position = bar->value();
    const QString literal_status = "Inspecting <project>";
    ipc.chat_chunk_received("interim_status", "fixture", literal_status, false, 0, {}, "working", "task-demo");
    app.processEvents();
    if (browser->document()->lastBlock().text() != literal_status || bar->value() != reading_position ||
        browser->textCursor().selectedText() != selection.selectedText()) return 42;

    panel.set_thread_context("idle", local_root);
    panel.load_thread("Idle", {});
    panel.set_draft_text("Keep this draft");
    if (send->accessibleName() != "Send" || send->isEnabled() || !browser->toPlainText().isEmpty()) return 38;
    ipc.chat_chunk_received("tool_call", "fixture", "run_tests", false, 0, {}, "working", "task-demo");
    if (!browser->toPlainText().isEmpty()) return 39;

    panel.set_thread_context("working", local_root);
    panel.load_thread("Working", working_turns);
    if (send->accessibleName() != "Stop" || !send->isEnabled() ||
        !browser->document()->lastBlock().text().contains("run tests")) return 40;

    panel.set_thread_context("idle", local_root);
    panel.load_thread("Idle", {});
    ipc.chat_chunk_received("done", "fixture", "Background result", true, 0, {}, "working", "task-demo");
    if (panel.is_streaming_thread("working") || !browser->toPlainText().isEmpty() || !send->isEnabled() ||
        composer->toPlainText() != "Keep this draft" ||
        active_requests != QStringList{"working", QString{}}) return 41;
    send->click();
    if (browser->document()->lastBlock().text().isEmpty()) return 43;
    ipc.chat_chunk_received("done", "fixture", "The review is complete.", true, 0, {}, "idle", "task-next");
    if (!browser->toPlainText().contains("The review is complete.") ||
        browser->toPlainText().contains("Submitting request") || panel.export_turns().size() != 2) return 44;

    panel.set_draft_text("Inspect the project");
    send->click();
    ipc.chat_chunk_received("task_started", "fixture", {}, false, 0, {}, "idle", "task-tools");
    if (!browser->toPlainText().contains("Show activity") || browser->toPlainText().contains("Hide activity")) return 47;
    ipc.chat_chunk_received("tool_call", "fixture", "read_file", false, 0, {}, "idle", "task-tools");
    if (!browser->toPlainText().contains("Hide activity") ||
        !browser->toPlainText().contains("Loading activity")) return 48;
    browser->anchorClicked(QUrl("aidu-activity:/task-tools"));
    ipc.chat_chunk_received("tool_result", "fixture", "read result", false, 0, {}, "idle", "task-tools");
    if (!browser->toPlainText().contains("Show activity") || browser->toPlainText().contains("Hide activity") ||
        browser->toPlainText().contains("read result")) return 49;
    ipc.chat_chunk_received("done", "fixture", "Files inspected.", true, 0, {}, "idle", "task-tools");

    panel.clear_for_new_thread("Message layout");
    const QString short_message = "Check the new invoice total and tests.";
    const QString long_message = QString("Please keep the project's existing test cases and add a concise explanation. ").repeated(6);
    panel.append_turn("user", {}, short_message);
    panel.append_turn("ai", {}, "The first message stays compact.");
    panel.append_turn("user", {}, long_message);
    app.processEvents();
    const auto bubble_sizes = [&] {
        QList<QSizeF> sizes;
        const auto* layout = browser->document()->documentLayout();
        for (const auto* frame : browser->document()->rootFrame()->childFrames()) {
            if (auto* bubble = qobject_cast<QTextTable*>(frame->childFrames().value(0)))
                sizes.append(layout->frameBoundingRect(bubble).size());
        }
        return sizes;
    };
    const auto wide = bubble_sizes();
    if (wide.size() != 2 || wide.first().width() + 90 >= wide.last().width()) return 45;
    panel.resize(480, 500);
    app.processEvents();
    const auto compact = bubble_sizes();
    if (compact.size() != 2 || compact.last().height() <= wide.last().height() ||
        compact.last().width() > 0.8 * browser->viewport()->width() + 1 ||
        panel.export_turns().last().toObject().value("text") != long_message) return 46;

    panel.set_thread_context("find-replies", local_root);
    panel.load_thread("Find replies", {});
    panel.set_draft_text("Unsent follow-up");
    panel.append_turn("user", {}, "Invoice review contains TAX.");
    for (int i = 0; i < 22; ++i) panel.append_turn("ai", {}, QString("Unrelated message %1.").arg(i));
    panel.append_turn("ai", {}, "Checked the tax calculation.");
    bar->setValue(0);
    const auto before_search = panel.export_turns();
    panel.focus_find_in_chat();
    auto* find = panel.findChild<QLineEdit*>("FindInChatInput");
    auto* count = panel.findChild<QLabel*>("FindInChatCount");
    if (!find || !count || !find->isVisible()) return 50;
    find->setText("tax");
    if (count->text() != "1 / 2" || browser->extraSelections().size() != 2) return 51;
    panel.move_to_chat_match(true);
    if (count->text() != "2 / 2" || bar->value() <= 0) return 52;
    panel.move_to_chat_match(true);
    if (count->text() != "1 / 2" || bar->value() > 30 || panel.export_turns() != before_search ||
        composer->toPlainText() != "Unsent follow-up") return 53;
    panel.append_turn("ai", {}, "Tax notes arrived later.");
    {
        QEventLoop wait;
        QTimer::singleShot(120, &wait, &QEventLoop::quit);
        wait.exec();
    }
    if (count->text() != "1 / 3" || browser->extraSelections().size() != 3 || bar->value() > 30) return 54;
    find->setText("absent phrase");
    if (count->text() != "No matches" || !browser->extraSelections().isEmpty()) return 55;
    find->setText("tax");
    panel.set_thread_context("find-other", local_root);
    panel.load_thread("Other chat", {QJsonObject{{"role", "user"}, {"text", "The tax report"}}});
    if (find->isVisible() || !find->text().isEmpty() || !browser->extraSelections().isEmpty()) return 56;

    const auto file_path = temp.filePath("review context.py");
    {
        QFile file(file_path);
        const QByteArray sample = "tax = 2\nreturn_value = tax\n";
        if (!file.open(QIODevice::WriteOnly) || file.write(sample) != sample.size()) return 57;
    }
    auto* add_file = panel.findChild<QPushButton*>("ComposerAddFiles");
    auto* file_strip = panel.findChild<QWidget*>("ComposerFileReferences");
    if (!add_file || !file_strip || !add_file->isEnabled()) return 58;
    panel.set_draft_text("Check this rule.");
    const auto attach_reference = [&] {
        QTimer::singleShot(0, &panel, [&] {
            if (auto* picker = panel.findChild<QFileDialog*>("ReferenceProjectFiles")) {
                picker->selectFile(file_path);
                static_cast<QDialog*>(picker)->accept();
            }
        });
        QTimer watchdog;
        watchdog.setSingleShot(true);
        QObject::connect(&watchdog, &QTimer::timeout, &panel, [&] {
            if (auto* picker = panel.findChild<QFileDialog*>("ReferenceProjectFiles")) picker->reject();
        });
        watchdog.start(1500);
        const QPointer<QMenu> menu = open_composer_options(add_file);
        if (!menu) return;
        if (auto* action = menu->findChild<QAction*>("ComposerReferenceFiles")) action->trigger();
        if (menu) menu->close();
    };
    attach_reference();
    if (!file_strip->isVisible() || composer->toPlainText() != "Check this rule.") return 59;
    auto* reference = file_strip->findChild<QPushButton*>("ComposerFileReference");
    auto* remove = file_strip->findChild<QToolButton*>("ComposerRemoveFileReference");
    if (!reference || !remove) return 68;
    reference->click();
    auto* reference_browser = panel.findChild<QWidget*>("WorkspaceFileBrowser");
    auto* reference_preview = reference_browser ? reference_browser->findChild<QPlainTextEdit*>("projectInspectorFile") : nullptr;
    if (!reference_preview || !reference_preview->isVisible() || !reference_preview->toPlainText().contains("tax = 2") ||
        !file_strip->isVisible() || composer->toPlainText() != "Check this rule.") return 69;
    remove->click();
    if (file_strip->isVisible() || !reference_preview->isVisible() || composer->toPlainText() != "Check this rule.") return 70;
    attach_reference();
    if (!file_strip->isVisible()) return 71;
    const auto saved_files = panel.composer_drafts("find-other");
    const auto stored = saved_files.constBegin().value().toObject();
    if (stored.value("text") != "Check this rule." ||
        stored.value("files").toArray() != QJsonArray{"review context.py"}) return 60;
    panel.set_thread_context("another-draft", local_root);
    if (file_strip->isVisible()) return 61;
    panel.set_thread_context("find-other", local_root);
    if (!file_strip->isVisible() || composer->toPlainText() != "Check this rule.") return 62;
    send->click();
    if (panel.export_turns().last().toObject().value("text") != "Check this rule.\n\nProject files:\n- review context.py" ||
        file_strip->isVisible() || !composer->toPlainText().isEmpty()) return 63;

    panel.load_thread("Other chat", panel.export_turns());
    auto history_reference = browser->document()->find("review context.py");
    if (history_reference.isNull()) return 72;
    history_reference.setPosition(history_reference.selectionStart() + 1);
    const QUrl history_link(history_reference.charFormat().anchorHref());
    if (history_link.scheme() != "aidu-project-file" ||
        history_link.path(QUrl::FullyDecoded) != "/review context.py") return 73;
    dock->setChecked(false);
    QMetaObject::invokeMethod(browser, "anchorClicked", Q_ARG(QUrl, QUrl("aidu-project-file:/../outside.txt")));
    if (reference_preview->isVisible()) return 74;
    QMetaObject::invokeMethod(browser, "anchorClicked", Q_ARG(QUrl, history_link));
    if (!reference_preview->isVisible() || !reference_preview->toPlainText().contains("tax = 2")) return 75;

    const auto after_reference = QStringLiteral("review context.py:2 (working tree, after change)");
    const auto before_reference = QStringLiteral("review context.py:1 (working tree, before change)");
    panel.load_thread("Other chat", {QJsonObject{{"role", "user"}, {"text", after_reference + "\n" + before_reference}}});
    auto after_link = browser->document()->find("review context.py:2");
    auto before_link = browser->document()->find("review context.py:1");
    if (after_link.isNull() || before_link.isNull()) return 76;
    after_link.setPosition(after_link.selectionStart() + 1);
    before_link.setPosition(before_link.selectionStart() + 1);
    const QUrl line_url(after_link.charFormat().anchorHref());
    const QUrl original_url(before_link.charFormat().anchorHref());
    if (line_url.fragment() != "2" || original_url.scheme() != "aidu-original-line" ||
        original_url.fragment() != "1" || original_url.query() != "head") return 77;
    QMetaObject::invokeMethod(browser, "anchorClicked", Q_ARG(QUrl, line_url));
    if (!reference_preview->isVisible() || reference_preview->textCursor().blockNumber() != 1 ||
        reference_preview->textCursor().selectedText() != "return_value = tax") return 78;

    panel.focus_project_search();
    auto* dock_search = panel.findChild<QLineEdit*>("WorkspaceDockSearch");
    auto* dock_results = panel.findChild<QListWidget*>("WorkspaceDockSearchResults");
    auto* dock_tabs = panel.findChild<QTabBar*>("WorkspaceDockTabs");
    auto* dock_back = panel.findChild<QPushButton*>("WorkspaceDockBack");
    if (!dock_search || !dock_results || !dock_tabs || !dock_back) return 64;
    const int tab_count = dock_tabs->count();
    dock_search->setText("review context");
    if (!dock_results->count()) {
        QEventLoop wait;
        QObject::connect(dock_results->model(), &QAbstractItemModel::rowsInserted, &wait, &QEventLoop::quit);
        QTimer::singleShot(2500, &wait, &QEventLoop::quit);
        wait.exec();
    }
    if (dock_results->count() != 1 || dock_results->item(0)->text() != "review context.py") return 65;
    QMetaObject::invokeMethod(dock_search, "returnPressed");
    auto* file_browser = panel.findChild<QWidget*>("WorkspaceFileBrowser");
    auto* preview = file_browser ? file_browser->findChild<QPlainTextEdit*>("projectInspectorFile") : nullptr;
    if (!preview || !preview->isVisible() || !preview->toPlainText().contains("tax = 2") ||
        !dock_back->isVisible() || dock_tabs->count() != tab_count) return 66;
    dock_back->click();
    if (preview->isVisible() || !dock_search->isVisible() || dock_search->text() != "review context" ||
        !dock_results->isVisible() || dock_tabs->count() != tab_count) return 67;

    const QJsonArray changed_turns{QJsonObject{{"role", "assistant"}, {"text", "Updated invoice.py."},
                                               {"task_id", "verified-edit"}}};
    const auto render_checks = [&](const QJsonArray& checks) {
        const QJsonObject result{{"changed_files", QJsonArray{"invoice.py"}}, {"checks", checks}};
        const QJsonArray tasks{QJsonObject{{"task_id", "verified-edit"}, {"result", result}}};
        panel.load_thread("Invoice", changed_turns, tasks);
        return panel.transcript_text();
    };
    const auto syntax_only = render_checks({"invoice.py: Python syntax OK (code not executed)"});
    if (!syntax_only.contains("1 changed file") || syntax_only.contains("Tests passed")) return 79;
    if (render_checks({QJsonObject{{"status", "passed"}, {"exit_code", 0}}}).count("Tests passed") != 1) return 80;
    if (!render_checks({QJsonObject{{"status", "failed"}, {"exit_code", 1}}}).contains("Tests failed")) return 81;
    if (!render_checks({QJsonObject{{"status", "skipped"}}}).contains("Tests skipped")) return 82;

    // A TCP split within a Cyrillic character or SSE separator must not corrupt the response.
    aidu::ui::ChatStream stream;
    const auto wire = QStringLiteral("data: {\"choices\":[{\"delta\":{\"content\":\"Привет\"}}]}\r\n\r\n"
        "data: {\"choices\":[],\"usage\":{\"prompt_tokens\":11,\"completion_tokens\":3}}\n\n"
        "data: [DONE]\n\n").toUtf8();
    QString answer;
    for (char byte : wire) answer += stream.receive(QByteArray(1, byte));
    answer += stream.finish();
    if (answer != QStringLiteral("Привет") || !stream.error.isEmpty() ||
        stream.metrics.value("completion_tokens").toInt() != 3) return 83;
    aidu::ui::ChatStream rejected;
    rejected.metrics.insert("context", 4096);
    rejected.http_error(400, R"({"error":{"type":"exceed_context_size_error","n_ctx":2048,"message":"private"}})");
    if (rejected.metrics.value("server_context") != 2048 || !rejected.error.contains("2048") ||
        rejected.error.contains("private")) return 90;
    aidu::ui::ChatStream invalid_limit;
    invalid_limit.metrics.insert("context", 4096);
    invalid_limit.http_error(400, R"({"error":{"type":"exceed_context_size_error","n_ctx":8192}})");
    if (invalid_limit.metrics.contains("server_context")) return 91;
    aidu::ui::ChatStream truncated;
    truncated.receive("data: {\"choices\":[{\"delta\":{\"content\":\"partial\"}}]}\n\n");
    truncated.finish();
    if (truncated.error.isEmpty()) return 84;
    aidu::ui::ChatStream gemini;
    gemini.gemini = true;
    auto visible = gemini.receive("data: {\"candidates\":[{\"content\":{\"parts\":[{\"thought\":true,\"text\":\"skip\"},"
                                  "{\"text\":\"visible\"}]},\"finishReason\":\"STOP\"}]}\n\n");
    visible += gemini.finish();
    if (visible != "visible" || !gemini.error.isEmpty()) return 85;

    const auto structured = QStringLiteral("1. Nodes\n   - Bluetooth\n   - LoRa\n\n2. Compare");
    const auto table = QStringLiteral("| Connection | Range |\n| --- | --- |\n| LoRa | 2 km |\n\n");
    QJsonArray structured_history;
    for (int i = 0; i < 24; ++i) {
        structured_history.append(QJsonObject{{"role", "user"}, {"text", structured}});
        structured_history.append(QJsonObject{{"role", "assistant"}, {"text", table}});
    }
    panel.load_thread("Nodes", structured_history);
    app.processEvents();
    auto* outline = panel.findChild<QSlider*>("ConversationOutline");
    if (!outline || outline->maximum() != 23 || !outline->isVisible()) return 86;
    const int edge = outline->mapTo(&panel, QPoint(outline->width(), 0)).x();
    if (browser->viewport()->mapTo(&panel, QPoint(16, 0)).x() - edge < 24) return 87;
    if (!browser->document()->find("Bluetooth").block().textList() ||
        !browser->document()->find("2 km").currentTable()) return 88;
    if (panel.export_turns().first().toObject().value("text").toString() != structured) return 89;
    // Changing split orientation used to clear the navigation gutter on compact windows.
    for (int width : {1050, 510}) {
        panel.resize(width, 500);
        panel.restore_split_layout(panel.split_layout());
        app.processEvents();
        const int rail_end = outline->mapTo(&panel, QPoint(outline->width(), 0)).x();
        if (browser->viewport()->mapTo(&panel, QPoint(16, 0)).x() - rail_end < 24) return 96;
    }
    latest->click();
    panel.append_turn("ai", "fixture", (structured + "\n\n").repeated(100));
    app.processEvents();
    if (bar->value() != bar->maximum()) return 94;
    bar->setValue(0);
    panel.append_turn("ai", "fixture", (structured + "\n\n").repeated(100));
    app.processEvents();
    if (bar->value() != 0) return 95;

    ipc.chat_chunk_received("done", "fixture", {}, true, 0, {}, "find-other", "task-reference");
    ReadyGgufProfile model("fixture-gguf", false);
    panel.set_thread_context("composer-probe", temp.path());
    panel.focus_new_chat();
    panel.dock_button()->setChecked(false);
    panel.attach_chat_providers({&model});
    panel.load_thread("Shared chat", {QJsonObject{{"role", "user"}, {"text", "Remember 42"}},
                                     QJsonObject{{"role", "assistant"}, {"text", "Recorded 42"}}});
    auto* choices = panel.findChild<QListWidget*>("ChatModelChoices");
    const auto screenshots = qEnvironmentVariable("AIDU_COMPOSER_SCREENSHOTS");
    const auto select_model = [&](const QString& id) {
        panel.open_model_picker();
        QListWidgetItem* item = nullptr;
        if (choices) {
            for (int i = 0; i < choices->count(); ++i) {
                const auto candidate = choices->item(i);
                if (candidate->data(Qt::UserRole).toString().startsWith("coding:")) return false;
                if (candidate->data(Qt::UserRole).toString() == id) {
                    if (item) return false;
                    item = candidate;
                }
            }
        }
        if (!item) return false;
        choices->itemClicked(item);
        return true;
    };
    if (!select_model("fixture-gguf")) return 101;
    if (!screenshots.isEmpty()) {
        if (!QDir().mkpath(screenshots)) return 123;
        panel.resize(1080, 760);
        panel.open_model_picker();
        app.processEvents();
        if (!panel.grab().save(QDir(screenshots).filePath("model-picker.png"))) return 123;
        panel.close_model_picker();
    }
    QPointer<QMenu> menu = open_composer_options(add_file);
    if (!menu || menu->findChild<QMenu*>("ComposerTools") ||
        !menu->findChild<QAction*>("ComposerAttachFiles") || !menu->findChild<QAction*>("ComposerSystemMessage")) {
        std::cerr << "Unexpected composer menu with executor offline. Profile active = " << panel.uses_profile() << '\n';
        if (menu) {
            for (const auto* action : menu->actions())
                std::cerr << action->objectName().toStdString() << " " << action->text().toStdString() << '\n';
        }
        return 102;
    }
    if (!screenshots.isEmpty() && !menu->grab().save(QDir(screenshots).filePath("composer-vision-menu.png"))) return 123;
    menu->close();

    panel.set_runtime_online(true);
    if (!set_project_tools(add_file, {"read_file", "edit_file"}) || add_file->text() != "2" ||
        panel.current_thread_id() != "composer-probe" || !panel.transcript_text().contains("Recorded 42")) return 103;
    if (!screenshots.isEmpty()) {
        menu = open_composer_options(add_file);
        auto* submenu = menu ? menu->findChild<QMenu*>("ComposerTools") : nullptr;
        if (!submenu) return 123;
        const auto directory = QDir(screenshots);
        app.processEvents();
        if (!panel.grab().save(directory.filePath("composer-window.png")) ||
            !menu->grab().save(directory.filePath("composer-menu.png"))) return 123;
        const auto item = menu->actionGeometry(submenu->menuAction());
        submenu->popup(menu->mapToGlobal(item.topRight()));
        app.processEvents();
        if (!submenu->grab().save(directory.filePath("composer-tools.png"))) return 123;
        submenu->close();
        if (menu) menu->close();
    }
    panel.set_runtime_online(false);
    panel.set_draft_text("Try a tool");
    auto* composer_send = panel.findChild<QPushButton*>("ConversationSend");
    if (!composer_send) return 104;
    composer_send->click();
    if (!model.messages.isEmpty() || composer->toPlainText() != "Try a tool") return 105;
    menu = open_composer_options(add_file);
    if (!menu || menu->findChild<QMenu*>("ComposerTools")) return 106;
    auto* disable = menu->findChild<QAction*>("ComposerDisableTools");
    if (!disable) return 107;
    disable->trigger();
    menu->close();
    if (!add_file->text().isEmpty()) return 108;

    menu = open_composer_options(add_file);
    auto* system = menu ? menu->findChild<QAction*>("ComposerSystemMessage") : nullptr;
    if (!system) return 109;
    bool system_edited = false;
    QTimer::singleShot(0, &panel, [&] {
        auto* dialog = panel.findChild<QDialog*>("ComposerSystemMessageDialog");
        if (!dialog) { if (menu) menu->close(); return; }
        auto* editor = dialog->findChild<QPlainTextEdit*>("ComposerSystemMessageInput");
        if (!editor) { dialog->reject(); return; }
        editor->setPlainText("Use the attached evidence.");
        system_edited = true;
        dialog->accept();
    });
    system->trigger();
    if (menu) menu->close();
    if (!system_edited) return 110;

    QMimeData dropped_files;
    dropped_files.setUrls({QUrl::fromLocalFile(file_path)});
    QDragEnterEvent drag(QPoint(10, 10), Qt::CopyAction, &dropped_files, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(composer->viewport(), &drag);
    QDropEvent drop(QPointF(10, 10), Qt::CopyAction, &dropped_files, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(composer->viewport(), &drop);
    if (!drop.isAccepted()) return 111;
    QImage image(32, 24, QImage::Format_RGB32);
    image.fill(Qt::blue);
    QApplication::clipboard()->setImage(image);
    composer->paste();
    app.processEvents();
    const auto saved = panel.composer_drafts("composer-probe");
    const auto attachment_draft = saved.constBegin().value().toObject().value("attachments").toArray();
    if (attachment_draft.size() != 2 || !file_strip->isVisible()) return 112;
    const auto has_visible_attachment_icon = [&] {
        const auto chips = file_strip->findChildren<QPushButton*>("ComposerAttachmentPreview");
        return std::any_of(chips.cbegin(), chips.cend(), [](const QPushButton* chip) {
            return chip->isVisible() && !chip->icon().isNull();
        });
    };
    if (!has_visible_attachment_icon()) return 113;
    if (!select_model("api:text-only")) return 114;
    menu = open_composer_options(add_file);
    if (!menu || menu->findChild<QAction*>("ComposerSystemMessage") || menu->findChild<QMenu*>("ComposerTools")) return 115;
    menu->close();
    composer_send->click();
    if (!model.messages.isEmpty()) return 116;
    if (!select_model("weights:ranker") || add_file->isVisible()) return 117;
    if (!select_model("fixture-gguf") || !has_visible_attachment_icon()) return 118;
    panel.set_draft_text("Read both files.");
    composer_send->click();
    const auto messages = model.messages;
    if (model.sent_model != "fixture-gguf" || messages.size() != 4 ||
        messages.first().toObject().value("content") != "Use the attached evidence." ||
        messages.at(2).toObject().value("content") != "Recorded 42") return 119;
    const auto parts = messages.last().toObject().value("content").toArray();
    if (parts.size() != 2 || !parts.first().toObject().value("text").toString().contains("tax = 2") ||
        !parts.last().toObject().value("image_url").toObject().value("url").toString().startsWith("data:image/jpeg;base64,"))
        return 120;
    if (file_strip->isVisible() || panel.export_turns().at(2).toObject().value("attachments").toArray().size() != 2 ||
        !panel.transcript_text().contains("Direct response") || !panel.transcript_text().contains("review context.py"))
        return 121;
    const auto outgoing = panel.export_turns();
    panel.set_thread_context("switched", temp.path());
    panel.set_thread_context("composer-probe", temp.path());
    panel.restore_profile_thread("fixture-gguf");
    panel.load_thread("Shared chat", outgoing);
    if (!add_file->text().isEmpty() || !panel.transcript_text().contains("Recorded 42") ||
        panel.export_turns().at(2).toObject().value("attachments").toArray().size() != 2) return 122;

    std::cout << "reading position preserved across chats and resize; bottom follows new messages; 100 deltas coalesced into "
              << document_changes << " document changes" << std::endl;
    return 0;
}
