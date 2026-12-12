#pragma once

#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <utility>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPointer>
#include <QRegularExpression>
#include <QTimer>
#include <functional>

namespace aidu::ui {

// One send owns the upload and polling requests. Never serialize paths or upload URLs.
class GeminiUpload final : public QObject {
public:
    using Done = std::function<void(QJsonObject, QString)>;
    using Progress = std::function<void(QString)>;

    GeminiUpload(QNetworkAccessManager* network, QUrl base, QByteArray key, QJsonObject body,
                 Progress progress, Done done, QObject* parent)
        : QObject(parent), network_(network), base_(std::move(base)), key_(std::move(key)),
          body_(std::move(body)), progress_(std::move(progress)), done_(std::move(done)) {}

    void cancel() {
        done_ = {};
        if (reply_) reply_->abort();
        deleteLater();
    }

    void next() {
        if (!done_) return;
        const auto contents = body_["contents"].toArray();
        for (int i = 0; i < contents.size(); ++i) {
            const auto parts = contents.at(i).toObject()["parts"].toArray();
            for (int j = 0; j < parts.size(); ++j) {
                const auto local = parts.at(j).toObject().value("_upload").toObject();
                if (local.isEmpty()) continue;
                row_ = i;
                part_ = j;
                mime_ = local["mime"].toString();
                file_.close();
                file_.setFileName(local["path"].toString());
                expected_ = local["size"].toInteger();
                modified_ = local["mtime"].toInteger();
                if (!unchanged() || !file_.open(QIODevice::ReadOnly))
                    return fail(tr("Media changed or is inaccessible. Attach it again."));
                auto url = base_;
                url.setPath("/upload" + base_.path() + "/files");
                auto request = prepare(url);
                request.setRawHeader("X-Goog-Upload-Protocol", "resumable");
                request.setRawHeader("X-Goog-Upload-Command", "start");
                request.setRawHeader("X-Goog-Upload-Header-Content-Length", QByteArray::number(expected_));
                request.setRawHeader("X-Goog-Upload-Header-Content-Type", mime_.toUtf8());
                request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
                progress_(tr("Gemini Files · Preparing upload…"));
                watch(network_->post(request, QByteArrayLiteral("{\"file\":{\"display_name\":\"media\"}}")), Stage::Start);
                return;
            }
        }
        finish({});
    }

private:
    enum class Stage { Start, Upload, Poll };
    bool unchanged() const {
        const QFileInfo info(file_.fileName());
        return info.isFile() && !info.isSymLink() && info.size() == expected_ &&
               expected_ > 0 && expected_ <= 2LL * 1024 * 1024 * 1024 &&
               info.lastModified().toMSecsSinceEpoch() == modified_;
    }
    bool sameOrigin(const QUrl& url) const {
        return url.isValid() && !url.isRelative() && url.userInfo().isEmpty() &&
               url.scheme() == base_.scheme() && url.host() == base_.host() &&
               url.port(url.scheme() == "https" ? 443 : 80) == base_.port(base_.scheme() == "https" ? 443 : 80);
    }
    QNetworkRequest prepare(const QUrl& url) const {
        QNetworkRequest request(url);
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        request.setTransferTimeout(180000);
        if (!key_.isEmpty()) request.setRawHeader("x-goog-api-key", key_);
        return request;
    }
    void watch(QNetworkReply* reply, Stage step) {
        reply_ = reply;
        connect(reply, &QNetworkReply::finished, this, [this, reply, step] {
            reply->deleteLater();
            if (!done_ || reply != reply_) return;
            reply_.clear();
            const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (reply->error() != QNetworkReply::NoError || status < 200 || status >= 300)
                return fail(tr("Gemini Files request failed (HTTP %1). Retry or check Files API access.").arg(status));
            if (step == Stage::Start) {
                const auto url = QUrl::fromEncoded(reply->rawHeader("X-Goog-Upload-URL"));
                if (!sameOrigin(url)) return fail(tr("Untrusted Gemini upload URL."));
                auto request = prepare(url);
                request.setRawHeader("X-Goog-Upload-Command", "upload, finalize");
                request.setRawHeader("X-Goog-Upload-Offset", "0");
                request.setHeader(QNetworkRequest::ContentLengthHeader, expected_);
                request.setHeader(QNetworkRequest::ContentTypeHeader, mime_);
                request.setAttribute(QNetworkRequest::DoNotBufferUploadDataAttribute, true);
                auto* transfer = network_->post(request, &file_);
                connect(transfer, &QNetworkReply::uploadProgress, this, [this](qint64 n, qint64 total) {
                    if (done_ && total > 0) progress_(tr("Gemini Files · Uploading %1%").arg(n * 100 / total));
                });
                watch(transfer, Stage::Upload);
                return;
            }
            if (step == Stage::Upload) {
                file_.close();
                if (!unchanged()) return fail(tr("Media changed during upload. Attach it again."));
                polls_ = 0;
            }
            auto data = QJsonDocument::fromJson(reply->read(1024 * 1024)).object();
            if (data.contains("file")) data = data["file"].toObject();
            const auto name = data["name"].toString();
            static const QRegularExpression valid("^files/[a-zA-Z0-9_-]+$");
            if (!valid.match(name).hasMatch()) return fail(tr("Invalid Gemini file reference."));
            const auto state = data["state"].toString();
            if (state == "PROCESSING" && ++polls_ <= 300) {
                progress_(tr("Gemini Files · Processing media…"));
                QTimer::singleShot(2000, this, [this, name] {
                    if (done_) watch(network_->get(prepare(QUrl(base_.toString() + "/" + name))), Stage::Poll);
                });
                return;
            }
            const auto uri = data["uri"].toString();
            if (state != "ACTIVE" || !sameOrigin(QUrl(uri)))
                return fail(tr("Gemini could not process the file (%1).").arg(state.left(24)));
            auto contents = body_["contents"].toArray();
            auto turn = contents.at(row_).toObject();
            auto parts = turn["parts"].toArray();
            parts[part_] = QJsonObject{{"fileData", QJsonObject{{"fileUri",uri}, {"mimeType",mime_}}}};
            turn["parts"] = parts;
            contents[row_] = turn;
            body_["contents"] = contents;
            next();
        });
    }
    void fail(const QString& reason) { finish(reason); }
    void finish(const QString& error) {
        auto callback = std::exchange(done_, {});
        deleteLater();
        if (callback) callback(error.isEmpty() ? body_ : QJsonObject{}, error);
    }
    QNetworkAccessManager* network_;
    QUrl base_;
    QByteArray key_;
    QJsonObject body_;
    Progress progress_;
    Done done_;
    QPointer<QNetworkReply> reply_;
    QFile file_;
    QString mime_;
    int row_ = 0, part_ = 0, polls_ = 0;
    qint64 expected_ = 0, modified_ = 0;
};

} // namespace aidu::ui
