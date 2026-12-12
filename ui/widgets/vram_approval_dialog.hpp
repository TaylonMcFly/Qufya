#pragma once

#include <QDialog>
#include <QString>

namespace aidu::ui {

class VramApprovalDialog final : public QDialog {
    Q_OBJECT
public:
    enum Choice { DenyFallbackApi = 4, AllowOnce = 1, AllowSession = 2 };

    VramApprovalDialog(const QString& runner_id,
                       const QString& model_id,
                       quint64 requested_mb,
                       quint64 free_vram_mb,
                       QWidget* parent = nullptr);

    Choice choice() const noexcept { return choice_; }

private:
    Choice choice_ = DenyFallbackApi;
};

} // namespace aidu::ui
