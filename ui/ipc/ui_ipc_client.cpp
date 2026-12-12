#include "ui/ipc/ui_ipc_client.hpp"
#include "core/ipc/framed_transport.hpp"
#include "core/ipc/proto_wire.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QUuid>
#include <chrono>

namespace aidu::ui {

namespace {

uint64_t now_ms() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
}

} // namespace

UiIpcClient::UiIpcClient(config::ConfigSync& cfg, QObject* parent)
    : QObject(parent), cfg_(cfg) {
    qRegisterMetaType<QVector<aidu::ui::EcosystemItem>>("QVector<aidu::ui::EcosystemItem>");
}

UiIpcClient::~UiIpcClient() {
    shutdown();
}

void UiIpcClient::shutdown() {
    stopping_.store(true);
    ++active_chat_token_;
    std::vector<Worker> to_join;
    {
        std::lock_guard lk(threads_mu_);
        to_join.swap(workers_);
    }
    for (auto& worker : to_join) {
        if (worker.thread.joinable()) worker.thread.join();
    }
}

template <typename Fn>
void UiIpcClient::spawn_worker(Fn&& fn) {
    if (stopping_.load()) return;
    std::lock_guard lk(threads_mu_);
    if (stopping_.load()) return;
    for (auto it = workers_.begin(); it != workers_.end();) {
        if (it->finished->load()) {
            if (it->thread.joinable()) it->thread.join();
            it = workers_.erase(it);
        } else {
            ++it;
        }
    }
    auto finished = std::make_shared<std::atomic<bool>>(false);
    std::thread thread([work = std::forward<Fn>(fn), finished]() mutable {
        work();
        finished->store(true);
    });
    workers_.push_back({std::move(thread), std::move(finished)});
}

QString UiIpcClient::endpoint_for(const std::string& which) const {
    auto snap = cfg_.snapshot();
    std::string key = "paths." + config::ConfigSync::active_os_key() + ".ipc_" + which;
    if (const auto* v = config::get_by_dotted_key(snap, key); v && v->is_string()) {
        return QString::fromStdString(std::get<std::string>(v->data));
    }
#ifdef _WIN32
    return which == "broker" ? "\\\\.\\pipe\\aidu-broker-v1" : "\\\\.\\pipe\\aidu-orch-v1";
#else
    return which == "broker" ? "/run/aidu/broker.sock" : "/run/aidu/orch.sock";
#endif
}

void UiIpcClient::request_action(const std::string& target,
                                 const std::string& action,
                                 const std::string& raw_json,
                                 int timeout_ms,
                                 std::function<void(bool ok, const QByteArray& raw, const QString& err)> cb,
                                 std::function<void(bool ok, const QByteArray& raw, const QString& err, bool outcome_unknown)> detailed_cb) {
    QString ep = endpoint_for(target);
    spawn_worker([this, ep, action, raw_json, timeout_ms, cb = std::move(cb), detailed_cb = std::move(detailed_cb)]() {
        const auto reply = [this, &cb, &detailed_cb](bool ok, const QByteArray& raw, const QString& error, bool uncertain) {
            if (stopping_.load()) return;
            if (detailed_cb) detailed_cb(ok, raw, error, uncertain);
            else if (cb) cb(ok, raw, error);
        };
        if (stopping_.load()) return;
        auto conn = ipc::connect_platform_client(ep.toStdString(), timeout_ms);
        if (!conn || stopping_.load()) {
            reply(false, {}, "IPC endpoint unreachable", false);
            return;
        }
        ipc::EnvelopeMsg env;
        env.seq = now_ms();
        env.action = action;
        env.raw_json = raw_json;
        auto bytes = env.encode();
        if (!conn->send_frame(0, ipc::kFlagReq, bytes)) {
            reply(false, {}, "Failed sending IPC frame", true);
            return;
        }
        ipc::Frame f;
        if (!conn->recv_frame(f) || stopping_.load()) {
            reply(false, {}, "IPC read failed", true);
            return;
        }
        auto dec = ipc::EnvelopeMsg::decode(f.payload);
        if (!dec) {
            reply(false, {}, "Malformed IPC envelope", true);
            return;
        }
        if (dec->kind == ipc::EnvelopeMsg::BodyKind::Error) {
            // Only this explicit rejection proves the operation was not dispatched.
            const bool uncertain = action == "worktree_create" && dec->error.code != "WORKTREE_NOT_DISPATCHED";
            reply(false, {}, QString::fromStdString(dec->error.message), uncertain);
            return;
        }
        reply(true, QByteArray::fromStdString(dec->raw_json), {}, false);
    });
}

void UiIpcClient::ping_services() {
    QString ep_b = endpoint_for("broker");
    QString ep_o = endpoint_for("orchestrator");
    spawn_worker([this, ep_b, ep_o]() {
        auto check_one = [this](const std::string& ep) -> bool {
            if (stopping_.load()) return false;
            auto conn = ipc::connect_platform_client(ep, 2500);
            if (!conn || stopping_.load()) return false;
            ipc::EnvelopeMsg env;
            env.seq = 1;
            env.kind = ipc::EnvelopeMsg::BodyKind::PingMs;
            env.ping_ms = now_ms();
            auto b = env.encode();
            if (!conn->send_frame(0, ipc::kFlagReq, b)) return false;
            ipc::Frame resp;
            if (!conn->recv_frame(resp)) return false;
            auto dec = ipc::EnvelopeMsg::decode(resp.payload);
            return dec && dec->kind == ipc::EnvelopeMsg::BodyKind::Pong;
        };
        bool b_ok = check_one(ep_b.toStdString());
        // Old services respond to ping but ignore per-tool restrictions.
        // Only a service advertising the scoped contract can back the menu.
        bool o_ok = false;
        bool upgrade = false;
        if (auto conn = ipc::connect_platform_client(ep_o.toStdString(), 2500)) {
            ipc::EnvelopeMsg env;
            env.seq = now_ms();
            env.action = "project_tools";
            env.raw_json = "{}";
            ipc::Frame response;
            if (conn->send_frame(0, ipc::kFlagReq, env.encode()) && conn->recv_frame(response)) {
                const auto reply = ipc::EnvelopeMsg::decode(response.payload);
                if (reply) {
                    const auto contract = QJsonDocument::fromJson(QByteArray::fromStdString(reply->raw_json)).object();
                    o_ok = contract.value("version").toInt() == 1;
                    upgrade = !o_ok;
                }
            }
        }
        if (stopping_.load()) return;
        QString detail = QString("Broker: %1 · Orch: %2")
                             .arg(b_ok ? "ONLINE" : "OFFLINE", o_ok ? "ONLINE" : "OFFLINE");
        if (upgrade) detail = "restart-required";
        QMetaObject::invokeMethod(this, [this, b_ok, o_ok, detail]() {
            if (!stopping_.load()) emit service_status_received(b_ok, o_ok, detail);
        }, Qt::QueuedConnection);
    });
}

bool UiIpcClient::cancel_chat() {
    if (stopping_.load()) return false;
    QString task_id;
    std::shared_ptr<ChatRequestState> request;
    {
        std::lock_guard lk(active_task_mu_);
        request = active_request_;
    }
    if (!request) return false;
    {
        std::lock_guard lk(request->mutex);
        request->cancel_requested = true;
        if (!request->task_id.isEmpty() && !request->cancel_sent) {
            task_id = request->task_id;
            request->cancel_sent = true;
        }
    }
    if (!task_id.isEmpty()) request_chat_stop(task_id);
    return true;
}

void UiIpcClient::request_chat_stop(const QString& task_id) {
    QJsonObject body{{"task_id", task_id}};
    request_action("orchestrator", "agent_cancel",
                   QJsonDocument(body).toJson(QJsonDocument::Compact).toStdString(), 1000, {});
}

void UiIpcClient::send_chat(const QString& prompt,
                            const QString& effort,
                            const QString& model_override,
                            const QString& role,
                            const QString& project_root,
                            const QString& thread_id,
                            bool allow_write, bool allow_test,
                            const QStringList& enabled_tools, const QString& system_message,
                            const QJsonArray& history) {
    QString ep = endpoint_for("orchestrator");
    const uint64_t token = ++active_chat_token_;
    const auto request = std::make_shared<ChatRequestState>();
    {
        std::lock_guard lk(active_task_mu_);
        active_request_ = request;
    }
    const QString request_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    spawn_worker([this, ep, prompt, effort, model_override, role, project_root, thread_id, request_id, token, request,
                  allow_write, allow_test, enabled_tools, system_message, history]() {
        const auto post_chunk = [this, token, thread_id, request](
                const QString& kind, const QString& model, const QString& text, bool is_final,
                int revision, const QString& effort, const QString& task_id, bool terminal_received) {
            QMetaObject::invokeMethod(this, [=, this]() {
                if (stopping_.load() || active_chat_token_.load() != token) return;
                bool cancelled;
                {
                    std::lock_guard lk(request->mutex);
                    cancelled = request->cancel_requested;
                }
                if (is_final) {
                    std::lock_guard lk(active_task_mu_);
                    if (active_request_ == request) active_request_.reset();
                }
                if (cancelled) {
                    if (is_final) emit chat_stop_finished(thread_id, terminal_received);
                } else {
                    emit chat_chunk_received(kind, model, text, is_final, revision, effort, thread_id, task_id);
                }
            }, Qt::QueuedConnection);
        };
        auto conn = ipc::connect_platform_client(ep.toStdString(), 1500);
        if (stopping_.load() || active_chat_token_.load() != token) return;
        if (!conn) {
            post_chunk("error", "offline", "Cannot reach aidu-orchestrator IPC.", true, 0, effort, {}, false);
            return;
        }
        QJsonObject obj;
        obj["prompt"] = prompt;
        obj["effort"] = effort;
        obj["task_kind"] = "heavy_coding";
        obj["role"] = role;
        obj["project_root"] = project_root;
        obj["thread_id"] = thread_id;
        obj["request_id"] = request_id;
        obj["allow_write"] = allow_write;
        obj["allow_test"] = allow_test;
        obj["enabled_tools"] = QJsonArray::fromStringList(enabled_tools);
        if (!system_message.isEmpty()) obj["system_message"] = system_message;
        if (!history.isEmpty()) obj["history"] = history;
        if (!model_override.isEmpty()) {
            obj["model_override"] = model_override;
        }

        ipc::EnvelopeMsg env;
        env.seq = now_ms();
        env.action = "agent_chat_scoped";
        env.raw_json = QJsonDocument(obj).toJson(QJsonDocument::Compact).toStdString();
        auto bytes = env.encode();
        {
            std::lock_guard lk(request->mutex);
            if (request->cancel_requested) {
                post_chunk("error", "ipc", "Chat cancelled before dispatch.", true, 0, effort, {}, false);
                return;
            }
        }
        if (!conn->send_frame(1, ipc::kFlagReq, bytes)) {
            post_chunk("error", "ipc", "Failed sending prompt frame.", true, 0, effort, {}, false);
            return;
        }

        ipc::Frame f;
        uint32_t consumed_credit = 0;
        while (!stopping_.load() && conn->recv_frame(f)) {
            if (stopping_.load() || active_chat_token_.load() != token) return;
            if (f.flags & ipc::kFlagStreamData) {
                consumed_credit += static_cast<uint32_t>(f.payload.size());
                if (consumed_credit >= 32768) {
                    if (!conn->send_window_update(f.stream_id, consumed_credit)) break;
                    consumed_credit = 0;
                }
            }
            auto dec = ipc::EnvelopeMsg::decode(f.payload);
            if (!dec) break;
            if (dec->kind == ipc::EnvelopeMsg::BodyKind::Error) {
                post_chunk("error", "orchestrator", QString::fromStdString(dec->error.message),
                           true, 0, effort, {}, true);
                return;
            }
            auto doc = QJsonDocument::fromJson(QByteArray::fromStdString(dec->raw_json));
            auto jo = doc.object();
            QString kind = jo.value("kind").toString("delta");
            QString model = jo.value("model_used").toString();
            QString text = jo.value("text").toString();
            if (kind == "task_started") {
                QString cancel_id;
                {
                    std::lock_guard lk(request->mutex);
                    request->task_id = jo.value("task_id").toString();
                    if (request->cancel_requested && !request->cancel_sent && !request->task_id.isEmpty()) {
                        request->cancel_sent = true;
                        cancel_id = request->task_id;
                    }
                }
                if (!cancel_id.isEmpty()) request_chat_stop(cancel_id);
            }
            int rev = jo.value("config_rev").toInt(0);
            QString eff = jo.value("effort").toString(effort);
            bool is_final = jo.value("is_final").toBool() || ((f.flags & ipc::kFlagStreamEnd) != 0);
            const QString task_id = jo.value("task_id").toString();
            post_chunk(kind, model, text, is_final, rev, eff, task_id, is_final);
            if (is_final) return;
        }
        post_chunk("error", "ipc", "Chat connection closed before completion.", true, 0, effort, {}, false);
    });
}

void UiIpcClient::load_thread(const QString& thread_id) {
    QJsonObject body{{"thread_id", thread_id}, {"limit", 200}};
    request_action("orchestrator", "thread_load",
                   QJsonDocument(body).toJson(QJsonDocument::Compact).toStdString(), 2500,
                   [this, thread_id](bool ok, const QByteArray& raw, const QString&) {
                       if (!ok) return;
                       const auto thread = QJsonDocument::fromJson(raw).object();
                       QMetaObject::invokeMethod(this, [this, thread_id, thread]() {
                           if (!stopping_.load()) emit thread_loaded(thread_id, thread);
                       }, Qt::QueuedConnection);
                   });
}

void UiIpcClient::handoff_worktree(const QString& operation_id, const QString& thread_id, const QString& project_root,
                                   const QString& runtime_instance_id, const QString& title, bool carry_changes,
                                   const QString& destination_root, const QString& transfer_digest) {
    QJsonObject body{{"operation_id", operation_id}, {"thread_id", thread_id}, {"project_root", project_root},
                     {"runtime_instance_id", runtime_instance_id}};
    if (destination_root.isEmpty()) {
        body["title"] = title;
        body["carry_changes"] = carry_changes;
    } else {
        body["destination_root"] = destination_root;
    }
    if (!transfer_digest.isEmpty()) body["digest"] = transfer_digest;
    const std::string action = !transfer_digest.isEmpty() ? "worktree_transfer_apply" :
                               destination_root.isEmpty() ? "worktree_create" : "worktree_switch";
    request_action("orchestrator", action,
                   QJsonDocument(body).toJson(QJsonDocument::Compact).toStdString(), 2500,
                   {}, [this, operation_id, thread_id, project_root](bool ok, const QByteArray& raw, const QString& error, bool unknown) {
                       const QJsonObject data = ok ? QJsonDocument::fromJson(raw).object() : QJsonObject{};
                       QMetaObject::invokeMethod(this, [this, operation_id, thread_id, project_root, data, error, unknown]() {
                           if (!stopping_.load()) emit worktree_created(thread_id, project_root, operation_id, data, error, unknown);
                       }, Qt::QueuedConnection);
                   });
}

void UiIpcClient::preview_worktree_transfer(const QString& thread_id, const QString& project_root) {
    const QJsonObject body{{"thread_id", thread_id}, {"project_root", project_root}};
    request_action("orchestrator", "worktree_transfer_preview",
                   QJsonDocument(body).toJson(QJsonDocument::Compact).toStdString(), 2500,
                   [this, thread_id, project_root](bool ok, const QByteArray& raw, const QString& error) {
        const auto preview = ok ? QJsonDocument::fromJson(raw).object() : QJsonObject{};
        QMetaObject::invokeMethod(this, [this, thread_id, project_root, preview, error] {
            if (!stopping_.load()) emit worktree_transfer_preview_received(thread_id, project_root, preview, error);
        }, Qt::QueuedConnection);
    });
}

void UiIpcClient::check_worktree_handoff(const QString& operation_id, const QString& thread_id, const QString& project_root,
                                        const QString& recovery_runtime_instance_id) {
    QJsonObject body{{"operation_id", operation_id}, {"thread_id", thread_id}, {"project_root", project_root}};
    if (!recovery_runtime_instance_id.isEmpty()) body["recovery_runtime_instance_id"] = recovery_runtime_instance_id;
    request_action("orchestrator", "worktree_handoff_status",
                   QJsonDocument(body).toJson(QJsonDocument::Compact).toStdString(), 2500,
                   [this, operation_id](bool ok, const QByteArray& raw, const QString& error) {
                       const auto data = ok ? QJsonDocument::fromJson(raw).object() : QJsonObject{};
                       QMetaObject::invokeMethod(this, [this, operation_id, data, error]() {
                           if (!stopping_.load()) emit worktree_handoff_status_received(operation_id, data, error);
                       }, Qt::QueuedConnection);
                   });
}

void UiIpcClient::load_thread_activity(const QString& thread_id, const QString& project_root, const QString& before_task_id) {
    static std::atomic<quint64> next_request_id{0};
    const quint64 request_id = ++next_request_id;
    QJsonObject body{{"thread_id", thread_id}, {"project_root", project_root},
                     {"task_limit", 25}, {"event_limit", 25}, {"before_task_id", before_task_id}};
    request_action("orchestrator", "thread_activity",
                   QJsonDocument(body).toJson(QJsonDocument::Compact).toStdString(), 2500,
                   [this, thread_id, request_id](bool ok, const QByteArray& raw, const QString& error) {
                       const auto data = ok ? QJsonDocument::fromJson(raw).object()
                                            : QJsonObject{{"error", error}};
                       QMetaObject::invokeMethod(this, [this, thread_id, request_id, data]() {
                           if (!stopping_.load()) emit thread_activity_received(thread_id, request_id, data);
                       }, Qt::QueuedConnection);
                   });
}

quint64 UiIpcClient::load_task_events(const QString& thread_id, const QString& project_root, const QString& task_id, qint64 before_index) {
    static std::atomic<quint64> next_request_id{0};
    const quint64 request_id = ++next_request_id;
    QJsonObject body{{"thread_id", thread_id}, {"project_root", project_root}, {"task_id", task_id}, {"event_limit", 25}};
    if (before_index > 0) body["before_index"] = before_index;
    request_action("orchestrator", "task_activity_events",
                   QJsonDocument(body).toJson(QJsonDocument::Compact).toStdString(), 2500,
                   [this, thread_id, task_id, request_id](bool ok, const QByteArray& raw, const QString& error) {
                       const auto data = ok ? QJsonDocument::fromJson(raw).object() : QJsonObject{{"error", error}};
                       QMetaObject::invokeMethod(this, [this, thread_id, task_id, request_id, data]() {
                           if (!stopping_.load()) emit task_events_received(thread_id, task_id, request_id, data);
                       }, Qt::QueuedConnection);
                   });
    return request_id;
}

void UiIpcClient::list_threads(const QString& project_root) {
    QJsonObject body{{"limit", 200}};
    if (!project_root.isEmpty()) body["project_root"] = project_root;
    request_action("orchestrator", "thread_list",
                   QJsonDocument(body).toJson(QJsonDocument::Compact).toStdString(), 2500,
                   [this](bool ok, const QByteArray& raw, const QString&) {
                       if (!ok) return;
                       const auto threads = QJsonDocument::fromJson(raw).object().value("threads").toArray();
                       QMetaObject::invokeMethod(this, [this, threads]() {
                           if (!stopping_.load()) emit threads_received(threads);
                       }, Qt::QueuedConnection);
                   });
}

void UiIpcClient::restore_thread(const QString& thread_id, const QString& title,
                                const QString& project_root, const QJsonArray& turns) {
    QJsonObject body{{"thread_id", thread_id}, {"title", title},
                     {"project_root", project_root}, {"turns", turns}};
    request_action("orchestrator", "thread_restore",
                   QJsonDocument(body).toJson(QJsonDocument::Compact).toStdString(), 4000,
                   [this, thread_id](bool ok, const QByteArray&, const QString&) {
                       if (ok) load_thread(thread_id);
                   });
}

void UiIpcClient::fetch_telemetry() {
    request_action("orchestrator", "telemetry_snapshot", "", 2500,
                   [this](bool ok, const QByteArray& raw, const QString&) {
                       if (!ok) return;
                       auto doc = QJsonDocument::fromJson(raw);
                       QVector<EcosystemItem> items;
                       for (const auto& val : doc.object().value("items").toArray()) {
                           auto o = val.toObject();
                           EcosystemItem it;
                           it.group = o.value("group").toString("Internal");
                           it.pid = static_cast<quint32>(o.value("pid").toInt(0));
                           it.name = o.value("name").toString();
                           it.ram_mb = static_cast<quint64>(o.value("ram_mb").toInteger(0));
                           it.vram_mb = static_cast<quint64>(o.value("vram_mb").toInteger(0));
                           it.cpu_percent = o.value("cpu_percent").toDouble(0.0);
                           it.state = o.value("state").toString();
                           it.is_heavy = o.value("is_heavy").toBool(false);
                           it.action_target = o.value("action_target").toString();
                           items.push_back(std::move(it));
                       }
                       QMetaObject::invokeMethod(this, [this, items]() {
                           if (!stopping_.load()) emit telemetry_received(items);
                       }, Qt::QueuedConnection);
                   });
}

void UiIpcClient::fetch_model_catalog() {
    request_action("orchestrator", "catalog_models", "", 2500,
                   [this](bool ok, const QByteArray& raw, const QString& err) {
                       QJsonObject obj = ok ? QJsonDocument::fromJson(raw).object()
                                            : QJsonObject{{"error", err}};
                       QMetaObject::invokeMethod(this, [this, obj]() {
                           if (!stopping_.load()) emit model_catalog_received(obj);
                       }, Qt::QueuedConnection);
                   });
}

void UiIpcClient::fetch_hub_status() {
    request_action("orchestrator", "hub_status", "", 3000,
                   [this](bool ok, const QByteArray& raw, const QString& err) {
                       QJsonObject obj = ok ? QJsonDocument::fromJson(raw).object()
                                            : QJsonObject{{"error", err}};
                       QMetaObject::invokeMethod(this, [this, obj]() {
                           if (!stopping_.load()) emit hub_status_received(obj);
                       }, Qt::QueuedConnection);
                   });
}

void UiIpcClient::verify_broker_audit() {
    request_action("broker", "verify_audit", "", 2500,
                   [this](bool ok, const QByteArray& raw, const QString& err) {
                       QJsonObject obj = ok ? QJsonDocument::fromJson(raw).object()
                                            : QJsonObject{{"valid", false}, {"error", err}};
                       QMetaObject::invokeMethod(this, [this, obj]() {
                           if (!stopping_.load()) emit audit_verified(obj);
                       }, Qt::QueuedConnection);
                   });
}

void UiIpcClient::run_kokoro_tts(const QString& text, const QString& lang) {
    QJsonObject req{{"text", text}, {"language", lang}};
    request_action("orchestrator", "runner_tts_speak",
                   QJsonDocument(req).toJson(QJsonDocument::Compact).toStdString(), 2500,
                   [this](bool ok, const QByteArray& raw, const QString& err) {
                       QJsonObject obj = ok ? QJsonDocument::fromJson(raw).object()
                                            : QJsonObject{{"ok", false}, {"error", err}};
                       if (ok && !obj.contains("ok")) obj["ok"] = true;
                       QMetaObject::invokeMethod(this, [this, obj]() {
                           if (!stopping_.load()) emit kokoro_tts_finished(obj);
                       }, Qt::QueuedConnection);
                   });
}

void UiIpcClient::request_conversation_voice(quint64 token, const QString& thread_id, const QString& project_root,
                                             const QString& wav_path) {
    QJsonObject body{{"thread_id", thread_id}, {"project_root", project_root}};
    if (!wav_path.isEmpty()) body["audio_path"] = wav_path;
    request_action("orchestrator", wav_path.isEmpty() ? "voice_speak_reply" : "voice_transcribe",
                   QJsonDocument(body).toJson(QJsonDocument::Compact).toStdString(), 2500,
                   [this, token, thread_id, project_root](bool ok, const QByteArray& raw, const QString& error) {
        const auto result = ok ? QJsonDocument::fromJson(raw).object() : QJsonObject{};
        QMetaObject::invokeMethod(this, [this, token, thread_id, project_root, result, error] {
            if (!stopping_.load()) emit conversation_voice_finished(token, thread_id, project_root, result, error);
        }, Qt::QueuedConnection);
    });
}

void UiIpcClient::run_news_digest() {
    QJsonObject req{{"query", "open source AI systems"}};
    request_action("orchestrator", "parse_news",
                   QJsonDocument(req).toJson(QJsonDocument::Compact).toStdString(), 2500,
                   [this](bool ok, const QByteArray& raw, const QString& err) {
                       QJsonObject out;
                       if (ok) {
                           out["ok"] = true;
                           out["items"] = QJsonDocument::fromJson(raw).array();
                       } else {
                           out["ok"] = false;
                           out["error"] = err;
                       }
                       QMetaObject::invokeMethod(this, [this, out]() {
                           if (!stopping_.load()) emit news_digest_finished(out);
                       }, Qt::QueuedConnection);
                   });
}

void UiIpcClient::inspect_asr_gate(const QString& mode) {
    QJsonObject req{{"mode", mode}};
    request_action("orchestrator", "runner_asr_inspect",
                   QJsonDocument(req).toJson(QJsonDocument::Compact).toStdString(), 2500,
                   [this](bool ok, const QByteArray& raw, const QString& err) {
                       QJsonObject obj = ok ? QJsonDocument::fromJson(raw).object()
                                            : QJsonObject{{"error", err}};
                       QMetaObject::invokeMethod(this, [this, obj]() {
                           if (!stopping_.load()) emit asr_gate_inspected(obj);
                       }, Qt::QueuedConnection);
                   });
}

void UiIpcClient::unload_runner(const QString& runner_id) {
    QString json = QString("{\"runner_id\":\"%1\"}").arg(runner_id);
    request_action("orchestrator", "runner_unload", json.toStdString(), 600,
                   [this, runner_id](bool ok, const QByteArray&, const QString&) {
                       QMetaObject::invokeMethod(this, [this, runner_id, ok]() {
                           if (!stopping_.load()) emit runner_unloaded(runner_id, ok);
                       }, Qt::QueuedConnection);
                   });
}

} // namespace aidu::ui
