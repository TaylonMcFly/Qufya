#pragma once

#include <QJsonObject>
#include <QProcess>
#include <QTimer>
#include <QTemporaryDir>
#include <memory>
#include <functional>

namespace aidu::ui {

// One stdio session per explicit request. Only the host supplies repository paths and arguments.
class ProjectMcp final : public QObject {
public:
    using Result = std::function<void(QString text, QString error)>;
    explicit ProjectMcp(QObject* parent);
    ~ProjectMcp() override;
    static QStringList tools();
    static bool repository(const QString& root);
    void run(QString root, QString tool, Result callback);
    void run_desktop(QString root, QString tool, QString file, Result callback);
    static bool desktop_installed();
    void cancel();

private:
    void send(const QString& method, const QJsonObject& params, int id);
    void receive();
    void finish(QString text, QString error);
    std::unique_ptr<QTemporaryDir> home_;
    QString file_;
    QProcess process_;
    QTimer timeout_;
    QByteArray buffer_;
    QString root_, tool_;
    Result callback_;
    int pending_ = 0;
    int total_ = 0;
};

} // namespace aidu::ui
