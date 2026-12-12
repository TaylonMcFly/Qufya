#include "ui/panels/taskbar/host_os_section.hpp"
#include "core/os_abstraction/os_governor.hpp"
#include "core/telemetry/telemetry.hpp"
#include "ui/theme/icon_library.hpp"

#include <QHBoxLayout>
#include <QHeaderView>
#include <QPushButton>
#include <QScrollBar>
#include <QSet>
#include <QVBoxLayout>
#include <algorithm>
#include <array>
#include <unordered_map>

namespace aidu::ui {

HostOsSection::HostOsSection(config::ConfigSync& cfg, QWidget* parent)
    : QWidget(parent) {
    QString wl_pref = "auto";
    const auto snapshot = cfg.snapshot();
    if (const auto* v = config::get_by_dotted_key(snapshot, "ui.taskbar.wayland_window_backend"); v && v->is_string()) {
        wl_pref = QString::fromStdString(std::get<std::string>(v->data));
    }
    backend_ = create_host_window_backend(wl_pref);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(8);

    auto* bar = new QHBoxLayout();
    bar->setSpacing(8);
    badge_ = new QLabel(backend_->capability_badge(), this);
    badge_->setObjectName("PillCyan");
    search_ = new QLineEdit(this);
    search_->setPlaceholderText("Filter host windows or processes…");
    search_->addAction(IconLibrary::icon("search", QColor("#909BB0"), 14), QLineEdit::LeadingPosition);

    auto* btn_focus = new QPushButton("Switch / Focus", this);
    auto* btn_prio = new QPushButton("Low Priority", this);
    auto* btn_kill = new QPushButton("Terminate", this);
    btn_kill->setObjectName("DangerBtn");
    btn_focus->setEnabled(backend_->supports_window_focus());
    bar->addWidget(badge_);
    bar->addWidget(search_, 1);
    bar->addWidget(btn_focus);
    bar->addWidget(btn_prio);
    bar->addWidget(btn_kill);
    root->addLayout(bar);

    table_ = new QTableWidget(0, 5, this);
    table_->setHorizontalHeaderLabels({"Handle", "PID", "App Group", "Title / Process", "RAM (MB)"});
    table_->setAlternatingRowColors(true);
    table_->verticalHeader()->setVisible(false);
    table_->horizontalHeader()->setHighlightSections(false);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setWordWrap(false);
    table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    table_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    root->addWidget(table_, 1);

    connect(search_, &QLineEdit::textChanged, this, [this]() { refresh(); });
    connect(btn_focus, &QPushButton::clicked, this, [this]() {
        int r = table_->currentRow();
        if (r < 0) return;
        uint64_t h = table_->item(r, 0)->text().toULongLong();
        if (h) backend_->activate_window(h);
    });
    connect(btn_prio, &QPushButton::clicked, this, [this]() {
        int r = table_->currentRow();
        if (r < 0) return;
        os::set_process_priority_low(table_->item(r, 1)->text().toUInt(), true);
    });
    connect(btn_kill, &QPushButton::clicked, this, [this]() {
        int r = table_->currentRow();
        if (r < 0) return;
        os::kill_process(table_->item(r, 1)->text().toUInt(), 1);
        refresh();
    });
}

void HostOsSection::refresh() {
    const QString q = search_ ? search_->text().trimmed().toLower() : QString();
    auto procs = telemetry::enumerate_processes(512);
    std::sort(procs.begin(), procs.end(), [](const auto& a, const auto& b) {
        return a.ram_mb > b.ram_mb;
    });
    std::unordered_map<uint32_t, uint64_t> ram_by_pid;
    for (const auto& p : procs) ram_by_pid[p.pid] = p.ram_mb;

    auto* selection = table_->selectionModel();
    const auto row_key = [this](int row) {
        const auto* item = table_->item(row, 0);
        return item ? item->data(Qt::UserRole).toString() : QString{};
    };
    const auto current_key = row_key(table_->currentRow());
    QSet<QString> selected_keys;
    for (const auto& index : selection->selectedRows())
        selected_keys.insert(row_key(index.row()));
    auto* scroll = table_->verticalScrollBar();
    const int scroll_position = scroll->value();

    QItemSelection restored_selection;
    QModelIndex restored_current;
    int row = 0;
    const auto write_row = [&](const std::array<QString, 5>& values) {
        if (row == table_->rowCount()) table_->insertRow(row);
        for (int column = 0; column < table_->columnCount(); ++column) {
            auto* item = table_->item(row, column);
            if (!item) {
                item = new QTableWidgetItem;
                const bool numeric = column == 0 || column == 1 || column == 4;
                item->setTextAlignment((numeric ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter);
                item->setFlags(item->flags() & ~Qt::ItemIsEditable);
                table_->setItem(row, column, item);
            }
            item->setText(values[column]);
        }
        const auto key = values[0] + '/' + values[1] + '/' + values[2];
        table_->item(row, 0)->setData(Qt::UserRole, key);
        const auto index = table_->model()->index(row, 0);
        if (key == current_key) restored_current = index;
        if (selected_keys.contains(key)) restored_selection.select(index, index);
        ++row;
    };

    for (const auto& w : backend_->list_windows()) {
        if (!q.isEmpty() && !w.app_name.toLower().contains(q) && !w.title.toLower().contains(q)) continue;
        const auto ram = ram_by_pid.find(w.pid);
        write_row({QString::number(w.handle), QString::number(w.pid), "[WIN] " + w.app_name, w.title,
                   ram != ram_by_pid.end() ? QString::number(ram->second) : QStringLiteral("-")});
    }

    const int max_procs = qMin(static_cast<int>(procs.size()), 40);
    for (int i = 0; i < max_procs; ++i) {
        const auto& p = procs[i];
        QString n = QString::fromStdString(p.name);
        if (!q.isEmpty() && !n.toLower().contains(q)) continue;
        write_row({QStringLiteral("0"), QString::number(p.pid), "[PROC] " + n, n, QString::number(p.ram_mb)});
    }
    table_->setRowCount(row);
    selection->select(restored_selection, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    selection->setCurrentIndex(restored_current, QItemSelectionModel::NoUpdate);
    scroll->setValue(scroll_position);
}

int HostOsSection::row_count() const { return table_->rowCount(); }
QString HostOsSection::backend_badge() const { return backend_->capability_badge(); }

} // namespace aidu::ui
