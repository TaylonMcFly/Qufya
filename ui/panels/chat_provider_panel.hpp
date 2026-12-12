#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include <QWidget>
#include <functional>

class QNetworkAccessManager;
class QNetworkReply;
class QNetworkRequest;

namespace aidu::ui {

class ChatProviderPanel : public QWidget {
    Q_OBJECT
public:
    using QWidget::QWidget;
    using ChatDelta = std::function<void(const QString&, bool)>;
    using ChatCompletion = std::function<void(const QJsonObject&, const QString&)>;
    using CountResult = std::function<void(int)>;

    virtual QList<QPair<QString, QString>> chat_models() const = 0;
    virtual QString chat_blocker(const QString& id) const = 0;
    // 0 means offline, -1 means the provider has not advertised a limit.
    virtual int chat_context(const QString& id) const = 0;
    virtual QJsonObject model_info(const QString& id) const = 0;
    virtual QJsonObject capabilities(const QString& id) const;
    virtual void send_chat(const QString& id, const QJsonArray& messages, int prompt_tokens,
                           ChatDelta delta, ChatCompletion done) = 0;
    virtual bool cancel_chat() = 0;
    virtual bool exact_count() const { return false; }
    virtual void count_tokens(const QJsonArray& messages, CountResult done);
    virtual void cancel_count() {}
    virtual void count_remote(const QString&, const QJsonArray&, CountResult done) { done(-1); }

signals:
    void chat_models_changed();
    void transfer_progress(const QString& status);
    void reasoning_updated(const QString& text);

protected:
    static QString capability_signature(const QJsonObject& settings);
    static QJsonObject file_stamp(const QString& path);
    static QJsonObject validated_capabilities(QJsonObject defaults, const QJsonObject& test,
                                              const QString& signature);
    static bool has_content_part(const QJsonArray& messages, const QString& type);
    static QJsonArray vision_probe_messages(const QColor& color);
    static bool vision_probe_matches(const QString& answer, const QString& color);
    void post_chat(QNetworkAccessManager* network, QNetworkRequest request, const QJsonObject& body,
                   int context, ChatDelta delta, ChatCompletion done, bool gemini = false);
    void abort_request();
    QPointer<QNetworkReply> request_;
};

} // namespace aidu::ui
