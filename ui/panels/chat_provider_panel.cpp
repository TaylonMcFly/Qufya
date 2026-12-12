#include "ui/panels/chat_provider_panel.hpp"
#include "ui/ipc/chat_stream.hpp"

#include <QBuffer>
#include <QElapsedTimer>
#include <QCryptographicHash>
#include <QDateTime>
#include <QFileInfo>
#include <QImage>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <memory>

namespace aidu::ui {

QJsonObject ChatProviderPanel::capabilities(const QString&) const {
    QJsonObject result;
    for (const auto* key : {"text", "vision", "audio", "video", "tools", "structured", "reasoning",
                            "system", "streaming", "embeddings", "reranking"})
        result.insert(key, "unknown");
    return result;
}

QString ChatProviderPanel::capability_signature(const QJsonObject& settings) {
    return QString::fromLatin1(QCryptographicHash::hash(QJsonDocument(settings).toJson(QJsonDocument::Compact),
                                                       QCryptographicHash::Sha256).toHex());
}

QJsonObject ChatProviderPanel::file_stamp(const QString& path) {
    const QFileInfo file(path);
    if (!file.isFile()) return {};
    return {{"path", file.canonicalFilePath()}, {"size", file.size()},
            {"modified", file.lastModified().toMSecsSinceEpoch()},
            {"changed", file.metadataChangeTime().toMSecsSinceEpoch()}};
}

QJsonObject ChatProviderPanel::validated_capabilities(QJsonObject defaults, const QJsonObject& test,
                                                      const QString& signature) {
    if (test.value("signature") != signature) return defaults;
    for (auto it = defaults.begin(); it != defaults.end(); ++it) {
        const auto value = test.value(it.key()).toString();
        if (it.value() == "unknown" && (value == "supported" || value == "failed" || value == "unsupported"))
            it.value() = value;
    }
    return defaults;
}

bool ChatProviderPanel::has_content_part(const QJsonArray& messages, const QString& type) {
    for (const auto& message : messages) {
        for (const auto& part : message.toObject().value("content").toArray())
            if (part.toObject().value("type") == type) return true;
    }
    return false;
}

QJsonArray ChatProviderPanel::vision_probe_messages(const QColor& color) {
    QImage image(224, 224, QImage::Format_RGB888);
    image.fill(color);
    QByteArray png;
    QBuffer buffer(&png);
    buffer.open(QIODevice::WriteOnly);
    if (!image.save(&buffer, "PNG")) return {};
    const auto url = QStringLiteral("data:image/png;base64,") + QString::fromLatin1(png.toBase64());
    return {QJsonObject{{"role", "user"}, {"content", QJsonArray{
        QJsonObject{{"type", "image_url"}, {"image_url", QJsonObject{{"url", url}}}},
        QJsonObject{{"type", "text"}, {"text", "What is the main color of this image? Reply with one English color word."}}
    }}}};
}

bool ChatProviderPanel::vision_probe_matches(const QString& answer, const QString& color) {
    auto normalized = answer.simplified().toLower();
    while (normalized.endsWith('.') || normalized.endsWith('!')) normalized.chop(1);
    return normalized == color;
}

void ChatProviderPanel::count_tokens(const QJsonArray& messages, CountResult done) {
    // Drafts stay on the device. The provider reports actual usage with the response.
    int estimate = 3;
    for (const auto& item : messages) {
        const auto content = item.toObject().value("content");
        estimate += 5 + int(content.toString().toUtf8().size() + 2) / 3;
        for (const auto& part : content.toArray()) {
            const auto block = part.toObject();
            if (block.value("type") == "text") estimate += int(block.value("text").toString().toUtf8().size() + 2) / 3;
            else if (block.value("type") == "image_url") estimate += 1024;
        }
    }
    done(estimate);
}

void ChatProviderPanel::abort_request() {
    cancel_count();
    auto* reply = request_.data();
    request_.clear();
    if (reply) reply->abort();
}

void ChatProviderPanel::post_chat(QNetworkAccessManager* network, QNetworkRequest request, const QJsonObject& body,
                                  int context, ChatDelta delta, ChatCompletion done, bool gemini) {
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setTransferTimeout(120000);
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    QElapsedTimer elapsed;
    elapsed.start();
    auto* reply = network->post(request, QJsonDocument(body).toJson(QJsonDocument::Compact));
    request_ = reply;
    reply->setReadBufferSize(128 * 1024);
    auto stream = std::make_shared<ChatStream>();
    stream->gemini = gemini;
    stream->metrics.insert("context", context);
    auto error_body = std::make_shared<QByteArray>();
    auto read = [this, reply, stream, delta, error_body] {
        if (request_ != reply || !reply->isOpen()) return;
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status != 200) {
            const auto bytes = reply->readAll();
            if (error_body->size() + bytes.size() > 16 * 1024) stream->http_error(status, {});
            else error_body->append(bytes);
            return;
        }
        const auto previous = stream->metrics.value("reasoning_text").toString().size();
        const auto text = stream->receive(reply->readAll());
        const auto reasoning = stream->metrics.value("reasoning_text").toString();
        if (previous != reasoning.size()) emit reasoning_updated(reasoning);
        if (!text.isEmpty() || stream->reasoning) delta(text, stream->reasoning);
    };
    connect(reply, &QNetworkReply::readyRead, this, [read, reply, stream] {
        read();
        if (!stream->error.isEmpty() && !reply->isFinished()) reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, read, stream, delta, done, error_body, elapsed] {
        reply->deleteLater();
        if (request_ != reply) return;
        if (reply->bytesAvailable()) read();
        request_.clear();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (stream->error.isEmpty() && status && status != 200) stream->http_error(status, *error_body);
        if (stream->error.isEmpty() && reply->error() != QNetworkReply::NoError)
            stream->error = reply->errorString();
        const auto tail = stream->finish();
        if (!tail.isEmpty()) delta(tail, stream->reasoning);
        if (!stream->metrics.contains("predicted_ms"))
            stream->metrics.insert("elapsed_ms", double(elapsed.elapsed()));
        done(stream->metrics, stream->error);
    });
}

} // namespace aidu::ui
