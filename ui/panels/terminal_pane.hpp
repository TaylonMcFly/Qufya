#pragma once

#include <QHash>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QProcess>
#include <QStringList>
#include <QWidget>

namespace aidu::ui {

class TerminalPane final : public QWidget {
    Q_OBJECT
public:
    explicit TerminalPane(const QString& working_dir, QWidget* parent = nullptr);
    ~TerminalPane() override;

    void set_chat_context(const QString& thread_id, const QString& dir);
    void run_command(const QString& cmd);
    void propose_inspection(const QString& action);
    void log_tool(const QString& thread, const QString& event);
    void restart_shell();
    void clear_output();
    QString output_text() const;
    bool is_shell_running() const;

signals:
    void attach_output(const QString& text);

protected:
    void showEvent(QShowEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    struct ShellSession {
        QString draft;
        QStringList history;
        QString output;
        qsizetype last_command = 0;
        QByteArray pending_input;
        QProcess* process = nullptr;
        int scroll_value = 0;
        bool following_output = true;
    };

    void start_shell();
    void stop_shell(ShellSession& session);
    void close_shell();
    void append_text(const QString& key, const QString& txt);
    void update_project_label();

    QString working_dir_;
    QString fallback_dir_;
    QString session_key_;
    QHash<QString, ShellSession> sessions_;
    qsizetype history_position_ = -1;
    QLabel* project_label_ = nullptr;
    QPlainTextEdit* output_ = nullptr;
    QLineEdit* input_ = nullptr;
};

} // namespace aidu::ui
