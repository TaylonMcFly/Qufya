#include "ui/panels/taskbar/ecosystem_section.hpp"
#include "core/os_abstraction/os_governor.hpp"
#include "core/telemetry/telemetry.hpp"

#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QVBoxLayout>

namespace aidu::ui {

EcosystemSection::EcosystemSection(config::ConfigSync& cfg, UiIpcClient& ipc, QWidget* parent)
    : QWidget(parent), cfg_(cfg), ipc_(ipc) {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(8);

    auto* top = new QHBoxLayout();
    top->setSpacing(6);
    f_all_ = new QPushButton("All", this);
    f_online_ = new QPushButton("Online", this);
    f_internal_ = new QPushButton("Internal", this);
    f_heavy_ = new QPushButton("System-Heavy", this);
    for (auto* b : {f_all_, f_online_, f_internal_, f_heavy_}) {
        b->setObjectName("SegBtn");
        b->setCheckable(true);
        top->addWidget(b);
    }
    f_all_->setChecked(true);
    top->addStretch();
    for (const char* op : {"Pause", "Resume", "Throttle", "Unload", "Kill"}) {
        auto* btn = new QPushButton(op, this);
        if (QString(op) == "Kill") btn->setObjectName("DangerBtn");
        connect(btn, &QPushButton::clicked, this, [this, op]() { act_on_selected(QString(op).toLower()); });
        top->addWidget(btn);
    }
    root->addLayout(top);

    table_ = new QTableWidget(0, 7, this);
    table_->setHorizontalHeaderLabels({"Group", "PID", "Process / Endpoint", "RAM (MB)", "VRAM (MB)", "Threshold", "State"});
    table_->setAlternatingRowColors(true);
    table_->verticalHeader()->setVisible(false);
    table_->horizontalHeader()->setHighlightSections(false);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setWordWrap(false);
    table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    table_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(5, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(6, QHeaderView::ResizeToContents);
    root->addWidget(table_, 1);

    connect(f_all_, &QPushButton::clicked, this, [this]() { set_filter("All"); });
    connect(f_online_, &QPushButton::clicked, this, [this]() { set_filter("Online"); });
    connect(f_internal_, &QPushButton::clicked, this, [this]() { set_filter("Internal"); });
    connect(f_heavy_, &QPushButton::clicked, this, [this]() { set_filter("System-Heavy"); });
    connect(&ipc_, &UiIpcClient::telemetry_received, this, [this](const QVector<EcosystemItem>& items) {
        cached_items_ = items;
        render_rows();
    });
}

void EcosystemSection::set_filter(const QString& group) {
    current_filter_ = group;
    f_all_->setChecked(group == "All");
    f_online_->setChecked(group == "Online");
    f_internal_->setChecked(group == "Internal");
    f_heavy_->setChecked(group == "System-Heavy");
    render_rows();
}

void EcosystemSection::refresh() {
    ipc_.fetch_telemetry();
    if (cached_items_.isEmpty()) {
        auto snap = cfg_.snapshot();
        uint64_t heavy_ram_mb = 2048;
        if (const auto* v = config::get_by_dotted_key(snap, "ui.taskbar.heavy_thresholds.ram_mb"); v && v->is_int()) {
            heavy_ram_mb = static_cast<uint64_t>(std::get<int64_t>(v->data));
        }
        QVector<EcosystemItem> local_items;
        for (const auto& p : telemetry::enumerate_processes(128)) {
            QString name = QString::fromStdString(p.name);
            QString low = name.toLower();
            bool is_eco = low.contains("aidu") || low.contains("python") || low.contains("llama") || low.contains("opencode");
            bool is_heavy = p.ram_mb >= heavy_ram_mb;
            if (!is_eco && !is_heavy) continue;
            EcosystemItem it;
            it.group = is_heavy ? "System-Heavy" : "Internal";
            it.pid = p.pid;
            it.name = name;
            it.ram_mb = p.ram_mb;
            it.state = "running";
            it.is_heavy = is_heavy;
            it.action_target = QString::number(p.pid);
            local_items.push_back(std::move(it));
        }
        cached_items_ = std::move(local_items);
        render_rows();
    }
}

void EcosystemSection::render_rows() {
    table_->setRowCount(0);
    for (const auto& it : cached_items_) {
        if (current_filter_ != "All" && it.group != current_filter_) continue;
        int r = table_->rowCount();
        table_->insertRow(r);
        auto make_it = [](const QString& s, Qt::Alignment align = Qt::AlignLeft | Qt::AlignVCenter) {
            auto* item = new QTableWidgetItem(s);
            item->setTextAlignment(align);
            item->setFlags(item->flags() & ~Qt::ItemIsEditable);
            return item;
        };
        auto* grp_it = make_it(it.group);
        if (it.group == "Online") grp_it->setForeground(QColor("#38BDF8"));
        else if (it.is_heavy) grp_it->setForeground(QColor("#F45B69"));
        else grp_it->setForeground(QColor("#34D399"));

        table_->setItem(r, 0, grp_it);
        table_->setItem(r, 1, make_it(QString::number(it.pid), Qt::AlignRight | Qt::AlignVCenter));
        table_->setItem(r, 2, make_it(it.name));
        table_->setItem(r, 3, make_it(QString::number(it.ram_mb), Qt::AlignRight | Qt::AlignVCenter));
        table_->setItem(r, 4, make_it(QString::number(it.vram_mb), Qt::AlignRight | Qt::AlignVCenter));
        auto* th_it = make_it(it.is_heavy ? "EXCEEDED" : "OK", Qt::AlignCenter);
        th_it->setForeground(it.is_heavy ? QColor("#F45B69") : QColor("#34D399"));
        table_->setItem(r, 5, th_it);
        table_->setItem(r, 6, make_it(it.state));
        table_->item(r, 0)->setData(Qt::UserRole, it.action_target);
    }
}

int EcosystemSection::row_count() const { return table_->rowCount(); }

void EcosystemSection::act_on_selected(const QString& op) {
    int r = table_->currentRow();
    if (r < 0) return;
    QString target = table_->item(r, 0)->data(Qt::UserRole).toString();
    QString name = table_->item(r, 2)->text();
    if (op == "unload" && name.startsWith("runner:")) {
        ipc_.unload_runner(target);
        refresh();
        return;
    }
    uint32_t pid = table_->item(r, 1)->text().toUInt();
    if (pid == 0) return;
    if (op == "pause") os::suspend_process(pid);
    else if (op == "resume") os::resume_process(pid);
    else if (op == "throttle") os::set_process_priority_low(pid, true);
    else if (op == "kill") os::kill_process(pid, 1);
    refresh();
}

} // namespace aidu::ui
