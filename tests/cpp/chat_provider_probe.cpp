#include "ui/panels/manual_models_panel.hpp"
#include "ui/panels/gguf_panel.hpp"

#include <QApplication>
#include <QBuffer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonDocument>
#include <QLabel>
#include <QNetworkProxy>
#include <QPushButton>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <iostream>

namespace {

bool await_result(const std::function<bool()>& check, int ms) {
    QEventLoop loop;
    QTimer poll;
    QObject::connect(&poll, &QTimer::timeout, &loop, [&] { if (check()) loop.quit(); });
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    if (!check()) {
        poll.start(30);
        loop.exec();
    }
    return check();
}

int live_gguf(aidu::config::ConfigSync& cfg, const QStringList& args) {
    using namespace aidu::config;
    QTcpServer probe;
    if (!probe.listen(QHostAddress::LocalHost)) return 20;
    const int port = probe.serverPort();
    probe.close();
    auto config = cfg.snapshot();
    const auto key = "ui.gguf." + ConfigSync::active_os_key();
    set_by_dotted_key(config, key + ".server", TomlValue(args.at(2).toStdString()));
    set_by_dotted_key(config, key + ".profiles", TomlValue(TomlArray{TomlValue(TomlTable{
        {"id", TomlValue(std::string("live-vision"))}, {"name", TomlValue(std::string("vision-probe"))},
        {"model", TomlValue(args.at(3).toStdString())}, {"projector", TomlValue(args.at(4).toStdString())},
        {"advanced", TomlValue(std::string("--no-warmup --parallel 1 --jinja -t 6 --temp 0"))},
        {"port", TomlValue(int64_t(port))}, {"context", TomlValue(int64_t(4096))}, {"gpu_layers", TomlValue(int64_t(0))}
    })}));
    std::string problem;
    if (!cfg.save_atomic(config, problem)) return 21;
    aidu::ui::GgufPanel panel(cfg);
    const QString id = "live-vision";
    auto* start = panel.findChild<QPushButton*>("GgufStart");
    auto* test = panel.findChild<QPushButton*>("GgufTest");
    auto* stop = panel.findChild<QPushButton*>("GgufStop");
    auto* status = panel.findChild<QLabel*>("GgufStatus");
    if (!start || !test || !stop || !status || panel.capabilities(id).value("vision") != "unknown") return 22;
    start->click();
    if (!await_result([&] { return test->isEnabled() || start->isEnabled(); }, 200000) || !test->isEnabled()) {
        std::cerr << status->text().toStdString() << '\n';
        return 23;
    }
    test->click();
    if (!await_result([&] { return test->isEnabled() || start->isEnabled(); }, 220000)) return 24;
    const auto verified = panel.capabilities(id);
    std::cout << status->text().toStdString() << '\n' << QJsonDocument(verified).toJson(QJsonDocument::Compact).toStdString() << '\n';
    if (verified.value("vision") != "supported" || verified.value("text") != "supported" ||
        verified.value("structured") != "supported" || verified.value("streaming") != "supported") return 25;
    QImage image(384, 384, QImage::Format_RGB888);
    image.fill(Qt::green);
    QByteArray png;
    QBuffer buffer(&png);
    buffer.open(QIODevice::WriteOnly);
    if (!image.save(&buffer, "PNG")) return 26;
    const auto url = QStringLiteral("data:image/png;base64,") + QString::fromLatin1(png.toBase64());
    const QString prompt = "What is the main color of this image? Reply with one English color word.";
    const QJsonArray text{QJsonObject{{"role", "user"}, {"content", prompt}}};
    const QJsonArray attachment{QJsonObject{{"role", "user"}, {"content", QJsonArray{
        QJsonObject{{"type", "image_url"}, {"image_url", QJsonObject{{"url", url}}}},
        QJsonObject{{"type", "text"}, {"text", prompt}}
    }}}};
    int text_tokens = -2;
    panel.count_tokens(text, [&](int count) { text_tokens = count; });
    if (!await_result([&] { return text_tokens != -2; }, 8000) || text_tokens < 1) return 27;
    int vision_tokens = -2;
    panel.count_tokens(attachment, [&](int count) { vision_tokens = count; });
    if (!await_result([&] { return vision_tokens != -2; }, 95000) || vision_tokens <= text_tokens) return 28;
    QString answer, issue;
    QJsonObject usage;
    bool done = false;
    panel.send_chat(id, attachment, vision_tokens,
        [&](const QString& text, bool) { answer += text; },
        [&](const QJsonObject& metrics, const QString& error) { usage = metrics; issue = error; done = true; });
    if (!await_result([&] { return done; }, 95000)) {
        panel.cancel_chat();
        return 29;
    }
    std::cout << "Image chat: " << answer.trimmed().toStdString() << ", text tokens: " << text_tokens
              << ", image prompt tokens: " << vision_tokens << ", server usage: " << usage.value("prompt_tokens").toInt() << '\n';
    if (!issue.isEmpty() || answer.trimmed().compare("green", Qt::CaseInsensitive) != 0 ||
        usage.value("prompt_tokens") != vision_tokens)
        return 30;
    stop->click();
    if (!await_result([&] { return start->isEnabled(); }, 7000)) return 31;
    const auto reloaded_config = cfg.snapshot();
    aidu::config::ConfigSync persisted{cfg.path()};
    if (!persisted.load_desktop(problem)) return 32;
    aidu::ui::GgufPanel restored(persisted);
    if (restored.capabilities(id).value("vision") != "supported") return 33;
    auto changed = reloaded_config;
    auto records = *get_by_dotted_key(changed, key + ".profiles")->as_array();
    auto* first = records.front().as_table();
    first->insert_or_assign("context", TomlValue(int64_t(3072)));
    set_by_dotted_key(changed, key + ".profiles", TomlValue(std::move(records)));
    if (!persisted.save_atomic(changed, problem)) return 34;
    restored.reload_from_config();
    return restored.capabilities(id).value("vision") == "unknown" ? 0 : 35;
}

} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QNetworkProxy::setApplicationProxy(QNetworkProxy::NoProxy);
    QTemporaryDir temp;
    const auto args = app.arguments();
    if ((args.size() != 2 && args.size() != 5) || !temp.isValid()) return 2;
    const auto path = temp.filePath(QFileInfo(args.at(1)).suffix() == "ini" ? "settings.ini" : "config.toml");
    if (!QFile::copy(args.at(1), path)) return 2;
    aidu::config::ConfigSync cfg{std::filesystem::path(path.toStdU16String())};
    std::string error;
    if (!cfg.load_desktop(error) || cfg.path().filename() != "settings.ini") {
        std::cerr << "Temporary INI migration: " << error << '\n';
        return 3;
    }
    if (args.size() == 5) return live_gguf(cfg, args);
    QTcpServer server;
    if (!server.listen(QHostAddress::LocalHost)) return 4;
    const auto base = std::string("http://127.0.0.1:") + std::to_string(server.serverPort());
    using namespace aidu::config;
    const auto profile = [&](const std::string& protocol, const std::string& suffix) {
        return TomlValue(TomlTable{
            {"name", TomlValue(protocol)}, {"id", TomlValue("api:" + protocol)}, {"protocol", TomlValue(protocol)},
            {"model", TomlValue(std::string("test"))}, {"endpoint", TomlValue(base + suffix)},
            {"key_variable", TomlValue(std::string("AIDU_TEST_ONLY"))}, {"context", TomlValue(int64_t(4096))}
        });
    };
    auto config = cfg.snapshot();
    set_by_dotted_key(config, "ui.api." + ConfigSync::active_os_key() + ".profiles",
                      TomlValue(TomlArray{profile("gemini", "/v1beta"), profile("openai", "/v1")}));
    if (!cfg.save_atomic(config, error)) return 5;
    qunsetenv("AIDU_TEST_ONLY");
    using Panel = aidu::ui::ManualModelsPanel;
    Panel panel(cfg, Panel::Source::Api, nullptr);
    if (panel.chat_models().size() != 2 || panel.chat_blocker("api:gemini").isEmpty() ||
        panel.capabilities("api:gemini").value("text") != "unavailable") return 6;
    qputenv("AIDU_TEST_ONLY", "local-test");
    int requests = 0;
    bool valid = true;
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
        auto* socket = server.nextPendingConnection();
        QObject::connect(socket, &QTcpSocket::readyRead, socket, [&, socket, raw = QByteArray{}]() mutable {
            raw += socket->readAll();
            const auto boundary = raw.indexOf("\r\n\r\n");
            if (boundary < 0) return;
            const auto body = QJsonDocument::fromJson(raw.mid(boundary + 4)).object();
            if (body.isEmpty()) return;
            const auto headers = raw.left(boundary).toLower();
            ++requests;
            if (requests == 4) { panel.cancel_chat(); return; }
            QByteArray data;
            if (requests == 1 || requests >= 5) {
                valid &= raw.startsWith("POST /v1beta/models/test:streamGenerateContent?alt=sse ") &&
                         headers.contains("x-goog-api-key: local-test") && !headers.contains("authorization:");
                const auto contents = body["contents"].toArray();
                QByteArray answer = "ok";
                if (requests == 1) valid &= contents.at(1).toObject()["role"] == "model";
                if (requests == 5) {
                    const auto system = body["systemInstruction"].toObject()["parts"].toArray();
                    valid &= contents.size() == 1 && !system.isEmpty() &&
                             system.first().toObject().value("text").toString().contains("ZEBRA");
                    answer = "Zebra";
                }
                if (requests == 6 || requests == 7) {
                    const auto parts = contents.first().toObject().value("parts").toArray();
                    const auto inline_data = parts.first().toObject().value("inlineData").toObject();
                    const auto image = QImage::fromData(QByteArray::fromBase64(inline_data.value("data").toString().toLatin1()));
                    valid &= inline_data.value("mimeType") == "image/png" && !image.isNull() && parts.size() == 2 &&
                             !parts.last().toObject().value("text").toString().isEmpty();
                    if (!image.isNull())
                        valid &= image.pixelColor(20, 20) == QColor(requests == 6 ? Qt::red : Qt::blue);
                    answer = requests == 6 ? "Red" : "Blue";
                }
                data = "data: {\"candidates\":[{\"content\":{\"parts\":[{\"text\":\"" + answer +
                       "\"}]},\"finishReason\":\"STOP\"}]}\n\n";
            } else {
                valid &= raw.startsWith("POST /v1/chat/completions ") && headers.contains("authorization: bearer local-test") &&
                         body["messages"].toArray().size() == 3 && body["stream"].toBool();
                if (requests == 2)
                    data = R"({"error":{"type":"exceed_context_size_error","n_ctx":2048,"message":"private"}})";
                else {
                    valid &= body["max_tokens"] == 2016;
                    data = "data: {\"choices\":[{\"delta\":{\"content\":\"ok\"}}]}\n\ndata: [DONE]\n\n";
                }
            }
            const QByteArray status = requests == 2 ? "400 Bad Request" : "200 OK";
            socket->write("HTTP/1.1 " + status + "\r\nContent-Length: " + QByteArray::number(data.size()) +
                          "\r\nConnection: close\r\n\r\n" + data);
            socket->disconnectFromHost();
        });
    });
    const QJsonArray messages{QJsonObject{{"role","user"},{"content","one"}},
                              QJsonObject{{"role","assistant"},{"content","two"}},
                              QJsonObject{{"role","user"},{"content","three"}}};
    for (int i = 1; i <= 4; ++i) {
        QEventLoop loop;
        QString answer, issue;
        bool done = false;
        panel.send_chat(i == 1 ? "api:gemini" : "api:openai", messages, 32,
            [&](const QString& text, bool) { answer += text; },
            [&](const QJsonObject&, const QString& problem) { done = true; issue = problem; loop.quit(); });
        QTimer::singleShot(3500, &loop, &QEventLoop::quit);
        if (!done) loop.exec();
        if (!done || !valid || requests != i) return 7;
        if (i == 2) {
            if (!issue.contains("2048") || issue.contains("private") || panel.chat_context("api:openai") != 2048 ||
                panel.chat_context("api:gemini") != 4096) return 8;
        } else if (i == 4) {
            if (issue.isEmpty() || !answer.isEmpty() || !panel.chat_blocker("api:openai").isEmpty()) return 9;
        } else if (!issue.isEmpty() || answer != "ok") return 10;
    }
    auto* test = panel.findChild<QPushButton*>("ProfileTest");
    if (!test || panel.capabilities("api:gemini").value("vision") != "unknown") return 12;
    test->click();
    if (!await_result([&] { return panel.capabilities("api:gemini").value("vision") == "supported"; }, 8000) ||
        !valid || requests != 7 || panel.capabilities("api:gemini").value("text") != "supported" ||
        panel.capabilities("api:gemini").value("system") != "supported") return 13;
    aidu::config::ConfigSync persisted{cfg.path()};
    if (!persisted.load_desktop(error)) return 14;
    Panel restored(persisted, Panel::Source::Api, nullptr);
    if (restored.capabilities("api:gemini").value("vision") != "supported" ||
        restored.capabilities("api:openai").value("vision") != "unknown") return 14;
    QFile saved(QString::fromStdU16String(cfg.path().u16string()));
    if (!saved.open(QIODevice::ReadOnly) || saved.readAll().contains("local-test")) return 11;
    std::cout << "PASS: loopback API protocols, context correction, cancel, key handling and verified inline image input\n";
    return 0;
}
