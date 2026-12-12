#include "ui/widgets/vram_approval_dialog.hpp"
#include "ui/theme/icon_library.hpp"

#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

namespace aidu::ui {

VramApprovalDialog::VramApprovalDialog(const QString& runner_id,
                                       const QString& model_id,
                                       quint64 requested_mb,
                                       quint64 free_vram_mb,
                                       QWidget* parent)
    : QDialog(parent) {
    setWindowTitle("VRAM Gate Policy · ask_before_load");
    setModal(true);
    setMinimumWidth(460);

    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(16, 16, 16, 16);
    outer->setSpacing(12);

    auto* card = new QFrame(this);
    card->setObjectName("ModalCard");
    auto* cl = new QVBoxLayout(card);
    cl->setContentsMargins(16, 16, 16, 16);
    cl->setSpacing(12);

    auto* hdr = new QHBoxLayout();
    auto* icon_lbl = new QLabel(card);
    icon_lbl->setPixmap(IconLibrary::pixmap("shield_vram", QColor("#E59A3C"), 22));
    icon_lbl->setStyleSheet("background: transparent;");
    auto* title = new QLabel("GPU VRAM Allocation Request", card);
    title->setObjectName("CardTitle");
    auto* policy_pill = new QLabel("ask_before_load", card);
    policy_pill->setObjectName("PillWarn");
    hdr->addWidget(icon_lbl);
    hdr->addWidget(title);
    hdr->addStretch();
    hdr->addWidget(policy_pill);
    cl->addLayout(hdr);

    auto* info = new QFrame(card);
    info->setObjectName("StatusStrip");
    auto* il = new QHBoxLayout(info);
    il->setContentsMargins(12, 8, 12, 8);
    il->setSpacing(12);
    auto* l_runner = new QLabel(QString("Runner: <b>%1</b>").arg(runner_id), info);
    auto* l_req = new QLabel(QString("Est. Need: <b>%1 MB</b>").arg(requested_mb), info);
    auto* l_free = new QLabel(QString("Free VRAM: <b>%1 MB</b>").arg(free_vram_mb), info);
    l_runner->setObjectName("MonoLabel");
    l_req->setObjectName("MonoLabel");
    l_free->setObjectName("MonoLabel");
    il->addWidget(l_runner);
    il->addWidget(l_req);
    il->addWidget(l_free);
    il->addStretch();
    cl->addWidget(info);

    auto* msg = new QLabel(
        QString("Model <b>%1</b> requires loading weights onto GPU memory.<br>"
                "To preserve <b>0 MB VRAM</b> until explicitly approved, deny and route to the configured API fallback.")
            .arg(model_id),
        card);
    msg->setWordWrap(true);
    msg->setObjectName("Muted");
    cl->addWidget(msg);

    auto* row = new QHBoxLayout();
    row->setSpacing(8);
    auto* btn_deny = new QPushButton("Deny -> Use API (0 MB VRAM)", card);
    btn_deny->setObjectName("Accent");
    auto* btn_once = new QPushButton("Allow Once", card);
    auto* btn_sess = new QPushButton("Allow Session", card);
    row->addWidget(btn_deny, 1);
    row->addWidget(btn_once);
    row->addWidget(btn_sess);
    cl->addLayout(row);
    outer->addWidget(card);

    connect(btn_deny, &QPushButton::clicked, this, [this]() { choice_ = DenyFallbackApi; accept(); });
    connect(btn_once, &QPushButton::clicked, this, [this]() { choice_ = AllowOnce; accept(); });
    connect(btn_sess, &QPushButton::clicked, this, [this]() { choice_ = AllowSession; accept(); });
}

} // namespace aidu::ui
