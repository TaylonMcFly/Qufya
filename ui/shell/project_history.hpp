#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QHash>

namespace aidu::ui {

// The desktop may hold direct chat turns the CLI never saw. Preserve them
// and their usage data when a task finishes or a CLI continuation arrives.
inline QJsonArray merge_project_history(QJsonArray local, const QJsonArray& remote) {
    auto key = [](const QJsonObject& turn) {
        auto role = turn.value("role").toString();
        if (role == "ai") role = "assistant";
        // A task has one request and at most one final response (success or error).
        return turn.value("task_id").toString() + (role == "user" ? "/request" : "/result");
    };
    QHash<QString, qsizetype> positions;
    for (qsizetype i = 0; i < local.size(); ++i) {
        const auto obj = local.at(i).toObject();
        if (!obj.value("task_id").toString().isEmpty()) positions.insert(key(obj), i);
    }
    qsizetype next = 0;
    for (const auto& value : remote) {
        auto entry = value.toObject();
        const auto id = entry.value("task_id").toString();
        if (id.isEmpty()) continue;
        auto pos = positions.value(key(entry), -1);
        if (pos < 0 && (id.startsWith("history-") || id.startsWith("restore-") ||
                        (next && local.at(next - 1).toObject().value("task_id").toString() == id))) {
            // Direct turns receive IDs on first synchronization. Match them
            // in order, never collapse identical prompts from different tasks.
            for (auto i = next; i < local.size(); ++i) {
                auto candidate = local.at(i).toObject();
                if (!candidate.value("task_id").toString().isEmpty()) continue;
                auto role = candidate.value("role").toString();
                if (role == "ai") role = "assistant";
                if (entry.value("role") == role && candidate.value("text") == entry.value("text")) {
                    pos = i;
                    break;
                }
            }
            if (pos < 0 && id.startsWith("history-")) continue;
        }
        if (pos < 0) {
            pos = local.size();
            local.append(entry);
        } else {
            auto previous = local.at(pos).toObject();
            if (previous.contains("attachments")) entry["text"] = previous.value("text");
            for (const auto& field : {"meta", "usage", "attachments"})
                if (previous.contains(field)) entry.insert(field, previous.value(field));
            if (entry.value("model").toString().isEmpty()) entry["model"] = previous.value("model");
            local[pos] = entry;
        }
        positions.insert(key(entry), pos);
        next = pos + 1;
    }
    return local;
}

} // namespace aidu::ui
