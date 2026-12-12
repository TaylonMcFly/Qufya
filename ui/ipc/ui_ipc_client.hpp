#pragma once

#include "core/config_sync/config_sync.hpp"

#include <QJsonObject>
#include <QJsonArray>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <memory>
#include <thread>
#include <vector>

namespace aidu::ui {

struct EcosystemItem {
    QString group; // "Online" | "Internal" | "System-Heavy"
    quint32 pid = 0;
    QString name;
    quint64 ram_mb = 0;
    quint64 vram_mb = 0;
    double cpu_percent = 0.0;
    QString state;
    bool is_heavy = false;
    QString action_target;
};

class UiIpcClient final : public QObject {
    Q_OBJECT
public:
    explicit UiIpcClient(config::ConfigSync& cfg, QObject* parent = nullptr);
    ~UiIpcClient() override;

    void shutdown();
    void send_chat(const QString& prompt,
                   const QString& effort = "high",
                   const QString& model_override = {},
                   const QString& role = "text_reasoning",
                   const QString& project_root = {},
                   const QString& thread_id = {},
                   bool allow_write = false, bool allow_test = false,
                   const QStringList& enabled_tools = {}, const QString& system_message = {},
                   const QJsonArray& history = {});
    void load_thread(const QString& thread_id);
    void handoff_worktree(const QString& operation_id, const QString& thread_id, const QString& project_root,
                          const QString& runtime_instance_id, const QString& title, bool carry_changes,
                          const QString& destination_root, const QString& transfer_digest = {});
    void preview_worktree_transfer(const QString& thread_id, const QString& project_root);
    void check_worktree_handoff(const QString& operation_id, const QString& thread_id, const QString& project_root,
                                const QString& recovery_runtime_instance_id = {});
    void load_thread_activity(const QString& thread_id, const QString& project_root, const QString& before_task_id = {});
    quint64 load_task_events(const QString& thread_id, const QString& project_root, const QString& task_id, qint64 before_index = 0);
    void list_threads(const QString& project_root = {});
    void restore_thread(const QString& thread_id, const QString& title,
                        const QString& project_root, const QJsonArray& turns);
    bool cancel_chat();
    void fetch_telemetry();
    void fetch_model_catalog();
    void fetch_hub_status();
    void verify_broker_audit();
    void run_kokoro_tts(const QString& text, const QString& lang = "en");
    void request_conversation_voice(quint64 token, const QString& thread_id, const QString& project_root,
                                    const QString& wav_path = {});
    void run_news_digest();
    void inspect_asr_gate(const QString& mode = "live_voice");
    void unload_runner(const QString& runner_id);
    void ping_services();

signals:
    void chat_chunk_received(const QString& kind,
                             const QString& model_used,
                             const QString& text,
                             bool is_final,
                             int config_rev,
                             const QString& effort,
                             const QString& thread_id = {},
                             const QString& task_id = {});
    void chat_stop_finished(const QString& thread_id, bool terminal_received);
    void telemetry_received(const QVector<aidu::ui::EcosystemItem>& items);
    void service_status_received(bool broker_ok, bool orch_ok, const QString& detail);
    void model_catalog_received(const QJsonObject& catalog);
    void hub_status_received(const QJsonObject& hub);
    void audit_verified(const QJsonObject& result);
    void kokoro_tts_finished(const QJsonObject& result);
    void conversation_voice_finished(quint64 token, const QString& thread_id, const QString& project_root,
                                      const QJsonObject& result, const QString& error);
    void news_digest_finished(const QJsonObject& result);
    void asr_gate_inspected(const QJsonObject& result);
    void runner_unloaded(const QString& runner_id, bool ok);
    void thread_loaded(const QString& thread_id, const QJsonObject& thread);
    void worktree_created(const QString& thread_id, const QString& source_root, const QString& operation_id,
                          const QJsonObject& result, const QString& error, bool outcome_unknown);
    void worktree_handoff_status_received(const QString& operation_id, const QJsonObject& status, const QString& error);
    void worktree_transfer_preview_received(const QString& thread_id, const QString& project_root,
                                             const QJsonObject& preview, const QString& error);
    void threads_received(const QJsonArray& threads);
    void thread_activity_received(const QString& thread_id, quint64 request_id, const QJsonObject& activity);
    void task_events_received(const QString& thread_id, const QString& task_id, quint64 request_id, const QJsonObject& events);

private:
    struct ChatRequestState {
        std::mutex mutex;
        QString task_id;
        bool cancel_requested = false;
        bool cancel_sent = false;
    };
    struct Worker {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> finished;
    };
    template <typename Fn>
    void spawn_worker(Fn&& fn);
    void request_chat_stop(const QString& task_id);
    void request_action(const std::string& target,
                        const std::string& action,
                        const std::string& raw_json,
                        int timeout_ms,
                        std::function<void(bool ok, const QByteArray& raw, const QString& err)> cb,
                        std::function<void(bool ok, const QByteArray& raw, const QString& err, bool outcome_unknown)> detailed_cb = {});
    QString endpoint_for(const std::string& which) const;

    config::ConfigSync& cfg_;
    std::atomic<bool> stopping_{false};
    std::atomic<uint64_t> active_chat_token_{0};
    std::mutex active_task_mu_;
    std::shared_ptr<ChatRequestState> active_request_;
    std::mutex threads_mu_;
    std::vector<Worker> workers_;
};

} // namespace aidu::ui
