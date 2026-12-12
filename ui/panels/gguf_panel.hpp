#pragma once

#include "core/config_sync/config_sync.hpp"
#include "ui/panels/chat_provider_panel.hpp"

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QPair>
#include <QPointer>
#include <QTimer>
#include <QWidget>
#include <functional>

class QAction;
class QLabel;
class QListWidget;
class QNetworkAccessManager;
class QNetworkReply;
class QProcess;
class QPushButton;
class QToolButton;

namespace aidu::ui {

class GgufPanel final : public ChatProviderPanel {
    Q_OBJECT
public:
    explicit GgufPanel(config::ConfigSync& cfg, QWidget* parent = nullptr);
    ~GgufPanel() override;

    void reload_from_config();

    QList<QPair<QString, QString>> chat_models() const override;
    QString chat_blocker(const QString& profile_id) const override;
    int chat_context(const QString& profile_id) const override;
    QJsonObject model_info(const QString& profile_id) const override;
    QJsonObject capabilities(const QString& profile_id) const override;
    bool exact_count() const override { return true; }
    void count_tokens(const QJsonArray& messages, CountResult done) override;
    void cancel_count() override;
    void send_chat(const QString& profile_id, const QJsonArray& messages, int prompt_tokens,
                   ChatDelta delta, ChatCompletion done) override;
    bool cancel_chat() override;

private:
    struct Profile {
        QString id;
        QString name;
        QString model;
        QString projector;
        QString advanced = QStringLiteral("--no-warmup --parallel 1");
        int port = 8081;
        int context = 0;
        int gpu_layers = 0;
        QJsonObject tested;
    };

    enum class State { Stopped, Starting, Ready, Stopping };
    using Reply = std::function<void(const QJsonObject&, const QString&)>;

    void choose_server();
    void edit_profile(bool adding);
    void remove_profile();
    bool save_profiles(const QString& server, const QList<Profile>& profiles);
    void refresh_profiles(const QString& selected_id);
    void update_actions();
    void start();
    void test();
    QString projector_path(const Profile& profile) const;
    QString profile_signature(const Profile& profile) const;
    void test_structured(QJsonObject results, const QString& text_status);
    void test_vision(QJsonObject results, const QString& text_status);
    void save_test(QJsonObject results, const QString& status);
    void stop(const QString& outcome);
    void finished(const QString& outcome);
    void poll_health();
    void request_json(const QString& path, const QJsonObject& body, int timeout_ms, Reply done, bool counting = false);

    void complete_chat(const QJsonObject& metrics, const QString& error);
    void drain_log();
    void show_log();

    config::ConfigSync& cfg_;
    QString server_;
    QList<Profile> profiles_;
    Profile running_;
    QString running_signature_;
    State state_ = State::Stopped;
    QString stop_outcome_;
    QByteArray log_;
    QElapsedTimer startup_;
    QTimer health_timer_;
    QTimer stop_timer_;

    QPointer<QNetworkReply> count_request_;
    QJsonObject metadata_;
    ChatCompletion chat_completion_;
    QNetworkAccessManager* network_ = nullptr;
    QProcess* process_ = nullptr;
    QLabel* server_label_ = nullptr;
    QLabel* empty_label_ = nullptr;
    QLabel* status_ = nullptr;
    QListWidget* list_ = nullptr;
    QPushButton* browse_ = nullptr;
    QPushButton* add_ = nullptr;
    QPushButton* start_ = nullptr;
    QPushButton* test_ = nullptr;
    QPushButton* stop_ = nullptr;
    QAction* edit_ = nullptr;
    QAction* remove_ = nullptr;
    QAction* show_log_ = nullptr;
};

} // namespace aidu::ui
