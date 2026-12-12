#include "ui/panels/project_inspector.hpp"
#include "ui/theme/theme_tokens.hpp"

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileSystemModel>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QPixmap>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QTabWidget>
#include <QAbstractItemModel>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QThread>
#include <QToolButton>
#include <QTreeView>
#include <QTreeWidget>
#include <QtGui/qimage.h>
#include <iostream>

static bool write_file(const QString& path, const QByteArray& data) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

static bool git(const QString& root, const QStringList& args) {
    QProcess process;
    process.setWorkingDirectory(root);
    process.start("git", args);
    return process.waitForFinished(10000) && process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
}

static QByteArray git_bytes(const QString& root, const QStringList& args) {
    QProcess process;
    process.setWorkingDirectory(root);
    process.start("git", args);
    if (!process.waitForFinished(10000) || process.exitCode() != 0) return {};
    return process.readAllStandardOutput();
}

static QModelIndex find_child(QTreeView* tree, const QModelIndex& parent, const QString& name) {
    auto* model = tree->model();
    for (int i = 0; i < model->rowCount(parent); ++i) {
        const QModelIndex index = model->index(i, 0, parent);
        if (index.data().toString() == name) return index;
    }
    return {};
}

static bool wait_child(QApplication& app, QTreeView* tree, const QPersistentModelIndex& parent, const QString& name) {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 5000) {
        app.processEvents();
        if (parent.isValid() && find_child(tree, parent, name).isValid()) return true;
        QThread::msleep(10);
    }
    return false;
}

static bool wait_top_child(QApplication& app, QTreeView* tree, const QString& name) {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 5000) {
        app.processEvents();
        if (tree->rootIndex().isValid() && find_child(tree, tree->rootIndex(), name).isValid()) return true;
        QThread::msleep(10);
    }
    return false;
}

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QTemporaryDir temp;
    if (!temp.isValid()) return 1;
    const QString root = temp.path() + "/repo";
    if (!QDir().mkpath(root) || !git(root, {"init"}) || !git(root, {"config", "user.email", "fixture@example.invalid"}) ||
        !git(root, {"config", "user.name", "Fixture"}) || !write_file(root + "/hello.txt", "before\n") ||
        !git(root, {"add", "hello.txt"}) || !git(root, {"commit", "-m", "initial"}) ||
        !write_file(root + "/hello.txt", "after\n")) return 2;
    aidu::ui::ProjectInspector inspector;
    inspector.set_project_root(root);
    inspector.open_relative_path("hello.txt");
    auto* file = inspector.findChild<QPlainTextEdit*>("projectInspectorFile");
    auto* diff = inspector.findChild<QPlainTextEdit*>("projectInspectorDiff");
    auto* status = inspector.findChild<QLabel*>("projectInspectorStatus");
    if (!file || !diff || !status || file->toPlainText() != "after\n") return 3;
    QElapsedTimer timer;
    timer.start();
    while (diff->toPlainText().contains("Loading Git") && timer.elapsed() < 8000) {
        app.processEvents();
        QThread::msleep(10);
    }
    if (!diff->toPlainText().contains("-before") || !diff->toPlainText().contains("+after")) return 4;

    const auto wait_for_original = [&](const QString& expected) {
        QElapsedTimer elapsed;
        elapsed.start();
        while (elapsed.elapsed() < 6000 && diff->textCursor().selectedText() != expected) {
            app.processEvents();
            QThread::msleep(10);
        }
        return diff->textCursor().selectedText() == expected;
    };
    if (!inspector.open_original_diff_line("hello.txt", 1, false) || !wait_for_original("-before")) return 105;
    if (!git(root, {"add", "hello.txt"}) || !write_file(root + "/hello.txt", "later\n") ||
        !inspector.open_original_diff_line("hello.txt", 1, true) || !wait_for_original("-after")) return 106;
    const auto old_line = inspector.file_preview_state();
    inspector.set_project_root(root);
    if (old_line.value("original_line").toInt() != 1 || !old_line.value("against_index").toBool() ||
        !inspector.restore_file_preview(old_line) || !wait_for_original("-after")) return 107;
    if (!QFile::remove(root + "/hello.txt") || !inspector.open_original_diff_line("hello.txt", 1, true) ||
        !wait_for_original("-after") || !file->toPlainText().isEmpty()) return 108;
    if (!git(root, {"reset", "--", "hello.txt"}) || !write_file(root + "/hello.txt", "after\n")) return 109;

    const QString artifacts = temp.path() + "/task_artifacts";
    const QString first_task = "abcdef123456";
    const QString second_task = "abcdef123457";
    const QByteArray first_diff = "--- a/hello.txt\n+++ b/hello.txt\n@@ -1 +1 @@\n-before\n+intermediate\n";
    const QByteArray second_diff = "--- a/hello.txt\n+++ b/hello.txt\n@@ -1 +1 @@\n-intermediate\n+after\n";
    const QByteArray first_with_header_text =
        first_diff + "@@ -9 +9 @@\n--- a/another file.txt\n+++ b/another file.txt\n";
    const QByteArray another_diff =
        "--- a/another file.txt\n+++ b/another file.txt\n@@ -0,0 +1,2 @@\n+Review notes\n+Apply changes\n";
    const QByteArray protected_diff = "--- a/.netrc\n+++ b/.netrc\n@@ -0,0 +1 @@\n+PRIVATE_TOKEN\n";
    if (!QDir().mkpath(artifacts + '/' + first_task) || !QDir().mkpath(artifacts + '/' + second_task) ||
        !write_file(root + "/another file.txt", "Review notes\nApply changes\n") ||
        !write_file(artifacts + '/' + first_task + "/changes.diff", first_diff) ||
        !write_file(artifacts + '/' + second_task + "/changes.diff", second_diff + another_diff + protected_diff)) return 23;
    inspector.open_task_change(artifacts, first_task, "hello.txt");
    if (diff->toPlainText() != QString::fromUtf8(first_diff) || file->toPlainText() != "after\n") return 24;
    auto* tabs = inspector.findChild<QTabWidget*>("projectInspectorTabs");
    inspector.open_task_patch(artifacts, second_task, {"hello.txt", "another file.txt", ".netrc"});
    if (!tabs || tabs->isTabVisible(tabs->indexOf(file)) ||
        diff->toPlainText() != QString::fromUtf8(second_diff + another_diff) ||
        !status->text().contains("Some saved file changes are unavailable")) return 32;
    inspector.resize(480, 430);
    inspector.show();
    app.processEvents();
    auto* next_hunk = inspector.findChild<QToolButton*>("NextDiffHunk");
    auto* previous_hunk = inspector.findChild<QToolButton*>("PreviousDiffHunk");
    if (!next_hunk || !previous_hunk || !next_hunk->isVisible() || !next_hunk->isEnabled() ||
        previous_hunk->isEnabled()) return 50;
    next_hunk->click();
    if (diff->textCursor().block().text() != "@@ -1 +1 @@" || !next_hunk->isEnabled()) return 51;
    next_hunk->click();
    if (diff->textCursor().block().text() != "@@ -0,0 +1,2 @@" || next_hunk->isEnabled()) return 52;
    previous_hunk->click();
    if (diff->textCursor().block().text() != "@@ -1 +1 @@") return 53;
    auto* gutter = diff->findChild<QWidget*>("ProjectLineNumbers");
    auto* reference = diff->findChild<QToolButton*>("ReferenceDiffLine");
    if (!gutter || !reference) return 54;
    QString referenced_path, referenced_scope;
    qint64 referenced_line = 0;
    bool before = false;
    QObject::connect(&inspector, &aidu::ui::ProjectInspector::diff_line_referenced, &app,
                     [&](const QString& path, qint64 line, bool original, const QString& scope) {
        referenced_path = path;
        referenced_line = line;
        before = original;
        referenced_scope = scope;
    });
    const auto hover = [&](const QString& text) {
        auto cursor = diff->document()->find(text);
        if (cursor.isNull()) return false;
        diff->setTextCursor(cursor);
        diff->ensureCursorVisible();
        const QPoint point(gutter->width() - 3, diff->cursorRect(cursor).center().y());
        QMouseEvent move(QEvent::MouseMove, point, gutter->mapToGlobal(point),
                         Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(gutter, &move);
        return reference->isVisible();
    };
    if (!hover("+Apply changes")) return 55;
    reference->click();
    if (referenced_path != "another file.txt" || referenced_line != 2 || before ||
        !referenced_scope.contains(second_task)) return 56;
    if (!hover("-intermediate")) return 57;
    reference->click();
    if (referenced_path != "hello.txt" || referenced_line != 1 || !before ||
        hover("+++ b/hello.txt")) return 58;
    inspector.open_task_change(artifacts, second_task, "hello.txt");
    if (diff->toPlainText() != QString::fromUtf8(second_diff) || !tabs->isTabVisible(tabs->indexOf(file))) return 25;
    inspector.open_task_change(artifacts, second_task, "another file.txt");
    if (diff->toPlainText() != QString::fromUtf8(another_diff) ||
        file->toPlainText() != "Review notes\nApply changes\n") return 27;
    if (argc == 2) {
        app.setStyleSheet(aidu::ui::ThemeTokens{}.to_stylesheet());
        inspector.resize(450, 330);
        inspector.show();
        app.processEvents();
        if (!inspector.grab().save(QString::fromLocal8Bit(argv[1]))) return 28;
    }
    if (!write_file(artifacts + '/' + first_task + "/changes.diff", first_with_header_text + another_diff)) return 29;
    inspector.open_task_change(artifacts, first_task, "hello.txt");
    if (diff->toPlainText() != QString::fromUtf8(first_with_header_text)) return 30;
    inspector.open_task_change(artifacts, first_task, "another file.txt");
    if (diff->toPlainText() != QString::fromUtf8(another_diff)) return 31;
    inspector.open_task_change(artifacts, "abcdef123458", "hello.txt");
    if (!diff->toPlainText().contains("Saved diff unavailable")) return 26;

    if (!write_file(temp.path() + "/outside.txt", "PRIVATE_OUTSIDE") ||
        !write_file(root + "/.netrc", "PRIVATE_TOKEN") ||
        !QDir().mkpath(root + "/var/state") ||
        !write_file(root + "/var/state/tasks.db", "PRIVATE_STATE")) return 5;
    if (aidu::ui::ProjectInspector::reference_path(root, root + "/hello.txt") != "hello.txt" ||
        !aidu::ui::ProjectInspector::reference_path(root, root + "/.netrc").isEmpty() ||
        !aidu::ui::ProjectInspector::reference_path(root, temp.path() + "/outside.txt").isEmpty()) return 77;
    for (const auto& path : {"../outside.txt", ".netrc", "var/state/tasks.db", "/etc/passwd", "C:/Windows/win.ini"}) {
        inspector.open_relative_path(path);
        if (!file->toPlainText().isEmpty() || !diff->toPlainText().isEmpty()) return 6;
    }
    if (!write_file(root + "/large.txt", QByteArray(2'000'001, 'x')) ||
        !write_file(root + "/binary.txt", QByteArray("binary\0data", 11))) return 7;
    for (const auto& path : {"large.txt", "binary.txt"}) {
        inspector.open_relative_path(path);
        if (!file->toPlainText().isEmpty()) return 8;
    }
    const QColor preview_color(40, 167, 115);
    QImage diagram(96, 60, QImage::Format_RGB32);
    diagram.fill(preview_color);
    QImage oversized(4001, 3000, QImage::Format_Grayscale8);
    oversized.fill(100);
    if (!diagram.save(root + "/diagram.png", "PNG") || !diagram.save(root + "/diagram.jpg", "JPEG") ||
        !diagram.save(root + "/private_key.png", "PNG") || !oversized.save(root + "/oversized.png", "PNG") ||
        !write_file(root + "/vector.png", "<svg xmlns='http://www.w3.org/2000/svg' width='30' height='30'/>")) return 90;
    inspector.open_relative_path("diagram.png");
    app.processEvents();
    const auto png = file->viewport()->grab().toImage();
    if (!file->isVisible() || file->accessibleDescription() != "Image preview, 96 × 60 pixels" ||
        png.pixelColor(png.rect().center()) != preview_color) return 91;
    inspector.open_relative_path("diagram.jpg");
    app.processEvents();
    const auto jpeg = file->viewport()->grab().toImage();
    const auto center_color = jpeg.pixelColor(jpeg.rect().center());
    if (file->accessibleDescription().isEmpty() || center_color.green() < 150 || center_color.red() > 55) return 92;
    inspector.open_relative_path("oversized.png");
    if (!file->accessibleDescription().isEmpty() || !status->text().contains("12 megapixels")) return 93;
    inspector.open_relative_path("vector.png");
    if (!file->accessibleDescription().isEmpty() || !status->text().contains("format is unavailable")) return 94;
    inspector.open_relative_path("private_key.png");
    if (!file->accessibleDescription().isEmpty() || !status->text().contains("outside the permitted")) return 95;
    inspector.open_relative_path("hello.txt");
    if (!file->accessibleDescription().isEmpty() || file->toPlainText() != "after\n") return 96;
#ifndef _WIN32
    if (!QFile::link(temp.path() + "/outside.txt", root + "/link.txt")) return 9;
    if (!QFile::link(temp.path(), root + "/outside-dir")) return 9;
    inspector.open_relative_path("link.txt");
    if (!file->toPlainText().isEmpty()) return 10;
#endif
    if (!QDir().mkpath(root + "/src") || !write_file(root + "/src/code.py", "print('ok')\n")) return 12;
    auto* browse = inspector.findChild<QPushButton*>("projectBrowserToggle");
    auto* tree = inspector.findChild<QTreeView*>("projectBrowserTree");
    auto* filter = inspector.findChild<QLineEdit*>("projectBrowserFilter");
    auto* results = inspector.findChild<QListWidget*>("projectBrowserResults");
    if (!browse || !tree || !filter || !results || tree->model()) return 13;
    inspector.set_project_root(root);
    inspector.resize(480, 700);
    inspector.show();
    browse->click();
    if (!tree->model() || !wait_top_child(app, tree, "src")) {
        std::cerr << "browser root valid=" << tree->rootIndex().isValid()
                  << " rows=" << (tree->model() ? tree->model()->rowCount(tree->rootIndex()) : -1) << "\n";
        if (tree->model()) for (int i = 0; i < tree->model()->rowCount(tree->rootIndex()); ++i)
            std::cerr << tree->model()->index(i, 0, tree->rootIndex()).data().toString().toStdString() << "\n";
        return 14;
    }
    app.processEvents();
    const int browser_height = tree->height();
    if (tabs->isVisible() || browser_height < inspector.height() / 2) return 82;
    const QPersistentModelIndex top = tree->rootIndex();
    if (find_child(tree, top, ".netrc").isValid() || find_child(tree, top, ".git").isValid() ||
        find_child(tree, top, "link.txt").isValid() || find_child(tree, top, "outside-dir").isValid()) return 15;
    const QPersistentModelIndex var_dir = find_child(tree, top, "var");
    if (!var_dir.isValid()) return 15;
    tree->expand(var_dir);
    QElapsedTimer settle;
    settle.start();
    while (settle.elapsed() < 200) { app.processEvents(); QThread::msleep(10); }
    if (find_child(tree, var_dir, "state").isValid()) return 15;
    const QPersistentModelIndex source_dir = find_child(tree, top, "src");
    tree->expand(source_dir);
    if (!wait_child(app, tree, source_dir, "code.py")) return 16;
    const QPersistentModelIndex source_file = find_child(tree, source_dir, "code.py");
    tree->setCurrentIndex(source_file);
    if (file->toPlainText() != "print('ok')\n") return 17;
    app.processEvents();
    const int split_height = tree->height();
    if (!tabs->isVisible() || !file->isVisible() || split_height >= browser_height) return 83;
    inspector.resize(390, 420);
    app.processEvents();
    if (!file->isVisible() || tree->height() >= split_height) return 84;
    inspector.resize(480, 700);
    app.processEvents();
    const auto wait_for_match = [&](const QString& expected) {
        QElapsedTimer wait;
        wait.start();
        while (wait.elapsed() < 5000 && results->count() == 0) {
            app.processEvents();
            QThread::msleep(10);
        }
        return !tree->isVisible() && results->isVisible() && results->count() == 1 &&
               results->item(0)->text() == expected;
    };
    tree->collapse(source_dir);
    if (tree->isExpanded(source_dir)) return 18;
    filter->setText("SRC/code");
    if (!wait_for_match("src/code.py")) return 18;
    for (const QString& excluded : {QString(".netrc"), QString("tasks.db"), QString("outside")}) {
        filter->setText(excluded);
        if (results->count() != 0) return 18;
    }
    filter->setText("hello");
    if (!wait_for_match("hello.txt")) return 18;
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    const QPointer<QFileSystemModel> browsing_model = inspector.findChild<QFileSystemModel*>();
    if (!browsing_model) return 33;
    inspector.hide();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    if (tree->model() || browsing_model || !browse->isChecked() || filter->text() != "hello") return 33;
    inspector.show();
    if (!tree->model() || !wait_for_match("hello.txt") || file->toPlainText() != "print('ok')\n") return 34;
    const QString fresh_path = "src/fresh  filename.py";
    if (!write_file(root + "/" + fresh_path, "print('direct path')\n")) return 78;
    filter->setText(fresh_path);
    QMetaObject::invokeMethod(filter, "returnPressed");
    if (file->toPlainText() != "print('direct path')\n") return 79;
    for (const QString& blocked_path : {QString(".netrc"), QString("../outside.txt")}) {
        filter->setText(blocked_path);
        QMetaObject::invokeMethod(filter, "returnPressed");
        if (file->toPlainText() != "print('direct path')\n") return 80;
    }
    if (!QFile::remove(root + "/" + fresh_path)) return 81;
    const QString next_root = temp.path() + "/new-project";
    if (!QDir().mkpath(next_root) || !write_file(next_root + "/next.txt", "next project\n")) return 20;
    inspector.set_project_root(next_root);
    if (!filter->text().isEmpty() || !wait_top_child(app, tree, "next.txt") ||
        find_child(tree, tree->rootIndex(), "hello.txt").isValid()) return 21;
    tree->setCurrentIndex(find_child(tree, tree->rootIndex(), "next.txt"));
    if (file->toPlainText() != "next project\n") return 22;
    browse->click();
    if (tree->model()) return 19;
    inspector.set_project_root(root);
    inspector.open_relative_path("hello.txt");
    inspector.set_project_root(temp.path());
    app.processEvents();
    if (!file->toPlainText().isEmpty() || !diff->toPlainText().isEmpty()) return 11;
    if (!git(root, {"add", "hello.txt"}) || !write_file(root + "/hello.txt", "unstaged\n") ||
        !write_file(root + "/src/new file.txt", "new file\n")) return 35;
    inspector.set_project_root(root);
    inspector.show_working_changes();
    auto* changes = inspector.findChild<QTreeWidget*>("projectChanges");
    const auto wait_for = [&](auto ready) {
        QElapsedTimer wait;
        wait.start();
        while (wait.elapsed() < 6000) {
            app.processEvents();
            if (ready()) return true;
            QThread::msleep(10);
        }
        return false;
    };
    if (!changes || !wait_for([&] { return changes->topLevelItemCount() == 3 &&
                                         diff->toPlainText().contains("+after"); })) return 36;
    if (changes->topLevelItem(0)->text(0) != "Staged" || changes->topLevelItem(1)->text(0) != "Unstaged" ||
        !changes->findItems(".netrc", Qt::MatchExactly | Qt::MatchRecursive).isEmpty()) return 37;
    changes->setCurrentItem(changes->topLevelItem(1)->child(0));
    if (!wait_for([&] { return diff->toPlainText().contains("-after") &&
                                 diff->toPlainText().contains("+unstaged"); })) return 38;
    auto* index_action = inspector.findChild<QPushButton*>("ProjectIndexAction");
    if (!index_action || !index_action->isVisible() || !index_action->isEnabled() ||
        index_action->text() != "Stage") return 59;
    if (!write_file(root + "/.git/index.lock", "")) return 60;
    index_action->click();
    if (!wait_for([&] { return status->text().contains("index.lock") && index_action->isEnabled(); }) ||
        !QFile::remove(root + "/.git/index.lock")) return 61;
    index_action->click();
    if (!wait_for([&] { return index_action->isEnabled() && index_action->text() == "Unstage" &&
                                 changes->topLevelItemCount() == 2 &&
                                 diff->toPlainText().contains("-before") &&
                                 diff->toPlainText().contains("+unstaged"); }) ||
        !git(root, {"diff", "--quiet", "--", "hello.txt"})) return 62;
    index_action->click();
    if (!wait_for([&] { return index_action->isEnabled() && index_action->text() == "Stage" &&
                                 diff->toPlainText().contains("-before") &&
                                 diff->toPlainText().contains("+unstaged"); }) ||
        !git(root, {"diff", "--cached", "--quiet", "--", "hello.txt"})) return 63;
    const auto new_files = changes->findItems("src/new file.txt", Qt::MatchExactly | Qt::MatchRecursive);
    if (new_files.size() != 1) return 39;
    changes->setCurrentItem(new_files.first());
    if (file->toPlainText() != "new file\n" || tabs->currentWidget() != file) return 40;
    inspector.set_project_root(root + "/src");
    inspector.show_working_changes();
    if (!wait_for([&] { return changes->topLevelItemCount() == 1 && changes->topLevelItem(0)->childCount() == 2; }) ||
        !changes->findItems("hello.txt", Qt::MatchExactly | Qt::MatchRecursive).isEmpty() ||
        changes->findItems("new file.txt", Qt::MatchExactly | Qt::MatchRecursive).size() != 1) return 41;
    changes->setCurrentItem(changes->findItems("new file.txt", Qt::MatchExactly | Qt::MatchRecursive).first());
    index_action->click();
    if (!wait_for([&] { return index_action->isEnabled() && index_action->text() == "Unstage" &&
                                 diff->toPlainText().contains("+new file"); }) ||
        !git(root, {"ls-files", "--error-unmatch", "--", "src/new file.txt"}) ||
        !git(root, {"diff", "--cached", "--quiet", "--", "hello.txt"})) return 64;
    index_action->click();
    if (!wait_for([&] { return index_action->isEnabled() && index_action->text() == "Stage" &&
                                 tabs->currentWidget() == file && file->toPlainText() == "new file\n"; }) ||
        !git(root, {"diff", "--cached", "--quiet", "--"})) return 65;

    if (!write_file(root + "/src/batch[1].txt", "literal bracket path\n") ||
        !write_file(root + "/src/batch1.txt", "unselected similarly named file\n")) return 97;
    inspector.set_project_root(root);
    inspector.show_working_changes();
    const auto change_item = [&](const QString& path) -> QTreeWidgetItem* {
        const auto rows = changes->findItems(path, Qt::MatchExactly | Qt::MatchRecursive);
        return rows.size() == 1 ? rows.first() : nullptr;
    };
    if (!wait_for([&] { return change_item("src/batch[1].txt") && change_item("hello.txt") && index_action->isEnabled(); }))
        return 98;
    changes->setCurrentItem(change_item("hello.txt"));
    change_item("src/batch[1].txt")->setSelected(true);
    if (index_action->text() != "Stage 2" || !index_action->isEnabled() ||
        !write_file(root + "/.git/index.lock", "")) return 99;
    index_action->click();
    if (!wait_for([&] { return status->text().contains("index.lock") && index_action->isEnabled(); }) ||
        !QFile::remove(root + "/.git/index.lock") || !git(root, {"diff", "--cached", "--quiet", "--"})) return 100;
    index_action->click();
    if (!wait_for([&] { return index_action->isEnabled() && index_action->text() == "Unstage 2" &&
                                 changes->selectedItems().size() == 2; }) ||
        git_bytes(root, {"diff", "--cached", "--name-only", "-z"}).split('\0') !=
            QList<QByteArray>{"hello.txt", "src/batch[1].txt", {}}) return 101;
    index_action->click();
    if (!wait_for([&] { return index_action->isEnabled() && index_action->text() == "Stage 2" &&
                                 changes->selectedItems().size() == 2; }) ||
        !git(root, {"diff", "--cached", "--quiet", "--"}) ||
        !QFileInfo::exists(root + "/src/batch[1].txt") || !QFileInfo::exists(root + "/src/batch1.txt")) return 102;

    const auto original_head = git_bytes(root, {"rev-parse", "HEAD"});
    if (!git(root, {"add", "--", "hello.txt", "src/new file.txt"})) return 103;
    inspector.set_project_root(root + "/src");
    inspector.show_working_changes();
    auto* commit = inspector.findChild<QPushButton*>("ProjectCommitAction");
    if (!commit || !wait_for([&] { return commit->isVisible() && commit->isEnabled(); })) return 104;
    commit->click();
    if (!wait_for([&] { return status->text().contains("outside this project’s review"); }) ||
        git_bytes(root, {"rev-parse", "HEAD"}) != original_head ||
        git_bytes(root, {"diff", "--cached", "--name-only", "-z"}).split('\0') !=
            QList<QByteArray>{"hello.txt", "src/new file.txt", {}} ||
        !git(root, {"reset", "-q", "--", "hello.txt", "src/new file.txt"})) return 105;

    const QString branch_root = temp.path() + "/branch-review";
    if (!QDir().mkpath(branch_root + "/src") || !git(branch_root, {"init", "-b", "main"}) ||
        !git(branch_root, {"config", "user.email", "fixture@example.invalid"}) ||
        !git(branch_root, {"config", "user.name", "Fixture"}) ||
        !git(branch_root, {"config", "commit.gpgsign", "false"}) ||
        !write_file(branch_root + "/shared.txt", "base line\n") || !git(branch_root, {"add", "shared.txt"}) ||
        !git(branch_root, {"commit", "-m", "Common base"}) || !git(branch_root, {"checkout", "-b", "topic"}) ||
        !write_file(branch_root + "/shared.txt", "topic line\n") ||
        !write_file(branch_root + "/src/only.txt", "topic file\n") || !git(branch_root, {"add", "."}) ||
        !git(branch_root, {"commit", "-m", "Topic changes"}) || !git(branch_root, {"checkout", "main"}) ||
        !write_file(branch_root + "/base-only.txt", "other branch\n") ||
        !git(branch_root, {"add", "base-only.txt"}) || !git(branch_root, {"commit", "-m", "Base advances"}) ||
        !git(branch_root, {"checkout", "topic"}) || !write_file(branch_root + "/shared.txt", "working line\n") ||
        !write_file(branch_root + "/staged.txt", "staged line\n") || !git(branch_root, {"add", "staged.txt"})) return 42;

    auto* scope = inspector.findChild<QComboBox*>("projectReviewScope");
    auto* refresh = inspector.findChild<QPushButton*>("projectChangesRefresh");
    if (!scope || !refresh) return 43;
    const auto compare_with_main = [&] {
        if (!wait_for([&] { return scope->isEnabled() && scope->findText("Compare with main") > 0; })) return false;
        const int index = scope->findText("Compare with main");
        scope->setCurrentIndex(index);
        emit scope->activated(index);
        return wait_for([&] { return changes->topLevelItemCount() == 1 &&
                                     changes->topLevelItem(0)->text(0) == "Branch changes"; });
    };
    inspector.set_project_root(branch_root);
    inspector.show_working_changes();
    if (!compare_with_main() || changes->topLevelItem(0)->childCount() != 2) return 44;
    if (index_action->isVisible()) return 66;
    const auto shared = changes->findItems("shared.txt", Qt::MatchExactly | Qt::MatchRecursive);
    if (shared.size() != 1 || changes->findItems("src/only.txt", Qt::MatchExactly | Qt::MatchRecursive).size() != 1)
        return 45;
    changes->setCurrentItem(shared.first());
    if (!wait_for([&] { return diff->toPlainText().contains("+topic line"); }) ||
        !diff->toPlainText().contains("-base line") || diff->toPlainText().contains("working line") ||
        tabs->isTabVisible(tabs->indexOf(file))) return 46;
    refresh->click();
    if (!wait_for([&] { return scope->isEnabled() && scope->currentText() == "Compare with main" &&
                                 diff->toPlainText().contains("+topic line"); })) return 47;
    scope->setCurrentIndex(0);
    emit scope->activated(0);
    if (!wait_for([&] { return changes->topLevelItemCount() == 2 && changes->topLevelItem(0)->text(0) == "Staged"; }) ||
        changes->topLevelItem(1)->text(0) != "Unstaged") return 48;
    inspector.set_project_root(branch_root + "/src");
    inspector.show_working_changes();
    if (!compare_with_main() || changes->topLevelItem(0)->childCount() != 1 ||
        changes->topLevelItem(0)->child(0)->text(0) != "only.txt" ||
        !wait_for([&] { return diff->toPlainText().contains("+topic file"); })) return 49;
    const auto hunk_file = branch_root + "/src/hunk file.txt";
    QByteArray original;
    for (int i = 1; i <= 50; ++i) original += "row " + QByteArray::number(i) + '\n';
    auto first_only = original;
    first_only.replace("row 4\n", "row 4\nfirst insertion\n");
    auto second_only = original;
    second_only.replace("row 40\n", "second rewrite\n");
    auto both = first_only;
    both.replace("row 40\n", "second rewrite\n");
    const QString path = "src/hunk file.txt";
    if (!write_file(hunk_file, original) || !git(branch_root, {"add", "--", path}) ||
        !git(branch_root, {"commit", "-m", "Two-hunk fixture", "--only", "--", path}) ||
        !write_file(hunk_file, both)) return 67;
    inspector.show_working_changes();
    auto* hunk_action = inspector.findChild<QPushButton*>("ProjectHunkAction");
    const auto in_index = [&](const QByteArray& expected) {
        return git_bytes(branch_root, {"show", ":" + path}) == expected;
    };
    const auto select_line = [&](const QString& text) {
        auto cursor = diff->document()->find(text);
        if (cursor.isNull()) return false;
        diff->setTextCursor(cursor);
        return hunk_action->isVisible() && hunk_action->isEnabled();
    };
    if (!hunk_action || !wait_for([&] { return diff->toPlainText().contains("+second rewrite"); }) ||
        !select_line("+second rewrite") ||
        !write_file(hunk_file, both + "changed after preview\n")) return 68;
    const auto diff_header = diff->document()->find("diff --git ").block();
    const auto hunk_header = diff->document()->find("@@ ").block();
    if (!diff_header.isValid() || diff_header.isVisible() || !hunk_header.isValid() || !hunk_header.isVisible()) {
        std::cerr << "Single-file diff should hide its Git preamble and retain the hunk header.\n";
        return 77;
    }
    hunk_action->click();
    if (!wait_for([&] { return status->text().contains("diff changed"); }) || !in_index(original)) {
        std::cerr << "Stale hunk result: " << status->text().toStdString() << '\n';
        return 69;
    }
    if (!write_file(hunk_file, both)) return 70;
    refresh->click();
    if (!wait_for([&] { return hunk_action->isVisible() && diff->toPlainText().contains("+second rewrite"); }) ||
        !select_line("+second rewrite")) return 71;
    hunk_action->click();
    if (!wait_for([&] { return hunk_action->isVisible() && hunk_action->text() == "Unstage hunk" &&
                                 diff->toPlainText().contains("+second rewrite"); }) ||
        !in_index(second_only) || diff->toPlainText().contains("+first insertion")) {
        std::cerr << "Stage hunk result: " << status->text().toStdString() << '\n';
        return 72;
    }
    const auto matches = changes->findItems("hunk file.txt", Qt::MatchExactly | Qt::MatchRecursive);
    if (matches.size() != 2) return 73;
    changes->setCurrentItem(matches.last());
    if (!wait_for([&] { return hunk_action->text() == "Stage hunk" && diff->toPlainText().contains("+first insertion"); })) return 74;
    index_action->click();
    if (!wait_for([&] { return hunk_action->text() == "Unstage hunk" && diff->toPlainText().contains("+first insertion"); }) ||
        !in_index(both) || !select_line("+second rewrite")) return 75;
    hunk_action->click();
    if (!wait_for([&] { return hunk_action->text() == "Stage hunk" && diff->toPlainText().contains("+second rewrite"); }) ||
        !in_index(first_only) || !QFileInfo::exists(hunk_file)) {
        std::cerr << "Unstage hunk result: " << status->text().toStdString() << '\n';
        return 76;
    }
    std::cout << "Scoped file/diff preview passed; traversal, credentials, state, binary, large files and links rejected.\n";
    return 0;
}
