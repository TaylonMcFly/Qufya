#include "ui/panels/settings_routing_panel.hpp"

#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QMessageBox>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QStyle>
#include <QSyntaxHighlighter>
#include <QTextCharFormat>
#include <QVBoxLayout>
#include <map>

namespace aidu::ui {

namespace {

class TomlDiffHighlighter final : public QSyntaxHighlighter {
public:
    explicit TomlDiffHighlighter(QTextDocument* doc) : QSyntaxHighlighter(doc) {
        add_fmt_.setForeground(QColor("#34D399"));
        del_fmt_.setForeground(QColor("#F45B69"));
        sec_fmt_.setForeground(QColor("#E59A3C"));
        sec_fmt_.setFontWeight(QFont::Bold);
        key_fmt_.setForeground(QColor("#38BDF8"));
    }

protected:
    void highlightBlock(const QString& text) override {
        if (text.startsWith("+ ")) {
            setFormat(0, text.size(), add_fmt_);
        } else if (text.startsWith("- ")) {
            setFormat(0, text.size(), del_fmt_);
        } else if (text.trimmed().startsWith('[')) {
            setFormat(0, text.size(), sec_fmt_);
        } else if (text.contains('=')) {
            int eq = text.indexOf('=');
            setFormat(0, eq, key_fmt_);
        }
    }

private:
    QTextCharFormat add_fmt_, del_fmt_, sec_fmt_, key_fmt_;
};

void flatten_toml(const config::TomlTable& tbl, const QString& prefix, std::map<QString, QString>& out) {
    for (const auto& [k, v] : tbl) {
        const QString full = prefix.isEmpty() ? QString::fromStdString(k) : (prefix + "." + QString::fromStdString(k));
        if (const auto* sub = v.as_table()) {
            flatten_toml(*sub, full, out);
        } else if (const auto* arr = v.as_array()) {
            QStringList items;
            for (const auto& el : *arr) {
                if (const auto* el_tbl = el.as_table()) {
                    QStringList kv;
                    for (const auto& [ek, ev] : *el_tbl) {
                        kv << QString::fromStdString(ek) + "=" + QString::fromStdString(ev.to_display_string());
                    }
                    items << "{" + kv.join(", ") + "}";
                } else {
                    items << QString::fromStdString(el.to_display_string());
                }
            }
            out[full] = "[" + items.join(", ") + "]";
        } else {
            out[full] = QString::fromStdString(v.to_display_string());
        }
    }
}

void prep_table(QTableWidget* t) {
    t->setAlternatingRowColors(true);
    t->verticalHeader()->setVisible(false);
    t->horizontalHeader()->setHighlightSections(false);
    t->setWordWrap(false);
}

} // namespace

SettingsRoutingPanel::SettingsRoutingPanel(config::ConfigSync& cfg, QWidget* parent)
    : QWidget(parent), cfg_(cfg) {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(16, 12, 16, 12);
    root->setSpacing(10);

    splitter_ = new QSplitter(Qt::Horizontal, this);

    // Left: Scrollable Routing Editor Cards
    auto* left_scroll = new QScrollArea(splitter_);
    left_scroll->setWidgetResizable(true);
    auto* controls = new QWidget(left_scroll);
    auto* cl = new QVBoxLayout(controls);
    cl->setContentsMargins(0, 0, 8, 0);
    cl->setSpacing(10);

    auto* role_card = new QFrame(controls);
    role_card->setObjectName("Card");
    auto* rcl = new QVBoxLayout(role_card);
    rcl->setContentsMargins(12, 10, 12, 10);
    rcl->setSpacing(8);
    auto* role_hdr = new QLabel("Role Routing & Single-Model Override", role_card);
    role_hdr->setObjectName("CardTitle");
    rcl->addWidget(role_hdr);

    auto* form = new QFormLayout();
    form->setSpacing(6);
    auto make_loc = [role_card]() {
        auto* c = new QComboBox(role_card);
        c->addItems({"api", "local"});
        return c;
    };
    text_role_ = make_loc();
    mm_role_ = make_loc();
    parser_role_ = make_loc();
    asr_role_ = make_loc();
    tts_role_ = make_loc();
    form->addRow("text_reasoning:", text_role_);
    form->addRow("multimodal:", mm_role_);
    form->addRow("parser_preprocessor:", parser_role_);
    form->addRow("asr:", asr_role_);
    form->addRow("tts:", tts_role_);

    single_override_chk_ = new QCheckBox("Force Single-Model Override", role_card);
    single_override_model_ = new QComboBox(role_card);
    form->addRow(single_override_chk_, single_override_model_);
    rcl->addLayout(form);
    cl->addWidget(role_card);

    auto* sub_card = new QFrame(controls);
    sub_card->setObjectName("Card");
    auto* scl = new QVBoxLayout(sub_card);
    scl->setContentsMargins(12, 10, 12, 10);
    scl->setSpacing(6);
    auto* sub_lbl = new QLabel("Provider Sub-Model Mapping (editable cells)", sub_card);
    sub_lbl->setObjectName("CardTitle");
    scl->addWidget(sub_lbl);
    submodels_tbl_ = new QTableWidget(0, 3, sub_card);
    submodels_tbl_->setHorizontalHeaderLabels({"Locality", "Slot", "Model ID"});
    prep_table(submodels_tbl_);
    submodels_tbl_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    submodels_tbl_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    submodels_tbl_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    submodels_tbl_->setMinimumHeight(180);
    scl->addWidget(submodels_tbl_);
    cl->addWidget(sub_card);

    auto* eff_card = new QFrame(controls);
    eff_card->setObjectName("Card");
    auto* ecl = new QVBoxLayout(eff_card);
    ecl->setContentsMargins(12, 10, 12, 10);
    ecl->setSpacing(6);
    auto* eff_lbl = new QLabel("Effort Tiers & Fallback Chains (editable)", eff_card);
    eff_lbl->setObjectName("CardTitle");
    ecl->addWidget(eff_lbl);
    effort_tbl_ = new QTableWidget(0, 4, eff_card);
    effort_tbl_->setHorizontalHeaderLabels({"Tier", "API Model", "Local Model", "Fallback Chain"});
    prep_table(effort_tbl_);
    effort_tbl_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    effort_tbl_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    effort_tbl_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    effort_tbl_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    effort_tbl_->setMinimumHeight(125);
    ecl->addWidget(effort_tbl_);
    cl->addWidget(eff_card);

    auto* exc_card = new QFrame(controls);
    exc_card->setObjectName("Card");
    auto* xcl = new QVBoxLayout(exc_card);
    xcl->setContentsMargins(12, 10, 12, 10);
    xcl->setSpacing(6);
    auto* exc_hdr = new QHBoxLayout();
    auto* exc_lbl = new QLabel("Module / Env Exceptions (web_parsing_api vs duckduckgo)", exc_card);
    exc_lbl->setObjectName("CardTitle");
    auto* btn_add_exc = new QPushButton("+ Exception", exc_card);
    auto* btn_del_exc = new QPushButton("- Remove", exc_card);
    exc_hdr->addWidget(exc_lbl, 1);
    exc_hdr->addWidget(btn_add_exc);
    exc_hdr->addWidget(btn_del_exc);
    xcl->addLayout(exc_hdr);

    exceptions_tbl_ = new QTableWidget(0, 6, exc_card);
    exceptions_tbl_->setHorizontalHeaderLabels({"ID", "Module", "Env", "Role", "Backend", "Override"});
    prep_table(exceptions_tbl_);
    exceptions_tbl_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    exceptions_tbl_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    exceptions_tbl_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    exceptions_tbl_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    exceptions_tbl_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    exceptions_tbl_->horizontalHeader()->setSectionResizeMode(5, QHeaderView::Stretch);
    exceptions_tbl_->setMinimumHeight(130);
    xcl->addWidget(exceptions_tbl_);
    cl->addWidget(exc_card);
    left_scroll->setWidget(controls);

    // Right: Syntax-checked Live settings.ini Diff & Atomic Apply Card
    auto* right_card = new QFrame(splitter_);
    right_card->setObjectName("Card");
    auto* rl = new QVBoxLayout(right_card);
    rl->setContentsMargins(12, 10, 12, 10);
    rl->setSpacing(8);

    auto* rhdr = new QHBoxLayout();
    auto* rl_title = new QLabel("Live settings.ini Diff & Validation", right_card);
    rl_title->setObjectName("CardTitle");
    diff_status_pill_ = new QLabel("SYNCED", right_card);
    diff_status_pill_->setObjectName("PillOk");
    rhdr->addWidget(rl_title);
    rhdr->addStretch();
    rhdr->addWidget(diff_status_pill_);
    rl->addLayout(rhdr);

    toml_diff_view_ = new QPlainTextEdit(right_card);
    toml_diff_view_->setReadOnly(true);
    toml_diff_view_->setStyleSheet("QPlainTextEdit { font-family: 'JetBrains Mono', Consolas; font-size: 9pt; }");
    new TomlDiffHighlighter(toml_diff_view_->document());
    rl->addWidget(toml_diff_view_, 1);

    auto* btn_row = new QHBoxLayout();
    auto* btn_reload = new QPushButton("Reload from Disk", right_card);
    auto* btn_apply = new QPushButton("Apply Atomically to settings.ini", right_card);
    btn_apply->setObjectName("Accent");
    btn_row->addWidget(btn_reload);
    btn_row->addWidget(btn_apply, 1);
    rl->addLayout(btn_row);

    splitter_->addWidget(left_scroll);
    splitter_->addWidget(right_card);
    splitter_->setSizes({840, 500});
    root->addWidget(splitter_, 1);

    for (auto* cb : {text_role_, mm_role_, parser_role_, asr_role_, tts_role_, single_override_model_}) {
        connect(cb, &QComboBox::currentTextChanged, this, [this]() { if (!loading_) refresh_preview_and_diff(); });
    }
    connect(single_override_chk_, &QCheckBox::toggled, this, [this]() { if (!loading_) refresh_preview_and_diff(); });
    connect(submodels_tbl_, &QTableWidget::itemChanged, this, [this]() { if (!loading_) refresh_preview_and_diff(); });
    connect(effort_tbl_, &QTableWidget::itemChanged, this, [this]() { if (!loading_) refresh_preview_and_diff(); });
    connect(exceptions_tbl_, &QTableWidget::itemChanged, this, [this]() { if (!loading_) refresh_preview_and_diff(); });

    connect(btn_add_exc, &QPushButton::clicked, this, [this]() {
        int r = exceptions_tbl_->rowCount();
        exceptions_tbl_->insertRow(r);
        exceptions_tbl_->setItem(r, 0, new QTableWidgetItem("custom_rule_" + QString::number(r + 1)));
        exceptions_tbl_->setItem(r, 1, new QTableWidgetItem("agents.parser_pipeline"));
        exceptions_tbl_->setItem(r, 2, new QTableWidgetItem("staging"));
        exceptions_tbl_->setItem(r, 3, new QTableWidgetItem(""));
        exceptions_tbl_->setItem(r, 4, new QTableWidgetItem("web_parsing_api"));
        exceptions_tbl_->setItem(r, 5, new QTableWidgetItem("gemini_multimodal_screen"));
        refresh_preview_and_diff();
    });
    connect(btn_del_exc, &QPushButton::clicked, this, [this]() {
        int r = exceptions_tbl_->currentRow();
        if (r >= 0) {
            exceptions_tbl_->removeRow(r);
            refresh_preview_and_diff();
        }
    });
    connect(btn_reload, &QPushButton::clicked, this, [this]() { reload_from_config(); });
    connect(btn_apply, &QPushButton::clicked, this, [this]() { apply_atomic(); });

    reload_from_config();
}

void SettingsRoutingPanel::resizeEvent(QResizeEvent* ev) {
    QWidget::resizeEvent(ev);
    splitter_->setOrientation(ev->size().width() < 860 ? Qt::Vertical : Qt::Horizontal);
}

void SettingsRoutingPanel::reload_from_config() {
    loading_ = true;
    auto tbl = cfg_.snapshot();
    auto set_combo = [&](QComboBox* c, const char* key) {
        if (const auto* v = config::get_by_dotted_key(tbl, key); v && v->is_string()) {
            c->setCurrentText(QString::fromStdString(std::get<std::string>(v->data)));
        }
    };
    set_combo(text_role_, "routing.roles.text_reasoning");
    set_combo(mm_role_, "routing.roles.multimodal");
    set_combo(parser_role_, "routing.roles.parser_preprocessor");
    set_combo(asr_role_, "routing.roles.asr");
    set_combo(tts_role_, "routing.roles.tts");

    single_override_model_->clear();
    if (const auto* models = config::get_by_dotted_key(tbl, "models"); models && models->as_table()) {
        for (const auto& [mid, _] : *models->as_table()) {
            single_override_model_->addItem(QString::fromStdString(mid));
        }
    }
    if (const auto* v = config::get_by_dotted_key(tbl, "routing.single_model_override.enabled"); v && v->is_bool()) {
        single_override_chk_->setChecked(std::get<bool>(v->data));
    }
    if (const auto* v = config::get_by_dotted_key(tbl, "routing.single_model_override.model_id"); v && v->is_string()) {
        single_override_model_->setCurrentText(QString::fromStdString(std::get<std::string>(v->data)));
    }

    submodels_tbl_->setRowCount(0);
    for (const char* loc : {"api", "local"}) {
        std::string key = std::string("routing.sub_models.") + loc;
        if (const auto* sub = config::get_by_dotted_key(tbl, key); sub && sub->as_table()) {
            for (const auto& [slot, val] : *sub->as_table()) {
                int r = submodels_tbl_->rowCount();
                submodels_tbl_->insertRow(r);
                auto* loc_it = new QTableWidgetItem(loc);
                loc_it->setFlags(loc_it->flags() & ~Qt::ItemIsEditable);
                auto* slot_it = new QTableWidgetItem(QString::fromStdString(slot));
                slot_it->setFlags(slot_it->flags() & ~Qt::ItemIsEditable);
                submodels_tbl_->setItem(r, 0, loc_it);
                submodels_tbl_->setItem(r, 1, slot_it);
                submodels_tbl_->setItem(r, 2, new QTableWidgetItem(QString::fromStdString(val.to_display_string())));
            }
        }
    }

    effort_tbl_->setRowCount(0);
    for (const char* tier : {"low", "medium", "high"}) {
        std::string k = std::string("routing.effort.") + tier;
        if (const auto* sub = config::get_by_dotted_key(tbl, k); sub && sub->as_table()) {
            int r = effort_tbl_->rowCount();
            effort_tbl_->insertRow(r);
            auto* tier_it = new QTableWidgetItem(tier);
            tier_it->setFlags(tier_it->flags() & ~Qt::ItemIsEditable);
            effort_tbl_->setItem(r, 0, tier_it);
            const auto* am = config::get_by_dotted_key(tbl, k + ".api_model");
            const auto* lm = config::get_by_dotted_key(tbl, k + ".local_model");
            const auto* fc = config::get_by_dotted_key(tbl, k + ".fallback_chain");
            QStringList fb;
            if (fc && fc->as_array()) {
                for (const auto& el : *fc->as_array()) fb.append(QString::fromStdString(el.to_display_string()));
            }
            effort_tbl_->setItem(r, 1, new QTableWidgetItem(am ? QString::fromStdString(am->to_display_string()) : ""));
            effort_tbl_->setItem(r, 2, new QTableWidgetItem(lm ? QString::fromStdString(lm->to_display_string()) : ""));
            effort_tbl_->setItem(r, 3, new QTableWidgetItem(fb.join(", ")));
        }
    }

    exceptions_tbl_->setRowCount(0);
    if (const auto* ex = config::get_by_dotted_key(tbl, "routing.exceptions"); ex && ex->as_array()) {
        for (const auto& item : *ex->as_array()) {
            if (!item.as_table()) continue;
            const auto& m = *item.as_table();
            int r = exceptions_tbl_->rowCount();
            exceptions_tbl_->insertRow(r);
            auto get_s = [&](const char* f) {
                auto it = m.find(f);
                return it != m.end() ? QString::fromStdString(it->second.to_display_string()) : QString();
            };
            exceptions_tbl_->setItem(r, 0, new QTableWidgetItem(get_s("id")));
            exceptions_tbl_->setItem(r, 1, new QTableWidgetItem(get_s("module")));
            exceptions_tbl_->setItem(r, 2, new QTableWidgetItem(get_s("environment")));
            exceptions_tbl_->setItem(r, 3, new QTableWidgetItem(get_s("role")));
            exceptions_tbl_->setItem(r, 4, new QTableWidgetItem(get_s("search_backend")));
            exceptions_tbl_->setItem(r, 5, new QTableWidgetItem(get_s("model_override")));
        }
    }
    loading_ = false;
    refresh_preview_and_diff();
}

config::TomlTable SettingsRoutingPanel::build_updated_table() const {
    auto tbl = cfg_.snapshot();
    config::set_by_dotted_key(tbl, "routing.roles.text_reasoning", config::TomlValue(text_role_->currentText().toStdString()));
    config::set_by_dotted_key(tbl, "routing.roles.multimodal", config::TomlValue(mm_role_->currentText().toStdString()));
    config::set_by_dotted_key(tbl, "routing.roles.parser_preprocessor", config::TomlValue(parser_role_->currentText().toStdString()));
    config::set_by_dotted_key(tbl, "routing.roles.asr", config::TomlValue(asr_role_->currentText().toStdString()));
    config::set_by_dotted_key(tbl, "routing.roles.tts", config::TomlValue(tts_role_->currentText().toStdString()));
    config::set_by_dotted_key(tbl, "routing.single_model_override.enabled", config::TomlValue(single_override_chk_->isChecked()));
    config::set_by_dotted_key(tbl, "routing.single_model_override.model_id", config::TomlValue(single_override_model_->currentText().toStdString()));

    for (int r = 0; r < submodels_tbl_->rowCount(); ++r) {
        auto* loc = submodels_tbl_->item(r, 0);
        auto* slot = submodels_tbl_->item(r, 1);
        auto* mid = submodels_tbl_->item(r, 2);
        if (loc && slot && mid) {
            std::string key = "routing.sub_models." + loc->text().toStdString() + "." + slot->text().toStdString();
            config::set_by_dotted_key(tbl, key, config::TomlValue(mid->text().trimmed().toStdString()));
        }
    }

    for (int r = 0; r < effort_tbl_->rowCount(); ++r) {
        auto* tier = effort_tbl_->item(r, 0);
        auto* am = effort_tbl_->item(r, 1);
        auto* lm = effort_tbl_->item(r, 2);
        auto* fc = effort_tbl_->item(r, 3);
        if (!tier) continue;
        std::string pfx = "routing.effort." + tier->text().toStdString();
        if (am) config::set_by_dotted_key(tbl, pfx + ".api_model", config::TomlValue(am->text().trimmed().toStdString()));
        if (lm) config::set_by_dotted_key(tbl, pfx + ".local_model", config::TomlValue(lm->text().trimmed().toStdString()));
        if (fc) {
            config::TomlArray arr;
            for (const QString& part : fc->text().split(',', Qt::SkipEmptyParts)) {
                arr.emplace_back(part.trimmed().toStdString());
            }
            config::set_by_dotted_key(tbl, pfx + ".fallback_chain", config::TomlValue(std::move(arr)));
        }
    }

    config::TomlArray exc_arr;
    for (int r = 0; r < exceptions_tbl_->rowCount(); ++r) {
        config::TomlTable row_tbl;
        auto put = [&](int c, const char* k) {
            if (auto* it = exceptions_tbl_->item(r, c); it && !it->text().trimmed().isEmpty()) {
                row_tbl[k] = config::TomlValue(it->text().trimmed().toStdString());
            }
        };
        put(0, "id");
        put(1, "module");
        put(2, "environment");
        put(3, "role");
        put(4, "search_backend");
        put(5, "model_override");
        if (!row_tbl.empty()) exc_arr.emplace_back(std::move(row_tbl));
    }
    config::set_by_dotted_key(tbl, "routing.exceptions", config::TomlValue(std::move(exc_arr)));
    return tbl;
}

void SettingsRoutingPanel::set_demo_pending_change(bool enable) {
    if (enable) {
        parser_role_->setCurrentText(parser_role_->currentText() == "api" ? "local" : "api");
    } else {
        reload_from_config();
    }
}

void SettingsRoutingPanel::refresh_preview_and_diff() {
    auto cur_tbl = cfg_.snapshot();
    auto next_tbl = build_updated_table();
    std::map<QString, QString> a_map, b_map;
    flatten_toml(cur_tbl, "", a_map);
    flatten_toml(next_tbl, "", b_map);

    QStringList diff_lines;
    int changes = 0;
    for (const auto& [k, av] : a_map) {
        auto bit = b_map.find(k);
        if (bit == b_map.end()) {
            diff_lines << QString("- %1 = %2").arg(k, av);
            ++changes;
        } else if (bit->second != av) {
            diff_lines << QString("- %1 = %2").arg(k, av);
            diff_lines << QString("+ %1 = %2").arg(k, bit->second);
            ++changes;
        }
    }
    for (const auto& [k, bv] : b_map) {
        if (!a_map.count(k)) {
            diff_lines << QString("+ %1 = %2").arg(k, bv);
            ++changes;
        }
    }

    QString out;
    if (changes == 0) {
        diff_status_pill_->setText(QString("SYNCED · rev #%1").arg(cfg_.current_rev()));
        diff_status_pill_->setObjectName("PillOk");
        out = QString("# No pending changes · sha256=%1\n\n").arg(QString::fromStdString(cfg_.current_sha256()));
        if (const auto* r = config::get_by_dotted_key(next_tbl, "routing"); r && r->as_table()) {
            config::TomlTable subset;
            subset["routing"] = *r;
            out += QString::fromStdString(config::serialize_ini(subset));
        }
    } else {
        diff_status_pill_->setText(QString("%1 PENDING CHANGE(S)").arg(changes));
        diff_status_pill_->setObjectName("PillWarn");
        out = "--- settings.ini (active on disk)\n+++ settings.ini (pending atomic write)\n\n" + diff_lines.join('\n');
    }
    diff_status_pill_->style()->unpolish(diff_status_pill_);
    diff_status_pill_->style()->polish(diff_status_pill_);
    toml_diff_view_->setPlainText(out);
}

bool SettingsRoutingPanel::apply_atomic() {
    std::string err;
    if (!cfg_.save_atomic(build_updated_table(), err)) {
        QMessageBox::warning(this, "Validation Error", QString::fromStdString(err));
        return false;
    }
    refresh_preview_and_diff();
    emit config_applied(QString::fromStdString(cfg_.current_sha256()));
    return true;
}

} // namespace aidu::ui
