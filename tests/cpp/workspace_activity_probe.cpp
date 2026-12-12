#include "core/config_sync/config_sync.hpp"
#include "ui/ipc/ui_ipc_client.hpp"
#include "ui/panels/workspace_panel.hpp"
#include "ui/theme/theme_tokens.hpp"
#ifdef AIDU_HAS_MULTIMEDIA
#include "ui/audio/voice_audio.hpp"
#endif

#include <QApplication>
#include <QAction>
#include <QDir>
#include <QDialog>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTabWidget>
#include <QTimer>
#include <QThread>
#include <QTreeView>
#include <QTreeWidget>
#include <filesystem>
#include <iostream>

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    if (argc != 4) return 2;
    aidu::config::ConfigSync cfg{std::filesystem::path(argv[1])};
    std::string error;
    if (!cfg.load(error)) return 3;
    app.setStyleSheet(aidu::ui::ThemeTokens::from_config(cfg.snapshot()).to_stylesheet());
    aidu::ui::UiIpcClient ipc(cfg);
    const QString project = QString::fromLocal8Bit(argv[2]);
    const QString event_task = "e7e170000001";
    aidu::ui::WorkspacePanel panel(cfg, ipc, nullptr, project);
    panel.set_thread_context(QString::fromLocal8Bit(argv[3]), QString::fromLocal8Bit(argv[2]));
    panel.resize(1100, 700);
    panel.show();
    const QString voice_file = qEnvironmentVariable("AIDU_VOICE_TEST_WAV");
    if (!voice_file.isEmpty()) {
        const QString source_thread = QString::fromLocal8Bit(argv[3]);
        const QString source_project = QString::fromLocal8Bit(argv[2]);
        const QString other_project = qEnvironmentVariable("AIDU_VOICE_TEST_OTHER_PROJECT");
        auto* composer = panel.findChild<QPlainTextEdit*>("ComposerInput");
        if (!composer || other_project.isEmpty()) return 8;
        const bool loopback = qEnvironmentVariableIsSet("AIDU_VOICE_TEST_LOOPBACK");
        QString recorded_path;
        std::shared_ptr<QTemporaryFile> recording;
#ifdef AIDU_HAS_MULTIMEDIA
        std::unique_ptr<aidu::ui::VoiceAudio> test_player;
#endif
        if (!loopback) {
            QFile fixture(voice_file);
            recording = std::make_shared<QTemporaryFile>(QDir(QDir::tempPath()).filePath("aidu-voice-test-XXXXXX.wav"));
            if (!fixture.open(QIODevice::ReadOnly) || !recording->open()) return 8;
            const auto wav = fixture.readAll();
            if (recording->write(wav) != wav.size()) return 8;
            recording->close();
            recorded_path = recording->fileName();
        }
        panel.set_draft_text("Original draft");
        int result = 8;
        int replies = 0;
        QTimer accept;
        QObject::connect(&accept, &QTimer::timeout, &app, [&] {
            auto* dialog = panel.findChild<QDialog*>("VoiceDraftReview");
            if (!dialog || !dialog->isVisible()) return;
            if (panel.current_thread_id() != source_thread) { dialog->reject(); app.exit(8); return; }
            auto* buttons = dialog->findChild<QDialogButtonBox*>();
            if (buttons) buttons->button(QDialogButtonBox::Ok)->click();
        });
        QObject::connect(&ipc, &aidu::ui::UiIpcClient::conversation_voice_finished, &app,
                         [&](quint64, const QString&, const QString&, const QJsonObject& data, const QString& error) {
            if (!error.isEmpty() || !data.value("draft_only").toBool()) { app.exit(8); return; }
            ++replies;
            if (replies == 1) {
                if (QFileInfo::exists(recorded_path) || composer->toPlainText() != "Other project draft" ||
                    panel.findChild<QDialog*>("VoiceDraftReview")) {
                    app.exit(8); return;
                }
                panel.set_thread_context(source_thread, source_project);
                if (composer->toPlainText() != "Original draft") { app.exit(8); return; }
                panel.request_voice_draft(voice_file);
                return;
            }
            if (composer->toPlainText() != "Original draft\nVoice fixture") { app.exit(8); return; }
            panel.set_thread_context("other-project", other_project);
            if (composer->toPlainText() == "Other project draft") result = 0;
            app.exit(result);
        });
        accept.start(20);
        auto switch_project = [&] {
            panel.set_thread_context("other-project", other_project);
            panel.set_draft_text("Other project draft");
        };
        if (!loopback) {
            panel.request_recorded_voice(std::move(recording));
            switch_project();
            if (!QFileInfo::exists(recorded_path)) return 8;
        } else {
#ifdef AIDU_HAS_MULTIMEDIA
            auto* action = panel.findChild<QAction*>("VoiceRecordMicrophone");
            auto* button = panel.findChild<QPushButton*>("ConversationAudio");
            if (!action || !button) return 8;
            test_player = std::make_unique<aidu::ui::VoiceAudio>();
            QTimer::singleShot(0, &app, [&, action, button] {
                action->trigger();
                if (button->text() != "Finish recording") { app.exit(8); return; }
                panel.set_thread_context("other-project", other_project);
                if (button->text() != "Audio") { app.exit(8); return; }
                panel.set_thread_context(source_thread, source_project);
                action->trigger();
                if (button->text() != "Finish recording" || !test_player->play(voice_file)) { app.exit(8); return; }
                QTimer::singleShot(1600, &app, [&, button] {
                    button->click();
                    test_player->stop();
                    switch_project();
                });
            });
#else
            return 8;
#endif
        }
        QTimer::singleShot(10000, &app, [&] { app.exit(8); });
        int status = app.exec();
        ipc.shutdown();
        return status;
    }
    if (qEnvironmentVariableIsSet("AIDU_ACTIVITY_TEST_INLINE")) {
        auto* browser = panel.findChild<QTextBrowser*>("ConversationTranscript");
        QLabel* notice = nullptr;
        for (auto* label : panel.findChildren<QLabel*>()) {
            if (label->accessibleName() == "Conversation status") notice = label;
        }
        if (!browser || !notice) return 9;
        QAction terminal_action("Terminal", &panel);
        terminal_action.setCheckable(true);
        auto* terminal = new QWidget(&panel);
        panel.attach_terminal(terminal, &terminal_action);
        const auto thread = panel.current_thread_id();
        const auto root = QString::fromLocal8Bit(argv[2]);
        const QString missing_task = "ffffffffffff";
        QJsonObject original;
        auto click = [browser](const QString& caption) {
            auto cursor = browser->document()->find(caption);
            if (cursor.isNull()) return false;
            cursor.setPosition(cursor.selectionStart() + 2);
            browser->setTextCursor(cursor);
            browser->ensureCursorVisible();
            const QPoint local = browser->cursorRect(cursor).center();
            const QPoint global = browser->viewport()->mapToGlobal(local);
            QMouseEvent press(QEvent::MouseButtonPress, local, global, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QMouseEvent release(QEvent::MouseButtonRelease, local, global, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QCoreApplication::sendEvent(browser->viewport(), &press);
            QCoreApplication::sendEvent(browser->viewport(), &release);
            return true;
        };
        int replies = 0;
        bool left_while_loading = false;
        QObject::connect(&ipc, &aidu::ui::UiIpcClient::thread_loaded, &app, [&](const QString& id, const QJsonObject& data) {
            if (id != thread) return;
            original = data;
            panel.load_thread(data.value("title").toString(), data.value("turns").toArray(), data.value("tasks").toArray());
            if (!panel.transcript_text().contains("2 changed files") || !click("View changes") ||
                !notice->isVisible() || !notice->text().contains("Loading saved changes")) { app.exit(9); return; }
        });
        QObject::connect(&ipc, &aidu::ui::UiIpcClient::task_events_received, &app,
                         [&](const QString& id, const QString& task, quint64, const QJsonObject& data) {
            if (id == thread && task == missing_task) {
                if (left_while_loading) {
                    app.exit(data.contains("error") && !notice->isVisible() &&
                             panel.current_thread_id() == "unrelated" ? 0 : 9);
                    return;
                }
                if (!data.contains("error") || !notice->isVisible() ||
                    !notice->text().contains("Could not load saved changes") || !click("unlisted.txt") ||
                    !notice->text().contains("Loading saved changes")) { app.exit(9); return; }
                panel.set_thread_context("unrelated", root);
                left_while_loading = true;
                if (notice->isVisible()) app.exit(9);
                return;
            }
            if (id != thread || task != event_task) { app.exit(9); return; }
            if (++replies == 1) {
                const auto* diff = panel.findChild<QPlainTextEdit*>("projectInspectorDiff");
                if (!diff || !diff->isVisible() || !diff->toPlainText().contains("+++ b/hello.py") ||
                    !diff->toPlainText().contains("+++ b/notes.txt") || notice->isVisible()) { app.exit(9); return; }
                QTimer::singleShot(0, &app, [&] {
                    const auto directory = qEnvironmentVariable("AIDU_ACTIVITY_CAPTURE_DIR");
                    if (!directory.isEmpty() && QDir().mkpath(directory))
                        panel.grab().save(QDir(directory).filePath("workspace-task-patch.png"));
                    if (!click("hello.py")) app.exit(9);
                });
                return;
            }
            if (replies == 2) {
                auto* changed_file = panel.findChild<QPlainTextEdit*>("projectInspectorFile");
                auto* diff = panel.findChild<QPlainTextEdit*>("projectInspectorDiff");
                auto* tabs = panel.findChild<QTabWidget*>("projectInspectorTabs");
                const auto* browse = panel.findChild<QPushButton*>("projectBrowserToggle");
                auto* files = panel.files_button();
                if (!changed_file || !changed_file->toPlainText().contains("print('fixture')") ||
                    !diff || !diff->isVisible() || !diff->toPlainText().contains("+++ b/hello.py") ||
                    diff->toPlainText().contains("notes.txt") || !tabs || !browse) { app.exit(9); return; }
                files->click();
                if (diff->isVisible()) { app.exit(9); return; }
                files->click();
                if (browse->isChecked() || !diff->isVisible()) { app.exit(9); return; }
                tabs->setCurrentWidget(changed_file);
                panel.show_terminal(true);
                if (!terminal->isVisible() || changed_file->isVisible()) { app.exit(9); return; }
                files->click();
                if (terminal->isVisible() || !changed_file->isVisible() ||
                    tabs->currentWidget() != changed_file) { app.exit(9); return; }
                panel.activity_action()->trigger();
                files->click();
                if (browse->isChecked() || !changed_file->isVisible() || tabs->currentWidget() != changed_file ||
                    !click("Show activity") ||
                    !panel.transcript_text().contains("Loading activity")) { app.exit(9); return; }
                panel.set_thread_context("unrelated", root);
                if (files->isChecked() || diff->isVisible() || !diff->toPlainText().isEmpty()) { app.exit(9); return; }
                panel.load_thread("Other", {QJsonObject{{"role", "user"}, {"text", "Other conversation"}}});
                return;
            }
            if (replies == 3) {
                if (!panel.transcript_text().contains("Other conversation") ||
                    panel.transcript_text().contains("event-59")) { app.exit(9); return; }
                panel.set_thread_context(thread, root);
                panel.load_thread(original.value("title").toString(), original.value("turns").toArray(),
                                  original.value("tasks").toArray());
                if (!click("Show activity")) app.exit(9);
                return;
            }
            const auto text = panel.transcript_text();
            const auto directory = qEnvironmentVariable("AIDU_ACTIVITY_CAPTURE_DIR");
            const auto* activity_tree = panel.findChild<QTreeWidget*>("TaskActivityTree");
            if (!activity_tree || activity_tree->isVisible()) { app.exit(9); return; }
            if (replies == 4) {
                if (!text.contains("event-59") || text.contains("event-00") || text.contains("Newer events") ||
                    !click("Older events") || !panel.transcript_text().contains("Loading activity")) app.exit(9);
                return;
            }
            if (replies == 5) {
                if (!text.contains("event-34") || text.contains("event-59") || text.contains("event-00") ||
                    !click("Older events")) app.exit(9);
                return;
            }
            if (replies == 6) {
                if (!text.contains("event-00") || !text.contains("event-09") || text.contains("Older events") ||
                    text.contains("event-10") || !text.contains("Newer events")) { app.exit(9); return; }
                if (!directory.isEmpty() && QDir().mkpath(directory))
                    panel.grab().save(QDir(directory).filePath("workspace-inline-activity.png"));
                if (!click("Newer events")) app.exit(9);
                return;
            }
            if (replies == 7) {
                if (!text.contains("event-34") || text.contains("event-59") || !click("Newer events")) app.exit(9);
                return;
            }
            if (replies != 8 || !text.contains("event-59") || text.contains("event-00")) { app.exit(9); return; }
            if (!click("Hide activity") || panel.transcript_text().contains("event-59")) { app.exit(9); return; }
            auto turns = original.value("turns").toArray();
            auto tasks = original.value("tasks").toArray();
            turns.append(QJsonObject{{"role", "assistant"}, {"text", "Previous entry"}, {"task_id", missing_task}});
            tasks.append(QJsonObject{{"task_id", missing_task},
                {"result", QJsonObject{{"changed_files", QJsonArray{"unlisted.txt"}}}}});
            panel.load_thread(original.value("title").toString(), turns, tasks);
            if (!click("unlisted.txt") || !notice->isVisible() ||
                !notice->text().contains("Loading saved changes")) app.exit(9);
        });
        QTimer::singleShot(10000, &app, [&] { app.exit(9); });
        ipc.load_thread(thread);
        const int result = app.exec();
        ipc.shutdown();
        return result;
    }
    auto* tree = panel.findChild<QTreeWidget*>("TaskActivityTree");
    auto* activity = panel.findChild<QAction*>("WorkspaceActivity");
    if (!tree || !activity) return 4;
    ipc.thread_activity_received("another-session", 9999999,
                                 QJsonObject{{"tasks", QJsonArray{QJsonObject{{"task_id", "wrong-thread"}}}}});
    if (tree->topLevelItemCount() != 0) return 4;
    int outcome = 5;
    int page = 0;
    QObject::connect(&ipc, &aidu::ui::UiIpcClient::task_events_received, &app,
                     [&](const QString& id, const QString& task_id, quint64, const QJsonObject&) {
        if (!qEnvironmentVariableIsSet("AIDU_ACTIVITY_TEST_EVENT_PAGES") || id != QString::fromLocal8Bit(argv[3]) || task_id != event_task) return;
        QTimer::singleShot(0, &app, [&]() {
            auto* newer = panel.findChild<QPushButton*>("ActivityNewer");
            auto* older = panel.findChild<QPushButton*>("ActivityOlder");
            auto* back = panel.findChild<QPushButton*>("ActivityBackToTasks");
            if (!newer || !older || !back || tree->topLevelItemCount() == 0) { app.quit(); return; }
            if (page == 0 && tree->topLevelItemCount() == 25 && tree->topLevelItem(0)->text(0).contains("event-35") && older->isEnabled() && !newer->isEnabled()) {
                ++page; older->click(); return;
            }
            if (page == 1 && tree->topLevelItemCount() == 25 && tree->topLevelItem(0)->text(0).contains("event-10") && older->isEnabled() && newer->isEnabled()) {
                ++page; older->click(); return;
            }
            if (page == 2 && tree->topLevelItemCount() == 10 && tree->topLevelItem(0)->text(0).contains("event-00") && !older->isEnabled() && newer->isEnabled()) {
                ++page; newer->click(); return;
            }
            if (page == 3 && tree->topLevelItemCount() == 25 && tree->topLevelItem(0)->text(0).contains("event-10")) {
                ++page; back->click(); return;
            }
            app.quit();
        });
    });
    QObject::connect(&ipc, &aidu::ui::UiIpcClient::thread_activity_received, &app,
                     [&](const QString& id, quint64, const QJsonObject&) {
        if (id != QString::fromLocal8Bit(argv[3])) return;
        QTimer::singleShot(0, &app, [&]() {
            if (qEnvironmentVariableIsSet("AIDU_ACTIVITY_TEST_FILES")) {
                auto* files_button = panel.findChild<QPushButton*>("WorkspaceFiles");
                auto* browse = panel.findChild<QPushButton*>("projectBrowserToggle");
                if (files_button && browse) {
                    files_button->click();
                    if (browse->isChecked() && browse->isVisible()) outcome = 0;
                    const QString capture_dir = qEnvironmentVariable("AIDU_ACTIVITY_CAPTURE_DIR");
                    if (!capture_dir.isEmpty()) {
                        QDir().mkpath(capture_dir);
                        auto* browser = panel.findChild<QTreeView*>("projectBrowserTree");
                        QElapsedTimer wait;
                        wait.start();
                        while (browser && (!browser->model() || !browser->rootIndex().isValid() ||
                               browser->model()->rowCount(browser->rootIndex()) == 0) && wait.elapsed() < 3000) {
                            app.processEvents(); QThread::msleep(10);
                        }
                        panel.grab().save(capture_dir + "/workspace-files-wide.png");
                        panel.resize(480, 700);
                        app.processEvents();
                        if (panel.width() != 480) outcome = 5;
                        panel.grab().save(capture_dir + "/workspace-files-compact.png");
                    }
                }
                app.quit(); return;
            }
            if (qEnvironmentVariableIsSet("AIDU_ACTIVITY_TEST_EVENT_PAGES")) {
                if (page == 4) {
                    if (tree->topLevelItemCount() == 1 && tree->topLevelItem(0)->text(0).contains("events request")) outcome = 0;
                    app.quit(); return;
                }
                if (tree->topLevelItemCount() != 1) { app.quit(); return; }
                auto* task = tree->topLevelItem(0);
                for (int i = 0; i < task->childCount(); ++i) {
                    auto* item = task->child(i);
                    if (item->text(0).contains("View event history")) { tree->itemActivated(item, 0); return; }
                }
                app.quit(); return;
            }
            if (qEnvironmentVariableIsSet("AIDU_ACTIVITY_TEST_PAGES")) {
                auto* newer = panel.findChild<QPushButton*>("ActivityNewer");
                auto* older = panel.findChild<QPushButton*>("ActivityOlder");
                if (!newer || !older) { app.quit(); return; }
                if (page == 0) {
                    if (tree->topLevelItemCount() != 25 || !older->isEnabled() || newer->isEnabled() ||
                        !tree->topLevelItem(0)->text(0).contains("page-05")) { app.quit(); return; }
                    ++page; older->click(); return;
                }
                if (page == 1) {
                    if (tree->topLevelItemCount() != 5 || older->isEnabled() || !newer->isEnabled() ||
                        !tree->topLevelItem(0)->text(0).contains("page-00")) { app.quit(); return; }
                    ++page; newer->click(); return;
                }
                if (tree->topLevelItemCount() == 25 && older->isEnabled() && !newer->isEnabled() &&
                    tree->topLevelItem(0)->text(0).contains("page-05")) outcome = 0;
                app.quit(); return;
            }
            const int expected_count = qEnvironmentVariableIntValue("AIDU_ACTIVITY_EXPECTED_COUNT") > 0
                ? qEnvironmentVariableIntValue("AIDU_ACTIVITY_EXPECTED_COUNT") : 2;
            const QString expected_prompt = qEnvironmentVariable("AIDU_ACTIVITY_EXPECTED_PROMPT", "first");
            const QString expected_file = qEnvironmentVariable("AIDU_ACTIVITY_EXPECTED_FILE", "hello.py");
            const QString expected_content = qEnvironmentVariable("AIDU_ACTIVITY_EXPECTED_CONTENT", "fixture contents");
            if (tree->topLevelItemCount() != expected_count) { app.quit(); return; }
            auto* task = tree->topLevelItem(0);
            if (!task->text(0).contains(expected_prompt) || task->childCount() < 3) { app.quit(); return; }
            QTreeWidgetItem* changed = nullptr;
            bool saw_call = false, saw_result = false;
            for (int i = 0; i < task->childCount(); ++i)
                if (task->child(i)->text(0).contains("Changed file")) changed = task->child(i);
                else if (task->child(i)->text(0).contains("tool_call")) saw_call = true;
                else if (task->child(i)->text(0).contains("tool_result")) saw_result = true;
            if (!saw_call || !saw_result || !changed || changed->data(0, Qt::UserRole + 1).toString() != expected_file) { app.quit(); return; }
            tree->itemActivated(changed, 0);
            auto* file = panel.findChild<QPlainTextEdit*>("projectInspectorFile");
            if (!file || !file->toPlainText().contains(expected_content)) { app.quit(); return; }
            const QString capture_dir = qEnvironmentVariable("AIDU_ACTIVITY_CAPTURE_DIR");
            if (!capture_dir.isEmpty()) {
                QDir().mkpath(capture_dir);
                app.processEvents();
                panel.grab().save(capture_dir + "/workspace-activity-wide.png");
                panel.resize(720, 700);
                app.processEvents();
                panel.grab().save(capture_dir + "/workspace-activity-narrow.png");
            }
            panel.resize(480, 700);
            app.processEvents();
            if (panel.width() != 480) { app.quit(); return; }
            if (!capture_dir.isEmpty()) panel.grab().save(capture_dir + "/workspace-activity-compact.png");
            outcome = 0;
            app.quit();
        });
    });
    QTimer::singleShot(10000, &app, &QCoreApplication::quit);
    activity->trigger();
    app.exec();
    ipc.shutdown();
    std::cout << "workspace_activity_result=" << outcome << std::endl;
    return outcome;
}
