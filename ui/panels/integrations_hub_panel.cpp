#include "ui/panels/integrations_hub_panel.hpp"
#include "ui/theme/icon_library.hpp"

#include <QFile>
#include <QFrame>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QResizeEvent>
#include <QScrollArea>
#include <QStyle>
#include <QVBoxLayout>

namespace aidu::ui {

namespace {

void style_pill(QLabel* lbl, const QString& text, const QString& obj) {
    lbl->setText(text);
    lbl->setObjectName(obj);
    lbl->style()->unpolish(lbl);
    lbl->style()->polish(lbl);
}

QFrame* make_card(QWidget* parent, const QString& title, QLabel** opt_pill = nullptr) {
    auto* f = new QFrame(parent);
    f->setObjectName("Card");
    auto* vl = new QVBoxLayout(f);
    vl->setContentsMargins(14, 12, 14, 12);
    vl->setSpacing(8);
    auto* hdr = new QHBoxLayout();
    auto* lbl = new QLabel(title, f);
    lbl->setObjectName("CardTitle");
    hdr->addWidget(lbl, 1);
    if (opt_pill) {
        auto* p = new QLabel("--", f);
        p->setObjectName("PillMuted");
        hdr->addWidget(p);
        *opt_pill = p;
    }
    vl->addLayout(hdr);
    return f;
}

} // namespace

IntegrationsHubPanel::IntegrationsHubPanel(config::ConfigSync& cfg, UiIpcClient& ipc, QWidget* parent)
    : QWidget(parent), cfg_(cfg), ipc_(ipc) {
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(16, 12, 16, 12);
    outer->setSpacing(10);

    auto* top = new QHBoxLayout();
    auto* title = new QLabel("Voice Studio, MCP, Oracle Relay & DualOS Integrations", this);
    title->setObjectName("CardTitle");
    auto* btn_ref = new QPushButton("Refresh Hub", this);
    btn_ref->setIcon(IconLibrary::icon("refresh", QColor("#EEF2F7"), 14));
    top->addWidget(title, 1);
    top->addWidget(btn_ref);
    outer->addLayout(top);

    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    auto* content = new QWidget(scroll);
    grid_ = new QGridLayout(content);
    grid_->setContentsMargins(0, 0, 6, 0);
    grid_->setSpacing(12);

    // Card 1: Local Voice Studio
    auto* vcard = make_card(content, "Local Voice Studio");
    voice_card_ = vcard;
    auto* vl = static_cast<QVBoxLayout*>(vcard->layout());

    ck_grid_ = new QGridLayout();
    ck_grid_->setSpacing(8);
    kokoro_en_pill_ = new QLabel("Kokoro-82M EN: --", vcard);
    kokoro_ru_pill_ = new QLabel("Kokoro-82M RU: --", vcard);
    asr_06b_pill_ = new QLabel("Qwen3-ASR-0.6B: --", vcard);
    asr_17b_pill_ = new QLabel("Qwen3-ASR-1.7B: --", vcard);
    for (auto* p : {kokoro_en_pill_, kokoro_ru_pill_, asr_06b_pill_, asr_17b_pill_}) {
        p->setObjectName("PillMuted");
        p->setAlignment(Qt::AlignCenter);
    }
    ck_grid_->addWidget(kokoro_en_pill_, 0, 0);
    ck_grid_->addWidget(kokoro_ru_pill_, 0, 1);
    ck_grid_->addWidget(asr_06b_pill_, 0, 2);
    ck_grid_->addWidget(asr_17b_pill_, 0, 3);
    vl->addLayout(ck_grid_);

    auto* path_row = new QHBoxLayout();
    auto* path_lbl = new QLabel("Custom Launcher:", vcard);
    path_lbl->setObjectName("Muted");
    custom_launcher_edit_ = new QLineEdit(vcard);
    custom_launcher_edit_->setPlaceholderText("Optional external voice launcher path");
    auto* btn_save_launcher = new QPushButton("Save Path", vcard);
    path_row->addWidget(path_lbl);
    path_row->addWidget(custom_launcher_edit_, 1);
    path_row->addWidget(btn_save_launcher);
    vl->addLayout(path_row);

    auto* tts_row = new QHBoxLayout();
    tts_lang_ = new QComboBox(vcard);
    tts_lang_->addItems({"en", "ru"});
    tts_input_ = new QLineEdit("AiDualOS CPU voice synthesis operational.", vcard);
    tts_row->addWidget(tts_lang_);
    tts_row->addWidget(tts_input_, 1);
    vl->addLayout(tts_row);

    auto* tts_actions = new QHBoxLayout();
    auto* btn_speak = new QPushButton("Synthesize CPU (0 MB VRAM)", vcard);
    btn_speak->setObjectName("Accent");
    auto* btn_asr = new QPushButton("Inspect Qwen3-ASR (VRAM Gate)", vcard);
    tts_actions->addWidget(btn_speak);
    tts_actions->addWidget(btn_asr);
    tts_actions->addStretch();
    vl->addLayout(tts_actions);

    tts_result_lbl_ = new QLabel("Ready for CPU-only 24 kHz EN/RU Kokoro synthesis (0 MB VRAM).", vcard);
    tts_result_lbl_->setObjectName("MonoLabel");
    tts_result_lbl_->setWordWrap(true);
    vl->addWidget(tts_result_lbl_);

    // Card 2: MCP Servers & Broker Audit
    auto* mcard = make_card(content, "MCP Servers & Elevated Broker Audit", &audit_pill_);
    mcp_card_ = mcard;
    auto* ml = static_cast<QVBoxLayout*>(mcard->layout());
    mcp_summary_lbl_ = new QLabel("Open Hub or click Refresh to query MCP host…", mcard);
    mcp_summary_lbl_->setObjectName("MonoLabel");
    mcp_summary_lbl_->setWordWrap(true);
    auto* btn_audit = new QPushButton("Verify Hash-Chained Audit Log", mcard);
    ml->addWidget(mcp_summary_lbl_, 1);
    ml->addWidget(btn_audit, 0, Qt::AlignLeft);

    // Card 3: Oracle Cloud Relay Gateway /v1
    auto* ocard = make_card(content, "Oracle Cloud Relay (/v1)", &oracle_pill_);
    oracle_card_ = ocard;
    auto* ol = static_cast<QVBoxLayout*>(ocard->layout());
    oracle_detail_lbl_ = new QLabel("Querying Oracle gateway…", ocard);
    oracle_detail_lbl_->setObjectName("MonoLabel");
    oracle_detail_lbl_->setWordWrap(true);
    ol->addWidget(oracle_detail_lbl_, 1);

    // Card 4: DualOS VirtualBox Session
    auto* vbcard = make_card(content, "DualOS VirtualBox (AiOS Debian)", &vbox_pill_);
    vbox_card_ = vbcard;
    auto* vbl = static_cast<QVBoxLayout*>(vbcard->layout());
    vbox_detail_lbl_ = new QLabel("Querying VBoxManage…", vbcard);
    vbox_detail_lbl_->setObjectName("MonoLabel");
    vbox_detail_lbl_->setWordWrap(true);
    vbl->addWidget(vbox_detail_lbl_, 1);

    // Card 5: Media Acquisition & Live News Digest
    auto* mdcard = make_card(content, "Autonomous Media & Parser Monitor");
    media_card_ = mdcard;
    auto* mdl = static_cast<QVBoxLayout*>(mdcard->layout());
    media_detail_lbl_ = new QLabel("Inspecting yt-dlp / ffmpeg / feeds…", mdcard);
    media_detail_lbl_->setObjectName("MonoLabel");
    media_detail_lbl_->setWordWrap(true);
    auto* btn_news = new QPushButton("Run Live News Digest (API Preprocessor)", mdcard);
    btn_news->setObjectName("Accent");
    news_output_ = new QPlainTextEdit(mdcard);
    news_output_->setReadOnly(true);
    news_output_->setMinimumHeight(96);
    news_output_->setMaximumHeight(120);
    news_output_->setStyleSheet("QPlainTextEdit { font-family: 'JetBrains Mono', Consolas; font-size: 8.5pt; }");
    mdl->addWidget(media_detail_lbl_);
    mdl->addWidget(btn_news, 0, Qt::AlignLeft);
    mdl->addWidget(news_output_);

    grid_->addWidget(voice_card_, 0, 0, 1, 2);
    grid_->addWidget(mcp_card_, 1, 0);
    grid_->addWidget(oracle_card_, 1, 1);
    grid_->addWidget(vbox_card_, 2, 0);
    grid_->addWidget(media_card_, 2, 1);

    scroll->setWidget(content);
    outer->addWidget(scroll, 1);

    connect(btn_ref, &QPushButton::clicked, this, &IntegrationsHubPanel::refresh_all);
    connect(btn_save_launcher, &QPushButton::clicked, this, [this]() {
        auto tbl = cfg_.snapshot();
        config::set_by_dotted_key(tbl, "runners.asr_qwen.custom_launcher",
                                  config::TomlValue(custom_launcher_edit_->text().trimmed().toStdString()));
        std::string err;
        if (cfg_.save_atomic(tbl, err)) {
            tts_result_lbl_->setText("Saved custom voice launcher path atomically to settings.ini.");
        }
    });
    connect(btn_speak, &QPushButton::clicked, this, &IntegrationsHubPanel::trigger_demo_kokoro_tts);
    connect(btn_asr, &QPushButton::clicked, this, [this]() { ipc_.inspect_asr_gate("live_voice"); });
    connect(btn_audit, &QPushButton::clicked, this, [this]() { ipc_.verify_broker_audit(); });
    connect(btn_news, &QPushButton::clicked, this, &IntegrationsHubPanel::trigger_demo_news);

    connect(&ipc_, &UiIpcClient::hub_status_received, this, [this](const QJsonObject& hub) {
        if (hub.contains("error")) return;
        const auto voice = hub.value("voice").toObject();
        style_pill(kokoro_en_pill_,
                   voice.value("en_ready").toBool() ? "Kokoro EN: READY (CPU)" : "Kokoro EN: MISSING",
                   voice.value("en_ready").toBool() ? "PillOk" : "PillDanger");
        style_pill(kokoro_ru_pill_,
                   voice.value("ru_ready").toBool() ? "Kokoro RU: READY (CPU)" : "Kokoro RU: MISSING",
                   voice.value("ru_ready").toBool() ? "PillOk" : "PillDanger");

        const auto a06 = voice.value("asr_06b").toObject();
        const auto a17 = voice.value("asr_17b").toObject();
        style_pill(asr_06b_pill_,
                   a06.value("ready").toBool() ? QString("ASR-0.6B (%1)").arg(a06.value("schema").toString()) : "ASR-0.6B: N/A",
                   a06.value("ready").toBool() ? "PillWarn" : "PillMuted");
        style_pill(asr_17b_pill_,
                   a17.value("ready").toBool() ? QString("ASR-1.7B (%1)").arg(a17.value("schema").toString()) : "ASR-1.7B: N/A",
                   a17.value("ready").toBool() ? "PillWarn" : "PillMuted");
        custom_launcher_edit_->setText(voice.value("custom_launcher").toString());

        QStringList mcp_lines;
        for (const auto& v : hub.value("mcp").toArray()) {
            auto o = v.toObject();
            mcp_lines << QString("• %1 [%2 · %3]: %4 tool(s)")
                             .arg(o.value("name").toString(), o.value("zone").toString(), o.value("transport").toString())
                             .arg(o.value("tool_count").toInt());
        }
        mcp_summary_lbl_->setText(mcp_lines.join('\n'));

        const auto ora = hub.value("oracle").toObject();
        const bool ok_ora = ora.value("reachable").toBool();
        const auto ora_st = ora.value("system_status").toObject();
        style_pill(oracle_pill_, ok_ora ? "ONLINE" : "DEGRADED", ok_ora ? "PillOk" : "PillWarn");
        oracle_detail_lbl_->setText(
            ok_ora
                ? QString("Endpoint: %1\nProtocol: %2\nQueue: %3 queued · %4 running · worker=%5")
                      .arg(ora.value("endpoint").toString(), ora.value("protocol").toString())
                      .arg(ora_st.value("queued_tasks").toInt(0))
                      .arg(ora_st.value("running_tasks").toInt(0))
                      .arg(ora_st.value("worker_state").toString("idle"))
                : QString("Endpoint: %1\nProtocol: %2\nStatus: %3")
                      .arg(ora.value("endpoint").toString(), ora.value("protocol").toString(),
                           ora.value("error").toString("Offline")));

        const auto vb = hub.value("vbox").toObject();
        const auto parity = vb.value("parity").toObject();
        style_pill(vbox_pill_, parity.value("savestate_safe").toBool() ? "SAVESTATE SAFE" : "HIBERNATE SAFE",
                   parity.value("savestate_safe").toBool() ? "PillOk" : "PillWarn");
        vbox_detail_lbl_->setText(
            QString("VM: %1\nVBoxManage: %2\nMode: %3")
                .arg(vb.value("vm_name").toString(), vb.value("vbox_version").toString(),
                     parity.value("recommended_mode").toString()));

        const auto mp = hub.value("media_parser").toObject();
        const QString parser_endpoint = mp.value("web_parsing_is_placeholder").toBool()
            ? "Set services.web_parsing_api.base_url in settings.ini"
            : mp.value("web_parsing_url").toString();
        media_detail_lbl_->setText(
            QString("yt-dlp: %1 | ffmpeg: %2 | RAM cap: %3 MB | Feeds: %4\nParser endpoint: %5\n%6: %7")
                .arg(mp.value("yt_dlp_found").toBool() ? "OK" : "MISSING")
                .arg(mp.value("ffmpeg_found").toBool() ? "OK" : "MISSING")
                .arg(mp.value("ram_capture_max_mb").toInt())
                .arg(mp.value("feeds_count").toInt())
                .arg(parser_endpoint, mp.value("web_parsing_key_env").toString("WEB_PARSING_API_KEY"),
                     mp.value("web_parsing_key_present").toBool() ? "Available" : "Unset"));
    });

    connect(&ipc_, &UiIpcClient::audit_verified, this, [this](const QJsonObject& res) {
        bool valid = res.value("valid").toBool();
        int cnt = res.value("entries").toInt();
        style_pill(audit_pill_,
                   valid ? QString("AUDIT VALID (%1)").arg(cnt) : "AUDIT INVALID",
                   valid ? "PillOk" : "PillDanger");
    });

    connect(&ipc_, &UiIpcClient::kokoro_tts_finished, this, [this](const QJsonObject& res) {
        if (res.value("ok").toBool()) {
            const QString out = res.value("output").toString();
            const qint64 sz = QFile(out).size();
            tts_result_lbl_->setText(QString("Synthesized 24 kHz CPU WAV (%1 bytes, 0 MB VRAM) -> %2").arg(sz).arg(out));
        } else {
            tts_result_lbl_->setText("Kokoro error: " + res.value("error").toString());
        }
    });

    connect(&ipc_, &UiIpcClient::asr_gate_inspected, this, [this](const QJsonObject& res) {
        if (res.value("requires_approval").toBool()) {
            emit vram_gate_triggered("asr_qwen", res.value("model_id").toString(),
                                     static_cast<quint64>(res.value("estimated_vram_mb").toInteger(1800)));
        }
    });

    connect(&ipc_, &UiIpcClient::news_digest_finished, this, [this](const QJsonObject& res) {
        if (!res.value("ok").toBool()) {
            news_output_->setPlainText("News digest failed: " + res.value("error").toString());
            return;
        }
        QStringList lines;
        const auto arr = res.value("items").toArray();
        for (int i = 0; i < qMin(5, arr.size()); ++i) {
            auto o = arr[i].toObject();
            lines << QString("• [%1] %2").arg(o.value("source").toString(), o.value("title").toString());
        }
        news_output_->setPlainText(lines.isEmpty() ? "No feed items returned." : lines.join('\n'));
    });
}

void IntegrationsHubPanel::resizeEvent(QResizeEvent* ev) {
    QWidget::resizeEvent(ev);
    const bool narrow = ev->size().width() < 900;

    ck_grid_->removeWidget(kokoro_en_pill_);
    ck_grid_->removeWidget(kokoro_ru_pill_);
    ck_grid_->removeWidget(asr_06b_pill_);
    ck_grid_->removeWidget(asr_17b_pill_);
    if (narrow) {
        ck_grid_->addWidget(kokoro_en_pill_, 0, 0);
        ck_grid_->addWidget(kokoro_ru_pill_, 0, 1);
        ck_grid_->addWidget(asr_06b_pill_, 1, 0);
        ck_grid_->addWidget(asr_17b_pill_, 1, 1);
    } else {
        ck_grid_->addWidget(kokoro_en_pill_, 0, 0);
        ck_grid_->addWidget(kokoro_ru_pill_, 0, 1);
        ck_grid_->addWidget(asr_06b_pill_, 0, 2);
        ck_grid_->addWidget(asr_17b_pill_, 0, 3);
    }

    for (auto* w : {voice_card_, mcp_card_, oracle_card_, vbox_card_, media_card_}) {
        grid_->removeWidget(w);
    }
    if (narrow) {
        grid_->addWidget(voice_card_, 0, 0);
        grid_->addWidget(mcp_card_, 1, 0);
        grid_->addWidget(oracle_card_, 2, 0);
        grid_->addWidget(vbox_card_, 3, 0);
        grid_->addWidget(media_card_, 4, 0);
    } else {
        grid_->addWidget(voice_card_, 0, 0, 1, 2);
        grid_->addWidget(mcp_card_, 1, 0);
        grid_->addWidget(oracle_card_, 1, 1);
        grid_->addWidget(vbox_card_, 2, 0);
        grid_->addWidget(media_card_, 2, 1);
    }
}

void IntegrationsHubPanel::refresh_all() {
    ipc_.fetch_hub_status();
    ipc_.verify_broker_audit();
}

void IntegrationsHubPanel::trigger_demo_kokoro_tts() {
    tts_result_lbl_->setText("Synthesizing CPU-only Kokoro WAV (0 MB VRAM)…");
    ipc_.run_kokoro_tts(tts_input_->text().trimmed(), tts_lang_->currentText());
}

void IntegrationsHubPanel::trigger_demo_news() {
    news_output_->setPlainText("Running live RSS + Gemini API preprocessor…");
    ipc_.run_news_digest();
}

QString IntegrationsHubPanel::last_tts_status() const { return tts_result_lbl_->text(); }

} // namespace aidu::ui
