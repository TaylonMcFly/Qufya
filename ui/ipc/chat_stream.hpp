#pragma once

#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>

namespace aidu::ui {

// Keep bytes until an entire SSE record is available, including split UTF-8 characters.
class ChatStream {
public:
    QString receive(const QByteArray& bytes) {
        pending_ += bytes;
        QString delta;
        qsizetype start = 0;
        while (!done && error.isEmpty()) {
            const auto end = pending_.indexOf('\n', start);
            if (end < 0) break;
            const auto line = QByteArrayView(pending_).sliced(start, end - start).trimmed();
            start = end + 1;
            if (line.startsWith("data:")) {
                record_.append(line.sliced(5).trimmed());
                record_.append('\n');
            } else if (line.isEmpty() && !record_.isEmpty()) {
                delta += decode(record_.trimmed());
                record_.clear();
            }
        }
        pending_.remove(0, start);
        if (pending_.size() + record_.size() > 256 * 1024 || text_size_ > 512 * 1024)
            error = QStringLiteral("Chat response exceeded the size limit.");
        return delta;
    }

    QString finish() {
        const auto delta = receive("\n\n");
        if (gemini && metrics.contains("finish")) done = true;
        if (!done && error.isEmpty()) error = QStringLiteral("Connection closed before the response finished.");
        if (done && !has_text_ && error.isEmpty()) {
            error = metrics.value("finish") == "length" ? QStringLiteral("Token limit reached before an answer.")
                                                        : QStringLiteral("No answer received.");
        }
        return delta;
    }

    void http_error(int status, const QByteArray& body) {
        // Report bounded diagnostics only. Provider error messages can echo prompts or credentials.
        const auto detail = QJsonDocument::fromJson(body).object().value("error").toObject();
        const auto type = detail.value("type").toString();
        const auto code = detail.value("code").toString();
        const int limit = detail.value("n_ctx").toInt();
        if (status == 400 && (type == "exceed_context_size_error" || code == "context_length_exceeded")) {
            if (limit >= 256 && (metrics.value("context").toInt() <= 0 || limit < metrics.value("context").toInt())) {
                metrics.insert("server_context", limit);
                error = QStringLiteral("Server limit: %1 tokens. Retry will use the smaller context.").arg(limit);
            } else {
                error = QStringLiteral("Context limit reached. Shorten the message or check the profile context.");
            }
        } else if (status == 401 || status == 403) {
            error = QStringLiteral("Access denied (HTTP %1). Check the profile key and model access.").arg(status);
        } else if (status == 429) {
            error = QStringLiteral("Rate limit reached. Retry later.");
        } else {
            error = QStringLiteral("Chat request failed (HTTP %1).").arg(status);
        }
    }

    bool done = false;
    bool reasoning = false;
    bool gemini = false;
    QString error;
    QJsonObject metrics;

private:
    void add_reasoning(const QString& piece) {
        if (piece.isEmpty()) return;
        reasoning = true;
        auto text = metrics.value("reasoning_text").toString();
        constexpr int maxLength = 32768;
        if (text.size() >= maxLength) return;
        text += piece.left(maxLength - text.size());
        metrics.insert("reasoning_text", text);
    }

    QString decode(const QByteArray& record) {
        if (record == "[DONE]") {
            done = true;
            return {};
        }
        const auto item = QJsonDocument::fromJson(record).object();
        if (item.isEmpty() || item.contains("error")) {
            error = item.value("error").toObject().value("message").toString().left(240);
            if (error.isEmpty()) error = QStringLiteral("Invalid chat response.");
            return {};
        }
        if (gemini) return gemini_delta(item);
        const auto usage = item.value("usage").toObject();
        for (const auto key : {"prompt_tokens", "completion_tokens", "total_tokens"}) {
            if (usage.value(key).isDouble()) metrics.insert(key, usage.value(key));
        }
        const auto cached = usage.value("prompt_tokens_details").toObject().value("cached_tokens");
        const auto thinking = usage.value("completion_tokens_details").toObject().value("reasoning_tokens");
        if (cached.isDouble()) metrics.insert("cached_tokens", cached);
        if (thinking.isDouble()) metrics.insert("reasoning_tokens", thinking);
        const auto timings = item.value("timings").toObject();
        for (const auto key : {"prompt_ms", "prompt_per_second", "predicted_ms", "predicted_per_second"}) {
            if (timings.value(key).isDouble()) metrics.insert(key, timings.value(key));
        }
        const auto choices = item.value("choices").toArray();
        if (choices.isEmpty()) return {};
        const auto choice = choices.first().toObject();
        if (choice.value("finish_reason").isString()) metrics.insert("finish", choice.value("finish_reason"));
        const auto delta = choice.value("delta").toObject();
        add_reasoning(delta.value("reasoning_content").toString(delta.value("reasoning").toString()));
        const auto content = delta.value("content").toString();
        text_size_ += content.size();
        if (!content.trimmed().isEmpty()) has_text_ = true;
        return content;
    }

    QString gemini_delta(const QJsonObject& item) {
        const auto usage = item.value("usageMetadata").toObject();
        const auto copy = [&](const char* key, const char* name) {
            if (usage.value(key).isDouble()) metrics.insert(name, usage.value(key));
        };
        copy("promptTokenCount", "prompt_tokens");
        copy("candidatesTokenCount", "completion_tokens");
        copy("totalTokenCount", "total_tokens");
        copy("thoughtsTokenCount", "reasoning_tokens");
        copy("toolUsePromptTokenCount", "tool_tokens");
        copy("cachedContentTokenCount", "cached_tokens");
        for (const auto& detail : usage.value("promptTokensDetails").toArray()) {
            const auto part = detail.toObject();
            const auto kind = part.value("modality").toString().toLower();
            if ((kind == "audio" || kind == "video" || kind == "image") && part["tokenCount"].isDouble())
                metrics.insert(kind + "_tokens", part["tokenCount"]);
        }
        const auto candidates = item.value("candidates").toArray();
        if (candidates.isEmpty()) {
            if (item.value("promptFeedback").toObject().contains("blockReason"))
                error = QStringLiteral("The provider declined this request.");
            return {};
        }
        const auto candidate = candidates.first().toObject();
        const auto finish = candidate.value("finishReason").toString();
        if (!finish.isEmpty()) {
            metrics.insert("finish", finish == "MAX_TOKENS" ? "length" : finish);
            if (finish != "STOP" && finish != "MAX_TOKENS")
                error = QStringLiteral("Generation interrupted (%1).").arg(finish.left(48));
        }
        QString visible;
        for (const auto& value : candidate.value("content").toObject().value("parts").toArray()) {
            const auto part = value.toObject();
            if (part.value("thought").toBool()) add_reasoning(part.value("text").toString());
            else visible += part.value("text").toString();
        }
        text_size_ += visible.size();
        if (!visible.trimmed().isEmpty()) has_text_ = true;
        return visible;
    }

    QByteArray pending_;
    QByteArray record_;
    qsizetype text_size_ = 0;
    bool has_text_ = false;
};

} // namespace aidu::ui
