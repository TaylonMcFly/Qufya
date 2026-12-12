#pragma once

#include "core/config_sync/config_sync.hpp"
#include <QDir>
#include <QList>
#include <QString>

class QWidget;

namespace aidu::ui {

struct ProjectProfile {
    QString root, name;
    bool git = false;
    bool desktop = false;
};

inline QString project_key(QString path) {
    if (path.isEmpty()) return {};
    path = QDir::cleanPath(QDir::fromNativeSeparators(path));
#ifdef Q_OS_WIN
    path = path.toCaseFolded();
#endif
    return path;
}

inline std::string project_list_key() {
    return "ui.projects." + config::ConfigSync::active_os_key() + ".profiles";
}

inline QList<ProjectProfile> project_profiles(const config::TomlTable& settings) {
    QList<ProjectProfile> profiles;
    const auto* list = config::get_by_dotted_key(settings, project_list_key());
    if (!list || !list->is_array()) return profiles;
    for (const auto& row : *list->as_array()) {
        if (!row.is_table()) continue;
        const auto field = [&](const char* key) { return config::get_by_dotted_key(*row.as_table(), key); };
        const auto text = [&](const char* key) {
            const auto* v = field(key);
            return v && v->is_string() ? QString::fromStdString(std::get<std::string>(v->data)) : QString{};
        };
        const auto root = text("root");
        const auto* git = field("git");
        const auto* dc = field("desktop_commander");
        if (!root.isEmpty() && QDir::isAbsolutePath(root))
            profiles.append({root, text("name"), git && git->is_bool() && std::get<bool>(git->data),
                             dc && dc->is_bool() && std::get<bool>(dc->data)});
    }
    return profiles;
}

inline bool project_desktop_enabled(const config::TomlTable& settings, const QString& root) {
    const auto key = project_key(root);
    for (const auto& profile : project_profiles(settings))
        if (project_key(profile.root) == key) return profile.desktop;
    return false;
}

inline bool project_git_enabled(const config::TomlTable& settings, const QString& root) {
    const auto key = project_key(root);
    for (const auto& profile : project_profiles(settings))
        if (project_key(profile.root) == key) return profile.git;
    const auto* fallback = config::get_by_dotted_key(settings, "mcp.servers.git.enabled");
    return fallback && fallback->is_bool() && std::get<bool>(fallback->data);
}

bool save_project_mcp(config::ConfigSync& cfg, const QString& root, bool git, bool desktop, std::string& error);
QString edit_project(QWidget* parent, config::ConfigSync& cfg, QString root, QString parentDir);

} // namespace aidu::ui
