#include "ui/widgets/model_picker_popup.hpp"
#include "ui/theme/icon_library.hpp"

#include <QSet>
#include <QVBoxLayout>
#include <algorithm>

namespace aidu::ui {

ModelPickerPopup::ModelPickerPopup(QWidget* parent) : QFrame(parent) {
    setObjectName("PopupCard");
    setMinimumWidth(240);
    setMaximumWidth(360);
    setMaximumHeight(400);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(12, 12, 12, 12);
    layout->setSpacing(8);

    auto* title = new QLabel("Chat models", this);
    title->setObjectName("CardTitle");
    layout->addWidget(title);

    search_ = new QLineEdit(this);
    search_->setPlaceholderText("Search configured models…");
    search_->addAction(IconLibrary::icon("search", QColor("#909BB0"), 14), QLineEdit::LeadingPosition);
    layout->addWidget(search_);

    list_ = new QListWidget(this);
    list_->setObjectName("ChatModelChoices");
    list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list_->setTextElideMode(Qt::ElideRight);
    list_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    layout->addWidget(list_, 1);

    empty_ = new QLabel(this);
    empty_->setObjectName("Muted");
    empty_->setWordWrap(true);
    layout->addWidget(empty_);

    connect(search_, &QLineEdit::textChanged, this, &ModelPickerPopup::rebuild_list);
    connect(list_, &QListWidget::itemClicked, this, &ModelPickerPopup::select_item);
    connect(list_, &QListWidget::itemActivated, this, &ModelPickerPopup::select_item);
    connect(search_, &QLineEdit::returnPressed, this, [this] {
        select_item(list_->currentItem() ? list_->currentItem() : list_->item(0));
    });
}

void ModelPickerPopup::select_item(QListWidgetItem* item) {
    if (!item || !isVisible()) return;
    const auto id = item->data(Qt::UserRole).toString();
    if (item->data(Qt::UserRole + 1).toBool()) emit profile_selected(id);
    else emit model_selected(id);
}

void ModelPickerPopup::update_models(const config::TomlTable& settings, const QString& current_model,
                                     const QList<QPair<QString, QString>>& profile_models,
                                     const QString& current_profile, bool allow_api) {
    current_model_ = current_model;
    current_profile_ = current_profile;
    profile_models_ = profile_models;
    models_.clear();
    QSet<QString> seen;
    const auto* configured_models = config::get_by_dotted_key(settings, "models");
    if (allow_api && configured_models && configured_models->as_table()) {
        for (const auto& [id, slot] : *configured_models->as_table()) {
            const auto* definition = slot.as_table();
            if (!definition) continue;
            const auto* provider = config::get_by_dotted_key(*definition, "provider");
            const auto* locality = config::get_by_dotted_key(*definition, "locality");
            // The current project executor accepts Gemini API text prompts.
            if (!provider || !provider->is_string() || std::get<std::string>(provider->data) != "google_gemini") continue;
            if (locality && (!locality->is_string() || std::get<std::string>(locality->data) != "api")) continue;
            const auto* abilities = config::get_by_dotted_key(*definition, "capabilities");
            if (const auto* values = abilities ? abilities->as_array() : nullptr; values && !values->empty() &&
                std::none_of(values->cbegin(), values->cend(), [](const auto& value) {
                    if (!value.is_string()) return false;
                    const auto& ability = std::get<std::string>(value.data);
                    return ability == "text" || ability == "code" || ability == "reasoning";
                })) continue;
            const auto* name = config::get_by_dotted_key(*definition, "model_name");
            const auto model = QString::fromStdString(name && name->is_string() ? std::get<std::string>(name->data) : id).trimmed();
            if (model.isEmpty() || seen.contains(model.toCaseFolded())) continue;
            seen.insert(model.toCaseFolded());
            models_.append(model);
        }
    }
    rebuild_list();
}

void ModelPickerPopup::rebuild_list() {
    list_->clear();
    const QString filter = search_->text().trimmed();
    for (const auto& [id, name] : profile_models_) {
        const QString type = id.startsWith("api:") ? tr("API") :
                             id.startsWith("weights:") ? tr("Safetensors") : tr("GGUF");
        const auto title = tr("%1  ·  %2").arg(name, type);
        if (!title.contains(filter, Qt::CaseInsensitive)) continue;
        auto* entry = new QListWidgetItem(title, list_);
        entry->setData(Qt::UserRole, id);
        entry->setData(Qt::UserRole + 1, true);
        entry->setToolTip(title);
        if (id == current_profile_) list_->setCurrentItem(entry);
    }
    for (const auto& model : models_) {
        if (!model.contains(filter, Qt::CaseInsensitive)) continue;
        auto* entry = new QListWidgetItem(model, list_);
        entry->setData(Qt::UserRole, model);
        entry->setToolTip(model);
        if (current_profile_.isEmpty() && model == current_model_) list_->setCurrentItem(entry);
    }
    const bool found = list_->count() > 0;
    if (found) list_->setFixedHeight(qBound(34, list_->sizeHintForRow(0) * list_->count() + 2, 220));
    list_->setVisible(found);
    const bool configured = !models_.isEmpty() || !profile_models_.isEmpty();
    empty_->setText(configured ? tr("No matching models") : tr("No chat models configured"));
    empty_->setVisible(!found);
    search_->setVisible(configured);
}

int ModelPickerPopup::item_count() const { return list_->count(); }

} // namespace aidu::ui
