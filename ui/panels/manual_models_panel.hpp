#pragma once

#include "ui/panels/chat_provider_panel.hpp"
#include <QHash>
#include "core/config_sync/config_sync.hpp"

class QComboBox;
class QLabel;
class QPushButton;
class QProcess;

namespace aidu::ui {

class ManualModelsPanel final : public ChatProviderPanel {
public:
    enum class Source { Api, Safetensors };
    ManualModelsPanel(config::ConfigSync& cfg, Source source, QWidget* parent);
    ~ManualModelsPanel() override;

    void reload_from_config();
    QList<QPair<QString, QString>> chat_models() const override;
    QString chat_blocker(const QString& id) const override;
    int chat_context(const QString& id) const override;
    QJsonObject model_info(const QString& id) const override;
    QJsonObject capabilities(const QString& id) const override;
    void send_chat(const QString& id, const QJsonArray& messages, int prompt_tokens,
                   ChatDelta delta, ChatCompletion done) override;
    bool cancel_chat() override;
    void count_remote(const QString& id, const QJsonArray& messages, CountResult done) override;
    void cancel_count() override;

private:
    struct Profile {
        QString id;
        QString name;
        QString model;
        QString endpoint;
        QString key_variable;
        QString protocol;
        int context = 0;
        QJsonObject tested;
        bool session_key = false;
    };
    QString config_key() const;
    Profile find(const QString& id) const;
    void edit(bool adding);
    bool save(const QList<Profile>& profiles, const QString& selected);
    void update_controls();
    void test();
    void test_text(const QString& id, const QString& signature, bool reranker, bool system);
    void test_vision(const QString& id, const QString& signature, QJsonObject results,
                     const QString& status, bool blue = false);
    void save_test(const QString& id, const QString& signature, QJsonObject results, const QString& status);
    QString profile_signature(const Profile& profile) const;
    void launch_worker(const Profile& profile, const QJsonArray& messages, int maximum, ChatDelta delta);
    void finish(const QJsonObject& usage, const QString& error);

    config::ConfigSync& cfg_;
    bool weights_;
    QList<Profile> profiles_;
    // Bind in-memory keys to the saved destination. A changed URL cannot inherit a credential.
    QHash<QString, QByteArray> session_keys_;
    static QString session_id(const Profile& p);
    QHash<QString, int> server_limits_;
    QComboBox* list_;
    QPushButton* add_;
    QPushButton* edit_;
    QPushButton* remove_;
    QPushButton* test_;
    QLabel* status_;
    class GeminiUpload* upload_ = nullptr;
    QPointer<QNetworkReply> count_reply_;
    QNetworkAccessManager* network_ = nullptr;
    QProcess* worker_ = nullptr;
    ChatCompletion done_;
    bool testing_ = false;
    bool test_cancelled_ = false;
};

} // namespace aidu::ui
