#include "ui/shell/project_profile.hpp"
#include "ui/ipc/git_mcp.hpp"
#include <QCheckBox>
#include <QCoreApplication>
#include <algorithm>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QVBoxLayout>

namespace aidu::ui {
namespace {
bool save_profile(config::ConfigSync& cfg, const ProjectProfile& p, bool forget, std::string& error) {
    using namespace config;
    auto settings = cfg.snapshot();
    const auto key = project_list_key();
    const auto* value = get_by_dotted_key(settings, key);
    if (value && !value->is_array()) {
        error = "Invalid project list in settings.ini";
        return false;
    }
    TomlArray rows = value ? *value->as_array() : TomlArray{};
    auto it = std::find_if(rows.begin(), rows.end(), [&](const auto& row) {
        const auto* path = row.is_table() ? get_by_dotted_key(*row.as_table(), "root") : nullptr;
        return path && path->is_string() &&
               project_key(QString::fromStdString(std::get<std::string>(path->data))) == project_key(p.root);
    });
    if (forget) {
        if (it != rows.end()) rows.erase(it);
    } else {
        if (it == rows.end()) it = rows.emplace(rows.begin(), TomlTable{});
        auto& record = *it->as_table();
        record["root"] = TomlValue(p.root.toStdString());
        record["name"] = TomlValue(p.name.toStdString());
        record["git"] = TomlValue(p.git);
        record["desktop_commander"] = TomlValue(p.desktop);
    }
    return set_by_dotted_key(settings, key, TomlValue(std::move(rows))) && cfg.save_atomic(settings, error);
}
}

bool save_project_mcp(config::ConfigSync& cfg, const QString& root, bool git, bool desktop, std::string& error) {
    for (auto profile : project_profiles(cfg.snapshot())) {
        if (project_key(profile.root) != project_key(root)) continue;
        profile.git = git;
        profile.desktop = desktop;
        return save_profile(cfg, profile, false, error);
    }
    return false;
}

QString edit_project(QWidget* parent, config::ConfigSync& cfg, QString root, QString parentDir) {
    const auto tr = [](const char* text) { return QCoreApplication::translate("ProjectDialog", text); };
    const bool editing = !root.isEmpty();
    QDialog dialog(parent);
    dialog.setObjectName("ProjectDialog");
    dialog.setWindowTitle(editing ? tr("Project settings") : tr("Add project"));
    dialog.setMinimumWidth(474);
    auto* layout = new QVBoxLayout(&dialog);
    layout->setSizeConstraint(QLayout::SetDefaultConstraint);
    layout->setContentsMargins(20, 18, 20, 18);
    layout->setSpacing(10);
    auto* mode = new QComboBox(&dialog);
    mode->setObjectName("ProjectMode");
    mode->addItems({tr("Create a new folder"), tr("Use an existing folder")});
    mode->setCurrentIndex(editing ? 1 : 0);
    mode->setVisible(!editing);
    layout->addWidget(mode);
    auto* name = new QLineEdit(&dialog);
    name->setObjectName("ProjectName");
    name->setMaxLength(100);
    layout->addWidget(new QLabel(tr("Project name")));
    layout->addWidget(name);
    auto* location = new QLabel;
    layout->addWidget(location);
    auto* row = new QHBoxLayout;
    auto* path = new QLineEdit(QDir::toNativeSeparators(editing ? root : parentDir), &dialog);
    path->setObjectName("ProjectFolder");
    path->setReadOnly(editing);
    row->addWidget(path, 1);
    auto* browse = new QPushButton(tr("Browse…"));
    browse->setVisible(!editing);
    row->addWidget(browse);
    layout->addLayout(row);
    auto* init = new QCheckBox(tr("Initialize a Git repository in the new folder"));
    init->setObjectName("InitializeGit");
    layout->addWidget(init);
    auto* tools = new QHBoxLayout;
    auto* git = new QCheckBox(tr("Git MCP for this project"));
    git->setObjectName("ProjectGitMcp");
    auto* test = new QPushButton(tr("Test"));
    test->setObjectName("TestProjectMcp");
    tools->addWidget(git);
    tools->addStretch();
    tools->addWidget(test);
    layout->addLayout(tools);
    auto* dcRow = new QHBoxLayout;
    auto* dc = new QCheckBox(tr("Desktop Commander · read only"));
    dc->setObjectName("ProjectDesktopCommander");
    dc->setToolTip(tr("List the project folder and preview UTF-8 text files. No terminal or writes."));
    auto* dcTest = new QPushButton(tr("Test"));
    dcTest->setObjectName("TestDesktopCommander");
    dcRow->addWidget(dc);
    dcRow->addStretch();
    dcRow->addWidget(dcTest);
    layout->addLayout(dcRow);
    auto* info = new QLabel;
    info->setWordWrap(true);
    info->setTextFormat(Qt::PlainText);
    layout->addWidget(info);
    auto* status = new QLabel;
    status->setObjectName("ProjectMcpResult");
    status->setWordWrap(true);
    status->setTextFormat(Qt::PlainText);
    layout->addWidget(status);
    auto* preview = new QPlainTextEdit;
    preview->setReadOnly(true);
    preview->setMinimumWidth(448);
    preview->setFixedHeight(156);
    preview->setObjectName("ProjectMcpPreview");
    preview->hide();
    layout->addWidget(preview);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    auto* save = buttons->button(QDialogButtonBox::Save);
    save->setObjectName("SaveProject");
    save->setDefault(true);
    layout->addWidget(buttons);
    const auto profiles = project_profiles(cfg.snapshot());
    bool registered = false;
    if (editing) {
        name->setText(QDir(root).dirName());
        for (const auto& profile : profiles) {
            if (project_key(profile.root) != project_key(root)) continue;
            registered = true;
            dc->setChecked(profile.desktop);
            name->setText(profile.name);
            break;
        }
    }
    const auto creating = [&] { return mode->currentIndex() == 0; };
    const auto selected = [&]() -> QString {
        const QFileInfo dir(QDir::fromNativeSeparators(path->text().trimmed()));
        return dir.isAbsolute() && dir.isDir() ? dir.canonicalFilePath() : QString{};
    };
    const auto update = [&] {
        const bool create = creating();
        const bool available = create ? init->isChecked() : ProjectMcp::repository(selected());
        location->setText(create ? tr("Parent folder") : tr("Project folder"));
        init->setVisible(create);
        git->setEnabled(available);
        test->setVisible(!create);
        dcTest->setVisible(!create);
        dcTest->setEnabled(!create && !selected().isEmpty());
        test->setEnabled(available && !create);
        save->setText(editing ? tr("Save") : create ? tr("Create project") : tr("Add project"));
        name->setPlaceholderText(create ? tr("New folder name") : tr("Use folder name"));
        info->setText(available ? (create ? tr("After creation, open Project settings to test Git MCP.") :
            tr("Test reads Git status or lists the project folder locally. Review results in chat before sending."))
            : create ? tr("Select Git initialization to enable Git MCP.") :
            tr("Git MCP requires a repository. Desktop Commander works with ordinary project folders."));
        path->setToolTip(path->text());
        status->clear();
        preview->hide();
    };
    QObject::connect(browse, &QPushButton::clicked, &dialog, [&] {
        const auto dir = QFileDialog::getExistingDirectory(&dialog, location->text(), path->text());
        if (!dir.isEmpty()) path->setText(QDir::toNativeSeparators(dir));
    });
    QObject::connect(mode, &QComboBox::currentIndexChanged, &dialog, [&] {
        git->setChecked(false);
        path->setText(creating() ? QDir::toNativeSeparators(parentDir) : QString{});
        update();
    });
    QObject::connect(path, &QLineEdit::textChanged, &dialog, [&] { git->setChecked(false); dc->setChecked(false); update(); });
    QObject::connect(init, &QCheckBox::toggled, &dialog, update);
    update();
    git->setChecked(editing && git->isEnabled() && project_git_enabled(cfg.snapshot(), root));
    const auto check = [&](bool desktop) {
        const auto folder = selected();
        preview->hide();
        status->setText(desktop ? tr("Checking Desktop Commander…") : tr("Checking Git MCP…"));
        dcTest->setEnabled(false);
        test->setEnabled(false);
        mode->setEnabled(false);
        path->setReadOnly(true);
        browse->setEnabled(false);
        save->setEnabled(false);
        auto* req = new ProjectMcp(&dialog);
        const auto done = [=, &dialog](QString text, QString error) {
            mode->setEnabled(true);
            path->setReadOnly(editing);
            browse->setEnabled(true);
            save->setEnabled(true);
            test->setEnabled(ProjectMcp::repository(folder));
            dcTest->setEnabled(true);
            status->setText(!error.isEmpty() ? error : desktop ?
                tr("Desktop Commander · Connected · list_directory passed") :
                tr("Connected · %1 read-only tools · git_status passed").arg(ProjectMcp::tools().size()));
            preview->setPlainText(text);
            preview->setVisible(error.isEmpty());
            dialog.layout()->activate();
            dialog.adjustSize();
        };
        if (desktop) req->run_desktop(folder, "list_directory", {}, done);
        else req->run(folder, "git_status", done);
    };
    QObject::connect(test, &QPushButton::clicked, &dialog, [&] { check(false); });
    QObject::connect(dcTest, &QPushButton::clicked, &dialog, [&] { check(true); });
    QString saved;
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (registered) {
        auto* forget = buttons->addButton(tr("Remove from list"), QDialogButtonBox::ActionRole);
        forget->setObjectName("ForgetProject");
        forget->setToolTip(tr("Keep files and chats. Chats retain their folder and use the default Git MCP setting."));
        QObject::connect(forget, &QPushButton::clicked, &dialog, [&] {
            std::string error;
            if (save_profile(cfg, {root, {}, false}, true, error)) dialog.accept();
            else status->setText(QString::fromStdString(error));
        });
    }
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        QString folder = selected();
        if (folder.isEmpty()) return status->setText(tr("Select an existing folder with an absolute path."));
        QString title = name->text().trimmed();
        const bool enable = git->isEnabled() && git->isChecked();
        if (creating()) {
            static const QRegularExpression invalid(R"rx([/\\:*?"<>|\x00-\x1f]|[. ]$|^(con|prn|aux|nul|com[1-9]|lpt[1-9])(\.|$))rx",
                                                    QRegularExpression::CaseInsensitiveOption);
            if (title.isEmpty() || title.contains(invalid))
                return status->setText(tr("Enter a valid folder name without path separators."));
            QDir parentFolder(folder);
            const auto target = parentFolder.filePath(title);
            if (QFileInfo::exists(target)) return status->setText(tr("Folder already exists. Choose Use an existing folder."));
            const auto bin = QStandardPaths::findExecutable("git");
            if (init->isChecked() && bin.isEmpty()) return status->setText(tr("Git was not found on PATH."));
            if (!parentFolder.mkdir(title)) return status->setText(tr("Could not create the folder. Check permissions."));
            folder = QFileInfo(target).canonicalFilePath();
            if (folder.isEmpty()) return status->setText(tr("Cannot access the new folder."));
            if (init->isChecked()) {
                QProcess proc;
                proc.setWorkingDirectory(folder);
                auto env = QProcessEnvironment::systemEnvironment();
                for (const auto& key : env.keys()) if (key.startsWith("GIT_", Qt::CaseInsensitive)) env.remove(key);
                proc.setProcessEnvironment(env);
                proc.start(bin, {"init", "--quiet", "--template=", "."});
                if (!proc.waitForFinished(5000) || proc.exitCode() != 0 || !ProjectMcp::repository(folder)) {
                    proc.kill();
                    mode->setCurrentIndex(1);
                    path->setText(QDir::toNativeSeparators(folder));
                    return status->setText(tr("Folder created. Git initialization failed. You can add the folder without Git."));
                }
            }
        }
        if (title.isEmpty()) title = QDir(folder).dirName();
        if (title.isEmpty()) return status->setText(tr("Enter a project name."));
        if (!editing) for (const auto& p : profiles)
            if (project_key(p.root) == project_key(folder))
                return status->setText(tr("Already added. Open project settings from the sidebar."));
        std::string error;
        if (!save_profile(cfg, {folder, title, enable && ProjectMcp::repository(folder), dc->isChecked()}, false, error)) {
            if (creating()) {
                mode->setCurrentIndex(1);
                path->setText(QDir::toNativeSeparators(folder));
                git->setChecked(enable);
            }
            return status->setText(tr("Could not save project. %1").arg(QString::fromStdString(error)));
        }
        saved = folder;
        dialog.accept();
    });
    dialog.exec();
    return saved;
}

} // namespace aidu::ui
