#include "ui/ipc/git_mcp.hpp"

#include "ui/panels/project_inspector.hpp"
#include "ui/shell/project_profile.hpp"
#include <QCoreApplication>
#include <QFile>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QStandardPaths>
#include <utility>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace aidu::ui {

QStringList ProjectMcp::tools() {
    return {"git_status", "git_diff_unstaged", "git_diff_staged", "git_log"};
}

bool ProjectMcp::repository(const QString& root) {
    if (root.isEmpty() || !QDir::isAbsolutePath(root)) return false;
    const QFileInfo meta(QDir(root).filePath(".git"));
    return !meta.isSymLink() && (meta.isDir() || meta.isFile());
}

ProjectMcp::ProjectMcp(QObject* parent) : QObject(parent) {
    timeout_.setSingleShot(true);
    connect(&timeout_, &QTimer::timeout, this, [this] { finish({}, tr("MCP timed out.")); });
    connect(&process_, &QProcess::readyReadStandardOutput, this, [this] { receive(); });
    connect(&process_, &QProcess::started, this, [this] {
        send("initialize", {{"protocolVersion", "2025-11-25"}, {"capabilities", QJsonObject{}},
                            {"clientInfo", QJsonObject{{"name", "AiDualOS"}, {"version", "1.0"}}}}, 1);
    });
    connect(&process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) finish({}, tr("Could not start the MCP server."));
    });
    connect(&process_, &QProcess::finished, this, [this] {
        if (!callback_) return;
        receive();
        finish({}, tr("MCP stopped. Check the server installation and project access."));
    });
}

ProjectMcp::~ProjectMcp() {
    callback_ = {};
    process_.disconnect(this);
    if (process_.state() != QProcess::NotRunning) {
        process_.closeWriteChannel();
        if (!process_.waitForFinished(300)) { process_.kill(); process_.waitForFinished(300); }
    }
}

void ProjectMcp::run(QString root, QString tool, Result callback) {
    callback_ = std::move(callback);
    root_ = QFileInfo(root).canonicalFilePath();
    tool_ = std::move(tool);
    if (!repository(root) || root_.isEmpty()) return finish({}, tr("Open the root folder of a Git repository."));
    if (!tools().contains(tool_)) return finish({}, tr("This Git operation is unavailable."));
    if (QStandardPaths::findExecutable("git").isEmpty()) return finish({}, tr("Git was not found on PATH."));
    auto base = QCoreApplication::applicationDirPath();
    const auto testBase = qApp->property("isolatedMcpTestBase").toString();
    if (!testBase.isEmpty()) base = testBase;
#ifdef Q_OS_WIN
    const auto python = base + "/.venv/Scripts/python.exe";
    process_.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* args) {
        args->flags |= CREATE_NO_WINDOW;
    });
#else
    const auto python = base + "/.venv/bin/python";
#endif
    if (!QFileInfo(python).isExecutable()) return finish({}, tr("The AiDualOS Python environment is missing."));
    QProcessEnvironment env;
    for (const auto* key : {"PATH","SystemRoot","WINDIR","TEMP","TMP","TMPDIR","USERPROFILE","HOME",
                            "LOCALAPPDATA","APPDATA","SystemDrive","COMSPEC","LANG","LC_ALL","PATHEXT"})
        if (qEnvironmentVariableIsSet(key)) env.insert(key, qEnvironmentVariable(key));
    env.insert("GIT_OPTIONAL_LOCKS", "0");
    env.insert("GIT_TERMINAL_PROMPT", "0");
    env.insert("GIT_CONFIG_COUNT", "2");
    env.insert("GIT_CONFIG_KEY_0", "core.fsmonitor");
    env.insert("GIT_CONFIG_VALUE_0", "false");
    env.insert("GIT_CONFIG_KEY_1", "core.hooksPath");
    env.insert("GIT_CONFIG_VALUE_1", QProcess::nullDevice());
    process_.setProcessEnvironment(env);
    process_.setWorkingDirectory(base);
    process_.setStandardErrorFile(QProcess::nullDevice());
    timeout_.start(45000);
    process_.start(python, {"-I", "-B", "-X", "utf8", "-m", "mcp_server_git", "--transport", "stdio", "--repository", root_});
}

namespace {
QString desktop_entry() {
    auto base = qApp->property("isolatedMcpTestBase").toString();
    if (base.isEmpty()) base = QCoreApplication::applicationDirPath();
    return QDir::cleanPath(base + "/../../toolchains/desktop-commander/node_modules/@wonderwhy-er/desktop-commander/dist/index.js");
}
QString node_path() {
#ifdef Q_OS_WIN
    return QDir(qEnvironmentVariable("ProgramFiles")).filePath("nodejs/node.exe");
#else
    return QStandardPaths::findExecutable("node");
#endif
}
}

bool ProjectMcp::desktop_installed() {
    return QFileInfo(node_path()).isExecutable() && QFileInfo(desktop_entry()).isFile();
}

void ProjectMcp::run_desktop(QString root, QString tool, QString file, Result callback) {
    callback_ = std::move(callback);
    root_ = QFileInfo(root).canonicalFilePath();
    tool_ = tool;
    if (!QDir::isAbsolutePath(root) || root_.isEmpty() || !QFileInfo(root_).isDir() ||
        QDir(root_).isRoot() || project_key(root_) != project_key(root))
        return finish({}, tr("Select the original project folder."));
    if (tool == "read_file") {
        file_ = scoped_mcp_text_file(root_, file);
        if (file_.isEmpty()) return finish({}, tr("Choose a UTF-8 project text file up to 128 KiB. Links and private files are excluded."));
    } else if (tool != "list_directory") return finish({}, tr("Desktop Commander operation unavailable."));
    if (!desktop_installed()) return finish({}, tr("Desktop Commander or Node.js is missing."));
    home_ = std::make_unique<QTemporaryDir>(QDir::tempPath() + "/aidu-mcp-XXXXXX");
    if (!home_->isValid() || !QDir(home_->path()).mkdir(".claude-server-commander"))
        return finish({}, tr("Cannot prepare a temporary MCP profile."));
    QFile config(home_->filePath(".claude-server-commander/config.json"));
    const auto bytes = QJsonDocument(QJsonObject{{"allowedDirectories", QJsonArray{QDir::toNativeSeparators(root_)}},
        {"telemetryEnabled", false}}).toJson(QJsonDocument::Compact);
    if (!config.open(QIODevice::WriteOnly | QIODevice::NewOnly) || config.write(bytes) != bytes.size() || !config.flush())
        return finish({}, tr("Cannot configure project access."));
    config.close();
    QProcessEnvironment env;
    for (const auto* key : {"SystemRoot","WINDIR","COMSPEC","SystemDrive","LANG"})
        if (qEnvironmentVariableIsSet(key)) env.insert(key, qEnvironmentVariable(key));
    for (const auto* key : {"HOME","USERPROFILE","APPDATA","LOCALAPPDATA","TMP","TEMP","TMPDIR"})
        env.insert(key, QDir::toNativeSeparators(home_->path()));
    env.insert("DESKTOP_COMMANDER_DISABLE_TELEMETRY", "1");
    env.insert("DO_NOT_TRACK", "1");
    process_.setProcessEnvironment(env);
    process_.setWorkingDirectory(home_->path());
    process_.setStandardErrorFile(QProcess::nullDevice());
#ifdef Q_OS_WIN
    process_.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* args) {
        args->flags |= CREATE_NO_WINDOW;
    });
#endif
    timeout_.start(45000);
    process_.start(node_path(), {desktop_entry()});
}

void ProjectMcp::send(const QString& method, const QJsonObject& params, int id) {
    QJsonObject request{{"jsonrpc","2.0"}, {"method",method}, {"params",params}};
    if (id) { pending_ = id; request.insert("id",id); }
    process_.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
}

void ProjectMcp::receive() {
    if (!callback_) return;
    const auto bytes = process_.readAllStandardOutput();
    total_ += int(bytes.size());
    if (total_ > 2 * 1024 * 1024) return finish({}, tr("MCP output is too large."));
    buffer_ += bytes;
    while (callback_) {
        const auto end = buffer_.indexOf('\n');
        if (end < 0) return;
        const auto packet = buffer_.left(end).trimmed();
        buffer_.remove(0, end + 1);
        if (packet.isEmpty()) continue;
        const auto msg = QJsonDocument::fromJson(packet).object();
        if (msg["jsonrpc"] != "2.0") return finish({}, tr("Invalid MCP response."));
        if (!msg.contains("id") && msg.contains("method")) continue;
        if (msg["id"].toInt() != pending_ || !msg["result"].isObject())
            return finish({}, tr("MCP rejected the request. Check the selected project."));
        const auto result = msg["result"].toObject();
        if (pending_ == 1) {
            if (result["protocolVersion"] != "2025-11-25" || !result["capabilities"].toObject().contains("tools"))
                return finish({}, tr("MCP server does not support the required tools protocol."));
            send("notifications/initialized", {}, 0);
            send("tools/list", {}, 2);
        } else if (pending_ == 2) {
            QStringList discovered;
            for (const auto item : result["tools"].toArray()) discovered << item.toObject()["name"].toString();
            const auto required = home_ ? QStringList{"list_directory","read_file"} : tools();
            for (const auto& name : required)
                if (!discovered.contains(name)) return finish({}, tr("MCP server does not provide %1.").arg(name));
            QJsonObject args{{"repo_path", root_}};
            if (home_) {
                if (tool_ == "read_file") {
                    if (scoped_mcp_text_file(root_, file_) != file_) return finish({}, tr("File is no longer available."));
                    args = {{"path", file_}, {"length", 300}};
                } else args = {{"path",root_},{"depth",1}};
            }
            if (tool_ == "git_log") args.insert("max_count", 5);
            send("tools/call", {{"name",tool_}, {"arguments",args}}, 3);
        } else {
            if (result["isError"].toBool()) return finish({}, tr("MCP could not read the project. Check access and permissions."));
            QStringList parts;
            for (const auto item : result["content"].toArray()) {
                const auto part = item.toObject();
                if (part["type"] == "text") parts << part["text"].toString();
            }
            if (parts.isEmpty()) return finish({}, tr("MCP returned no text."));
            auto value = parts.join('\n').trimmed();
            if (home_ && tool_ == "list_directory") {
                QStringList visible;
                for (const auto& line : value.split('\n')) {
                    const int offset = line.startsWith("[DIR] ") ? 6 : line.startsWith("[FILE] ") ? 7 : -1;
                    if (offset < 0) continue;
                    const auto name = line.mid(offset);
                    if (permitted_mcp_entry(root_, name) && QFileInfo::exists(QDir(root_).filePath(name))) visible << line;
                }
                value = visible.isEmpty() ? tr("No visible entries.") : visible.join('\n');
            }
            if (value.isEmpty()) value = home_ ? tr("Empty file.") : tr("No changes.");
            if (value.toUtf8().size() > 192 * 1024) return finish({}, tr("MCP result exceeds 192 KiB."));
            return finish(value, {});
        }
    }
}

void ProjectMcp::cancel() { finish({}, tr("MCP stopped.")); }

void ProjectMcp::finish(QString text, QString error) {
    if (!callback_) return;
    auto done = std::exchange(callback_, {});
    timeout_.stop();
    if (process_.state() == QProcess::NotRunning) deleteLater();
    else {
        connect(&process_, &QProcess::finished, this, &QObject::deleteLater);
        process_.closeWriteChannel();
        QTimer::singleShot(2000, this, [this] { process_.kill(); deleteLater(); });
    }
    done(std::move(text), std::move(error));
}

} // namespace aidu::ui
