#include "ui/panels/taskbar/taskbar_window.hpp"
#include "core/telemetry/telemetry.hpp"

#include <QFrame>
#include <QHBoxLayout>
#include <QVBoxLayout>

namespace aidu::ui {

TaskbarWindow::TaskbarWindow(config::ConfigSync& cfg, UiIpcClient& ipc, QWidget* parent)
    : QWidget(parent) {
    setWindowTitle("AiDualOS Taskbar & Process Governor");
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(16, 12, 16, 12);
    root->setSpacing(10);

    // Unified 2-row Telemetry & Section Switcher (never clips at 720px)
    auto* top = new QFrame(this);
    top->setObjectName("StatusStrip");
    auto* tv = new QVBoxLayout(top);
    tv->setContentsMargins(10, 8, 10, 8);
    tv->setSpacing(6);

    auto* row1 = new QHBoxLayout();
    row1->setSpacing(8);
    sec_a_btn_ = new QPushButton("Ecosystem (Sec A)", top);
    sec_b_btn_ = new QPushButton("Host OS (Sec B)", top);
    for (auto* b : {sec_a_btn_, sec_b_btn_}) {
        b->setObjectName("SegBtn");
        b->setCheckable(true);
        b->setMinimumWidth(148);
    }
    sec_a_btn_->setChecked(true);
    count_pill_ = new QLabel("Eco 0 · Host 0", top);
    count_pill_->setObjectName("PillMuted");
    row1->addWidget(sec_a_btn_);
    row1->addWidget(sec_b_btn_);
    row1->addStretch();
    row1->addWidget(count_pill_);
    tv->addLayout(row1);

    auto* row2 = new QHBoxLayout();
    row2->setSpacing(8);
    ram_pill_ = new QLabel("Host RAM: --", top);
    ram_pill_->setObjectName("PillCyan");
    vram_pill_ = new QLabel("AiDualOS VRAM: 0 MB", top);
    vram_pill_->setObjectName("PillOk");
    row2->addWidget(ram_pill_);
    row2->addWidget(vram_pill_);
    row2->addStretch();
    tv->addLayout(row2);
    root->addWidget(top);

    stack_ = new QStackedWidget(this);
    eco_ = new EcosystemSection(cfg, ipc, stack_);
    host_ = new HostOsSection(cfg, stack_);
    stack_->addWidget(eco_);
    stack_->addWidget(host_);
    root->addWidget(stack_, 1);

    connect(sec_a_btn_, &QPushButton::clicked, this, [this]() { show_section(0); });
    connect(sec_b_btn_, &QPushButton::clicked, this, [this]() { show_section(1); });

    timer_ = new QTimer(this);
    apply_settings(cfg.snapshot());
    connect(timer_, &QTimer::timeout, this, &TaskbarWindow::refresh);
}

void TaskbarWindow::apply_settings(const config::TomlTable& snapshot) {
    int poll_ms = 1200;
    if (const auto* v = config::get_by_dotted_key(snapshot, "ui.optimization.telemetry_poll_ms"); v && v->is_int()) {
        poll_ms = static_cast<int>(std::get<int64_t>(v->data));
    }
    if (timer_->interval() != poll_ms) timer_->setInterval(qBound(350, poll_ms, 10000));
}

void TaskbarWindow::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    refresh();
    timer_->start();
}

void TaskbarWindow::hideEvent(QHideEvent* event) {
    timer_->stop();
    QWidget::hideEvent(event);
}

void TaskbarWindow::refresh() {
    eco_->refresh();
    host_->refresh();
    update_telemetry_strip();
}

void TaskbarWindow::show_section(int idx) {
    stack_->setCurrentIndex(idx);
    sec_a_btn_->setChecked(idx == 0);
    sec_b_btn_->setChecked(idx == 1);
    update_telemetry_strip();
}

void TaskbarWindow::update_telemetry_strip() {
    auto mem = telemetry::query_system_memory();
    auto gpu = telemetry::query_gpu_readonly();
    ram_pill_->setText(QString("RAM %1 / %2 MB").arg(mem.used_ram_mb).arg(mem.total_ram_mb));
    if (gpu.available) {
        vram_pill_->setText(QString("Host GPU %1/%2 MB · AiDualOS 0 MB").arg(gpu.used_vram_mb).arg(gpu.total_vram_mb));
    } else {
        vram_pill_->setText("AiDualOS VRAM 0 MB");
    }
    count_pill_->setText(QString("Eco %1 · Host %2").arg(eco_->row_count()).arg(host_->row_count()));
}

} // namespace aidu::ui
