#include "ui/panels/gguf_panel.hpp"
#include "ui/widgets/preference_controls.hpp"


#include <QAction>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QColor>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QSet>
#include <QSpinBox>
#include <QTcpServer>
#include <QToolButton>
#include <QUuid>
#include <QVBoxLayout>
#include <algorithm>
#include <memory>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#endif

namespace aidu::ui {
namespace {

constexpr qsizetype max_log = 16 * 1024;
constexpr qsizetype max_response = 64 * 1024;
constexpr auto fast_arguments = "-fit off -fa on -ctk q8_0 -ctv q8_0 --cache-ram 2048 --no-warmup --parallel 1 "
                                "--jinja --reasoning-format deepseek --reasoning-budget 0 --temp 0.2 "
                                "--top-p 0.9 --top-k 40 --min-p 0.05 --presence-penalty 0.1";

std::string config_key() { return "ui.gguf." + config::ConfigSync::active_os_key(); }

QString string_value(const config::TomlTable& data, const char* key, const QString& fallback = {}) {
    const auto* value = config::get_by_dotted_key(data, key);
    return value && value->is_string() ? QString::fromStdString(std::get<std::string>(value->data)) : fallback;
}

int int_value(const config::TomlTable& data, const char* key, int fallback, int low, int high) {
    const auto* value = config::get_by_dotted_key(data, key);
    if (!value || !value->is_int()) return fallback;
    const auto number = std::get<int64_t>(value->data);
    return number >= low && number <= high ? static_cast<int>(number) : fallback;
}

QString endpoint(int port) { return QStringLiteral("http://127.0.0.1:%1").arg(port); }



QString completion_text(const QJsonObject& result) {
    const auto choices = result.value("choices").toArray();
    return choices.isEmpty() ? QString{} :
        choices.first().toObject().value("message").toObject().value("content").toString();
}

bool executable_file(const QString& path) {
    const QFileInfo file(path);
    return file.isFile() && file.isExecutable();
}

QString model_path(QString input) {
    input = input.trimmed();
    if (input.size() >= 2 && input.front() == input.back() &&
        (input.front() == QLatin1Char('"') || input.front() == QLatin1Char('\''))) {
        input = input.sliced(1, input.size() - 2);
    }
    return QDir::fromNativeSeparators(input);
}

QString suggested_projector(const QString& path) {
    if (path.isEmpty()) return {};
    const QFileInfo model(path);
    const auto directory = model.absoluteDir();
    const auto files = directory.entryInfoList({"*mmproj*.gguf"}, QDir::Files | QDir::Readable);
    if (files.size() == 1 && files.first().canonicalFilePath() != model.canonicalFilePath())
        return files.first().absoluteFilePath();
    return {};
}

QString gguf_file_error(const QString& path) {
    if (path.isEmpty()) return GgufPanel::tr("Choose a GGUF model file.");
    const QFileInfo info(path);
    if (!info.exists()) return GgufPanel::tr("Model file not found. Check the full path.");
    if (!info.isFile()) return GgufPanel::tr("Choose a GGUF file inside this folder.");
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return GgufPanel::tr("Could not read the model file: %1").arg(file.errorString());
    const auto header = file.read(4);
    if (file.error() != QFileDevice::NoError) return GgufPanel::tr("Could not read the model file: %1").arg(file.errorString());
    return header == QByteArrayLiteral("GGUF") ? QString{} : GgufPanel::tr("This file has no GGUF header.");
}

QString invalid_launch_option(const QStringList& arguments) {
    // The panel owns the executable, model, network binding and process lifetime.
    static const QSet<QString> switches{"--no-warmup", "--warmup", "--jinja", "--no-jinja", "--mlock", "--no-mmap"};
    static const QSet<QString> options{
        "-fit", "--fit", "-fa", "--flash-attn", "-ctk", "--cache-type-k", "-ctv", "--cache-type-v",
        "--cache-ram", "--parallel", "-np", "--reasoning", "--reasoning-format", "--reasoning-budget",
        "--temp", "--top-p", "--top-k", "--min-p", "--presence-penalty", "--frequency-penalty",
        "--repeat-penalty", "--seed", "-t", "--threads", "-tb", "--threads-batch", "-b", "--batch-size",
        "-ub", "--ubatch-size", "--lora", "--mmproj"
    };
    for (qsizetype i = 0; i < arguments.size(); ++i) {
        const auto& option = arguments[i];
        if (switches.contains(option)) continue;
        if (!options.contains(option) || i + 1 == arguments.size()) return option;
        const auto& value = arguments[++i];
        bool numeric = false;
        value.toDouble(&numeric);
        if (value.isEmpty() || (value.startsWith('-') && !numeric)) return option;
    }
    return {};
}

} // namespace

GgufPanel::GgufPanel(config::ConfigSync& cfg, QWidget* parent) : ChatProviderPanel(parent), cfg_(cfg) {
    setObjectName("GgufSettings");
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 10, 0, 0);
    layout->setSpacing(10);

    auto* engine = new QHBoxLayout;
    auto* engine_title = new QLabel(tr("llama-server"), this);
    server_label_ = new QLabel(this);
    server_label_->setTextFormat(Qt::PlainText);
    server_label_->setObjectName("GgufServerPath");
    server_label_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    browse_ = new QPushButton(tr("Browse…"), this);
    browse_->setObjectName("GgufChooseServer");
    browse_->setAccessibleName(tr("Choose llama-server executable"));
    engine->addWidget(engine_title);
    engine->addStretch(1);
    engine->addWidget(server_label_);
    engine->addWidget(browse_);
    layout->addLayout(engine);

    auto* models_header = new QHBoxLayout;
    models_header->addWidget(new QLabel(tr("Saved models"), this));
    models_header->addStretch(1);
    add_ = new QPushButton(QStringLiteral("+"), this);
    add_->setAccessibleName(tr("Add GGUF model"));
    add_->setToolTip(tr("Add GGUF model…"));
    add_->setObjectName("GgufAddModel");
    models_header->addWidget(add_);
    layout->addLayout(models_header);

    empty_label_ = new QLabel(tr("Add a local .gguf file to create a profile."), this);
    empty_label_->setObjectName("PreferenceComingSoon");
    empty_label_->setWordWrap(true);
    layout->addWidget(empty_label_);
    list_ = new QListWidget(this);
    list_->setObjectName("GgufProfiles");
    list_->setAccessibleName(tr("Saved GGUF models"));
    list_->setMaximumHeight(144);
    list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    layout->addWidget(list_);

    auto* controls = new QHBoxLayout;
    start_ = new QPushButton(tr("Start"), this);
    test_ = new QPushButton(tr("Test"), this);
    stop_ = new QPushButton(tr("Stop && unload"), this);
    start_->setObjectName("GgufStart");
    test_->setObjectName("GgufTest");
    stop_->setObjectName("GgufStop");
    controls->addWidget(start_);
    controls->addWidget(test_);
    controls->addWidget(stop_);
    controls->addStretch(1);
    auto* more = new QToolButton(this);
    more->setObjectName("GgufActions");
    more->setText(QStringLiteral("⋯"));
    more->setAccessibleName(tr("Model actions"));
    more->setPopupMode(QToolButton::InstantPopup);
    auto* menu = new QMenu(more);
    edit_ = menu->addAction(tr("Edit profile…"), this, [this] { edit_profile(false); });
    edit_->setObjectName("GgufEditProfile");
    remove_ = menu->addAction(tr("Remove profile"), this, &GgufPanel::remove_profile);
    remove_->setObjectName("GgufRemoveProfile");
    show_log_ = menu->addAction(tr("Server log…"), this, &GgufPanel::show_log);
    more->setMenu(menu);
    controls->addWidget(more);
    layout->addLayout(controls);
    status_ = new QLabel(this);
    status_->setObjectName("GgufStatus");
    status_->setTextFormat(Qt::PlainText);
    status_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    status_->setWordWrap(true);
    layout->addWidget(status_);

    network_ = new QNetworkAccessManager(this);
    network_->setProxy(QNetworkProxy::NoProxy);
    process_ = new QProcess(this);
    process_->setProcessChannelMode(QProcess::MergedChannels);
#ifdef _WIN32
    process_->setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* args) {
        args->flags |= CREATE_NO_WINDOW;
    });
#endif
    health_timer_.setInterval(800);
    stop_timer_.setSingleShot(true);
    stop_timer_.setInterval(1400);
    connect(&health_timer_, &QTimer::timeout, this, &GgufPanel::poll_health);
    connect(&stop_timer_, &QTimer::timeout, this, [this] {
        if (state_ == State::Stopping) process_->kill();
    });
    connect(process_, &QProcess::readyReadStandardOutput, this, &GgufPanel::drain_log);
    connect(process_, &QProcess::started, this, [this] {
        if (state_ == State::Stopping) process_->terminate();
        else {
            health_timer_.start();
            poll_health();
        }
    });
    connect(process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            finished(state_ == State::Stopping ? stop_outcome_ : tr("Could not start llama-server: %1").arg(process_->errorString()));
        }
    });
    connect(process_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus) {
        finished(state_ == State::Stopping ? stop_outcome_ : tr("llama-server exited (code %1). See Server log.").arg(code));
    });
    connect(browse_, &QPushButton::clicked, this, &GgufPanel::choose_server);
    connect(add_, &QPushButton::clicked, this, [this] { edit_profile(true); });
    connect(list_, &QListWidget::currentRowChanged, this, &GgufPanel::update_actions);
    connect(start_, &QPushButton::clicked, this, &GgufPanel::start);
    connect(test_, &QPushButton::clicked, this, &GgufPanel::test);
    connect(stop_, &QPushButton::clicked, this, [this] { stop(tr("Stopped. Model unloaded.")); });
    reload_from_config();
}

GgufPanel::~GgufPanel() {
    abort_request();
    process_->disconnect(this);
    if (process_->state() != QProcess::NotRunning) {
        process_->kill();
        process_->waitForFinished(1500);
    }
}

void GgufPanel::reload_from_config() {
    const auto selected = list_->currentItem() ? list_->currentItem()->data(Qt::UserRole).toString() : QString{};
    const auto snapshot = cfg_.snapshot();
    const auto* entry = config::get_by_dotted_key(snapshot, config_key());
    const auto* table = entry ? entry->as_table() : nullptr;
    server_ = table ? string_value(*table, "server") : QString{};
    profiles_.clear();
    QSet<QString> ids;
    const auto* records = table ? config::get_by_dotted_key(*table, "profiles") : nullptr;
    if (records && records->is_array()) {
        for (const auto& value : *records->as_array()) {
            const auto* item = value.as_table();
            if (!item) continue;
            Profile profile;
            profile.id = string_value(*item, "id");
            profile.name = string_value(*item, "name");
            profile.model = string_value(*item, "model");
            if (profile.id.isEmpty() || profile.name.isEmpty() || profile.model.isEmpty() || ids.contains(profile.id)) continue;
            ids.insert(profile.id);
            profile.projector = string_value(*item, "projector");
            profile.tested = QJsonDocument::fromJson(string_value(*item, "tested_capabilities").toUtf8()).object();
            profile.advanced = string_value(*item, "advanced", profile.advanced);
            profile.port = int_value(*item, "port", profile.port, 1, 65535);
            profile.context = int_value(*item, "context", profile.context, 128, 1048576);
            profile.gpu_layers = int_value(*item, "gpu_layers", profile.gpu_layers, 0, 999);
            profiles_.append(profile);
        }
    }
    refresh_profiles(selected);
}

bool GgufPanel::save_profiles(const QString& server, const QList<Profile>& profiles) {
    auto snapshot = cfg_.snapshot();
    const auto key = config_key();
    const auto* previous = config::get_by_dotted_key(snapshot, key + ".profiles");
    config::TomlArray records;
    for (const auto& profile : profiles) {
        config::TomlTable entry;
        if (previous && previous->is_array()) {
            for (const auto& value : *previous->as_array()) {
                const auto* item = value.as_table();
                if (item && string_value(*item, "id") == profile.id) { entry = *item; break; }
            }
        }
        config::TomlTable fields{
            {"id", config::TomlValue(profile.id.toStdString())}, {"name", config::TomlValue(profile.name.toStdString())},
            {"model", config::TomlValue(profile.model.toStdString())}, {"advanced", config::TomlValue(profile.advanced.toStdString())},
            {"projector", config::TomlValue(profile.projector.toStdString())},
            {"tested_capabilities", config::TomlValue(QJsonDocument(profile.tested).toJson(QJsonDocument::Compact).toStdString())},
            {"port", config::TomlValue(static_cast<int64_t>(profile.port))},
            {"context", config::TomlValue(static_cast<int64_t>(profile.context))},
            {"gpu_layers", config::TomlValue(static_cast<int64_t>(profile.gpu_layers))}
        };
        if (!profile.context) {
            fields.erase("context");
            entry.erase("context");
        }
        for (auto& [name, value] : fields) entry.insert_or_assign(name, std::move(value));
        records.emplace_back(std::move(entry));
    }
    config::set_by_dotted_key(snapshot, key + ".server", config::TomlValue(server.toStdString()));
    config::set_by_dotted_key(snapshot, key + ".profiles", config::TomlValue(std::move(records)));
    std::string error;
    if (!cfg_.save_atomic(snapshot, error)) {
        status_->setText(tr("Could not save GGUF settings: %1").arg(QString::fromStdString(error)));
        return false;
    }
    return true;
}

void GgufPanel::refresh_profiles(const QString& selected_id) {
    list_->clear();
    int selected = 0;
    for (const auto& profile : profiles_) {
        auto* item = new QListWidgetItem(profile.name, list_);
        item->setData(Qt::UserRole, profile.id);
        item->setToolTip(QDir::toNativeSeparators(profile.model));
        if (profile.id == selected_id) selected = list_->count() - 1;
    }
    list_->setVisible(!profiles_.isEmpty());
    empty_label_->setVisible(profiles_.isEmpty());
    if (!profiles_.isEmpty()) {
        list_->setCurrentRow(selected);
        const int visible_rows = qMin(4, list_->count());
        const int row_height = qMax(28, list_->sizeHintForRow(0));
        list_->setFixedHeight(qMin(144, visible_rows * row_height + 4));
    }
    server_label_->setText(server_.isEmpty() ? tr("Executable required for Start") : QFileInfo(server_).fileName());
    server_label_->setToolTip(server_.isEmpty() ? tr("Choose the local llama-server executable.") : QDir::toNativeSeparators(server_));
    update_actions();
    emit chat_models_changed();
}

void GgufPanel::update_actions() {
    const bool idle = state_ == State::Stopped;
    const bool selected = list_->currentRow() >= 0;
    list_->setEnabled(idle);
    browse_->setEnabled(idle);
    add_->setEnabled(idle);
    edit_->setEnabled(idle && selected);
    remove_->setEnabled(idle && selected);
    start_->setEnabled(idle && selected);
    test_->setEnabled(state_ == State::Ready && !request_);
    stop_->setEnabled(state_ == State::Ready || state_ == State::Starting);
    start_->setToolTip(!selected ? tr("Add or select a GGUF model first.")
                                : tr("Start the selected model using llama-server."));
    test_->setToolTip(tr("Tests the running model. A configured projector is checked with sample images."));
    stop_->setToolTip(tr("Stops the llama-server process started here and unloads its model."));
    show_log_->setEnabled(!log_.isEmpty());
}

void GgufPanel::choose_server() {
    const auto path = QFileDialog::getOpenFileName(this, tr("Choose llama-server"), QDir::toNativeSeparators(server_));
    if (path.isEmpty()) return;
    if (!executable_file(path)) {
        status_->setText(tr("Choose an executable llama-server file."));
        return;
    }
    const auto selected = list_->currentItem() ? list_->currentItem()->data(Qt::UserRole).toString() : QString{};
    if (save_profiles(path, profiles_)) {
        server_ = path;
        status_->clear();
        refresh_profiles(selected);
    }
}

void GgufPanel::edit_profile(bool adding) {
    const int index = list_->currentRow();
    if (!adding && index < 0) return;
    Profile draft = adding ? Profile{} : profiles_.at(index);
    QDialog dialog(this);
    dialog.setWindowTitle(adding ? tr("Add GGUF model") : tr("Edit GGUF profile"));
    dialog.setObjectName("GgufProfileDialog");
    auto* form = new QFormLayout(&dialog);
    auto* name = new QLineEdit(draft.name, &dialog);
    name->setObjectName("GgufProfileName");
    name->setPlaceholderText(tr("Use the filename"));
    auto* path = new QLineEdit(QDir::toNativeSeparators(draft.model), &dialog);
    path->setObjectName("GgufModelFile");
    auto* choose = new QPushButton(tr("Browse…"), &dialog);
    auto* file_row = new QHBoxLayout;
    file_row->addWidget(path, 1);
    file_row->addWidget(choose);
    connect(choose, &QPushButton::clicked, &dialog, [&] {
        const auto file = QFileDialog::getOpenFileName(&dialog, tr("Choose GGUF model"), model_path(path->text()), tr("GGUF models (*.gguf)"));
        if (!file.isEmpty()) path->setText(QDir::toNativeSeparators(file));
    });
    form->addRow(tr("Name / API alias"), name);
    auto* file_label = new QLabel(tr("Model file"), &dialog);
    file_label->setBuddy(path);
    form->addRow(file_label, file_row);
    auto* projector = new QLineEdit(QDir::toNativeSeparators(draft.projector), &dialog);
    projector->setObjectName("GgufProjectorFile");
    projector->setPlaceholderText(tr("Optional"));
    auto* projector_browse = new QPushButton(tr("Browse…"), &dialog);
    auto* projector_candidate = new QPushButton(tr("Use nearby projector"), &dialog);
    auto* projector_row = new QHBoxLayout;
    projector_row->addWidget(projector, 1);
    projector_row->addWidget(projector_browse);
    form->addRow(tr("Vision projector"), projector_row);
    form->addRow(projector_candidate);
    if (draft.projector.isEmpty() && !projector_path(draft).isEmpty())
        projector->setPlaceholderText(tr("Set in additional arguments"));
    const auto update_candidate = [=] {
        const auto candidate = suggested_projector(model_path(path->text()));
        projector_candidate->setVisible(!candidate.isEmpty());
        projector_candidate->setToolTip(QDir::toNativeSeparators(candidate));
    };
    connect(path, &QLineEdit::textChanged, &dialog, update_candidate);
    connect(projector_candidate, &QPushButton::clicked, projector, [=] {
        projector->setText(QDir::toNativeSeparators(suggested_projector(model_path(path->text()))));
    });
    connect(projector_browse, &QPushButton::clicked, &dialog, [&] {
        const auto selected = model_path(projector->text());
        const auto initial = selected.isEmpty() ? QFileInfo(model_path(path->text())).absolutePath() : selected;
        const auto file = QFileDialog::getOpenFileName(&dialog, tr("Choose vision projector"), initial, tr("GGUF files (*.gguf)"));
        if (!file.isEmpty()) projector->setText(QDir::toNativeSeparators(file));
    });
    update_candidate();
    const auto spin = [&](const QString& label, const char* object, int low, int high, int value) {
        auto* control = new PreferenceSpin(&dialog);
        control->setObjectName(object);
        control->setRange(low, high);
        control->setValue(value);
        form->addRow(label, control);
        return control;
    };
    auto* context = new ContextEdit(draft.context, 128, 1048576, &dialog);
    context->setObjectName("GgufContext");
    form->addRow(tr("Context tokens"), context);
    auto* gpu = spin(tr("GPU layers"), "GgufGpuLayers", 0, 999, draft.gpu_layers);
    gpu->setSpecialValueText(tr("CPU only"));
    auto* port = spin(tr("API port"), "GgufPort", 1, 65535, draft.port);

    auto* advanced_toggle = new QPushButton(tr("Advanced…"), &dialog);
    advanced_toggle->setCheckable(true);
    form->addRow(advanced_toggle);
    auto* extra = new QWidget(&dialog);
    auto* extra_layout = new QVBoxLayout(extra);
    extra_layout->setContentsMargins(0, 0, 0, 0);
    auto* arguments = new QPlainTextEdit(draft.advanced, extra);
    arguments->setObjectName("GgufArguments");
    arguments->setAccessibleName(tr("Additional llama-server arguments"));
    arguments->setMaximumHeight(78);
    auto* fast = new QPushButton(tr("Use fast / no-think options"), extra);
    extra_layout->addWidget(arguments);
    extra_layout->addWidget(fast, 0, Qt::AlignLeft);
    form->addRow(extra);
    extra->hide();
    connect(advanced_toggle, &QPushButton::toggled, extra, &QWidget::setVisible);
    connect(fast, &QPushButton::clicked, arguments, [arguments] { arguments->setPlainText(QString::fromLatin1(fast_arguments)); });

    auto* error = new QLabel(&dialog);
    error->setTextFormat(Qt::PlainText);
    error->setWordWrap(true);
    error->hide();
    form->addRow(error);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        const auto model = model_path(path->text());
        auto alias = name->text().trimmed();
        if (alias.isEmpty()) alias = QFileInfo(model).completeBaseName();
        const auto advanced = arguments->toPlainText().trimmed();
        const auto options = QProcess::splitCommand(advanced);
        const auto invalid = invalid_launch_option(options);
        const auto mmproj = model_path(projector->text());
        auto problem = gguf_file_error(model);
        if (problem.isEmpty()) {
            if (!context->valid()) problem = context->toolTip();
            else if (alias.isEmpty() || alias.contains(',')) problem = tr("Enter one API alias without commas.");
            else if (!invalid.isEmpty()) problem = tr("Unsupported option or missing value: %1").arg(invalid);
            else if (!mmproj.isEmpty() && options.contains("--mmproj"))
                problem = tr("Choose the projector in the Vision projector field or in additional arguments.");
            else if (!mmproj.isEmpty()) problem = gguf_file_error(mmproj);
        }
        if (!problem.isEmpty()) {
            error->setText(problem);
            error->show();
            return;
        }
        if (adding) draft.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        draft.name = alias;
        draft.model = QFileInfo(model).absoluteFilePath();
        draft.projector = mmproj.isEmpty() ? QString{} : QFileInfo(mmproj).absoluteFilePath();
        draft.advanced = advanced;
        draft.context = context->value();
        draft.gpu_layers = gpu->value();
        draft.port = port->value();
        dialog.accept();
    });
    dialog.resize(510, dialog.sizeHint().height());
    if (dialog.exec() != QDialog::Accepted) return;
    auto profiles = profiles_;
    if (adding) profiles.append(draft);
    else {
        const auto found = std::find_if(profiles.begin(), profiles.end(), [&draft](const Profile& item) { return item.id == draft.id; });
        if (found == profiles.end()) {
            status_->setText(tr("This profile was removed while editing."));
            return;
        }
        *found = draft;
    }
    if (save_profiles(server_, profiles)) {
        profiles_ = std::move(profiles);
        status_->clear();
        refresh_profiles(draft.id);
    }
}

void GgufPanel::remove_profile() {
    const int index = list_->currentRow();
    if (index < 0) return;
    auto profiles = profiles_;
    profiles.removeAt(index);
    if (save_profiles(server_, profiles)) {
        profiles_ = std::move(profiles);
        status_->setText(tr("Profile removed. GGUF file kept."));
        refresh_profiles({});
    }
}

void GgufPanel::start() {
    if (state_ != State::Stopped || list_->currentRow() < 0) return;
    const auto profile = profiles_.at(list_->currentRow());
    const auto advanced = QProcess::splitCommand(profile.advanced);
    const auto invalid = invalid_launch_option(advanced);
    const auto model = model_path(profile.model);
    const auto projector = projector_path(profile);
    auto file_error = gguf_file_error(model);
    if (file_error.isEmpty() && !projector.isEmpty()) file_error = gguf_file_error(projector);
    if (!file_error.isEmpty()) {
        status_->setText(file_error);
        return;
    }
    if (!invalid.isEmpty() || profile.name.contains(',') ||
        (!profile.projector.isEmpty() && advanced.contains("--mmproj"))) {
        status_->setText(tr("Check the API alias and additional arguments in this profile."));
        return;
    }
    QTcpServer port_check;
    if (!port_check.listen(QHostAddress::LocalHost, static_cast<quint16>(profile.port))) {
        status_->setText(tr("Port %1 is unavailable. Set a different port in this profile.").arg(profile.port));
        return;
    }
    port_check.close();

    if (!executable_file(server_)) {
        choose_server();
        if (state_ != State::Stopped || !executable_file(server_) || !list_->currentItem() ||
            list_->currentItem()->data(Qt::UserRole).toString() != profile.id) return;
    }
    const QFileInfo executable(server_);
    QStringList arguments{"-m", QFileInfo(model).absoluteFilePath(), "--alias", profile.name, "--host", "127.0.0.1",
                          "--port", QString::number(profile.port), "--no-webui",
                          "-ngl", QString::number(profile.gpu_layers)};
    if (profile.context > 0) arguments << "-c" << QString::number(profile.context);
    if (profile.gpu_layers == 0) {
        arguments << "--device" << "none";
        if (!projector.isEmpty()) arguments << "--no-mmproj-offload";
    }
    if (!profile.projector.isEmpty()) arguments << "--mmproj" << QFileInfo(projector).absoluteFilePath();
    arguments.append(advanced);
    auto environment = QProcessEnvironment::systemEnvironment();
    for (const auto& key : environment.keys()) {
        if (key.startsWith("LLAMA_ARG_", Qt::CaseInsensitive) || key.compare("LLAMA_API_KEY", Qt::CaseInsensitive) == 0)
            environment.remove(key);
    }
    process_->setProcessEnvironment(environment);
    process_->setWorkingDirectory(executable.absolutePath());
    running_ = profile;
    running_signature_ = profile_signature(profile);
    log_.clear();
    state_ = State::Starting;
    startup_.start();
    status_->setText(tr("Loading %1…").arg(profile.name));
    update_actions();
    emit chat_models_changed();
    process_->start(executable.absoluteFilePath(), arguments);
}

void GgufPanel::poll_health() {
    if (state_ != State::Starting || request_) return;
    if (startup_.elapsed() > 180000) {
        stop(tr("Model startup timed out. See Server log."));
        return;
    }
    request_json("/health", {}, 1800, [this](const QJsonObject& health, const QString& error) {
        if (state_ != State::Starting || !error.isEmpty() || health.value("status") != "ok") return;
        request_json("/v1/models", {}, 1800, [this](const QJsonObject& catalog, const QString& catalog_error) {
            if (state_ != State::Starting || !catalog_error.isEmpty()) return;
            const auto models = catalog.value("data").toArray();
            for (const auto& model : models) {
                if (model.toObject().value("id").toString() != running_.name) continue;
                health_timer_.stop();
                metadata_ = model.toObject().value("meta").toObject();
                request_json("/props", {}, 3000, [this](const QJsonObject& props, const QString&) {
                    if (state_ != State::Starting) return;
                    const auto context = props.value("default_generation_settings").toObject().value("n_ctx").toInt();
                    if (context > 0) metadata_.insert("n_ctx", context);
                    for (const auto key : {"build_info", "total_slots", "chat_template", "modalities", "chat_template_caps"})
                        if (props.contains(key)) metadata_.insert(key, props.value(key));
                    state_ = State::Ready;
                    status_->setText(tr("%1 ready · %2/v1").arg(running_.name, endpoint(running_.port)));
                    update_actions();
                    emit chat_models_changed();
                });
                return;
            }
            stop(tr("The server returned a different API alias. See Server log."));
        });
    });
}

QList<QPair<QString, QString>> GgufPanel::chat_models() const {
    QList<QPair<QString, QString>> models;
    models.reserve(profiles_.size());
    for (const auto& profile : profiles_) models.emplaceBack(profile.id, profile.name);
    return models;
}

QString GgufPanel::chat_blocker(const QString& profile_id) const {
    const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(), [&profile_id](const Profile& item) {
        return item.id == profile_id;
    });
    if (profile == profiles_.cend()) return tr("This GGUF profile no longer exists.");
    if (state_ == State::Stopping) return tr("llama-server is unloading its model.");
    if (state_ == State::Starting && running_.id == profile_id) return tr("%1 is loading…").arg(running_.name);
    if (state_ != State::Ready || running_.id != profile_id) {
        if (state_ != State::Stopped)
            return tr("Stop %1 and start %2 in Settings → Models → GGUF.").arg(running_.name, profile->name);
        return tr("Start %1 in Settings → Models → GGUF.").arg(profile->name);
    }
    if (request_) return tr("%1 is handling another request.").arg(running_.name);
    return {};
}

int GgufPanel::chat_context(const QString& profile_id) const {
    if (state_ != State::Ready || running_.id != profile_id) return 0;
    return metadata_.value("n_ctx").toInt(running_.context > 0 ? running_.context : -1);
}

QString GgufPanel::projector_path(const Profile& profile) const {
    if (!profile.projector.isEmpty()) return model_path(profile.projector);
    const auto options = QProcess::splitCommand(profile.advanced);
    const auto index = options.lastIndexOf("--mmproj");
    if (index < 0 || index + 1 >= options.size()) return {};
    return QFileInfo(QFileInfo(server_).absoluteDir(), options.at(index + 1)).absoluteFilePath();
}

QString GgufPanel::profile_signature(const Profile& profile) const {
    QJsonArray adapters;
    const auto options = QProcess::splitCommand(profile.advanced);
    for (qsizetype i = 0; i + 1 < options.size(); ++i) {
        if (options.at(i) == "--lora")
            adapters.append(file_stamp(QFileInfo(QFileInfo(server_).absoluteDir(), options.at(++i)).absoluteFilePath()));
    }
    QJsonArray shards;
    const QFileInfo model(profile.model);
    const auto split = QRegularExpression(QStringLiteral("^(.*)-[0-9]{5}-of-([0-9]{5})\\.gguf$")).match(model.fileName());
    if (split.hasMatch()) {
        const auto filter = split.captured(1) + "-?????-of-" + split.captured(2) + ".gguf";
        for (const auto& shard : model.absoluteDir().entryInfoList({filter}, QDir::Files))
            shards.append(file_stamp(shard.absoluteFilePath()));
    }
    return capability_signature({{"probe", 1}, {"model", file_stamp(profile.model)}, {"shards", shards},
                                 {"projector", file_stamp(projector_path(profile))}, {"adapters", adapters},
                                 {"server", file_stamp(server_)}, {"advanced", profile.advanced},
                                 {"name", profile.name}, {"context", profile.context}, {"port", profile.port},
                                 {"gpu_layers", profile.gpu_layers}});
}

QJsonObject GgufPanel::capabilities(const QString& id) const {
    auto result = ChatProviderPanel::capabilities(id);
    const auto it = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const Profile& p) { return p.id == id; });
    const auto projector = it == profiles_.cend() ? QString{} : projector_path(*it);
    if (it == profiles_.cend() || !executable_file(server_) || !QFileInfo(it->model).isFile() ||
        (!projector.isEmpty() && !QFileInfo(projector).isFile())) {
        for (auto value = result.begin(); value != result.end(); ++value) value.value() = "unavailable";
        return result;
    }
    for (const auto* key : {"audio", "tools", "embeddings", "reranking"}) result.insert(key, "unsupported");
    const auto modalities = metadata_.value("modalities").toObject();
    if (projector.isEmpty() || (state_ == State::Ready && running_.id == id && modalities.value("vision") == false))
        result.insert("vision", "unsupported");
    const auto signature = profile_signature(*it);
    if (state_ == State::Ready && running_.id == id && signature != running_signature_) return result;
    return validated_capabilities(result, it->tested, signature);
}

QJsonObject GgufPanel::model_info(const QString& profile_id) const {
    for (const auto& profile : profiles_) {
        if (profile.id != profile_id) continue;
        const bool live = chat_context(profile_id) != 0;
        const auto& selected = live ? running_ : profile;
        auto info = live ? metadata_ : QJsonObject{};
        info.insert("name", selected.name);
        info.insert("path", QDir::toNativeSeparators(selected.model));
        const auto projector = projector_path(selected);
        if (!projector.isEmpty()) info.insert("projector", QDir::toNativeSeparators(projector));
        const QFileInfo file(selected.model);
        if (file.isFile()) info.insert("file_size", file.size());
        info.insert("configured_context", selected.context);
        return info;
    }
    return {};
}

void GgufPanel::cancel_count() {
    auto* previous = count_request_.data();
    count_request_.clear();
    if (previous) previous->abort();
}

void GgufPanel::count_tokens(const QJsonArray& messages, CountResult done) {
    cancel_count();
    if (state_ != State::Ready) { done(-1); return; }
    if (has_content_part(messages, "image_url")) {
        if (request_ || capabilities(running_.id).value("vision") != "supported") { done(-1); return; }
        // llama.cpp builds before multimodal token counting need to prefill the
        // actual prompt to obtain a count that includes image embeddings.
        const QJsonObject body{{"model", running_.name}, {"messages", messages}, {"max_tokens", 1},
                               {"stream", false}, {"cache_prompt", true}};
        request_json("/v1/chat/completions", body, 90000, [done](const QJsonObject& result, const QString& error) {
            const auto detail = result.value("error").toObject();
            if (detail.value("type") == "exceed_context_size_error") done(detail.value("n_prompt_tokens").toInt(-1));
            else done(error.isEmpty() ? result.value("usage").toObject().value("prompt_tokens").toInt(-1) : -1);
        }, true);
        return;
    }
    request_json("/apply-template", {{"messages", messages}}, 3500,
                 [this, done](const QJsonObject& result, const QString& error) {
        const auto prompt = result.value("prompt").toString();
        if (!error.isEmpty() || prompt.isEmpty()) { done(-1); return; }
        request_json("/tokenize", {{"content", prompt}, {"parse_special", true}, {"add_special", true}}, 3500,
                     [done](const QJsonObject& token_result, const QString&) {
            const auto tokens = token_result.value("tokens").toArray();
            done(tokens.isEmpty() ? -1 : static_cast<int>(tokens.size()));
        }, true);
    }, true);
}

void GgufPanel::send_chat(const QString& profile_id, const QJsonArray& messages, int prompt_tokens,
                          ChatDelta delta, ChatCompletion done) {
    const auto blocker = chat_blocker(profile_id);
    if (!blocker.isEmpty()) { done({}, blocker); return; }
    const int context = chat_context(profile_id);
    if (has_content_part(messages, "input_media") || has_content_part(messages, "input_audio") ||
        (has_content_part(messages, "image_url") && capabilities(profile_id).value("vision") != "supported")) {
        done({}, tr("Image input requires a projector and a successful Test. Audio input is unavailable."));
        return;
    }
    if (messages.isEmpty() || messages.size() > 65 || prompt_tokens < 0 || (context > 0 && prompt_tokens >= context)) {
        done({}, tr("The request exceeds the local model's input limit."));
        return;
    }
    cancel_count();
    chat_completion_ = std::move(done);
    QJsonObject body{{"model", running_.name}, {"messages", messages}, {"stream", true},
                           {"stream_options", QJsonObject{{"include_usage", true}}},
                           {"max_tokens", qMin(context - prompt_tokens, 8192)}};
    if (context <= 0) body.remove("max_tokens");
    QNetworkRequest request(QUrl(endpoint(running_.port) + "/v1/chat/completions"));
    post_chat(network_, request, body, context, std::move(delta),
              [this](const QJsonObject& metrics, const QString& error) {
        complete_chat(metrics, error);
        update_actions();
        emit chat_models_changed();
    });
    update_actions();
    emit chat_models_changed();
}

bool GgufPanel::cancel_chat() {
    if (!chat_completion_) return false;
    abort_request();
    complete_chat({}, tr("Response stopped."));
    update_actions();
    emit chat_models_changed();
    return true;
}

void GgufPanel::complete_chat(const QJsonObject& metrics, const QString& error) {
    auto done = std::exchange(chat_completion_, {});
    if (done) done(metrics, error);
}

void GgufPanel::test() {
    if (state_ != State::Ready || request_) return;
    cancel_count();
    status_->setText(tr("Testing text and streaming for %1…").arg(running_.name));
    const QJsonArray messages{
        QJsonObject{{"role", "system"}, {"content", "The verification code is ZEBRA. Answer with just the code."}},
        QJsonObject{{"role", "user"}, {"content", "What is the verification code?"}}
    };
    const auto send = [this](const QJsonArray& input, ChatDelta delta, ChatCompletion done) {
        const QJsonObject body{{"model", running_.name}, {"max_tokens", 256}, {"temperature", 0}, {"stream", true},
                               {"stream_options", QJsonObject{{"include_usage", true}}}, {"messages", input}};
        const QNetworkRequest request(QUrl(endpoint(running_.port) + "/v1/chat/completions"));
        post_chat(network_, request, body, chat_context(running_.id), std::move(delta), std::move(done));
    };
    auto answer = std::make_shared<QString>();
    auto reasoning = std::make_shared<bool>(false);
    const auto collect = [answer, reasoning](const QString& text, bool thinking) {
        *answer += text;
        *reasoning = *reasoning || thinking;
    };
    send(messages, collect, [this, answer, reasoning, send, collect](const QJsonObject&, const QString& error) {
        const bool system = error.isEmpty() && vision_probe_matches(*answer, "zebra");
        if (error.isEmpty()) {
            test_structured({{"text", "supported"}, {"streaming", "supported"}, {"system", system ? "supported" : "failed"},
                             {"reasoning", *reasoning ? "supported" : "unknown"}},
                            tr("Text test response: %1").arg(answer->simplified().left(100)));
            return;
        }
        answer->clear();
        send({QJsonObject{{"role", "user"}, {"content", "Reply with only the number: 2 + 2."}}}, collect,
             [this, answer, reasoning](const QJsonObject&, const QString& issue) {
            const QString text_state = issue.isEmpty() ? "supported" : "failed";
            test_structured({{"text", text_state}, {"streaming", text_state}, {"system", "failed"},
                             {"reasoning", *reasoning ? "supported" : "unknown"}},
                            issue.isEmpty() ? tr("Text test response: %1").arg(answer->simplified().left(100))
                                            : tr("Text test failed: %1").arg(issue));
        });
    });
    update_actions();
    emit chat_models_changed();
}

void GgufPanel::test_structured(QJsonObject results, const QString& text_status) {
    const QJsonObject schema{{"type", "object"}, {"properties", QJsonObject{
        {"check", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"kiwi42"}}}}
    }}, {"required", QJsonArray{"check"}}, {"additionalProperties", false}};
    const QJsonObject format{{"type", "json_schema"}, {"json_schema", QJsonObject{
        {"name", "capability_check"}, {"strict", true}, {"schema", schema}
    }}};
    const QJsonObject body{{"model", running_.name}, {"max_tokens", 96}, {"temperature", 0}, {"stream", false},
                           {"response_format", format}, {"messages", QJsonArray{QJsonObject{
                               {"role", "user"}, {"content", "Return a JSON object that satisfies the response schema."}
                           }}}};
    request_json("/v1/chat/completions", body, 60000, [this, results, text_status](const QJsonObject& reply, const QString& error) mutable {
        const auto object = QJsonDocument::fromJson(completion_text(reply).toUtf8()).object();
        results.insert("structured", error.isEmpty() && object.size() == 1 && object.value("check") == "kiwi42"
                                     ? "supported" : "failed");
        test_vision(std::move(results), text_status);
    });
}

void GgufPanel::test_vision(QJsonObject results, const QString& text_status) {
    const auto projector = projector_path(running_);
    if (projector.isEmpty() || metadata_.value("modalities").toObject().value("vision") == false) {
        results.insert("vision", "unsupported");
        save_test(std::move(results), text_status + tr(" · Vision unavailable"));
        return;
    }
    status_->setText(tr("Testing vision for %1…").arg(running_.name));
    const auto probe = [this](const QColor& color, Reply done) {
        const QJsonObject body{{"model", running_.name}, {"max_tokens", 32}, {"temperature", 0},
                               {"stream", false}, {"messages", vision_probe_messages(color)}};
        request_json("/v1/chat/completions", body, 90000, std::move(done));
    };
    probe(Qt::red, [this, probe, results, text_status](const QJsonObject& red, const QString& error) mutable {
        if (!error.isEmpty() || !vision_probe_matches(completion_text(red), "red")) {
            results.insert("vision", "failed");
            save_test(std::move(results), text_status + tr(" · Vision test failed on the red image."));
            return;
        }
        probe(Qt::blue, [this, results, text_status](const QJsonObject& blue, const QString& issue) mutable {
            const bool confirmed = issue.isEmpty() && vision_probe_matches(completion_text(blue), "blue");
            results.insert("vision", confirmed ? "supported" : "failed");
            const auto status = confirmed ? tr(" · Vision confirmed on two images.")
                                          : tr(" · Vision test failed on the blue image.");
            save_test(std::move(results), text_status + status);
        });
    });
}

void GgufPanel::save_test(QJsonObject results, const QString& status) {
    auto profiles = profiles_;
    const auto found = std::find_if(profiles.begin(), profiles.end(), [this](const Profile& p) { return p.id == running_.id; });
    if (found == profiles.end() || profile_signature(*found) != running_signature_) {
        status_->setText(tr("The model or settings changed. Restart the profile and run Test again."));
        return;
    }
    results.insert("signature", running_signature_);
    found->tested = results;
    if (save_profiles(server_, profiles)) {
        profiles_ = std::move(profiles);
        status_->setText(status);
        emit chat_models_changed();
    }
}

void GgufPanel::stop(const QString& outcome) {
    if (state_ == State::Stopped || state_ == State::Stopping) return;
    state_ = State::Stopping;
    stop_outcome_ = outcome;
    health_timer_.stop();
    abort_request();
    complete_chat({}, tr("The local model was stopped."));
    status_->setText(tr("Unloading model…"));
    update_actions();
    emit chat_models_changed();
    process_->terminate();
    stop_timer_.start();
}

void GgufPanel::finished(const QString& outcome) {
    drain_log();
    health_timer_.stop();
    stop_timer_.stop();
    abort_request();
    state_ = State::Stopped;
    complete_chat({}, outcome);
    status_->setText(outcome);
    update_actions();
    emit chat_models_changed();
}

void GgufPanel::request_json(const QString& path, const QJsonObject& body, int timeout_ms, Reply done, bool counting) {
    QNetworkRequest request(QUrl(endpoint(running_.port) + path));
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setTransferTimeout(timeout_ms);
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    auto* reply = body.isEmpty() ? network_->get(request) : network_->post(request, QJsonDocument(body).toJson(QJsonDocument::Compact));
    if (counting) count_request_ = reply;
    else request_ = reply;
    const qsizetype limit = counting ? 1024 * 1024 : max_response;
    QTimer::singleShot(timeout_ms, reply, [reply] {
        if (reply->isFinished()) return;
        reply->setProperty("aiduTimedOut", true);
        reply->abort();
    });
    auto bytes = std::make_shared<QByteArray>();
    connect(reply, &QNetworkReply::readyRead, this, [reply, bytes, limit] {
        bytes->append(reply->read(limit + 1 - bytes->size()));
        if (bytes->size() > limit) reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, bytes, limit, counting, done = std::move(done)] {
        reply->deleteLater();
        auto& pending = counting ? count_request_ : request_;
        if (pending != reply) return;
        pending.clear();
        if (reply->isOpen() && bytes->size() <= limit) bytes->append(reply->read(limit + 1 - bytes->size()));
        const auto result = QJsonDocument::fromJson(*bytes).object();
        QString error;
        const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (bytes->size() > limit) error = tr("The response exceeded the local request limit.");
        else if (reply->property("aiduTimedOut").toBool() || reply->error() == QNetworkReply::TimeoutError)
            error = tr("The local request timed out.");
        else if (reply->error() != QNetworkReply::NoError || code != 200) {
            error = result.value("error").toObject().value("message").toString().left(240);
            if (error.isEmpty()) error = code ? tr("HTTP %1").arg(code) : reply->errorString();
        } else if (result.isEmpty()) error = tr("Invalid JSON response.");
        done(result, error);
        if (counting) return;
        update_actions();
        if (state_ == State::Ready) emit chat_models_changed();
    });
    if (counting) return;
    update_actions();
    if (state_ == State::Ready) emit chat_models_changed();
}


void GgufPanel::drain_log() {
    log_.append(process_->readAllStandardOutput());
    if (log_.size() > max_log) log_.remove(0, log_.size() - max_log);
    show_log_->setEnabled(!log_.isEmpty());
}

void GgufPanel::show_log() {
    QDialog dialog(this);
    dialog.setWindowTitle(tr("llama-server log"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* output = new QPlainTextEdit(QString::fromUtf8(log_), &dialog);
    output->setReadOnly(true);
    layout->addWidget(output);
    dialog.resize(650, 370);
    dialog.exec();
}

} // namespace aidu::ui
