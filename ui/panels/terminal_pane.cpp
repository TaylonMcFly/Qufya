#include "ui/panels/terminal_pane.hpp"
#include "ui/theme/icon_library.hpp"

#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QMenu>
#include <QMessageBox>
#include <QFileDialog>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollBar>
#include <QShowEvent>
#include <QTextBlock>
#include <QTextCursor>
#include <QVBoxLayout>

#ifdef _WIN32
#include <windows.h>
#endif

namespace aidu::ui {

namespace {

constexpr qsizetype command_history_limit = 100;
constexpr qsizetype output_limit = 128 * 1024;

#ifdef _WIN32
constexpr auto shell_name = "PowerShell";
constexpr auto shell_prompt = "PS>";
#else
constexpr auto shell_name = "Bash";
constexpr auto shell_prompt = "$";
#endif

class TerminalOutput final : public QPlainTextEdit {
public:
    explicit TerminalOutput(QWidget* parent) : QPlainTextEdit(parent) {
        connect(this, &QPlainTextEdit::updateRequest, this, [this] { position_prompt(); });
    }

    void set_prompt(QWidget* prompt) {
        prompt_ = prompt;
        position_prompt();
    }

protected:
    void resizeEvent(QResizeEvent* event) override {
        QPlainTextEdit::resizeEvent(event);
        position_prompt();
    }

private:
    void position_prompt() {
        if (!prompt_) return;

        const int prompt_height = prompt_->sizeHint().height();
        if (viewportMargins().bottom() != prompt_height)
            setViewportMargins(0, 0, 0, prompt_height);

        const QRect viewport_bounds = viewport()->geometry();
        const int inset = qRound(document()->documentMargin());
        int y = height();
        const auto* scroll = verticalScrollBar();
        if (scroll->value() >= scroll->maximum() - 1) {
            QTextCursor tail(document());
            tail.movePosition(QTextCursor::End);
            const QRect last_line = cursorRect(tail);
            const int next_line = tail.block().length() == 1 ? last_line.top() : last_line.bottom() + 1;
            y = viewport_bounds.top() + next_line;
        }

        // Keep focus and the draft when the user scrolls back through the output.
        const QRect bounds(viewport_bounds.left() + inset, y,
                           qMax(0, viewport_bounds.width() - 2 * inset), prompt_height);
        if (prompt_->geometry() != bounds) prompt_->setGeometry(bounds);
    }

    QWidget* prompt_ = nullptr;
};

QString checkout_key(const QString& directory) {
    const QString canonical = QFileInfo(directory).canonicalFilePath();
    const QString path = QDir::cleanPath(QDir::fromNativeSeparators(canonical.isEmpty() ? directory : canonical));
#ifdef _WIN32
    return path.toCaseFolded();
#else
    return path;
#endif
}

} // namespace

TerminalPane::TerminalPane(const QString& working_dir, QWidget* parent)
    : QWidget(parent), working_dir_(working_dir), fallback_dir_(working_dir),
      session_key_(QString(QChar::Null) + checkout_key(working_dir)) {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(10, 3, 10, 6);
    root->setSpacing(4);

    auto* hdr = new QHBoxLayout();
    hdr->setSpacing(6);
    auto* glyph = new QLabel(this);
    glyph->setPixmap(IconLibrary::pixmap("terminal", QColor("#858A94"), 14));
    glyph->setFixedSize(14, 14);
    auto* title = new QLabel(shell_name, this);
    title->setObjectName("TerminalHeading");
    project_label_ = new QLabel(this);
    project_label_->setObjectName("Muted");
    project_label_->setAccessibleName(tr("Project folder"));
    project_label_->setTextFormat(Qt::PlainText);
    project_label_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    project_label_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    update_project_label();
    auto* menu_button = new QPushButton("⋯", this);
    menu_button->setObjectName("TerminalMenu");
    menu_button->setProperty("toolbarAction", true);
    menu_button->setFixedSize(26, 24);
    menu_button->setAccessibleName(tr("Terminal actions"));
    menu_button->setToolTip(tr("Terminal actions"));
    auto* menu = new QMenu(menu_button);
    menu->addAction(tr("Clear output"), this, &TerminalPane::clear_output);
    menu->addAction(tr("Restart shell"), this, &TerminalPane::restart_shell);
    auto* close = menu->addAction(tr("Close shell"), this, &TerminalPane::close_shell);
    connect(menu, &QMenu::aboutToShow, this, [this, close] {
        const auto session = sessions_.constFind(session_key_);
        close->setEnabled(session != sessions_.cend() && session->process);
    });
    menu_button->setMenu(menu);
    hdr->addWidget(glyph);
    hdr->addWidget(title);
    hdr->addWidget(project_label_, 1);
    auto* share = new QPushButton(tr("To chat"), this);
    share->setObjectName("TerminalToChat");
    share->setToolTip(tr("Attach selected text or the latest command and output to the draft."));
    hdr->addWidget(share);
    hdr->addWidget(menu_button);
    root->addLayout(hdr);

    auto* terminal_output = new TerminalOutput(this);
    output_ = terminal_output;
    output_->setObjectName("TerminalOutput");
    output_->setAccessibleName(tr("Terminal output"));
    output_->setReadOnly(true);
    root->addWidget(output_, 1);
    connect(share, &QPushButton::clicked, this, [this] {
        const auto cursor = output_->textCursor();
        const auto& session = sessions_[session_key_];
        const auto text = cursor.hasSelection() ? cursor.selectedText().replace(QChar::ParagraphSeparator, '\n')
                                               : session.output.mid(session.last_command);
        emit attach_output(text.trimmed());
    });

    auto* prompt = new QWidget(output_);
    auto* row = new QHBoxLayout(prompt);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(4);
    auto* prompt_sym = new QLabel(shell_prompt, prompt);
    prompt_sym->setObjectName("MonoLabel");
    input_ = new QLineEdit(prompt);
    input_->setObjectName("TerminalInput");
    input_->setAccessibleName(tr("Terminal command"));
    input_->setToolTip(tr("Enter runs a command. Up and Down recall commands in this chat. Ctrl+L clears the output."));
    input_->installEventFilter(this);
    setFocusProxy(input_);
    input_->setPlaceholderText(tr("Type a command"));
    row->addWidget(prompt_sym);
    row->addWidget(input_, 1);
    terminal_output->set_prompt(prompt);

    connect(input_, &QLineEdit::textEdited, this, [this] {
        history_position_ = -1;
        auto* scroll = output_->verticalScrollBar();
        scroll->setValue(scroll->maximum());
    });
    connect(input_, &QLineEdit::returnPressed, this, [this] {
        const QString command = input_->text().trimmed();
        if (command.isEmpty()) return;

        auto& state = sessions_[session_key_];
        if (state.history.isEmpty() || state.history.last() != command) {
            state.history.append(command);
            if (state.history.size() > command_history_limit) state.history.removeFirst();
        }
        state.draft.clear();
        history_position_ = -1;
        input_->clear();
        auto* scroll = output_->verticalScrollBar();
        scroll->setValue(scroll->maximum());
        run_command(command);
    });
}

bool TerminalPane::eventFilter(QObject* watched, QEvent* event) {
    if (watched != input_ || event->type() != QEvent::KeyPress)
        return QWidget::eventFilter(watched, event);
    const auto* key = static_cast<QKeyEvent*>(event);
    if (key->key() == Qt::Key_L && key->modifiers() == Qt::ControlModifier) {
        clear_output();
        return true;
    }
    const bool older = key->key() == Qt::Key_Up;
    if ((!older && key->key() != Qt::Key_Down) || (key->modifiers() & ~Qt::KeypadModifier))
        return QWidget::eventFilter(watched, event);

    auto state = sessions_.find(session_key_);
    if (state == sessions_.end() || state->history.isEmpty()) return false;
    const qsizetype end = state->history.size();
    if (history_position_ < 0) {
        if (!older) return true;
        state->draft = input_->text();
        history_position_ = end;
    }
    history_position_ = qBound(qsizetype(0), history_position_ + (older ? -1 : 1), end);
    if (history_position_ == end) {
        input_->setText(state->draft);
        history_position_ = -1;
    } else {
        input_->setText(state->history.at(history_position_));
    }
    auto* scroll = output_->verticalScrollBar();
    scroll->setValue(scroll->maximum());
    return true;
}

void TerminalPane::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    if (!sessions_.contains(session_key_) || !sessions_[session_key_].process) start_shell();
}

TerminalPane::~TerminalPane() {
    const auto processes = findChildren<QProcess*>(Qt::FindDirectChildrenOnly);
    for (auto* process : processes) {
        process->disconnect(this);
        if (process->state() == QProcess::Starting)
            connect(process, &QProcess::started, process, &QProcess::kill);
        process->kill();
    }
    QElapsedTimer shutdown;
    shutdown.start();
    for (auto* process : processes) {
        if (process->state() != QProcess::NotRunning)
            process->waitForFinished(static_cast<int>(qMax(qint64(0), 500 - shutdown.elapsed())));
    }
}

void TerminalPane::start_shell() {
    const auto key = session_key_;
    const auto root = working_dir_;
    auto& session = sessions_[key];
    if (session.process && session.process->state() != QProcess::NotRunning) return;
    if (root.isEmpty() || !QDir(root).exists()) {
        append_text(key, tr("The project folder is unavailable.\n"));
        return;
    }
    stop_shell(session);
    auto* process = new QProcess(this);
    session.process = process;
    process->setWorkingDirectory(root);
    process->setProcessChannelMode(QProcess::MergedChannels);
#ifdef _WIN32
    process->setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* arguments) {
        arguments->flags |= CREATE_NO_WINDOW;
    });
#endif
    const auto drain = [this, key, process] {
        const auto bytes = process->readAllStandardOutput();
        if (!bytes.isEmpty()) append_text(key, QString::fromLocal8Bit(bytes));
    };
    connect(process, &QProcess::readyReadStandardOutput, this, drain);
    connect(process, &QProcess::started, this, [this, key, process] {
        auto& current = sessions_[key];
#ifdef _WIN32
        const QString path = process->workingDirectory();
        const QString command = QString("Set-Location -LiteralPath '%1'\n").arg(QString(path).replace("'", "''"));
        process->write(command.toUtf8());
#endif
        if (!current.pending_input.isEmpty()) process->write(current.pending_input);
        current.pending_input.clear();
    });
    const auto finish = [this, key, process, drain](const QString& message) {
        auto& current = sessions_[key];
        if (current.process != process) return;
        drain();
        current.process = nullptr;
        current.pending_input.clear();
        append_text(key, message);
        process->deleteLater();
    };
    connect(process, &QProcess::finished, this, [this, finish](int code, QProcess::ExitStatus) {
        finish(tr("\nShell exited (code %1).\n").arg(code));
    });
    connect(process, &QProcess::errorOccurred, this, [this, finish](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) finish(tr("Could not start the host shell.\n"));
    });

#ifdef _WIN32
    process->start("powershell.exe", {"-NoLogo", "-NoProfile", "-NoExit", "-Command", "-"});
#else
    // Bash stays alive on stdin. The Qt pane supplies the prompt and command echo.
    process->start("/bin/bash", {"-s"});
#endif
}

void TerminalPane::stop_shell(ShellSession& session) {
    auto* process = session.process;
    if (!process) return;
    session.process = nullptr;
    session.pending_input.clear();
    process->disconnect(this);
    if (process->state() != QProcess::NotRunning) {
        connect(process, &QProcess::finished, process, &QObject::deleteLater);
        connect(process, &QProcess::errorOccurred, process, [process](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart) process->deleteLater();
        });
        connect(process, &QProcess::started, process, &QProcess::kill);
        process->kill();
    } else {
        process->deleteLater();
    }
}

void TerminalPane::set_chat_context(const QString& thread_id, const QString& dir) {
    working_dir_ = dir.isEmpty() ? fallback_dir_ : dir;
    const QString next_key = thread_id + QChar::Null + checkout_key(working_dir_);
    if (next_key == session_key_) return;
    auto* scroll = output_->verticalScrollBar();
    if (!input_->text().isEmpty() || sessions_.contains(session_key_)) {
        auto& previous = sessions_[session_key_];
        if (history_position_ < 0) previous.draft = input_->text();
        previous.scroll_value = scroll->value();
        previous.following_output = scroll->value() >= scroll->maximum() - 2;
    }
    session_key_ = next_key;
    history_position_ = -1;
    const auto state = sessions_.constFind(session_key_);
    if (state == sessions_.cend()) {
        input_->clear();
        output_->clear();
    } else {
        input_->setText(state->draft);
        output_->setPlainText(state->output);
        scroll->setValue(state->following_output ? scroll->maximum() : state->scroll_value);
    }
    update_project_label();
}

void TerminalPane::update_project_label() {
    const QString name = QDir(working_dir_).dirName();
    const QString path = QDir::toNativeSeparators(working_dir_);
    project_label_->setText(name.isEmpty() ? path : name);
    project_label_->setToolTip(path);
}

void TerminalPane::run_command(const QString& cmd) {
    start_shell();
    auto& session = sessions_[session_key_];
    if (!session.process) return;
    session.last_command = session.output.size();
    const QString separator = session.output.isEmpty() || session.output.endsWith('\n') ? QString{} : QStringLiteral("\n");
    append_text(session_key_, QString("%1%2 %3\n").arg(separator, shell_prompt, cmd));
    const QByteArray bytes = (cmd + '\n').toUtf8();
    if (session.process->state() == QProcess::Starting) session.pending_input.append(bytes);
    else session.process->write(bytes);
}

void TerminalPane::log_tool(const QString& thread, const QString& event) {
    if (thread.isEmpty() || event.isEmpty()) return;
    const auto prefix = thread + QChar::Null;
    auto key = session_key_;
    if (!key.startsWith(prefix)) {
        key.clear();
        for (const auto& existing : sessions_.keys()) {
            if (existing.startsWith(prefix)) { key = existing; break; }
        }
    }
    if (key.isEmpty()) return;
    auto& session = sessions_[key];
    session.last_command = session.output.size();
    append_text(key, "\n[AI tool] " + event.left(8192) + "\n");
}

void TerminalPane::propose_inspection(const QString& action) {
    const auto key = session_key_;
    QString command;
    if (action == "list" || action == "folder") {
        QString dir = ".";
        if (action == "folder") {
            dir = QFileDialog::getExistingDirectory(this, tr("List folder in terminal"), working_dir_);
            if (dir.isEmpty() || session_key_ != key || dir.contains('\n') || dir.contains('\r')) return;
        }
#ifdef _WIN32
        for (const auto ch : dir)
            if (ch.unicode() >= 0x2018 && ch.unicode() <= 0x201B) return;
        command = "Microsoft.PowerShell.Management\\Get-ChildItem -Name -LiteralPath '" +
            QDir::toNativeSeparators(dir).replace("'", "''") + "' | Microsoft.PowerShell.Utility\\Select-Object -First 200";
#else
        command = "/bin/ls -1 -- '" + dir.replace("'", "'\\''") + "' | /usr/bin/head -n 200";
#endif
    } else if (action == "pwd") {
#ifdef _WIN32
        command = "Microsoft.PowerShell.Management\\Get-Location";
#else
        command = "/bin/pwd";
#endif
    } else return;
    QMessageBox prompt(QMessageBox::Question, tr("Run in this chat’s terminal?"),
        command, QMessageBox::Yes | QMessageBox::Cancel, this);
    prompt.setObjectName("ConfirmInspection");
    prompt.setTextFormat(Qt::PlainText);
    prompt.setInformativeText(tr("Output stays local. Select text or use To chat to attach the latest result."));
    prompt.setDefaultButton(QMessageBox::Cancel);
    if (prompt.exec() != QMessageBox::Yes || key != session_key_) return;
    append_text(key, "\n[AI]\n");
    run_command(command);
}

void TerminalPane::restart_shell() {
    stop_shell(sessions_[session_key_]);
    clear_output();
    start_shell();
}

void TerminalPane::close_shell() {
    stop_shell(sessions_[session_key_]);
    append_text(session_key_, tr("\nShell closed. Run a command to start a new one.\n"));
}

void TerminalPane::clear_output() {
    sessions_[session_key_].output.clear();
    sessions_[session_key_].last_command = 0;
    output_->clear();
}

void TerminalPane::append_text(const QString& key, const QString& txt) {
    auto& output = sessions_[key].output;
    output += txt;
    const bool trimmed = output.size() > output_limit;
    if (trimmed) {
        const auto keep_from = output.size() - 3 * output_limit / 4;
        const auto newline = output.indexOf('\n', keep_from);
        const auto removed = newline < 0 ? keep_from : newline + 1;
        output.remove(0, removed);
        auto& last = sessions_[key].last_command;
        last = qMax<qsizetype>(0, last - removed);
    }
    if (key != session_key_) return;
    auto* scroll = output_->verticalScrollBar();
    const bool following = scroll->value() >= scroll->maximum() - 2;
    if (trimmed) output_->setPlainText(output);
    else {
        QTextCursor tail(output_->document());
        tail.movePosition(QTextCursor::End);
        tail.insertText(txt);
    }
    if (following) scroll->setValue(scroll->maximum());
}

QString TerminalPane::output_text() const { return output_->toPlainText(); }
bool TerminalPane::is_shell_running() const {
    const auto state = sessions_.constFind(session_key_);
    return state != sessions_.cend() && state->process && state->process->state() == QProcess::Running;
}

} // namespace aidu::ui
