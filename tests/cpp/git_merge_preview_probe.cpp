#include "ui/panels/git_diff_panel.hpp"

#include <QApplication>
#include <QFile>
#include <QLabel>
#include <QProcess>
#include <QPushButton>
#include <QTemporaryDir>
#include <iostream>

static QString git(const QString& root, const QStringList& args) {
    QProcess p;
    p.setWorkingDirectory(root);
    p.start("git", args);
    if (!p.waitForFinished(10000) || p.exitCode() != 0) {
        std::cerr << "git failed: " << args.join(' ').toStdString() << " "
                  << p.readAllStandardError().toStdString() << std::endl;
        std::exit(2);
    }
    return QString::fromUtf8(p.readAllStandardOutput()).trimmed();
}

static void write(const QString& path, const QByteArray& bytes) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size()) std::exit(3);
}

static QPushButton* button(aidu::ui::GitDiffPanel& panel, const QString& text) {
    for (auto* btn : panel.findChildren<QPushButton*>()) if (btn->text() == text) return btn;
    std::cerr << "button missing: " << text.toStdString() << std::endl;
    std::exit(4);
}

static bool blocked(aidu::ui::GitDiffPanel& panel) {
    for (auto* label : panel.findChildren<QLabel*>())
        if (label->text().contains("changed since preview")) return true;
    return false;
}

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QTemporaryDir dir;
    if (!dir.isValid()) return 5;
    const QString root = dir.path();
    git(root, {"init", "-b", "main"});
    git(root, {"config", "user.email", "fixture@example.invalid"});
    git(root, {"config", "user.name", "Fixture"});
    write(root + "/file.txt", "base\n");
    git(root, {"add", "file.txt"});
    git(root, {"commit", "-m", "base"});
    const QString base = git(root, {"rev-parse", "HEAD"});
    git(root, {"checkout", "-b", "feature"});
    write(root + "/file.txt", "feature\n");
    git(root, {"commit", "-am", "feature"});
    const QString feature = git(root, {"rev-parse", "HEAD"});
    git(root, {"checkout", "main"});

    aidu::ui::GitDiffPanel panel(root);
    panel.show();
    app.processEvents();
    panel.prepare_merge_preview();
    if (!button(panel, "Confirm Merge")->isVisible()) return 6;
    git(root, {"update-ref", "refs/heads/feature", base});
    button(panel, "Confirm Merge")->click();
    if (git(root, {"rev-parse", "HEAD"}) != base || !blocked(panel)) return 7;

    git(root, {"update-ref", "refs/heads/feature", feature});
    panel.refresh();
    panel.prepare_merge_preview();
    if (!button(panel, "Confirm Merge")->isVisible()) return 8;
    write(root + "/untracked.txt", "dirty\n");
    button(panel, "Confirm Merge")->click();
    if (git(root, {"rev-parse", "HEAD"}) != base || !blocked(panel)) return 9;

    QFile::remove(root + "/untracked.txt");
    panel.refresh();
    panel.prepare_merge_preview();
    if (!button(panel, "Confirm Merge")->isVisible()) return 10;
    button(panel, "Confirm Merge")->click();
    if (git(root, {"rev-parse", "HEAD"}) != feature) return 11;
    std::cout << "stale source blocked; dirty destination blocked; fresh fast-forward succeeded" << std::endl;
    return 0;
}
