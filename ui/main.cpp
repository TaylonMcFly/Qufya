#include "core/config_sync/config_sync.hpp"
#include "core/telemetry/telemetry.hpp"
#include "ui/animation/animation_engine.hpp"
#include "ui/ipc/ui_ipc_client.hpp"
#include "ui/shell/main_window.hpp"
#include "ui/theme/theme_tokens.hpp"
#include "ui/widgets/vram_approval_dialog.hpp"

#include <QAction>
#include <QApplication>
#include <QCommandLineParser>
#include <QDateTime>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QMessageBox>
#include <QPixmap>
#include <QTimer>
#include <QTreeWidgetItemIterator>
#include <filesystem>
#include <iostream>

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#endif

int main(int argc, char** argv) {
    QElapsedTimer boot_clock;
    boot_clock.start();

    // Default 0-VRAM raster startup unless user opts into RHI telemetry graphs
    QApplication app(argc, argv);
    app.setApplicationName("AiDualOS Studio");

    QCommandLineParser parser;
    parser.addHelpOption();
    QCommandLineOption cfg_opt("config", "Path to settings.ini or legacy config.toml", "path", "config.toml");
    QCommandLineOption smoke_opt("smoke-test", "Run automated live UI smoke checks and exit");
    QCommandLineOption live_chat_opt("live-chat", "During --smoke-test, also send a live Gemini chat turn");
    QCommandLineOption project_task_smoke_opt("project-task-smoke", "Submit a project task through the real Qt workspace and exit");
    QCommandLineOption switch_thread_smoke_opt("switch-thread-smoke", "Switch to the second sidebar conversation while the project task runs");
    QCommandLineOption worktree_smoke_opt("worktree-smoke", "Create a worktree through the real sidebar dialog and exit");
    QCommandLineOption project_root_opt("project-root", "Project root for --project-task-smoke", "path");
    QCommandLineOption thread_id_opt("thread-id", "Persistent conversation ID for --project-task-smoke", "id");
    QCommandLineOption prompt_opt("prompt", "Task prompt for --project-task-smoke", "text");
    QCommandLineOption bench_opt("benchmark-capture", "Capture all 10 wide/narrow benchmark screenshots to DIR and exit", "dir");
    parser.addOption(cfg_opt);
    parser.addOption(smoke_opt);
    parser.addOption(live_chat_opt);
    parser.addOption(project_task_smoke_opt);
    parser.addOption(switch_thread_smoke_opt);
    parser.addOption(worktree_smoke_opt);
    parser.addOption(project_root_opt);
    parser.addOption(thread_id_opt);
    parser.addOption(prompt_opt);
    parser.addOption(bench_opt);
    parser.process(app);

    // A portable installation keeps its profiles and history next to the executable.
    // An explicit --config remains relative to the caller's working directory.
    const auto configPath = parser.isSet(cfg_opt) ? parser.value(cfg_opt)
        : QDir(QCoreApplication::applicationDirPath()).filePath("config.toml");
    aidu::config::ConfigSync cfg(configPath.toStdU16String());
    std::string err;
    if (!cfg.load_desktop(err)) {
        qWarning("config load failed: %s", err.c_str());
        if (app.platformName() != "offscreen")
            QMessageBox::critical(nullptr, "AiDualOS settings",
                QString::fromStdString(err) + "\n" + QString::fromStdU16String(cfg.path().u16string()) +
                "\nCheck your settings. If present, settings.ini.bak contains the previous version.");
        return 1;
    }

    app.setStyleSheet(aidu::ui::ThemeTokens::from_config(cfg.snapshot()).to_stylesheet());

    aidu::ui::AnimationEngine anim;
    anim.apply_settings(aidu::ui::AnimationSettings::from_config(cfg.snapshot()));
    aidu::ui::UiIpcClient ipc(cfg);

    aidu::ui::MainWindow win(cfg, ipc, anim);
    const auto apply_theme = [&]() {
        app.setStyleSheet(aidu::ui::ThemeTokens::from_config(cfg.snapshot()).to_stylesheet());
        win.apply_native_window_colors();
    };
    QObject::connect(&win, &aidu::ui::MainWindow::appearance_changed, &win, apply_theme);

    cfg.on_saved([&](const aidu::config::TomlTable&, const std::string&, uint64_t) {
        QMetaObject::invokeMethod(&win, [&]() {
            win.routing_panel()->reload_from_config();
            win.workspace()->reload_from_config();
            win.taskbar()->apply_settings(cfg.snapshot());
            anim.apply_settings(aidu::ui::AnimationSettings::from_config(cfg.snapshot()));
        }, Qt::QueuedConnection);
    });

    win.show();
    win.apply_native_window_colors();
    const qint64 startup_ms = boot_clock.elapsed();

    if (parser.isSet(worktree_smoke_opt)) {
        const QString expected_thread = parser.value(thread_id_opt);
        const QString expected_root = QFileInfo(parser.value(project_root_opt)).absoluteFilePath();
        if (expected_thread.isEmpty() || !QFileInfo(expected_root).isDir()) {
            qWarning("--worktree-smoke requires --thread-id and an existing --project-root");
            ipc.shutdown(); cfg.stop_watching(); return 2;
        }
        QEventLoop loop;
        int result_code = 2;
        bool started = false;
        const bool transfer = qEnvironmentVariableIsSet("AIDU_WORKTREE_TRANSFER_SMOKE");
        QObject::connect(&ipc, &aidu::ui::UiIpcClient::worktree_created, &loop,
                         [&](const QString& thread, const QString& source, const QString&, const QJsonObject& data, const QString& error, bool) {
            if (thread != expected_thread || QFileInfo(source).absoluteFilePath() != expected_root) return;
            if (error.isEmpty() && (transfer ? data.value("staged_in_local").toBool() : !data.value("project_root").toString().isEmpty())) {
                result_code = 0;
                std::cout << "UI_WORKTREE_SMOKE " << QJsonDocument(data).toJson(QJsonDocument::Compact).toStdString() << std::endl;
            } else std::cerr << "UI_WORKTREE_SMOKE error=" << error.toStdString() << std::endl;
            loop.quit();
        });
        if (transfer) QObject::connect(&ipc, &aidu::ui::UiIpcClient::worktree_transfer_preview_received, &loop,
                     [&](const QString&, const QString&, const QJsonObject&, const QString& error) {
            if (!error.isEmpty()) { std::cerr << error.toStdString() << std::endl; loop.quit(); }
        }, Qt::QueuedConnection);
        QObject::connect(&ipc, &aidu::ui::UiIpcClient::thread_loaded, &loop,
                         [&](const QString& thread, const QJsonObject&) {
            if (thread != expected_thread || started) return;
            started = true;
            auto* action = win.sidebar()->worktree_action();
            if (!action || !action->isEnabled()) { loop.quit(); return; }
            QTimer::singleShot(0, &win, [&win, &loop, transfer]() {
                auto* dialog = win.findChild<QDialog*>("WorktreeCreateDialog");
                auto* carry = win.findChild<QCheckBox*>("CarryWorktreeChanges");
                auto* buttons = win.findChild<QDialogButtonBox*>("WorktreeCreateButtons");
                if (!dialog || !carry || !carry->isChecked() || !buttons || !buttons->button(QDialogButtonBox::Ok)) {
                    if (dialog) dialog->reject();
                    loop.quit(); return;
                }
                const QString capture_dir = qEnvironmentVariable("AIDU_WORKTREE_CAPTURE_DIR");
                if (!capture_dir.isEmpty() && QDir().mkpath(capture_dir)) {
                    const QString name = carry->isVisible() ? "create-worktree.png" : "switch-checkout.png";
                    dialog->grab().save(QDir(capture_dir).filePath(name));
                }
                if (!transfer) { buttons->button(QDialogButtonBox::Ok)->click(); return; }
                auto* review = dialog->findChild<QPushButton*>("WorktreeReviewTransfer");
                if (!review) { dialog->reject(); loop.quit(); return; }
                review->click();
            });
            action->trigger();
            if (transfer) return;
            for (auto* send : win.workspace()->findChildren<QPushButton*>()) {
                if (send->objectName() == "ConversationSend" && send->accessibleName() == "Send" && send->isEnabled()) {
                    std::cerr << "UI_WORKTREE_SMOKE send remained enabled during handoff" << std::endl;
                    loop.quit(); return;
                }
            }
        });
        QTimer transfer_accept;
        if (transfer) {
            QObject::connect(&transfer_accept, &QTimer::timeout, &loop, [&] {
                auto* buttons = win.findChild<QDialogButtonBox*>("WorktreeTransferButtons");
                if (!buttons || !buttons->isVisible()) return;
                transfer_accept.stop();
                buttons->button(QDialogButtonBox::Ok)->click();
            });
            transfer_accept.start(25);
        }
        QTimer::singleShot(60000, &loop, &QEventLoop::quit);
        ipc.load_thread(expected_thread);
        loop.exec();
        ipc.shutdown(); cfg.stop_watching();
        return result_code;
    }

    if (parser.isSet(project_task_smoke_opt)) {
        const QString project_root = QFileInfo(parser.value(project_root_opt)).absoluteFilePath();
        const QString thread_id = parser.value(thread_id_opt);
        const QString prompt = parser.value(prompt_opt);
        if (!QFileInfo(project_root).isDir() || thread_id.isEmpty() || prompt.isEmpty()) {
            qWarning("--project-task-smoke requires an existing --project-root, --thread-id, and --prompt");
            ipc.shutdown();
            cfg.stop_watching();
            return 2;
        }
        win.workspace()->set_thread_context(thread_id, project_root);
        win.workspace()->set_active_project_cwd(project_root);
        win.workspace()->load_thread("Project task smoke", {});
        win.workspace()->set_draft_text(prompt);
        win.showNormal();
        QEventLoop chat_loop;
        int chat_result = 2;
        bool switched = false;
        int project_groups = 0;
        QObject::connect(&ipc, &aidu::ui::UiIpcClient::chat_chunk_received, &chat_loop,
                         [&](const QString& kind, const QString&, const QString&, bool is_final, int, const QString&) {
                             if (parser.isSet(switch_thread_smoke_opt) && kind == "task_started" && !switched) {
                                 auto* tree = win.sidebar()->findChild<QTreeWidget*>("ProjectChats");
                                 if (tree) {
                                     project_groups = tree->topLevelItemCount();
                                     for (QTreeWidgetItemIterator item(tree); *item; ++item) {
                                         if ((*item)->parent() && (*item)->data(0, Qt::UserRole).toInt() == 1) {
                                             tree->setCurrentItem(*item);
                                             switched = true;
                                             break;
                                         }
                                     }
                                 }
                             }
                             if (!is_final) return;
                             chat_result = kind == "done" ? 0 : 2;
                             if (parser.isSet(switch_thread_smoke_opt)) QTimer::singleShot(300, &chat_loop, &QEventLoop::quit);
                             else chat_loop.quit();
                         });
        QTimer::singleShot(0, &win, [&win]() {
            for (auto* button : win.workspace()->findChildren<QPushButton*>()) {
                if (button->objectName() == "ConversationSend" && button->accessibleName() == "Send" && button->isEnabled()) {
                    button->click();
                    return;
                }
            }
        });
        QTimer::singleShot(90000, &chat_loop, &QEventLoop::quit);
        chat_loop.exec();
        if (parser.isSet(switch_thread_smoke_opt)) {
            const QString visible = win.workspace()->transcript_text();
            const bool isolated = switched && visible.contains("DESTINATION_MARKER") && !visible.contains(prompt)
                                  && !visible.contains("SOURCE_RESULT_MARKER");
            std::cout << "UI_THREAD_SWITCH_SMOKE isolated=" << isolated << std::endl;
            std::cout << "UI_PROJECT_GROUPS count=" << project_groups << std::endl;
            if (!isolated) chat_result = 2;
        }
        std::cout << "UI_PROJECT_TASK_SMOKE result=" << (chat_result == 0 ? "done" : "failed")
                  << " project=\"" << project_root.toStdString() << "\" thread=" << thread_id.toStdString()
                  << " transcript_chars=" << win.workspace()->transcript_text().size() << std::endl;
        ipc.shutdown();
        cfg.stop_watching();
        return chat_result;
    }

    if (parser.isSet(bench_opt)) {
        const QString out_dir = parser.value(bench_opt);
        QDir().mkpath(out_dir);

        auto pump = [](int ms) {
            QEventLoop ev;
            QTimer::singleShot(ms, &ev, &QEventLoop::quit);
            ev.exec();
        };

        auto grab_pair = [&](const QString& id, auto&& pre_narrow_fn) {
            win.resize(1440, 900);
            pump(220);
            win.grab().save(out_dir + "/" + id + "-wide.png");
            pre_narrow_fn();
            win.resize(720, 860);
            pump(220);
            win.grab().save(out_dir + "/" + id + "-narrow.png");
        };

        auto noop = []() {};

        // Wait for live broker + orchestrator + model catalog readiness before grabbing State 01
        bool svc_ready = false, cat_ready = false;
        QEventLoop init_loop;
        QObject::connect(&ipc, &aidu::ui::UiIpcClient::service_status_received, &init_loop,
                         [&](bool b, bool o, const QString&) {
                             svc_ready = (b && o);
                             if (svc_ready && cat_ready) init_loop.quit();
                         });
        QObject::connect(&ipc, &aidu::ui::UiIpcClient::model_catalog_received, &init_loop,
                         [&](const QJsonObject& c) {
                             if (!c.contains("error")) cat_ready = true;
                             if (svc_ready && cat_ready) init_loop.quit();
                         });
        QTimer::singleShot(4000, &init_loop, &QEventLoop::quit);
        ipc.ping_services();
        ipc.fetch_model_catalog();
        init_loop.exec();
        win.workspace()->clear_for_new_thread("AiDualOS 2.0 Architecture Audit");
        pump(300);

        // State 01: Primary Workspace (Idle & Active Project)
        win.set_active_view(0);
        win.show_alert_banner("", false);
        grab_pair("01", noop);

        // State 02: Active Streaming Turn (Real Gemini + Interim Status)
        bool live_chat_ok = false;
        QEventLoop chat_loop;
        QObject::connect(&ipc, &aidu::ui::UiIpcClient::chat_chunk_received, &chat_loop,
                         [&](const QString& kind, const QString&, const QString&, bool is_final, int, const QString&) {
                             if (is_final && kind != "error") live_chat_ok = true;
                             if (is_final) chat_loop.quit();
                         });
        QTimer::singleShot(18000, &chat_loop, &QEventLoop::quit);
        win.workspace()->append_turn("user", "you", "Summarize AiDualOS 2.0 readiness in 2 short bullets.");
        ipc.send_chat("Summarize AiDualOS 2.0 readiness in 2 short bullets.", "high");
        chat_loop.exec();
        grab_pair("02", noop);

        // State 03: Chat model picker with a draft and terminal visible.
        win.resize(1440, 900);
        win.workspace()->set_draft_text("Inspect git diff and benchmark streaming throughput...");
        win.toggle_terminal_drawer(true);
        win.terminal_pane()->run_command("Write-Output 'Terminal context preserved alongside Model Picker'");
        pump(500);
        win.workspace()->open_model_picker();
        pump(220);
        win.grab().save(out_dir + "/03-wide.png");
        win.resize(720, 860);
        win.workspace()->open_model_picker();
        pump(220);
        win.grab().save(out_dir + "/03-narrow.png");
        win.workspace()->close_model_picker();

        // State 04: Persistent Right-Hand Terminal preserving shell output across view switch & resize
        win.set_active_view(0);
        win.toggle_terminal_drawer(true);
        win.terminal_pane()->run_command("git status -sb");
        pump(700);
        grab_pair("04", noop);
        win.toggle_terminal_drawer(false);

        // State 05: Git Changes, Diff & Worktree Merge Flow
        win.set_active_view(1);
        pump(400);
        win.git_panel()->prepare_merge_preview();
        grab_pair("05", noop);

        // State 06: Model Routing Matrix & Live Inline TOML Diff
        win.set_active_view(4);
        win.routing_panel()->set_demo_pending_change(true);
        pump(300);
        grab_pair("06", noop);
        win.routing_panel()->set_demo_pending_change(false);

        // State 07: settings in the current workspace.
        win.set_active_view(5);
        grab_pair("07", noop);

        // State 08: Custom Taskbar / Process Manager
        win.set_active_view(2);
        QEventLoop tel_wait;
        QObject::connect(&ipc, &aidu::ui::UiIpcClient::telemetry_received, &tel_wait,
                         [&](const QVector<aidu::ui::EcosystemItem>&) { tel_wait.quit(); });
        QTimer::singleShot(2500, &tel_wait, &QEventLoop::quit);
        win.taskbar()->show_section(0);
        win.taskbar()->ecosystem()->refresh();
        win.taskbar()->host_os()->refresh();
        tel_wait.exec();
        win.resize(1440, 900);
        pump(250);
        win.grab().save(out_dir + "/08-wide.png");
        win.taskbar()->show_section(1);
        win.resize(720, 860);
        pump(250);
        win.grab().save(out_dir + "/08-narrow.png");

        // State 09: Voice (Kokoro CPU EN/RU) & Integrations Hub
        win.set_active_view(3);
        bool tts_ok = false, hub_ok = false, news_ok = false;
        QEventLoop hub_loop;
        QObject::connect(&ipc, &aidu::ui::UiIpcClient::hub_status_received, &hub_loop,
                         [&](const QJsonObject& r) {
                             if (!r.contains("error")) hub_ok = true;
                             if (hub_ok && tts_ok && news_ok) hub_loop.quit();
                         });
        QObject::connect(&ipc, &aidu::ui::UiIpcClient::kokoro_tts_finished, &hub_loop,
                         [&](const QJsonObject& r) {
                             tts_ok = r.value("ok").toBool();
                             if (hub_ok && tts_ok && news_ok) hub_loop.quit();
                         });
        QObject::connect(&ipc, &aidu::ui::UiIpcClient::news_digest_finished, &hub_loop,
                         [&](const QJsonObject& r) {
                             news_ok = r.value("ok").toBool();
                             if (hub_ok && tts_ok && news_ok) hub_loop.quit();
                         });
        QTimer::singleShot(35000, &hub_loop, &QEventLoop::quit);
        win.hub_panel()->refresh_all();
        win.hub_panel()->trigger_demo_kokoro_tts();
        win.hub_panel()->trigger_demo_news();
        hub_loop.exec();
        pump(350);
        grab_pair("09", noop);

        // State 10: Narrow Split + Actionable Alert Banner + Live VRAM Approval Dialog
        win.set_active_view(0);
        win.show_alert_banner(
            "Web Parsing API is set to placeholder (https://parser.internal.example/v1); fallback active.",
            true, "Fix in Routing");
        auto gpu = aidu::telemetry::query_gpu_readonly();
        aidu::ui::VramApprovalDialog dlg("gguf_moe", "local_gguf_gpt_oss_20b", 5200, gpu.free_vram_mb, &win);
        dlg.adjustSize();
        for (const auto& vp : {std::pair<QString, std::pair<int,int>>{"10-wide", {1440, 900}},
                               std::pair<QString, std::pair<int,int>>{"10-narrow", {720, 860}}}) {
            win.resize(vp.second.first, vp.second.second);
            pump(200);
            QPixmap base = win.grab();
            QPixmap modal = dlg.grab();
            QPainter pt(&base);
            pt.fillRect(base.rect(), QColor(0, 0, 0, 145));
            int dx = qMax(8, (base.width() - modal.width()) / 2);
            int dy = qMax(8, (base.height() - modal.height()) / 2);
            pt.drawPixmap(dx, dy, modal);
            pt.end();
            base.save(out_dir + "/" + vp.first + ".png");
        }

        double rss_mb = 0.0;
#ifdef _WIN32
        PROCESS_MEMORY_COUNTERS_EX pmc{};
        if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
            rss_mb = static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0);
        }
#endif
        QFileInfo fi(QCoreApplication::applicationFilePath());
        QJsonObject m;
        m["pid"] = static_cast<qint64>(QCoreApplication::applicationPid());
        m["binary_path"] = fi.absoluteFilePath();
        m["binary_mtime"] = fi.lastModified().toString(Qt::ISODate);
        m["startup_ms"] = startup_ms;
        m["rss_mb"] = rss_mb;
        m["live_chat_ok"] = live_chat_ok;
        m["kokoro_tts_ok"] = tts_ok;
        m["model_picker_items"] = win.workspace()->model_picker()->item_count();
        m["missing_states"] = QJsonArray{};
        QFile mf(out_dir + "/metrics.json");
        if (mf.open(QIODevice::WriteOnly)) {
            mf.write(QJsonDocument(m).toJson(QJsonDocument::Indented));
        }
        ipc.shutdown();
        cfg.stop_watching();
        return 0;
    }

    if (parser.isSet(smoke_opt)) {
        bool broker_ok = false, orch_ok = false;
        QEventLoop loop;
        QObject::connect(&ipc, &aidu::ui::UiIpcClient::service_status_received, &loop,
                         [&](bool b, bool o, const QString&) {
                             broker_ok = b;
                             orch_ok = o;
                             loop.quit();
                         });
        QTimer::singleShot(2500, &loop, &QEventLoop::quit);
        ipc.ping_services();
        loop.exec();

        QEventLoop tel_loop;
        int eco_rows = 0;
        QObject::connect(&ipc, &aidu::ui::UiIpcClient::telemetry_received, &tel_loop,
                         [&](const QVector<aidu::ui::EcosystemItem>& items) {
                             eco_rows = items.size();
                             tel_loop.quit();
                         });
        QTimer::singleShot(1500, &tel_loop, &QEventLoop::quit);
        win.taskbar()->ecosystem()->refresh();
        tel_loop.exec();
        win.taskbar()->host_os()->refresh();

        win.show_vram_dialog("gguf_moe", "local_gguf_gpt_oss_20b", 5200, true);

        bool chat_ok = !parser.isSet(live_chat_opt);
        if (parser.isSet(live_chat_opt) && orch_ok) {
            QEventLoop chat_loop;
            QObject::connect(&ipc, &aidu::ui::UiIpcClient::chat_chunk_received, &chat_loop,
                             [&](const QString& kind, const QString&, const QString&, bool is_final, int, const QString&) {
                                 if (is_final && kind != "error") chat_ok = true;
                                 if (is_final) chat_loop.quit();
                             });
            QTimer::singleShot(15000, &chat_loop, &QEventLoop::quit);
            ipc.send_chat("Reply with the single word OK.", "low");
            chat_loop.exec();
        }

        bool anim_ok = false;
        anim.animate(32, [&](double p) { if (p >= 1.0) anim_ok = true; });
        QEventLoop anim_loop;
        QTimer::singleShot(120, &anim_loop, &QEventLoop::quit);
        anim_loop.exec();

        std::cout << "UI_SMOKE startup_ms=" << startup_ms
                  << " broker_ok=" << broker_ok
                  << " orch_ok=" << orch_ok
                  << " eco_rows=" << qMax(eco_rows, win.taskbar()->ecosystem()->row_count())
                  << " host_rows=" << win.taskbar()->host_os()->row_count()
                  << " host_backend=\"" << win.taskbar()->host_os()->backend_badge().toStdString() << "\""
                  << " anim_ok=" << anim_ok
                  << " chat_ok=" << chat_ok
                  << std::endl;
        const bool saved = win.routing_panel()->apply_atomic();
        ipc.shutdown();
        cfg.stop_watching();
        return (saved && anim_ok && chat_ok) ? 0 : 2;
    }

    int rc = app.exec();
    ipc.shutdown();
    cfg.stop_watching();
    return rc;
}
