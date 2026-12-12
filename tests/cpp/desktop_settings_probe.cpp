#include "ui/shell/main_window.hpp"
#include "ui/shell/project_history.hpp"
#include "ui/panels/gguf_panel.hpp"
#include "ui/panels/manual_models_panel.hpp"
#include <QComboBox>
#include <QTextBrowser>
#include "ui/panels/terminal_pane.hpp"
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QLineEdit>
#include <QTcpServer>
#include <QTcpSocket>
#include "ui/theme/theme_tokens.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QEventLoop>
#include <QFile>
#include <QJsonDocument>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProcess>
#include "ui/ipc/git_mcp.hpp"
#include <QNetworkProxy>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTimer>
#include <QTreeWidget>
#include <QMouseEvent>
#include <QToolButton>
#include <QScopeGuard>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif
#include <iostream>

using namespace aidu;
using namespace aidu::ui;
#define REQUIRE(x) do { if (!(x)) { std::cerr << "Failed at line " << __LINE__ << ": " #x << std::endl; return 1; } } while (false)

static bool wait_for(std::function<bool()> ready, int timeout = 15000) {
    if (ready()) return true;
    QEventLoop loop;
    QTimer timer;
    QObject::connect(&timer, &QTimer::timeout, &loop, [&] { if (ready()) loop.quit(); });
    QTimer::singleShot(timeout, &loop, &QEventLoop::quit);
    timer.start(30);
    loop.exec();
    return ready();
}

// Drive the actual settings dialogs and the "+" file picker. All data stays in a temporary profile.
static int check_desktop_profiles(MainWindow& window, config::ConfigSync& cfg, QTemporaryDir& temp) {
    auto* panel = window.optimization_panel();
    const auto page = [&](const QString& name) {
        for (auto* button : panel->findChildren<QPushButton*>()) {
            if (button->text() == name) {
                button->click();
                qApp->processEvents();
                return true;
            }
        }
        return false;
    };
    const auto shots = qEnvironmentVariable("AIDU_PROFILE_SCREENSHOTS");
    if (!shots.isEmpty()) REQUIRE(QDir().mkpath(shots));
    const auto capture = [&](QWidget* view, const QString& file) {
        return shots.isEmpty() || view->grab().save(QDir(shots).filePath(file + ".png"));
    };
    QTcpServer server;
    REQUIRE(server.listen(QHostAddress::LocalHost));
    bool valid = false;
    bool uploadStarted = false, bytesReceived = false, polled = false;
    const QString mediaDir = qEnvironmentVariable("AIDU_TEST_MEDIA");
    const bool mediaTest = !mediaDir.isEmpty();
    REQUIRE(!window.findChild<QPushButton*>("ChatBack") && !window.findChild<QPushButton*>("ChatForward"));
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
        auto* s = server.nextPendingConnection();
        QObject::connect(s, &QTcpSocket::readyRead, &server, [&, s, raw = QByteArray{}]() mutable {
            raw += s->readAll();
            auto pos = raw.indexOf("\r\n\r\n");
            if (pos < 0) return;
            const auto hdr = raw.left(pos).toLower();
            const auto port = QByteArray::number(server.serverPort());
            const auto origin = "http://127.0.0.1:" + port;
            const auto respond = [s](QByteArray body, QByteArray extra = {}) {
                s->write("HTTP/1.1 200 OK\r\n" + extra + "Content-Length: " + QByteArray::number(body.size()) +
                         "\r\nConnection: close\r\n\r\n" + body);
                s->disconnectFromHost();
            };
            if (raw.startsWith("POST /upload/v1beta/files ")) {
                if (!raw.mid(pos + 4).contains('}')) return;
                uploadStarted = hdr.contains("x-goog-upload-command: start") &&
                    hdr.contains("x-goog-upload-header-content-type: video/mp4") &&
                    hdr.contains("x-goog-upload-header-content-length: 34603008");
                respond({}, "X-Goog-Upload-URL: " + origin + "/upload-bytes\r\n");
                return;
            }
            if (raw.startsWith("POST /upload-bytes ")) {
                if (raw.size() - pos - 4 < 34603008) return;
                bytesReceived = raw.size() - pos - 4 == 34603008 && hdr.contains("upload, finalize") &&
                    raw.mid(pos + 8, 4) == "ftyp" && raw.endsWith("tail");
                respond(R"({"file":{"name":"files/test123","state":"PROCESSING"}})");
                return;
            }
            if (raw.startsWith("GET /v1beta/files/test123 ")) {
                polled = true;
                respond("{\"name\":\"files/test123\",\"state\":\"ACTIVE\",\"uri\":\"" + origin + "/v1beta/files/test123\"}");
                return;
            }
            for (const auto& line : hdr.split('\n'))
                if (line.startsWith("content-length:") && raw.size() - pos - 4 < line.mid(15).trimmed().toLongLong()) return;
            const auto data = QJsonDocument::fromJson(raw.mid(pos + 4)).object();
            if (raw.startsWith("POST /v1beta/models/gemini-3.1-flash-lite:streamGenerateContent?alt=sse ")) {
                const auto last = data["contents"].toArray().last().toObject()["parts"].toArray();
                const auto media = last.last().toObject()["fileData"].toObject();
                valid = media["fileUri"].toString().toUtf8() == origin + "/v1beta/files/test123" &&
                    media["mimeType"] == "video/mp4" && !raw.contains("large.mp4") && !raw.contains("_upload") &&
                    !raw.contains("local_media") && last.first().toObject()["text"].toString().size() > 300000 &&
                    data["generationConfig"].toObject()["thinkingConfig"].toObject()["includeThoughts"].toBool();
                QByteArray payload = R"(data: {"candidates":[{"content":{"parts":[{"thought":true,"text":"Checking video frames"},{"text":"Large file received"}]},"finishReason":"STOP"}],"usageMetadata":{"promptTokenCount":84321,"totalTokenCount":84335}})";
                respond(payload + "\n\n","Content-Type: text/event-stream\r\n");
                return;
            }
            if (data.isEmpty()) return;
            if (data.contains("generateContentRequest")) {
                const auto request = data["generateContentRequest"].toObject();
                if (!raw.startsWith("POST /v1beta/models/gemini-4-hydrogen:countTokens ") ||
                    request["model"] != "models/gemini-4-hydrogen" ||
                    request["contents"].toArray().last().toObject()["parts"].toArray().size() != 3) {
                    s->disconnectFromHost();
                    return;
                }
                const QByteArray body = R"({"totalTokens":211})";
                s->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " + QByteArray::number(body.size())
                         + "\r\nConnection: close\r\n\r\n" + body);
                s->disconnectFromHost();
                return;
            }
            if (data.contains("contents")) {
                const auto parts = data["contents"].toArray().last().toObject()["parts"].toArray();
                valid = raw.startsWith("POST /v1beta/models/gemini-4-hydrogen:streamGenerateContent?alt=sse ") &&
                        parts.size() == 3 && !raw.contains(temp.path().toUtf8());
                for (int i = 0; i < 2 && valid; ++i) {
                    QFile file(temp.filePath(i ? "blue.mp4" : "tone.wav"));
                    const auto part = parts.at(i + 1).toObject()["inlineData"].toObject();
                    valid &= file.open(QIODevice::ReadOnly) && file.readAll() == QByteArray::fromBase64(part["data"].toString().toLatin1())
                        && part["mimeType"] == (i ? "video/mp4" : "audio/wav");
                }
                QByteArray body = R"(data: {"candidates":[{"content":{"parts":[{"text":"media received"}]},"finishReason":"STOP"}],"usageMetadata":{"promptTokenCount":211,"candidatesTokenCount":2,"thoughtsTokenCount":9,"cachedContentTokenCount":13,"totalTokenCount":222,"promptTokensDetails":[{"modality":"VIDEO","tokenCount":160},{"modality":"AUDIO","tokenCount":38}]}})";
                body += "\n\n";
                s->write("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nContent-Length: " + QByteArray::number(body.size())
                         + "\r\nConnection: close\r\n\r\n" + body);
                s->disconnectFromHost();
                return;
            }
            const auto messages = data["messages"].toArray();
            if (messages.isEmpty()) return;
            const auto prompt = messages.last().toObject()["content"].toString();
            if (prompt.contains("Return exactly one identifier")) {
                respond("data: {\"choices\":[{\"delta\":{\"content\":\"list\"}}]}\n\ndata: [DONE]\n\n",
                        "Content-Type: text/event-stream\r\n");
                return;
            }
            valid = !data.contains("max_tokens") && raw.startsWith("POST /v1/chat/completions ") &&
                    raw.left(pos).toLower().contains("authorization: bearer temporary-fixture") &&
                    data["model"] == "local-echo" && prompt.contains("plain text 42") && prompt.contains("Привет") &&
                    prompt.contains("Кофе") && !prompt.contains("binary.txt") && !prompt.contains(temp.path());
            const QByteArray body = "data: {\"choices\":[{\"delta\":{\"content\":\"files received\"}}]}\n\ndata: [DONE]\n\n";
            s->write("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nContent-Length: " + QByteArray::number(body.size())
                     + "\r\nConnection: close\r\n\r\n" + body);
            s->disconnectFromHost();
        });
    });
    const QString python = qEnvironmentVariable("AIDU_TEST_SAFETENSORS_PYTHON");
    const QString weights = qEnvironmentVariable("AIDU_TEST_SAFETENSORS_FOLDER");
    const bool run_weights = !weights.isEmpty() && !python.isEmpty();
    const auto write = [&](const QString& name, const QByteArray& bytes) {
        QFile out(temp.filePath(name));
        return out.open(QIODevice::WriteOnly) && out.write(bytes) == bytes.size();
    };
    if (!run_weights) {
        REQUIRE(write("model.safetensors", "fixture") && write("config.json", "{}"));
    }
    const auto add = [&](ChatProviderPanel* provider, bool local) {
        auto* button = provider->findChild<QPushButton*>("ProfileAdd");
        if (!button || !button->isVisible() || !button->isEnabled()) return false;
        bool filled = false;
        QTimer::singleShot(0, provider, [&] {
            auto* dialog = provider->findChild<QDialog*>("ProfileEditor");
            if (!dialog) return;
            auto* model = dialog->findChild<QLineEdit*>("ProfileModel");
            auto* endpoint = dialog->findChild<QLineEdit*>("ProfileEndpoint");
            auto* box = dialog->findChild<QDialogButtonBox*>();
            if (!model || !endpoint || !box) { dialog->reject(); return; }
            auto* context = dialog->findChild<QLineEdit*>("ProfileContext");
            if (!context || !context->text().isEmpty() || context->placeholderText() != "Auto") { dialog->reject(); return; }
            context->setText("4096");
            if (!local) context->clear();
            if (local) {
                endpoint->setText(run_weights ? python : QCoreApplication::applicationFilePath());
                model->setText('"' + QDir::toNativeSeparators(run_weights ? QDir(weights).filePath("model.safetensors")
                                                                         : temp.filePath("model.safetensors")) + '"');
            } else {
                endpoint->setText(QString("http://127.0.0.1:%1/v1/chat/completions/").arg(server.serverPort()));
                model->setText("local-echo");
                auto* method = dialog->findChild<QComboBox*>("ProfileAuthentication");
                auto* key = dialog->findChild<QLineEdit*>("ProfileSessionKey");
                if (!method || !key) { dialog->reject(); return; }
                method->setCurrentIndex(method->findData("session"));
                if (!key->isVisible() || key->echoMode() != QLineEdit::Password) { dialog->reject(); return; }
                key->setText("temporary-fixture");
            }
            dialog->layout()->activate();
            if (!capture(dialog, local ? "safetensors" : "api")) { dialog->reject(); return; }
            box->button(QDialogButtonBox::Save)->click();
            filled = dialog->result() == QDialog::Accepted;
            if (!filled) dialog->reject();
        });
        button->click();
        qApp->processEvents();
        return filled && !provider->chat_models().empty();
    };
    REQUIRE(page("Models") && page("API providers"));
    auto* api = panel->findChild<ChatProviderPanel*>("ApiProfiles");
    REQUIRE(api && add(api, false));
    const auto id = api->chat_models().last().first;
    REQUIRE(api->chat_blocker(id).isEmpty());
    REQUIRE(capture(&window, "api-saved"));
    REQUIRE(page("Safetensors"));
    auto* local = panel->findChild<ChatProviderPanel*>("SafetensorsProfiles");
    REQUIRE(local && add(local, true));
    const auto local_id = local->chat_models().last().first;
    REQUIRE(local->chat_blocker(local_id).isEmpty());
    config::ConfigSync reloaded(cfg.path());
    std::string error;
    REQUIRE(reloaded.load_desktop(error));
    ManualModelsPanel api_again(reloaded, ManualModelsPanel::Source::Api, nullptr);
    ManualModelsPanel weights_again(reloaded, ManualModelsPanel::Source::Safetensors, nullptr);
    REQUIRE(api_again.chat_models() == api->chat_models() && !api_again.chat_blocker(id).isEmpty());
    REQUIRE(weights_again.chat_models() == local->chat_models());
    REQUIRE(api_again.chat_context(id) == -1 && weights_again.chat_context(local_id) == 4096);
    const auto profile_settings = reloaded.snapshot();
    const auto* stored = config::get_by_dotted_key(profile_settings, "ui.api." + config::ConfigSync::active_os_key() + ".profiles");
    REQUIRE(stored && stored->is_array() && !stored->as_array()->empty() && !stored->as_array()->back().as_table()->contains("context"));
#ifdef Q_OS_WIN
    QString testVariable;
    auto cleanup = qScopeGuard([&] {
        if (testVariable.isEmpty()) return;
        RegDeleteKeyValueW(HKEY_CURRENT_USER, L"Environment", reinterpret_cast<const wchar_t*>(testVariable.utf16()));
        SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, reinterpret_cast<LPARAM>(L"Environment"),
                            SMTO_ABORTIFHUNG, 150, nullptr);
    });
    if (qEnvironmentVariableIsSet("AIDU_TEST_USER_ENV")) {
        REQUIRE(page("API providers"));
        auto* edit = api->findChild<QPushButton*>("ProfileEdit");
        REQUIRE(edit && edit->isEnabled());
        QTimer::singleShot(0, api, [&] {
            auto* editor = api->findChild<QDialog*>("ProfileEditor");
            if (!editor) return;
            auto* method = editor->findChild<QComboBox*>("ProfileAuthentication");
            method->setCurrentIndex(method->findData("user_env"));
            editor->findChild<QLineEdit*>("ProfileSessionKey")->setText("temporary-fixture");
            qApp->processEvents();
            capture(editor, "windows-env");
            editor->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Save)->click();
            if (editor->result() != QDialog::Accepted) editor->reject();
        });
        edit->click();
        const auto settings = cfg.snapshot();
        const auto* entries = config::get_by_dotted_key(settings, "ui.api." + config::ConfigSync::active_os_key() + ".profiles");
        REQUIRE(entries && entries->is_array() && !entries->as_array()->empty());
        const auto& record = *entries->as_array()->back().as_table();
        const auto variable = QString::fromStdString(std::get<std::string>(record.at("key_variable").data));
        REQUIRE(variable.startsWith("AIDU_API_") && variable.size() == 41);
        testVariable = variable;
        REQUIRE(reloaded.load_desktop(error));
        api_again.reload_from_config();
        REQUIRE(api_again.chat_blocker(id).isEmpty());
        std::cout << "Windows ENV profile saved and reloaded without a session key" << std::endl;
    }
#endif
    for (const auto& name : {"settings.ini", "settings.ini.bak"}) {
        QFile settings(temp.filePath(name));
        REQUIRE(settings.open(QIODevice::ReadOnly) && !settings.readAll().contains("temporary-fixture"));
    }
    window.set_active_view(0);
    auto* workspace = window.workspace();
    workspace->set_thread_context("profile-probe", temp.path());
    workspace->focus_new_chat();
    workspace->open_model_picker();
    qApp->processEvents();
    auto* models = workspace->findChild<QListWidget*>("ChatModelChoices");
    REQUIRE(models && models->count() == 2);
    for (int i = 0; i < models->count(); ++i) {
        auto* row = models->item(i);
        if (row->data(Qt::UserRole) == id) { models->itemClicked(row); break; }
    }
    auto* more = workspace->findChild<QPushButton*>("ComposerAddFiles");
    REQUIRE(more && more->isVisible());
    REQUIRE(write("обычный.txt", "plain text 42") && write("wide.txt", QByteArray::fromHex("fffe1f0440043804320435044204")));
#ifdef _WIN32
    REQUIRE(write("legacy.txt", QByteArray::fromHex("caeef4e5")));
#else
    REQUIRE(write("legacy.txt", QString("Кофе").toUtf8()));
#endif
    REQUIRE(write("binary.txt", QByteArray::fromHex("00017fff")));
    const auto attach = [&](const char* name) -> int {
        more->click();
        QPointer<QMenu> menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        REQUIRE(menu);
        auto* action = menu->findChild<QAction*>("ComposerAttachFiles");
        REQUIRE(action);
        QTimer watchdog;
        watchdog.setSingleShot(true);
        QObject::connect(&watchdog, &QTimer::timeout, workspace, [workspace] {
            if (auto* picker = workspace->findChild<QFileDialog*>("ComposerAttachmentPicker")) picker->reject();
        });
        watchdog.start(2000);
        QTimer::singleShot(0, workspace, [&, name] {
            if (auto* picker = workspace->findChild<QFileDialog*>("ComposerAttachmentPicker")) {
                picker->selectFile(temp.filePath(QString::fromUtf8(name)));
                static_cast<QDialog*>(picker)->accept();
            }
        });
        action->trigger();
        if (menu) menu->close();
        return 0;
    };
    for (const auto& name : {"binary.txt", "обычный.txt", "wide.txt", "legacy.txt"}) REQUIRE(attach(name) == 0);
    workspace->set_draft_text("Read these files");
    qApp->processEvents();
    REQUIRE(capture(&window, "text-files"));
    auto* send = workspace->findChild<QPushButton*>("ConversationSend");
    REQUIRE(send && send->isEnabled());
    send->click();
    REQUIRE(wait_for([&] { return workspace->transcript_text().contains("files received"); }, 5500));
    REQUIRE(valid);
    std::cout << "API + Safetensors add, session key isolation, reload and composer text file delivery passed\n";
    if (mediaTest) {
        using namespace aidu::config;
        auto snap = cfg.snapshot();
        auto apiKey = "ui.api." + ConfigSync::active_os_key() + ".profiles";
        auto records = *get_by_dotted_key(snap, apiKey)->as_array();
        records.emplace_back(TomlTable{
            {"id",TomlValue(std::string("api:hydrogen"))},{"name",TomlValue(std::string("Hydrogen (local test)"))},
            {"model",TomlValue(std::string("gemini-4-hydrogen"))},{"protocol",TomlValue(std::string("gemini"))},
            {"endpoint",TomlValue("http://127.0.0.1:" + std::to_string(server.serverPort()) + "/v1beta")}});
        set_by_dotted_key(snap, apiKey, TomlValue(records));
        REQUIRE(cfg.save_atomic(snap,error));
        static_cast<ManualModelsPanel*>(api)->reload_from_config();
        workspace->restore_profile_thread("api:hydrogen");
        for (const auto& name : {"tone.wav","blue.mp4"}) {
            REQUIRE(QFile::copy(QDir(mediaDir).filePath(name),temp.filePath(name)));
            REQUIRE(attach(name) == 0);
        }
        workspace->set_draft_text("Describe the audio and video.");
        qApp->processEvents();
        REQUIRE(capture(&window,"media-draft"));
        workspace->restore_profile_thread(id);
        send->click();
        REQUIRE(workspace->transcript_text().contains("media received") == false && send->isEnabled());
        workspace->restore_profile_thread("api:hydrogen");
        valid = false;
        auto* context = workspace->findChild<QToolButton*>("ChatContext");
        REQUIRE(context);
        context->click();
        auto* info = workspace->findChild<QDialog*>("ChatModelInfo");
        REQUIRE(info);
        auto* count = info->findChild<QPushButton*>("CountWithGemini");
        REQUIRE(count);
        count->click();
        REQUIRE(wait_for([&] { return context->text() == "211"; }, 5000));
        REQUIRE(capture(info, "gemini-count"));
        info->close();
        qApp->processEvents();
        send->click();
        REQUIRE(wait_for([&] {return workspace->transcript_text().contains("media received");},8000));
        REQUIRE(valid);
        const auto transcript = workspace->transcript_text();
        std::cout << transcript.toStdString() << std::endl;
        REQUIRE(transcript.contains("222 total") && transcript.contains("38 audio") && transcript.contains("160 video")
                && transcript.contains("9 reasoning") && transcript.contains("13 cached"));
        REQUIRE(!QJsonDocument(workspace->export_turns()).toJson().contains("UklGR"));
        REQUIRE(context->text() == "222");
        REQUIRE(capture(&window,"media-response"));
        records.emplace_back(TomlTable{
            {"id",TomlValue(std::string("api:flash"))},{"name",TomlValue(std::string("Gemini Flash Lite (local test)"))},
            {"model",TomlValue(std::string("gemini-3.1-flash-lite"))},{"protocol",TomlValue(std::string("gemini"))},
            {"endpoint",TomlValue("http://127.0.0.1:" + std::to_string(server.serverPort()) + "/v1beta")}});
        set_by_dotted_key(snap, apiKey, TomlValue(records));
        REQUIRE(cfg.save_atomic(snap,error));
        static_cast<ManualModelsPanel*>(api)->reload_from_config();
        workspace->restore_profile_thread("api:flash");
        REQUIRE(QFile::copy(temp.filePath("blue.mp4"),temp.filePath("large.mp4")));
        QFile big(temp.filePath("large.mp4"));
        REQUIRE(big.open(QIODevice::ReadWrite) && big.resize(33 * 1024 * 1024) && big.seek(big.size()-4) && big.write("tail")==4);
        big.close();
        REQUIRE(write("large.txt",QByteArray("xyz abc ").repeated(40000)));
        REQUIRE(attach("large.txt") == 0 && attach("large.mp4") == 0);
        workspace->set_draft_text("Review video and text.");
        REQUIRE(!uploadStarted && send->isEnabled());
        valid = false;
        send->click();
        REQUIRE(wait_for([&] {return workspace->transcript_text().contains("Large file received");},12000));
        REQUIRE(uploadStarted && bytesReceived && polled && valid);
        auto* browser = workspace->findChild<QTextBrowser*>("ConversationTranscript");
        REQUIRE(browser && browser->toPlainText().contains("Reasoning") && !browser->toPlainText().contains("Checking video frames"));
        const auto turns = workspace->export_turns();
        REQUIRE(!QJsonDocument(turns).toJson().contains("local_media") && !QJsonDocument(turns).toJson().contains("upload-bytes"));
        browser->anchorClicked(QUrl("aidu-reasoning:/" + QString::number(turns.size()-1)));
        REQUIRE(browser->toPlainText().contains("Checking video frames") && capture(&window, "large-media"));
        std::cout << "PASS Gemini 33 MiB upload, 320000 byte text, polling, URI, usage and expandable summary" << std::endl;
        std::cout << "PASS Gemini audio and video bytes, switching, usage and session history" << std::endl;
    }
    if (run_weights) {
        bool finished = false;
        QString answer, problem;
        local->send_chat(local_id, {QJsonObject{{"role", "user"}, {"content", "world"}}}, 1,
            [&](const QString& s, bool) { answer += s; },
            [&](const QJsonObject&, const QString& err) { problem = err; finished = true; });
        REQUIRE(wait_for([&] { return finished; }, 180000));
        if (!problem.isEmpty()) std::cerr << problem.toStdString() << std::endl;
        REQUIRE(problem.isEmpty() && answer.contains("hello"));
        std::cout << "Qt Safetensors CPU generation passed\n";
    }
    window.set_active_view(5);
    REQUIRE(page("Integrations") && page("Plugins") && page("MCP"));
    auto* enable = panel->findChild<QCheckBox*>("EnableGitMcp");
    auto* test = panel->findChild<QPushButton*>("TestGitMcp");
    auto* result = panel->findChild<QLabel*>("GitMcpResult");
    REQUIRE(enable && enable->isVisible() && test && result && !enable->isChecked());
    enable->click();
    REQUIRE(reloaded.load_desktop(error));
    const auto enabled = reloaded.snapshot();
    const auto* flag = config::get_by_dotted_key(enabled, "mcp.servers.git.enabled");
    REQUIRE(flag && flag->is_bool() && std::get<bool>(flag->data));
    window.set_active_view(0);
    auto* sidebar = window.sidebar();
    auto* addProject = sidebar->findChild<QPushButton*>("AddProject");
    auto* tree = sidebar->findChild<QTreeWidget*>("ProjectChats");
    REQUIRE(addProject && tree);
    const auto newChat = [&](QString root = {}) {
        sidebar->new_thread_requested();
        QPointer<QMenu> menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (!menu || menu->objectName() != "NewChatDestination") return false;
        if (!capture(&window,"new-chat")) return false;
        if (!capture(menu,"new-chat-options")) return false;
        for (auto* action : menu->actions()) {
            if (root.isEmpty() ? action->objectName() == "NewPlainChat" :
                project_key(action->data().toString()) == project_key(root)) {
                action->trigger();
                if (menu) menu->close();
                return true;
            }
        }
        return false;
    };
    const bool mcpTest = !qEnvironmentVariableIsEmpty("AIDU_TEST_GIT_MCP");
    const auto create = [&](QString folder, QString title, bool existing, bool useGit) {
        bool done = false;
        QTimer::singleShot(0, &window, [&] {
            auto* editor = window.findChild<QDialog*>("ProjectDialog");
            if (!editor) return;
            editor->findChild<QComboBox*>("ProjectMode")->setCurrentIndex(existing ? 1 : 0);
            editor->findChild<QLineEdit*>("ProjectFolder")->setText(folder);
            auto* field = editor->findChild<QLineEdit*>("ProjectName");
            auto* submit = editor->findChild<QPushButton*>("SaveProject");
            if (!existing) {
                field->setText("../invalid");
                submit->click();
                if (editor->result() == QDialog::Accepted) return;
                editor->findChild<QCheckBox*>("InitializeGit")->setChecked(mcpTest);
            }
            field->setText(title);
            editor->findChild<QCheckBox*>("ProjectGitMcp")->setChecked(useGit);
            qApp->processEvents();
            if (!existing) capture(editor, "project-create");
            submit->click();
            done = editor->result() == QDialog::Accepted;
            if (!done) {
                std::cerr << editor->findChild<QLabel*>("ProjectMcpResult")->text().toStdString() << std::endl;
                editor->reject();
            }
        });
        addProject->click();
        qApp->processEvents();
        return done;
    };
    const auto first = temp.filePath("Проект A");
    REQUIRE(create(temp.path(), "Проект A", false, false));
    REQUIRE(QDir(first).exists() && project_key(workspace->current_project_folder()) == project_key(first));
    REQUIRE(reloaded.load_desktop(error) && project_profiles(reloaded.snapshot()).size() == 1);
    REQUIRE(!project_git_enabled(reloaded.snapshot(), first));
    REQUIRE(tree->topLevelItemCount() && tree->topLevelItem(0)->text(0) == "Проект A" && !tree->topLevelItem(0)->isHidden());
    REQUIRE(capture(&window, "project-sidebar"));
    std::cout << "Project creation, path validation, empty sidebar project, INI reload and Git override passed" << std::endl;
    if (!mcpTest) {
        QTimer::singleShot(0, &window, [&] {
            auto* editor = window.findChild<QDialog*>("ProjectDialog");
            if (!editor) return;
            if (auto* forget = editor->findChild<QPushButton*>("ForgetProject")) forget->click();
            if (editor->result() != QDialog::Accepted) editor->reject();
        });
        sidebar->project_settings_requested(first);
        REQUIRE(reloaded.load_desktop(error) && project_profiles(reloaded.snapshot()).isEmpty() && QDir(first).exists());
        std::cout << "Removing project registration preserved the folder" << std::endl;
        REQUIRE(create(first, "Project A", true, false));
        const auto createChat = [&](QString title) {
            sidebar->project_chat_requested(first);
            workspace->profile_thread_started(workspace->current_thread_id(), id);
            workspace->prompt_submitted(title);
            return workspace->current_thread_id();
        };
        REQUIRE(newChat(first) && !workspace->current_project_folder().isEmpty());
        REQUIRE(write("Проект A/terminal-proof.txt","ok"));
        auto* terminal = window.findChild<TerminalPane*>();
        REQUIRE(terminal);
        workspace->restore_profile_thread(id);
        workspace->set_draft_text("Please list this folder.");
        more->click();
        QPointer<QMenu> actions = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        REQUIRE(actions);
        auto* ask = actions->findChild<QAction*>("ChooseTerminalCommand");
        REQUIRE(ask && ask->isEnabled());
        int approvals = 0;
        QTimer approve;
        QObject::connect(&approve, &QTimer::timeout, &window, [&] {
            auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            if (!box || !box->button(QMessageBox::Yes)) return;
            if (box->objectName() == "ConfirmInspection") capture(box,"terminal-approval");
            ++approvals;
            box->button(QMessageBox::Yes)->click();
        });
        approve.start(40);
        ask->trigger();
        if (actions) actions->close();
        REQUIRE(wait_for([&] {return terminal->output_text().contains("terminal-proof.txt");},9000));
        approve.stop();
        REQUIRE(approvals == 2);
        auto* share = terminal->findChild<QPushButton*>("TerminalToChat");
        REQUIRE(share && share->isVisible());
        share->click();
        REQUIRE(QJsonDocument(workspace->composer_drafts(workspace->current_thread_id())).toJson().contains("terminal-proof.txt"));
        REQUIRE(capture(&window,"terminal-shared"));
        REQUIRE(newChat() && !terminal->output_text().contains("terminal-proof.txt"));
        REQUIRE(newChat(first) && terminal->output_text().contains("terminal-proof.txt"));
        workspace->show_terminal(false);
        std::cout << "PASS command selected by model fixture, real shell, terminal attachment and thread isolation" << std::endl;
        const auto removeId = createChat("Remove this chat");
        const auto keepId = createChat("Keep this chat");
        REQUIRE(removeId != keepId);
        REQUIRE(newChat());
        REQUIRE(workspace->current_project_folder().isEmpty());
        workspace->profile_thread_started(workspace->current_thread_id(), id);
        workspace->prompt_submitted("Plain conversation");
        auto items = tree->findItems("Plain conversation", Qt::MatchExactly | Qt::MatchRecursive);
        REQUIRE(items.size() == 1 && items.first()->parent()->text(0) == "Chats");
        sidebar->project_open_requested(first);
        REQUIRE(workspace->current_thread_id() == keepId && capture(&window, "split-chats"));
        auto* select = sidebar->findChild<QPushButton*>("SelectSessions");
        auto* button = sidebar->findChild<QPushButton*>("DeleteSelected");
        REQUIRE(select && button);
        select->click();
        qApp->processEvents();
        REQUIRE(button->isVisible() && !button->isEnabled());
        const auto mark = [&](QString title) {
            const auto rows = tree->findItems(title, Qt::MatchExactly | Qt::MatchRecursive);
            if (rows.isEmpty()) return false;
            auto* item = rows.first();
            tree->scrollToItem(item);
            const QPointF pos(tree->visualItemRect(item).center());
            QMouseEvent press(QEvent::MouseButtonPress, pos, tree->viewport()->mapToGlobal(pos),
                              Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(tree->viewport(), &press);
            return item->checkState(0) == Qt::Checked;
        };
        REQUIRE(mark("Remove this chat") && mark("Plain conversation") && button->isEnabled());
        REQUIRE(workspace->current_thread_id() == keepId && capture(&window,"select-sessions"));
        select->click();
        const auto removeSelection = [&](QString chat, QString project, bool confirm) {
            sidebar->begin_selection(chat, project);
            if (!button->isVisible() || !button->isEnabled()) return false;
            bool opened = false;
            QTimer::singleShot(0, &window, [&] {
                auto* modal = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
                if (!modal) return;
                opened = true;
                modal->button(confirm ? QMessageBox::Yes : QMessageBox::Cancel)->click();
            });
            button->click();
            if (!confirm) sidebar->end_selection();
            return opened;
        };
        const auto listed = [&](QString title) { return !tree->findItems(title, Qt::MatchExactly | Qt::MatchRecursive).empty(); };
        REQUIRE(removeSelection(removeId, {}, false) && listed("Remove this chat") && listed("Keep this chat"));
        REQUIRE(removeSelection(removeId, {}, true) && !listed("Remove this chat") && listed("Keep this chat"));
        REQUIRE(workspace->current_thread_id() == keepId);
        REQUIRE(write("Проект A/keep.txt", "fixture"));
        REQUIRE(removeSelection({}, first, true) && !listed("Keep this chat") && listed("Plain conversation"));
        REQUIRE(workspace->current_thread_id() != keepId && QFileInfo::exists(temp.filePath("Проект A/keep.txt")));
        REQUIRE(reloaded.load_desktop(error) && project_profiles(reloaded.snapshot()).isEmpty());
        QFile history(temp.filePath("var/state/ui_threads.json"));
        REQUIRE(history.open(QIODevice::ReadOnly));
        const auto bytes = history.readAll();
        REQUIRE(!bytes.contains(removeId.toUtf8()) && !bytes.contains(keepId.toUtf8()));
        std::cout << "Selective chat deletion, cancellation, project removal and file retention passed" << std::endl;

        return 0;
    }
    REQUIRE(ProjectMcp::repository(first));
    qApp->setProperty("isolatedMcpTestBase", qEnvironmentVariable("AIDU_TEST_GIT_MCP"));
    bool freshDone = false, freshOk = false;
    auto* freshCheck = new ProjectMcp(panel);
    freshCheck->run(first, "git_status", [&](QString status, QString errorText) {
        freshOk = errorText.isEmpty() && !status.isEmpty();
        freshDone = true;
    });
    REQUIRE(wait_for([&] { return freshDone; }, 50000) && freshOk);
    std::cout << "Real MCP on newly initialized Git project passed" << std::endl;
    const QString root = temp.filePath("Git проект");
    REQUIRE(QDir().mkpath(root));
    const auto git = [&](QStringList args) {
        QProcess proc;
        proc.setWorkingDirectory(root);
        proc.start("git", QStringList{"-c","user.name=Test","-c","user.email=test@example.invalid",
                                      "-c","commit.gpgsign=false","-c","core.hooksPath=" + QProcess::nullDevice()} + args);
        return proc.waitForFinished(12000) && proc.exitCode() == 0;
    };
    REQUIRE(git({"init","-q"}) && write("Git проект/notes.txt","fixture\n") && git({"add","notes.txt"}) &&
            git({"commit","-qm","Initial notes"}) && write("Git проект/notes.txt","staged proof\n") &&
            git({"add","notes.txt"}) && write("Git проект/notes.txt","unstaged proof\n") &&
            write("Git проект/orbit-572.txt","new file\n"));
    const bool dcTest = qEnvironmentVariableIsSet("AIDU_TEST_DESKTOP_COMMANDER");
    if (dcTest) REQUIRE(write("Git проект/.env", "private fixture"));
    REQUIRE(create(root, "Project B", true, true));
    REQUIRE(reloaded.load_desktop(error) && project_profiles(reloaded.snapshot()).size() == 2);
    REQUIRE(project_git_enabled(reloaded.snapshot(), root) && !project_git_enabled(reloaded.snapshot(), first));
    REQUIRE(project_key(workspace->current_project_folder()) == project_key(root));
    const auto secondId = workspace->current_thread_id();
    sidebar->project_open_requested(first);
    REQUIRE(workspace->current_thread_id() != secondId && project_key(workspace->current_project_folder()) == project_key(first));
    sidebar->project_chat_requested(root);
    REQUIRE(workspace->current_thread_id() == secondId);
    bool verified = false;
    QTimer::singleShot(0, &window, [&] {
        auto* editor = window.findChild<QDialog*>("ProjectDialog");
        if (!editor) return;
        auto* check = editor->findChild<QPushButton*>("TestProjectMcp");
        check->click();
        auto* preview = editor->findChild<QPlainTextEdit*>("ProjectMcpPreview");
        const bool ready = wait_for([&] { return check->isEnabled(); }, 50000);
        qApp->processEvents();
        verified = ready && preview->toPlainText().contains("orbit-572.txt") && capture(editor, "project-mcp") &&
            preview->geometry().bottom() < editor->findChild<QDialogButtonBox*>()->geometry().top();
        if (dcTest) {
            editor->findChild<QCheckBox*>("ProjectDesktopCommander")->setChecked(true);
            auto* dc = editor->findChild<QPushButton*>("TestDesktopCommander");
            dc->click();
            verified &= wait_for([&] { return dc->isEnabled(); }, 50000);
            qApp->processEvents();
            std::cout << editor->findChild<QLabel*>("ProjectMcpResult")->text().toStdString() << std::endl;
            verified &= capture(editor, "desktop-mcp") && preview->toPlainText().contains("orbit-572.txt")
                        && !preview->toPlainText().contains(".env") && !preview->toPlainText().contains(".git");
        }
        editor->findChild<QLineEdit*>("ProjectName")->setText("Project B renamed");
        editor->findChild<QPushButton*>("SaveProject")->click();
        if (editor->result() != QDialog::Accepted) editor->reject();
    });
    sidebar->project_settings_requested(root);
    REQUIRE(verified && tree->topLevelItem(0)->text(0) == "Project B renamed");
    if (dcTest) {
        REQUIRE(project_desktop_enabled(cfg.snapshot(), root) && !project_desktop_enabled(cfg.snapshot(), first));
        const auto checkDesktop = [&](QString operation, QString path, bool allowed) {
            bool finished = false, ok = false;
            auto* req = new ProjectMcp(panel);
            req->run_desktop(root, operation, path, [&](QString data, QString issue) {
                ok = allowed ? issue.isEmpty() && data.contains("unstaged proof") : !issue.isEmpty() && data.isEmpty();
                if (!ok) std::cerr << issue.toStdString() << std::endl;
                finished = true;
            });
            return wait_for([&] { return finished; }, 50000) && ok;
        };
        REQUIRE(checkDesktop("read_file", root + "/notes.txt", true));
        REQUIRE(checkDesktop("read_file", temp.filePath("settings.ini"), false));
        REQUIRE(checkDesktop("read_file", root + "/.env", false));
        REQUIRE(checkDesktop("start_process", {}, false));
        REQUIRE(checkDesktop("write_file", root + "/notes.txt", false));
        workspace->restore_profile_thread(id);
        more->click();
        QPointer<QMenu> popup = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        REQUIRE(popup);
        auto* dcMenu = popup->findChild<QMenu*>("ComposerDesktopCommander");
        REQUIRE(dcMenu && dcMenu->actions().size() == 3);
        dcMenu->actions().first()->trigger();
        if (popup) popup->close();
        REQUIRE(wait_for([&] {
            for (auto* chip : workspace->findChildren<QPushButton*>("ComposerAttachmentPreview"))
                if (chip->isVisible() && chip->text() == "list_directory.txt") return true;
            return false;
        }, 50000));
        REQUIRE(capture(&window, "desktop-draft"));
        std::cout << "Desktop Commander list, read, composer preview, project isolation, private file, write and process rejection passed" << std::endl;
    }
    REQUIRE(capture(&window, "project-switch"));
    std::cout << "Independent project settings, draft recovery, rename and real project MCP status passed" << std::endl;
    window.set_active_view(5);
    workspace->set_thread_context("mcp-test", root);
    test->click();
    REQUIRE(wait_for([&] { return test->isEnabled(); }, 50000));
    std::cout << result->text().toStdString() << std::endl;
    auto* status_view = panel->findChild<QPlainTextEdit*>("GitMcpStatusPreview");
    REQUIRE(status_view && status_view->toPlainText().contains("orbit-572.txt") && result->text().contains("4 read-only"));
    qApp->processEvents();
    REQUIRE(capture(&window, "mcp"));
    if (dcTest) {
        auto* dc = panel->findChild<QCheckBox*>("EnableDesktopCommander");
        auto* probe = panel->findChild<QPushButton*>("SettingsTestDesktopCommander");
        REQUIRE(dc && dc->isVisible() && dc->isChecked() && probe && probe->isEnabled());
        dc->click();
        REQUIRE(reloaded.load_desktop(error) && !project_desktop_enabled(reloaded.snapshot(), root));
        dc->click();
        REQUIRE(reloaded.load_desktop(error) && project_desktop_enabled(reloaded.snapshot(), root));
        probe->click();
        REQUIRE(wait_for([&] { return probe->isEnabled(); }, 50000));
        REQUIRE(status_view->toPlainText().contains("orbit-572.txt") && !status_view->toPlainText().contains(".env"));
        REQUIRE(capture(&window, "settings-commander"));
        std::cout << "Desktop Commander project toggle, persistence and local preview passed" << std::endl;
    }
    const auto verify = [&](QString name, QString expected, bool rejected) {
        bool ok = false, finished = false;
        auto* req = new ProjectMcp(panel);
        req->run(root, name, [&](QString data, QString issue) {
            ok = rejected ? !issue.isEmpty() : issue.isEmpty() && data.contains(expected);
            if (!ok) std::cerr << issue.toStdString() << data.left(200).toStdString() << std::endl;
            finished = true;
        });
        return wait_for([&] { return finished; }, 50000) && ok;
    };
    REQUIRE(verify("git_commit", {}, true));
    REQUIRE(verify("git_diff_unstaged", "unstaged proof", false));
    REQUIRE(verify("git_diff_staged", "staged proof", false));
    REQUIRE(verify("git_log", "Initial notes", false));
    std::cout << "Git MCP handshake, four read tools and denied write passed" << std::endl;

    if (qEnvironmentVariableIsEmpty("AIDU_TEST_TEXT_MODEL")) return 0;
    using namespace aidu::config;
    QTcpServer port;
    REQUIRE(port.listen(QHostAddress::LocalHost));
    const auto portNumber = port.serverPort();
    port.close();
    auto snapshot = cfg.snapshot();
    const auto key = "ui.gguf." + ConfigSync::active_os_key();
    set_by_dotted_key(snapshot, key + ".server", TomlValue(qEnvironmentVariable("AIDU_TEST_LLAMA").toStdString()));
    set_by_dotted_key(snapshot, key + ".profiles", TomlValue(TomlArray{TomlValue(TomlTable{
        {"id", TomlValue(std::string("mcp-text"))}, {"name", TomlValue(QFileInfo(qEnvironmentVariable("AIDU_TEST_TEXT_MODEL")).completeBaseName().toStdString())},
        {"model", TomlValue(qEnvironmentVariable("AIDU_TEST_TEXT_MODEL").toStdString())},
        {"advanced", TomlValue(std::string("--no-warmup --parallel 1 --jinja -t 4 --temp 0 -fa on -ctk q8_0 -ctv q8_0 --cache-ram 0 -b 128 -ub 64"))},
        {"port", TomlValue(int64_t(portNumber))}, {"context", TomlValue(int64_t(1024))}, {"gpu_layers", TomlValue(int64_t(0))}
    })}));
    REQUIRE(cfg.save_atomic(snapshot, error));
    auto* gguf = panel->gguf_panel();
    gguf->reload_from_config();
    auto* start = gguf->findChild<QPushButton*>("GgufStart");
    auto* ready = gguf->findChild<QPushButton*>("GgufTest");
    auto* stop = gguf->findChild<QPushButton*>("GgufStop");
    REQUIRE(start && ready && stop && start->isEnabled());
    start->click();
    REQUIRE(wait_for([&] { return ready->isEnabled() || start->isEnabled(); }, 320000));
    std::cout << gguf->findChild<QLabel*>("GgufStatus")->text().toStdString() << std::endl;
    REQUIRE(ready->isEnabled() && gguf->capabilities("mcp-text")["vision"] != "supported");
    window.set_active_view(0);
    workspace->focus_new_chat();
    workspace->set_thread_context("mcp-test", root);
    workspace->restore_profile_thread("mcp-text");
    if (dcTest) {
        workspace->set_draft_text("Read notes.txt and reply only with its exact content.");
        qApp->processEvents();
        more->click();
        QPointer<QMenu> popup = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        REQUIRE(popup);
        auto* dcMenu = popup->findChild<QMenu*>("ComposerDesktopCommander");
        REQUIRE(dcMenu && dcMenu->actions().size() == 3);
        auto* pick = dcMenu->findChild<QAction*>("DesktopChooseFile");
        REQUIRE(pick && pick->isEnabled());
        QTimer::singleShot(0, &window, [] {
            if (auto* prompt = qobject_cast<QMessageBox*>(QApplication::activeModalWidget()))
                prompt->button(QMessageBox::Yes)->click();
        });
        pick->trigger();
        if (popup) popup->close();
        REQUIRE(wait_for([&] {
            for (auto* chip : workspace->findChildren<QPushButton*>("ComposerAttachmentPreview"))
                if (chip->isVisible() && chip->text() == "notes.txt") return send->isEnabled();
            return false;
        }, 180000));
        REQUIRE(capture(&window, "ornith-draft"));
        send->click();
        REQUIRE(wait_for([&] {
            const auto turns = workspace->export_turns();
            return !turns.isEmpty() && turns.last().toObject()["role"] != "user" &&
                   !workspace->is_streaming_thread("mcp-test");
        }, 240000));
        const auto answer = workspace->export_turns();
        std::cout << workspace->transcript_text().right(500).toStdString() << std::endl;
        REQUIRE(capture(&window, "ornith-answer"));
        REQUIRE(!answer.isEmpty() && answer.last().toObject()["text"].toString().contains("unstaged proof", Qt::CaseInsensitive));
        REQUIRE(newChat());
        const auto plainId = workspace->current_thread_id();
        workspace->restore_coding_profile("mcp-text");
        REQUIRE(workspace->current_project_folder().isEmpty() && !workspace->uses_project_tools());
        workspace->set_draft_text("Hi");
        qApp->processEvents();
        REQUIRE(send->isEnabled());
        send->click();
        REQUIRE(wait_for([&] {
            const auto turns = workspace->export_turns();
            return turns.size() >= 2 && turns.last().toObject()["role"] != "user" &&
                !workspace->is_streaming_thread(plainId);
        }, 240000));
        const auto greeting = workspace->export_turns().last().toObject();
        std::cout << "Plain chat: " << workspace->transcript_text().right(300).toStdString() << std::endl;
        REQUIRE(!greeting["text"].toString().trimmed().isEmpty() && greeting["task_id"].toString().isEmpty() &&
                !workspace->transcript_text().contains("Same action repeated") && capture(&window, "ornith-hi"));
        stop->click();
        REQUIRE(wait_for([&] { return start->isEnabled(); }));
        return 0;
    }
    workspace->set_draft_text("Look at git status. Return only the filename of the untracked .txt file.");
    qApp->processEvents();
    more->click();
    QPointer<QMenu> menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
    REQUIRE(menu);
    auto* submenu = menu->findChild<QMenu*>("ComposerGitMcp");
    REQUIRE(submenu && submenu->actions().size() == 6);
    submenu->popup(menu->mapToGlobal(QPoint(menu->width(), 0)));
    qApp->processEvents();
    REQUIRE(capture(submenu, "git-menu"));
    auto* choose = submenu->findChild<QAction*>("ChooseGitMcpTool");
    REQUIRE(choose && choose->isEnabled());
    QTimer::singleShot(0, workspace, [] {
        auto* dialog = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (dialog) dialog->button(QMessageBox::Yes)->click();
    });
    choose->trigger();
    if (menu) menu->close();
    REQUIRE(wait_for([&] { return send->isEnabled(); }, 140000));
    for (auto* l : workspace->findChildren<QLabel*>("Muted"))
        if (l->isVisible()) std::cout << l->text().left(200).toStdString() << std::endl;
    bool found = false;
    for (auto* chip : workspace->findChildren<QPushButton*>("ComposerAttachmentPreview"))
        if (chip->isVisible() && chip->text() == "git_status.txt") found = true;
    REQUIRE(found);
    REQUIRE(capture(&window, "git-draft"));
    send->click();
    REQUIRE(wait_for([&] { return workspace->transcript_text().contains("orbit-572.txt") &&
        !workspace->is_streaming_thread("mcp-test"); }, 125000));
    std::cout << workspace->transcript_text().left(540).toStdString() << std::endl;
    const auto turns = workspace->export_turns();
    REQUIRE(!turns.isEmpty() && turns.last().toObject()["text"].toString().contains("orbit-572.txt"));
    REQUIRE(capture(&window, "git-answer"));
    stop->click();
    REQUIRE(wait_for([&] { return start->isEnabled(); }));
    return 0;
}

static int probe(const QStringList& args) {
    const bool live = args.size() == 4 && args[1] == "--live";
    REQUIRE(live || args.size() == 2);
    QTemporaryDir temp;
    REQUIRE(temp.isValid());
    const QString path = live ? args[2] : temp.filePath("config.toml");
    if (!live) {
        REQUIRE(QFile::copy(args[1], path));
        QFile file(path);
        REQUIRE(file.open(QFile::ReadWrite));
        const auto raw = file.readAll().replace("aidualos-desktop-example",
            QByteArray("settings-probe-") + QByteArray::number(QCoreApplication::applicationPid()));
        REQUIRE(file.resize(0) && file.seek(0) && file.write(raw) == raw.size());
    } else {
        REQUIRE(QFileInfo(path).absoluteDir().exists(".isolated-desktop-test"));
    }
    const auto config_path = std::filesystem::path(path.toStdU16String());
    std::string err;
    config::ConfigSync cfg(config_path);
    REQUIRE(cfg.load_desktop(err) && cfg.path().filename() == "settings.ini");
    qApp->setStyleSheet(ThemeTokens::from_config(cfg.snapshot()).to_stylesheet());
    AnimationEngine anim;
    anim.apply_settings(AnimationSettings::from_config(cfg.snapshot()));
    UiIpcClient ipc(cfg);
    const bool legacy = !live && qEnvironmentVariableIsEmpty("AIDU_TEST_GIT_MCP");
    if (legacy) {
        REQUIRE(QDir().mkpath(temp.filePath("var/state")));
        QFile history(temp.filePath("var/state/ui_threads.json"));
        const QJsonObject draft{{"text", "Remember this"}, {"enabled_tools", QJsonArray{"read_file"}}};
        const QJsonObject stored{{"id","legacy-chat"}, {"title","Old conversation"}, {"active",true},
                                 {"project_root",temp.path()}, {"gguf_profile_id","legacy-model"},
                                 {"composer_drafts",QJsonObject{{project_key(temp.path()), draft}}}};
        REQUIRE(history.open(QIODevice::WriteOnly) &&
                history.write(QJsonDocument(QJsonArray{stored}).toJson()) > 0);
    }
    MainWindow window(cfg, ipc, anim);
    if (legacy) {
        auto* tree = window.sidebar()->findChild<QTreeWidget*>("ProjectChats");
        REQUIRE(tree && tree->topLevelItemCount() == 1 && tree->topLevelItem(0)->text(0) == "Chats");
        auto* ws = window.workspace();
        const auto draft = ws->composer_drafts("legacy-chat").value("").toObject();
        REQUIRE(ws->current_project_folder().isEmpty() && draft.value("text") == "Remember this");
        REQUIRE(draft.value("enabled_tools").toArray().isEmpty() && !ws->uses_project_tools());
        std::cout << "Legacy state folder grouped under Chats, draft restored without project tools" << std::endl;
    }
    window.resize(1170, 740);
    window.show();
    window.set_active_view(5);
    auto* panel = window.optimization_panel();
    QSpinBox* font = nullptr;
    for (auto* field : panel->findChildren<QSpinBox*>())
        if (field->suffix().trimmed() == "pt") font = field;
    REQUIRE(font);
    int changes = 0;
    QObject::connect(&window, &MainWindow::appearance_changed, &window, [&] { ++changes; });
    const int target = font->value() == 11 ? 12 : 11;
    font->setValue(target);
    REQUIRE(changes == 1 && ThemeTokens::from_config(cfg.snapshot()).base_font_pt == target);
    config::ConfigSync readback(config_path);
    REQUIRE(readback.load(err) && ThemeTokens::from_config(readback.snapshot()).base_font_pt == target);
    if (!live) {
        const QJsonObject user{{"role", "user"}, {"text", "привет"}};
        const QJsonObject direct{{"role", "ai"}, {"text", "ответ"}, {"meta", "local"}};
        const QJsonObject cli{{"role", "assistant"}, {"text", "CLI"}, {"task_id", "job"}};
        auto a = user, b = direct;
        a["task_id"] = "history-task-0";
        b["role"] = "assistant";
        b["task_id"] = "history-task-1";
        auto merged = merge_project_history({user, direct}, {a, b, cli});
        REQUIRE(merged.size() == 3 && merged.at(1).toObject().value("meta") == "local");
        REQUIRE(merge_project_history(merged, {a, b, cli}) == merged);
        std::cout << "Desktop INI save + history reconciliation passed" << std::endl;
        const int checked = check_desktop_profiles(window, cfg, temp);
        ipc.shutdown();
        return checked;
    }

    auto* server = panel->findChild<GgufPanel*>();
    REQUIRE(server && server->chat_models().size() == 1);
    const auto id = server->chat_models().first().first;
    auto* start = server->findChild<QPushButton*>("GgufStart");
    auto* test = server->findChild<QPushButton*>("GgufTest");
    auto* stop = server->findChild<QPushButton*>("GgufStop");
    auto* status = server->findChild<QLabel*>("GgufStatus");
    REQUIRE(start && test && stop && status);
    bool online = false;
    QObject::connect(&ipc, &UiIpcClient::service_status_received, &window,
                     [&](bool, bool ok, const QString&) { online = ok; });
    ipc.ping_services();
    REQUIRE(wait_for([&] { return online; }));
    start->click();
    REQUIRE(wait_for([&] { return test->isEnabled() || start->isEnabled(); }, 80000));
    std::cout << status->text().toStdString() << std::endl;
    REQUIRE(test->isEnabled());
    if (server->capabilities(id).value("structured") != "supported") {
        test->click();
        REQUIRE(wait_for([&] { return test->isEnabled(); }, 180000));
    }
    std::cout << QJsonDocument(server->capabilities(id)).toJson(QJsonDocument::Compact).toStdString() << std::endl;
    REQUIRE(server->capabilities(id).value("structured") == "supported");
    auto* workspace = window.workspace();
    window.set_active_view(0);
    qApp->processEvents();
    REQUIRE(workspace->has_project_context());
    workspace->open_model_picker();
    qApp->processEvents();
    auto* models = workspace->findChild<QListWidget*>("ChatModelChoices");
    REQUIRE(models && models->count() == 1 && models->item(0)->data(Qt::UserRole) == id);
    QDir evidence(args[3]);
    REQUIRE(evidence.mkpath("."));
    REQUIRE(window.grab().save(evidence.filePath("model-picker.png")));
    models->itemClicked(models->item(0));
    auto* add = workspace->findChild<QPushButton*>("ComposerAddFiles");
    auto* send = workspace->findChild<QPushButton*>("ConversationSend");
    REQUIRE(add && send && add->isVisible());
    add->click();
    auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
    REQUIRE(menu);
    auto* tools = menu->findChild<QMenu*>("ComposerTools");
    REQUIRE(tools);
    auto* all = tools->findChild<QAction*>("ComposerToggleAllTools");
    REQUIRE(all);
    if (!all->isChecked()) all->trigger();
    menu->close();
    REQUIRE(workspace->uses_project_tools());
    add->click();
    menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
    REQUIRE(menu);
    tools = menu->findChild<QMenu*>("ComposerTools");
    REQUIRE(tools);
    tools->popup(menu->mapToGlobal(QPoint(menu->width(), 0)));
    qApp->processEvents();
    REQUIRE(menu->grab().save(evidence.filePath("composer.png")));
    REQUIRE(tools->grab().save(evidence.filePath("tools.png")));
    tools->close();
    menu->close();
    const auto thread = workspace->current_thread_id();
    workspace->set_draft_text(QString::fromUtf8("Прочитай fee.py. Замени только return 4 на return 9 в fee.py. Тесты не меняй."));
    QTimer::singleShot(0, &window, [&] {
        auto* approval = workspace->findChild<QDialog*>("ProjectTaskPermissions");
        if (!approval) return;
        auto* write = approval->findChild<QCheckBox*>("ProjectTaskAllowWrite");
        auto* run = approval->findChild<QCheckBox*>("ProjectTaskAllowTest");
        if (!write || !run || write->isChecked() || run->isChecked()) { approval->reject(); return; }
        write->click();
        run->click();
        approval->accept();
    });
    send->click();
    REQUIRE(wait_for([&] { return workspace->transcript_text().contains("Tests passed") ||
                             (!workspace->is_streaming_thread(thread) && workspace->export_turns().size() >= 2); }, 145000));
    wait_for([&] { return workspace->transcript_text().contains("Tests passed"); }, 3000);
    std::cout << "Thread " << thread.toStdString() << "\n" << workspace->transcript_text().toStdString() << std::endl;
    REQUIRE(workspace->transcript_text().count("Tests passed") == 1);
    REQUIRE(workspace->transcript_text().count("Прочитай fee.py") == 1);
    REQUIRE(window.grab().save(evidence.filePath("project-result.png")));
    stop->click();
    REQUIRE(wait_for([&] { return start->isEnabled(); }));
    ipc.shutdown();
    return 0;
}

int main(int argc, char** argv) {
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    QNetworkProxy::setApplicationProxy(QNetworkProxy::NoProxy);
    return probe(app.arguments());
}
