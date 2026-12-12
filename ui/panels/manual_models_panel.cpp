#include "ui/panels/manual_models_panel.hpp"
#include "ui/ipc/gemini_upload.hpp"

#include "ui/widgets/preference_controls.hpp"
#include <QColor>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHostAddress>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QNetworkAccessManager>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QSpinBox>
#include <QTimer>
#include <QUuid>
#include <QVBoxLayout>
#include <memory>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#endif

namespace aidu::ui {
namespace {

QString field(const config::TomlTable& item, const char* key) {
    const auto* value = config::get_by_dotted_key(item, key);
    return value && value->is_string() ? QString::fromStdString(std::get<std::string>(value->data)) : QString{};
}

bool allowed_base(const QString& base) {
    const QUrl url(base, QUrl::StrictMode);
    const bool local = QHostAddress(url.host()).isLoopback() || url.host() == "localhost";
    return url.isValid() && !url.host().isEmpty() && url.userInfo().isEmpty() &&
           !url.hasQuery() && !url.hasFragment() &&
           (url.scheme() == "https" || (local && url.scheme() == "http"));
}

bool valid_key_name(const QString& name) {
    static const QRegularExpression variable("^[a-zA-Z_][a-zA-Z_0-9]*$");
    return name.isEmpty() || variable.match(name).hasMatch();
}

bool managed_key(const QString& name) {
    static const QRegularExpression format("\\AAIDU_API_[A-F0-9]{32}\\z");
    return format.match(name).hasMatch();
}

QByteArray api_key(const QString& name) {
    if (name.isEmpty() || !valid_key_name(name)) return {};
#ifdef Q_OS_WIN
    if (managed_key(name)) {
        DWORD size = 0;
        const auto* key = reinterpret_cast<const wchar_t*>(name.utf16());
        if (RegGetValueW(HKEY_CURRENT_USER, L"Environment", key, RRF_RT_REG_SZ, nullptr, nullptr, &size)
            != ERROR_SUCCESS || size > 32768) return {};
        std::wstring value(size / sizeof(wchar_t), 0);
        if (RegGetValueW(HKEY_CURRENT_USER, L"Environment", key, RRF_RT_REG_SZ, nullptr, value.data(), &size)
            != ERROR_SUCCESS) return {};
        return QString::fromWCharArray(value.c_str()).toUtf8();
    }
#endif
    return qgetenv(name.toLatin1());
}

#ifdef Q_OS_WIN
bool write_user_key(const QString& name, const QByteArray& bytes) {
    if (!managed_key(name)) return false;
    const auto* key = reinterpret_cast<const wchar_t*>(name.utf16());
    const auto value = QString::fromUtf8(bytes);
    const auto result = bytes.isEmpty() ?
        RegDeleteKeyValueW(HKEY_CURRENT_USER, L"Environment", key) :
        RegSetKeyValueW(HKEY_CURRENT_USER, L"Environment", key, REG_SZ, value.utf16(),
                        DWORD((value.size() + 1) * sizeof(wchar_t)));
    if (result != ERROR_SUCCESS) return false;
    SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, reinterpret_cast<LPARAM>(L"Environment"),
                        SMTO_ABORTIFHUNG, 150, nullptr);
    return true;
}
#endif

QString clean_path(QString path) {
    path = path.trimmed();
    if (path.size() >= 2 && path.startsWith('"') && path.endsWith('"')) path = path.mid(1, path.size() - 2);
    return QDir::fromNativeSeparators(path);
}

QString normalize_base(QString base, bool gemini) {
    base = base.trimmed();
    while (base.endsWith('/')) base.chop(1);
    if (gemini && base.isEmpty()) return "https://generativelanguage.googleapis.com/v1beta";
    if (!gemini && base.endsWith("/chat/completions")) base.chop(QStringLiteral("/chat/completions").size());
    return base;
}

QString weight_error(const QString& python, const QString& folder) {
    const QDir dir(folder);
    if (!QFileInfo(python).isFile() || !QFileInfo(python).isExecutable())
        return ManualModelsPanel::tr("Choose a Python executable with Torch and Transformers installed.");
    if (folder.isEmpty() || !QFileInfo(dir.filePath("config.json")).isFile() ||
        dir.entryList({"*.safetensors"}, QDir::Files | QDir::Readable).isEmpty())
        return ManualModelsPanel::tr("Choose the model folder containing config.json and .safetensors weights.");
    return {};
}

QJsonArray gemini_parts(const QJsonValue& content) {
    if (content.isString()) return {QJsonObject{{"text", content}}};
    QJsonArray parts;
    for (const auto& value : content.toArray()) {
        const auto part = value.toObject();
        if (part.value("type") == "text") parts.append(QJsonObject{{"text", part.value("text")}});
        else if (part.value("type") == "input_media") {
            const auto mime = part.value("mime").toString();
            if (part.contains("local_media")) {
                parts.append(QJsonObject{{"_upload",part}});
                continue;
            }
            const auto data = part.value("data").toString();
            if ((!mime.startsWith("audio/") && !mime.startsWith("video/")) || data.isEmpty()) return {};
            parts.append(QJsonObject{{"inlineData", QJsonObject{{"mimeType", mime}, {"data", data}}}});
        } else if (part.value("type") == "image_url") {
            const auto url = part.value("image_url").toObject().value("url").toString();
            const auto separator = url.indexOf(";base64,");
            if (!url.startsWith("data:image/") || separator < 0) return {};
            parts.append(QJsonObject{{"inlineData", QJsonObject{
                {"mimeType", url.sliced(5, separator - 5)}, {"data", url.sliced(separator + 8)}
            }}});
        } else return {};
    }
    return parts;
}

QJsonObject gemini_input(const QJsonArray& messages) {
    QJsonObject body;
    QJsonArray contents;
    QJsonArray system_parts;
    for (const auto& entry : messages) {
        const auto message = entry.toObject();
        const auto parts = gemini_parts(message.value("content"));
        if (parts.isEmpty()) return {};
        if (message.value("role") == "system") {
            for (const auto& part : parts) system_parts.append(part);
            continue;
        }
        const auto role = message.value("role") == "assistant" ? "model" : "user";
        contents.append(QJsonObject{{"role", role}, {"parts", parts}});
    }
    body = {{"contents", contents}};
    if (!system_parts.isEmpty()) body.insert("systemInstruction", QJsonObject{{"parts", system_parts}});
    return body;
}

} // namespace

ManualModelsPanel::ManualModelsPanel(config::ConfigSync& cfg, Source source, QWidget* parent)
    : ChatProviderPanel(parent), cfg_(cfg), weights_(source == Source::Safetensors) {
    setObjectName(weights_ ? "SafetensorsProfiles" : "ApiProfiles");
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 10, 0, 0);
    root->setSpacing(10);
    auto* header = new QHBoxLayout;
    header->addWidget(new QLabel(weights_ ? tr("Local models · CPU") : tr("Saved connections"), this));
    header->addStretch();
    add_ = new QPushButton(weights_ ? tr("Add model…") : tr("Add provider…"), this);
    add_->setObjectName("ProfileAdd");
    header->addWidget(add_);
    root->addLayout(header);
    list_ = new PreferenceCombo(this);
    list_->setAccessibleName(tr("Saved profiles"));
    list_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    root->addWidget(list_);
    auto* buttons = new QHBoxLayout;
    test_ = new QPushButton(tr("Test"), this);
    test_->setObjectName("ProfileTest");
    if (!weights_) test_->setToolTip(tr("Tests the model with a short prompt and sample images."));
    edit_ = new QPushButton(tr("Edit…"), this);
    edit_->setObjectName("ProfileEdit");
    remove_ = new QPushButton(tr("Remove"), this);
    buttons->addWidget(test_);
    buttons->addWidget(edit_);
    buttons->addStretch();
    buttons->addWidget(remove_);
    root->addLayout(buttons);
    status_ = new QLabel(this);
    status_->setObjectName("ProfileStatus");
    status_->setTextFormat(Qt::PlainText);
    status_->setWordWrap(true);
    status_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    root->addWidget(status_);
    connect(add_, &QPushButton::clicked, this, [this] { edit(true); });
    connect(edit_, &QPushButton::clicked, this, [this] { edit(false); });
    connect(remove_, &QPushButton::clicked, this, [this] {
        const int index = list_->currentIndex();
        if (index < 0) return;
        auto profiles = profiles_;
        profiles.removeAt(index);
        const auto old_key = session_id(profiles_[index]);
        if (save(profiles, {})) session_keys_.remove(old_key);
    });
    connect(test_, &QPushButton::clicked, this, &ManualModelsPanel::test);
    connect(list_, &QComboBox::currentIndexChanged, this, [this] { status_->clear(); });
    reload_from_config();
}

ManualModelsPanel::~ManualModelsPanel() {
    abort_request();
    if (worker_) {
        worker_->disconnect(this);
        worker_->kill();
        worker_->waitForFinished(1500);
    }
}

QString ManualModelsPanel::config_key() const {
    return QStringLiteral("ui.%1.%2.profiles").arg(weights_ ? "safetensors" : "api",
                                                   QString::fromStdString(config::ConfigSync::active_os_key()));
}

void ManualModelsPanel::reload_from_config() {
    const auto selected = list_->currentData().toString();
    auto snapshot = cfg_.snapshot();
    const auto* stored = config::get_by_dotted_key(snapshot, config_key().toStdString());
    profiles_.clear();
    server_limits_.clear();
    list_->clear();
    if (stored && stored->is_array()) {
        for (const auto& item : *stored->as_array()) {
            const auto* table = item.as_table();
            if (!table) continue;
            Profile profile{field(*table, "id"), field(*table, "name"), field(*table, "model"),
                            field(*table, "endpoint"), field(*table, "key_variable"), field(*table, "protocol")};
            if (profile.name.isEmpty() || profile.model.isEmpty() ||
                !profile.id.startsWith(weights_ ? "weights:" : "api:") || list_->findData(profile.id) >= 0) continue;
            const auto* size = config::get_by_dotted_key(*table, "context");
            if (size && size->is_int()) profile.context = int(qBound(int64_t(256), std::get<int64_t>(size->data), int64_t(2097152)));
            const auto* session = config::get_by_dotted_key(*table, "session_key");
            profile.session_key = !weights_ && session && session->is_bool() && std::get<bool>(session->data);
            profile.tested = QJsonDocument::fromJson(field(*table, "tested_capabilities").toUtf8()).object();
            profiles_.append(profile);
            list_->addItem(profile.name, profile.id);
        }
    }
    list_->setCurrentIndex(qMax(0, list_->findData(selected)));
    update_controls();
    emit chat_models_changed();
}

void ManualModelsPanel::update_controls() {
    const bool available = !profiles_.empty();
    const bool idle = !done_;
    list_->setVisible(available);
    list_->setEnabled(idle);
    add_->setEnabled(idle);
    edit_->setVisible(available);
    edit_->setEnabled(idle);
    remove_->setVisible(available);
    remove_->setEnabled(idle);
    test_->setVisible(available);
    test_->setEnabled(idle || testing_);
    test_->setText(testing_ ? tr("Stop") : tr("Test"));
}

bool ManualModelsPanel::save(const QList<Profile>& profiles, const QString& selected) {
    auto snapshot = cfg_.snapshot();
    const auto key = config_key().toStdString();
    const auto* previous = config::get_by_dotted_key(snapshot, key);
    config::TomlArray records;
    for (const auto& p : profiles) {
        using Value = config::TomlValue;
        config::TomlTable entry;
        if (previous && previous->is_array()) {
            for (const auto& item : *previous->as_array()) {
                const auto* table = item.as_table();
                if (table && field(*table, "id") == p.id) { entry = *table; break; }
            }
        }
        config::TomlTable fields{
            {"name", Value(p.name.toStdString())}, {"id", Value(p.id.toStdString())},
            {"model", Value(p.model.toStdString())}, {"protocol", Value(p.protocol.toStdString())},
            {"endpoint", Value(p.endpoint.toStdString())}, {"context", Value(int64_t(p.context))},
            {"key_variable", Value(p.key_variable.toStdString())},
            {"tested_capabilities", Value(QJsonDocument(p.tested).toJson(QJsonDocument::Compact).toStdString())}
        };
        if (!weights_) fields.emplace("session_key", Value(p.session_key));
        if (!p.context) {
            fields.erase("context");
            entry.erase("context");
        }
        for (auto& [name, value] : fields) entry.insert_or_assign(name, std::move(value));
        records.emplace_back(std::move(entry));
    }
    config::set_by_dotted_key(snapshot, key, config::TomlValue(std::move(records)));
    std::string error;
    if (!cfg_.save_atomic(snapshot, error)) {
        status_->setText(tr("Could not save the profile. %1").arg(QString::fromStdString(error)));
        return false;
    }
    reload_from_config();
    if (!selected.isEmpty()) list_->setCurrentIndex(list_->findData(selected));
    status_->clear();
    return true;
}

void ManualModelsPanel::edit(bool adding) {
    if (!adding && list_->currentIndex() < 0) return;
    auto draft = adding ? Profile{} : profiles_.at(list_->currentIndex());
    QDialog dialog(this);
    dialog.setWindowTitle(weights_ ? tr("Safetensors · CPU") : tr("API connection"));
    dialog.setObjectName("ProfileEditor");
    dialog.resize(540, 324);
    auto* form = new QFormLayout(&dialog);
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    auto* name = new QLineEdit(draft.name, &dialog);
    name->setObjectName("ProfileName");
    name->setMaxLength(100);
    name->setPlaceholderText(tr("Optional · defaults to the model name"));
    auto* protocol = new PreferenceCombo(&dialog);
    protocol->setObjectName("ProfileProtocol");
    if (weights_) {
        protocol->addItem(tr("Text generation"), "text");
        protocol->addItem(tr("Qwen3 reranker"), "reranker");
    } else {
        protocol->addItem(tr("OpenAI compatible"), "openai");
        protocol->addItem(tr("Gemini"), "gemini");
    }
    protocol->setCurrentIndex(qMax(0, protocol->findData(draft.protocol)));
    auto* endpoint = new QLineEdit(draft.endpoint, &dialog);
    endpoint->setObjectName("ProfileEndpoint");
    auto* model = new QLineEdit(draft.model, &dialog);
    model->setObjectName("ProfileModel");
    auto* variable = new QLineEdit(draft.key_variable, &dialog);
    variable->setObjectName("ProfileKeyVariable");
    auto* context = new ContextEdit(draft.context, 256, 2097152, &dialog);
    context->setObjectName("ProfileContext");
    form->addRow(tr("Name"), name);
    form->addRow(weights_ ? tr("Role") : tr("Protocol"), protocol);
    auto* authentication = new PreferenceCombo(&dialog);
    authentication->setObjectName("ProfileAuthentication");
    auto* session = new QLineEdit(&dialog);
    session->setObjectName("ProfileSessionKey");
    session->setEchoMode(QLineEdit::Password);
    QByteArray entered_key;
    const auto previous = draft;
    if (weights_) {
        authentication->hide();
        session->hide();
        variable->hide();
        if (adding && list_->currentIndex() >= 0)
            endpoint->setText(QDir::toNativeSeparators(profiles_.at(list_->currentIndex()).endpoint));
        auto* folder = new QHBoxLayout;
        folder->addWidget(model);
        model->setPlaceholderText(tr("Transformers folder with config.json"));
        auto* browse = new QPushButton(tr("Folder…"), &dialog);
        auto* file = new QPushButton(tr("File…"), &dialog);
        browse->setObjectName("ProfileBrowseFolder");
        file->setObjectName("ProfileBrowseWeights");
        folder->addWidget(browse);
        folder->addWidget(file);
        connect(browse, &QPushButton::clicked, &dialog, [&dialog, model] {
            const auto path = QFileDialog::getExistingDirectory(&dialog, tr("Model folder"), clean_path(model->text()));
            if (!path.isEmpty()) model->setText(QDir::toNativeSeparators(path));
        });
        connect(file, &QPushButton::clicked, &dialog, [&dialog, model] {
            const auto path = QFileDialog::getOpenFileName(&dialog, tr("Select a weights file"),
                                                           clean_path(model->text()), tr("Safetensors (*.safetensors)"));
            if (!path.isEmpty()) model->setText(QDir::toNativeSeparators(QFileInfo(path).absolutePath()));
        });
        form->addRow(tr("Model"), folder);
        auto* row = new QHBoxLayout;
        endpoint->setPlaceholderText(tr("Python with Torch and Transformers"));
        row->addWidget(endpoint);
        auto* python = new QPushButton(tr("Browse…"), &dialog);
        python->setObjectName("ProfileBrowsePython");
        row->addWidget(python);
        connect(python, &QPushButton::clicked, &dialog, [&dialog, endpoint] {
            const auto path = QFileDialog::getOpenFileName(&dialog, tr("Python executable"), clean_path(endpoint->text()));
            if (!path.isEmpty()) endpoint->setText(QDir::toNativeSeparators(path));
        });
        form->addRow(tr("Python"), row);
    } else {
        const auto hint = [protocol, endpoint, model] {
            const bool gemini = protocol->currentData() == "gemini";
            endpoint->setPlaceholderText(gemini ? "https://generativelanguage.googleapis.com/v1beta" : "https://host/v1");
            model->setPlaceholderText(gemini ? tr("Gemini model ID") : tr("Model ID from the provider"));
        };
        connect(protocol, &QComboBox::currentIndexChanged, &dialog, hint);
        hint();
        form->addRow(tr("Base URL"), endpoint);
        form->addRow(tr("Model ID"), model);
        authentication->addItem(tr("No key"), "none");
        authentication->addItem(tr("API key · this session"), "session");
        authentication->addItem(tr("Environment variable"), "environment");
        authentication->setCurrentIndex(draft.session_key ? 1 : draft.key_variable.isEmpty() ? 0 : 2);
#ifdef Q_OS_WIN
        authentication->addItem(tr("API key · Windows user ENV"), "user_env");
        if (managed_key(draft.key_variable) || (draft.session_key && !session_keys_.contains(session_id(previous))))
            authentication->setCurrentIndex(authentication->findData("user_env"));
#endif
        variable->setPlaceholderText(tr("Variable name, e.g. MY_API_KEY"));
        form->addRow(tr("Authentication"), authentication);
        form->addRow(tr("Variable"), variable);
        form->addRow(tr("API key"), session);
        auto* hintEnv = new QLabel(&dialog);
        hintEnv->setWordWrap(true);
        hintEnv->setTextFormat(Qt::PlainText);
        hintEnv->setText(tr("Saved in your Windows user environment. Other programs can read it.") +
                         (managed_key(previous.key_variable) ? "\n" + previous.key_variable : QString{}));
        form->addRow(hintEnv);
        const auto show_method = [=, this] {
            const bool persist = authentication->currentData() == "user_env";
            form->setRowVisible(hintEnv, persist);
            form->setRowVisible(variable, authentication->currentData() == "environment");
            form->setRowVisible(session, authentication->currentData() == "session" || persist);
            const bool known = persist ? managed_key(previous.key_variable) && !api_key(previous.key_variable).isEmpty()
                                       : session_keys_.contains(session_id(previous));
            session->setPlaceholderText(known ? tr("Leave blank to keep the current key") :
                                       persist ? tr("Enter your API key once") : tr("Key is cleared when AiDualOS closes"));
        };
        connect(authentication, &QComboBox::currentIndexChanged, &dialog, show_method);
        show_method();
    }
    form->addRow(tr("Context tokens"), context);
    auto* validation = new QLabel(&dialog);
    validation->setObjectName("ProfileValidation");
    validation->setWordWrap(true);
    validation->setTextFormat(Qt::PlainText);
    form->addRow(validation);
    auto* actions = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    form->addRow(actions);
    connect(actions, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(actions, &QDialogButtonBox::accepted, &dialog, [&] {
        draft.name = name->text().trimmed();
        draft.protocol = protocol->currentData().toString();
        draft.endpoint = endpoint->text().trimmed();
        draft.model = model->text().trimmed();
        if (!context->valid()) { validation->setText(context->toolTip()); return; }
        draft.context = context->value();
        entered_key.clear();
        const bool variable_auth = !weights_ && authentication->currentData() == "environment";
        draft.session_key = !weights_ && authentication->currentData() == "session";
        draft.key_variable = variable_auth ? variable->text().trimmed() : QString{};
        QString problem;
        if (weights_) {
            draft.endpoint = clean_path(draft.endpoint);
            draft.model = clean_path(draft.model);
            const QFileInfo info(draft.model);
            if (info.isFile() && info.suffix().compare("safetensors", Qt::CaseInsensitive) == 0)
                draft.model = info.absolutePath();
            if (draft.name.isEmpty()) draft.name = QDir(draft.model).dirName().left(100);
            problem = weight_error(draft.endpoint, draft.model);
        } else {
            const bool gemini = draft.protocol == "gemini";
            draft.endpoint = normalize_base(draft.endpoint, gemini);
            if (gemini && draft.model.startsWith("models/")) draft.model.remove(0, 7);
            if (draft.name.isEmpty()) draft.name = draft.model.left(100);
            if (!allowed_base(draft.endpoint)) problem = tr("Use an HTTPS base URL or local HTTP without a key or query string.");
            else if (draft.model.isEmpty()) problem = tr("Enter a model ID.");
            else if (gemini && draft.model.contains('/')) problem = tr("Enter the Gemini model ID.");
            else if (variable_auth && (draft.key_variable.isEmpty() || !valid_key_name(draft.key_variable)))
                problem = tr("Enter the environment variable name. For a key, choose API key · this session.");
#ifdef Q_OS_WIN
            else if (authentication->currentData() == "user_env") {
                entered_key = session->text().trimmed().toUtf8();
                if (session_id(previous) == session_id(draft) && managed_key(previous.key_variable))
                    draft.key_variable = previous.key_variable;
                else draft.key_variable = "AIDU_API_" + QUuid::createUuid().toString(QUuid::Id128).toUpper();
                if ((entered_key.isEmpty() && api_key(draft.key_variable).isEmpty()) || entered_key.size() > 8192 ||
                    entered_key.contains('\r') || entered_key.contains('\n') || entered_key.contains('\0'))
                    problem = tr("Enter a valid API key for this endpoint.");
            }
#endif
            else if (draft.session_key) {
                entered_key = session->text().trimmed().toUtf8();
                if (entered_key.isEmpty() && session_id(previous) == session_id(draft))
                    entered_key = session_keys_.value(session_id(previous));
                if (entered_key.isEmpty() || entered_key.contains('\r') || entered_key.contains('\n') || entered_key.contains('\0'))
                    problem = tr("Enter a valid API key for this endpoint.");
            }
        }
        if (!problem.isEmpty()) { validation->setText(problem); return; }
        dialog.accept();
    });
    if (!dialog.exec()) return;
    auto updated = profiles_;
    if (adding) {
        draft.id = QString(weights_ ? "weights:" : "api:") + QUuid::createUuid().toString(QUuid::WithoutBraces);
        updated.append(draft);
    } else updated[list_->currentIndex()] = draft;
    const auto saved_id = session_id(draft);
    const auto old_key = session_keys_.value(saved_id);
#ifdef Q_OS_WIN
    const bool persist = authentication->currentData() == "user_env" && !entered_key.isEmpty();
    const auto rollback = persist ? api_key(draft.key_variable) : QByteArray{};
    if (persist && !write_user_key(draft.key_variable, entered_key)) {
        status_->setText(tr("Could not write the Windows user environment. Profile unchanged."));
        return;
    }
#endif
    if (draft.session_key) session_keys_.insert(saved_id, entered_key);
    if (!save(updated, draft.id)) {
#ifdef Q_OS_WIN
        if (persist && !write_user_key(draft.key_variable, rollback))
            status_->setText(tr("Could not restore %1 after the settings save failed.").arg(draft.key_variable));
#endif
        if (old_key.isEmpty()) session_keys_.remove(saved_id);
        else session_keys_.insert(saved_id, old_key);
        return;
    }
    if (session_id(previous) != saved_id || !draft.session_key) session_keys_.remove(session_id(previous));
    status_->setText(weights_ ? tr("Saved · %1. Use Test to run the model on CPU.").arg(draft.name)
                              : tr("Saved · %1. Use Test to check the connection.").arg(draft.name));
}

ManualModelsPanel::Profile ManualModelsPanel::find(const QString& id) const {
    for (const auto& entry : profiles_) if (entry.id == id) return entry;
    return {};
}

QList<QPair<QString, QString>> ManualModelsPanel::chat_models() const {
    QList<QPair<QString, QString>> entries;
    for (const auto& profile : profiles_) entries.emplaceBack(profile.id, profile.name);
    return entries;
}

QString ManualModelsPanel::session_id(const Profile& p) {
    return capability_signature({{"id", p.id}, {"protocol", p.protocol}, {"endpoint", p.endpoint}});
}

QString ManualModelsPanel::chat_blocker(const QString& id) const {
    const auto p = find(id);
    if (p.id.isEmpty()) return tr("This profile no longer exists.");
    if (done_ || worker_) return tr("The previous request is still running.");
    if (weights_) return weight_error(p.endpoint, p.model);
    if (!allowed_base(p.endpoint) || !valid_key_name(p.key_variable)) return tr("Check the URL and key variable.");
    if (p.session_key && !session_keys_.contains(session_id(p)))
        return tr("Open Settings → Models → API providers → Edit and enter your API key for this session.");
    if (!p.session_key && !p.key_variable.isEmpty() && api_key(p.key_variable).isEmpty())
        return tr("Set %1 before opening AiDualOS.").arg(p.key_variable);
    return {};
}

int ManualModelsPanel::chat_context(const QString& id) const {
    const auto profile = find(id);
    if (profile.id.isEmpty()) return 0;
    int limit = server_limits_.value(id);
    if (weights_ && !profile.context) {
        QFile file(QDir(profile.model).filePath("config.json"));
        if (file.open(QIODevice::ReadOnly) && file.size() <= 1024 * 1024) {
            const auto info = QJsonDocument::fromJson(file.readAll()).object();
            limit = info.value("max_position_embeddings").toInt(info.value("n_positions").toInt());
        }
    }
    if (profile.context) return limit > 0 ? qMin(limit, profile.context) : profile.context;
    return limit > 0 ? limit : -1;
}

QJsonObject ManualModelsPanel::model_info(const QString& id) const {
    const auto p = find(id);
    if (p.id.isEmpty()) return {};
    return {{"name", p.name}, {"model", p.model}, {"protocol", p.protocol},
            {"endpoint", p.endpoint}, {"configured_context", p.context}};
}

QString ManualModelsPanel::profile_signature(const Profile& p) const {
    QJsonObject input{{"model", p.model}, {"protocol", p.protocol}, {"endpoint", p.endpoint}, {"context", p.context},
                      {"probe", 1}, {"key_variable", p.key_variable}};
    if (p.session_key) input.insert("session_key", true);
    if (weights_) {
        QJsonArray files;
        const QDir dir(p.model);
        for (const auto& file : dir.entryInfoList({"*.safetensors", "*.json", "*.jinja", "*.model", "*.txt"}, QDir::Files))
            files.append(file_stamp(file.absoluteFilePath()));
        input.insert("files", files);
        input.insert("python", file_stamp(p.endpoint));
        input.insert("worker", file_stamp(QCoreApplication::applicationDirPath() + "/ui/weights_worker.py"));
    }
    return capability_signature(input);
}

QJsonObject ManualModelsPanel::capabilities(const QString& id) const {
    auto result = ChatProviderPanel::capabilities(id);
    const auto p = find(id);
    const bool unavailable = p.id.isEmpty() || (weights_ ? !weight_error(p.endpoint, p.model).isEmpty() :
        !allowed_base(p.endpoint) || !valid_key_name(p.key_variable) ||
        (p.session_key ? !session_keys_.contains(session_id(p)) :
         !p.key_variable.isEmpty() && api_key(p.key_variable).isEmpty()));
    if (unavailable) {
        for (auto it = result.begin(); it != result.end(); ++it) it.value() = "unavailable";
        return result;
    }
    for (const auto* key : {"audio", "video", "tools", "structured", "embeddings"}) result.insert(key, "unsupported");
    // Documented input modalities. Keep them separate from the image probe.
    if (!weights_ && p.protocol == "gemini" && (p.model == "gemini-4-hydrogen" || p.model.startsWith("gemini-3.1-flash") ||
        p.model.startsWith("gemini-3-flash") || p.model.startsWith("gemini-2.5-flash") ||
        p.model.startsWith("gemini-2.5-pro") || p.model.startsWith("gemini-3.1-pro"))) {
        result.insert("audio", "documented");
        result.insert("video", "documented");
    }
    if (p.protocol != "reranker") result.insert("reranking", "unsupported");
    if (weights_) {
        for (const auto* key : {"vision", "reasoning"}) result.insert(key, "unsupported");
        if (p.protocol == "reranker") {
            for (const auto* key : {"text", "streaming", "system"}) result.insert(key, "unsupported");
        }
    }
    return validated_capabilities(result, p.tested, profile_signature(p));
}

void ManualModelsPanel::cancel_count() {
    if (auto* reply = count_reply_.data()) {
        count_reply_.clear();
        reply->abort();
    }
}

void ManualModelsPanel::count_remote(const QString& id, const QJsonArray& messages, CountResult done) {
    cancel_count();
    const auto profile = find(id);
    if (weights_ || profile.protocol != "gemini" || !chat_blocker(id).isEmpty()) return done(-1);
    // Counting a draft must never upload a file or disclose its local path.
    for (const auto& m : messages)
        for (const auto& part : m.toObject()["content"].toArray())
            if (part.toObject().contains("local_media")) return done(-1);
    auto input = gemini_input(messages);
    if (input.isEmpty()) return done(-1);
    input.insert("model", "models/" + profile.model);
    QNetworkRequest request(QUrl(normalize_base(profile.endpoint, true) + "/models/" +
        QString::fromLatin1(QUrl::toPercentEncoding(profile.model)) + ":countTokens"));
    const auto key = profile.session_key ? session_keys_.value(session_id(profile)) : api_key(profile.key_variable);
    if (key.contains('\n') || key.contains('\r')) return done(-1);
    if (!key.isEmpty()) request.setRawHeader("x-goog-api-key", key);
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setTransferTimeout(30000);
    if (!network_) network_ = new QNetworkAccessManager(this);
    auto* reply = network_->post(request, QJsonDocument(QJsonObject{{"generateContentRequest", input}}).toJson(QJsonDocument::Compact));
    count_reply_ = reply;
    connect(reply, &QNetworkReply::readyRead, reply, [reply] { if (reply->bytesAvailable() > 65536) reply->abort(); });
    connect(reply, &QNetworkReply::finished, this, [this, reply, done] {
        reply->deleteLater();
        if (count_reply_ != reply) return;
        count_reply_.clear();
        const bool ok = reply->error() == QNetworkReply::NoError &&
            reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200;
        done(ok ? QJsonDocument::fromJson(reply->readAll()).object().value("totalTokens").toInt(-1) : -1);
    });
}

void ManualModelsPanel::send_chat(const QString& id, const QJsonArray& messages, int prompt_tokens,
                                  ChatDelta delta, ChatCompletion done) {
    const auto error = chat_blocker(id);
    if (!error.isEmpty()) { done({}, error); return; }
    if ((has_content_part(messages, "input_media") && capabilities(id)["audio"] != "documented") ||
        has_content_part(messages, "input_audio") ||
        (has_content_part(messages, "image_url") && (weights_ || (!testing_ && capabilities(id).value("vision") != "supported")))) {
        done({}, tr("This profile has no confirmed support for the attachment."));
        return;
    }
    const auto profile = find(id);
    done_ = std::move(done);
    update_controls();
    const int context = chat_context(id);
    const int maximum = context < 0 ? (testing_ ? 256 : 8192)
        : testing_ ? qMin(context / 2, 256) : qBound(16, context - prompt_tokens, 8192);
    if (weights_) {
        launch_worker(profile, messages, maximum, std::move(delta));
        return;
    }
    if (!network_) network_ = new QNetworkAccessManager(this);
    const bool gemini = profile.protocol == "gemini";
    const auto base = normalize_base(profile.endpoint, gemini);
    const auto key = profile.session_key ? session_keys_.value(session_id(profile))
        : api_key(profile.key_variable);
    if (key.contains('\r') || key.contains('\n')) { finish({}, tr("Invalid credential.")); return; }
    QNetworkRequest request;
    QJsonObject body;
    if (gemini) {
        const auto model = QString::fromLatin1(QUrl::toPercentEncoding(profile.model));
        request.setUrl(QUrl(base + "/models/" + model + ":streamGenerateContent?alt=sse"));
        if (!key.isEmpty()) request.setRawHeader("x-goog-api-key", key);
        body = gemini_input(messages);
        if (body.isEmpty()) { finish({}, tr("Invalid Gemini message content.")); return; }
        QJsonObject generation;
        if (testing_ || profile.context) generation.insert("maxOutputTokens", maximum);
        if (!testing_ && (profile.model.startsWith("gemini-3") || profile.model.startsWith("gemini-2.5")))
            generation.insert("thinkingConfig", QJsonObject{{"includeThoughts", true}});
        if (!generation.isEmpty()) body.insert("generationConfig", generation);
    } else {
        request.setUrl(QUrl(base + "/chat/completions"));
        if (!key.isEmpty()) request.setRawHeader("Authorization", "Bearer " + key);
        body = {{"model", profile.model}, {"messages", messages}, {"stream", true},
                {"stream_options", QJsonObject{{"include_usage", true}}}, {"max_tokens", maximum}};
    }
    if (!testing_ && !profile.context && !gemini) body.remove("max_tokens");
    auto send = [this, id, request, context, delta = std::move(delta), gemini](QJsonObject ready, QString error) mutable {
        upload_ = nullptr;
        if (!error.isEmpty()) return finish({}, error);
        post_chat(network_, request, ready, context, std::move(delta),
                  [this, id](const QJsonObject& usage, const QString& issue) {
                      if (usage.contains("server_context")) server_limits_.insert(id, usage["server_context"].toInt());
                      finish(usage, issue);
                  }, gemini);
    };
    if (gemini && has_content_part(messages, "input_media")) {
        upload_ = new GeminiUpload(network_, QUrl(base), key, body,
            [this](QString status) { emit transfer_progress(status); }, std::move(send), this);
        upload_->next();
    } else send(body, {});
}

void ManualModelsPanel::launch_worker(const Profile& profile, const QJsonArray& messages,
                                      int maximum, ChatDelta delta) {
    const auto script = QCoreApplication::applicationDirPath() + "/ui/weights_worker.py";
    if (!QFileInfo(script).isFile()) { finish({}, tr("Missing ui/weights_worker.py.")); return; }
    auto* child = new QProcess(this);
    child->setWorkingDirectory(QFileInfo(script).absolutePath());
    worker_ = child;
#ifdef _WIN32
    child->setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* options) {
        options->flags |= CREATE_NO_WINDOW;
    });
#endif
    child->setStandardErrorFile(QProcess::nullDevice());
    const QJsonObject input{{"messages", messages}, {"model", profile.model}, {"maximum", maximum},
                            {"context", profile.context}, {"protocol", profile.protocol}};
    connect(child, &QProcess::started, this, [child, input] {
        child->write(QJsonDocument(input).toJson(QJsonDocument::Compact) + '\n');
        child->closeWriteChannel();
    });
    struct Result {
        QJsonObject usage;
        QString error;
        bool has_text = false;
    };
    auto result = std::make_shared<Result>();
    auto read = [this, child, delta, result] {
        if (worker_ != child) return;
        while (child->canReadLine()) {
            const auto event = QJsonDocument::fromJson(child->readLine()).object();
            const auto text = event.value("delta").toString();
            if (!text.isEmpty()) {
                result->has_text = true;
                delta(text, false);
            }
            if (event.contains("usage")) result->usage = event.value("usage").toObject();
            if (event.contains("error")) result->error = event.value("error").toString().left(280);
        }
    };
    connect(child, &QProcess::readyReadStandardOutput, this, read);
    connect(child, &QProcess::errorOccurred, this, [this, child](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart || child != worker_) return;
        worker_ = nullptr;
        child->deleteLater();
        finish({}, tr("Could not start the selected Python executable."));
    });
    connect(child, &QProcess::finished, this, [this, child, read, result](int code, QProcess::ExitStatus) {
        child->deleteLater();
        if (worker_ != child) return;
        read();
        worker_ = nullptr;
        if ((code || !result->has_text || result->usage.isEmpty()) && result->error.isEmpty())
            result->error = tr("Incomplete result. Check the Python environment and model role.");
        finish(result->usage, result->error);
    });
    QTimer::singleShot(testing_ ? 180000 : 600000, child, [this, child, result] {
        if (child != worker_) return;
        result->error = tr("CPU inference timed out.");
        child->kill();
    });
    child->start(profile.endpoint, {"-I", "-B", "-u", script});
}

void ManualModelsPanel::finish(const QJsonObject& usage, const QString& error) {
    auto done = std::exchange(done_, {});
    testing_ = false;
    update_controls();
    if (done) done(usage, error);
}

bool ManualModelsPanel::cancel_chat() {
    if (!done_) return false;
    if (testing_) test_cancelled_ = true;
    if (upload_) std::exchange(upload_, nullptr)->cancel();
    if (worker_) {
        auto* child = std::exchange(worker_, nullptr);
        child->kill();
    }
    abort_request();
    finish({}, tr("Response stopped."));
    return true;
}

void ManualModelsPanel::test() {
    if (testing_) { cancel_chat(); return; }
    const auto id = list_->currentData().toString();
    if (id.isEmpty()) return;
    const auto problem = chat_blocker(id);
    if (!problem.isEmpty()) { status_->setText(problem); return; }
    test_cancelled_ = false;
    status_->setText(tr("Testing…"));
    const auto profile = find(id);
    const bool reranker = profile.protocol == "reranker";
    test_text(id, profile_signature(profile), reranker, !reranker);
}

void ManualModelsPanel::test_text(const QString& id, const QString& signature, bool reranker, bool system) {
    testing_ = true;
    QJsonArray messages;
    if (system) messages.append(QJsonObject{{"role", "system"}, {"content", "The verification code is ZEBRA. Answer with just the code."}});
    const auto prompt = reranker ? QStringLiteral("What is the capital of France?\nParis is the capital of France.") :
        system ? QStringLiteral("What is the verification code?") : QStringLiteral("Reply with only the number: 2 + 2.");
    messages.append(QJsonObject{{"role", "user"}, {"content", prompt}});
    auto answer = std::make_shared<QString>();
    auto reasoning = std::make_shared<bool>(false);
    send_chat(id, messages, 0,
              [answer, reasoning](const QString& text, bool thinking) {
                  *answer += text;
                  *reasoning = *reasoning || thinking;
              },
              [this, id, signature, answer, reasoning, reranker, system](const QJsonObject&, const QString& error) {
        if (test_cancelled_) { status_->setText(error); return; }
        if (system && !error.isEmpty()) {
            test_text(id, signature, false, false);
            return;
        }
        const auto status = error.isEmpty() ? tr("Test response: %1").arg(answer->simplified().left(140)) : error;
        const QString state = error.isEmpty() ? "supported" : "failed";
        QJsonObject results = reranker ? QJsonObject{{"reranking", state}} :
            QJsonObject{{"text", state}, {"streaming", state}, {"reasoning", *reasoning ? "supported" : "unknown"},
                        {"system", system && vision_probe_matches(*answer, "zebra") ? "supported" : "failed"}};
        if (weights_ || !error.isEmpty()) save_test(id, signature, std::move(results), status);
        else test_vision(id, signature, std::move(results), status);
    });
}

void ManualModelsPanel::test_vision(const QString& id, const QString& signature, QJsonObject results,
                                    const QString& status, bool blue) {
    testing_ = true;
    status_->setText(tr("Testing image input…"));
    auto answer = std::make_shared<QString>();
    send_chat(id, vision_probe_messages(blue ? Qt::blue : Qt::red), 0,
              [answer](const QString& text, bool) { *answer += text; },
              [this, id, signature, results, status, blue, answer](const QJsonObject&, const QString& error) mutable {
        if (test_cancelled_) { status_->setText(error); return; }
        const bool passed = error.isEmpty() && vision_probe_matches(*answer, blue ? "blue" : "red");
        if (passed && !blue) {
            test_vision(id, signature, std::move(results), status, true);
            return;
        }
        results.insert("vision", passed ? "supported" : "failed");
        save_test(id, signature, std::move(results), status + (passed ? tr(" · Vision confirmed.") : tr(" · Vision test failed.")));
    });
}

void ManualModelsPanel::save_test(const QString& id, const QString& signature, QJsonObject results,
                                  const QString& status) {
    auto profiles = profiles_;
    for (auto& profile : profiles) {
        if (profile.id != id || profile_signature(profile) != signature) continue;
        results.insert("signature", signature);
        profile.tested = results;
        if (save(profiles, id)) status_->setText(status);
        return;
    }
    status_->setText(tr("The profile changed. Run Test again."));
}

} // namespace aidu::ui
