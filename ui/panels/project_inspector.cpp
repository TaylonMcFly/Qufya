#include "ui/panels/project_inspector.hpp"
#include "ui/theme/icon_library.hpp"

#include <QComboBox>
#include <QContextMenuEvent>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemModel>
#include <QFontDatabase>
#include <QFrame>
#include <QHBoxLayout>
#include <QItemSelectionModel>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMap>
#include <QMenu>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QProcess>
#include <QProcessEnvironment>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSortFilterProxyModel>
#include <QStyleOptionComboBox>
#include <QStyle>
#include <QStringDecoder>
#include <QSyntaxHighlighter>
#include <QTabBar>
#include <QTabWidget>
#include <QTextBlock>
#include <QTimer>
#include <QToolButton>
#include <QTreeView>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <QtCore/qbuffer.h>
#include <QtCore/qdiriterator.h>
#include <QtCore/qmimedata.h>
#include <QtCore/qthreadpool.h>
#include <QtGui/qevent.h>
#include <QtGui/qimagereader.h>
#include <algorithm>
#include <atomic>
#include <iterator>
#include <memory>

#ifdef _WIN32
#include <windows.h>
#include <io.h>
#endif

namespace aidu::ui {
namespace {

class ReviewScopeComboBox final : public QComboBox {
public:
    using QComboBox::QComboBox;

protected:
    void paintEvent(QPaintEvent* event) override {
        QComboBox::paintEvent(event);
        QStyleOptionComboBox option;
        initStyleOption(&option);
        const auto arrow = style()->subControlRect(QStyle::CC_ComboBox, &option, QStyle::SC_ComboBoxArrow, this);
        if (arrow.isEmpty()) return;
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(option.palette.color(QPalette::ButtonText), 1.3, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        const QPointF center = arrow.center();
        painter.drawPolyline(QPolygonF{center + QPointF(-3, -1), center + QPointF(0, 2), center + QPointF(3, -1)});
    }
};

struct DiffLines {
    qint64 before = 0;
    qint64 after = 0;
};

class DiffHunk {
public:
    bool advance_to_header(QStringView line) {
        static const QRegularExpression header(
            QStringLiteral("^@@ -(\\d+)(?:,(\\d+))? \\+(\\d+)(?:,(\\d+))? @@"));
        const auto match = header.matchView(line);
        before_left_ = after_left_ = 0;
        if (!match.hasMatch()) return false;
        before_ = match.capturedView(1).toInt();
        after_ = match.capturedView(3).toInt();
        before_left_ = match.capturedStart(2) < 0 ? 1 : match.capturedView(2).toInt();
        after_left_ = match.capturedStart(4) < 0 ? 1 : match.capturedView(4).toInt();
        return true;
    }

    bool has_remaining_lines() const { return before_left_ > 0 || after_left_ > 0; }

    DiffLines consume(QStringView line) {
        DiffLines numbers;
        if (line.startsWith(u' ') && before_left_ > 0 && after_left_ > 0) {
            numbers = {before_++, after_++};
            --before_left_;
            --after_left_;
        } else if (line.startsWith(u'-') && before_left_ > 0) {
            numbers.before = before_++;
            --before_left_;
        } else if (line.startsWith(u'+') && after_left_ > 0) {
            numbers.after = after_++;
            --after_left_;
        }
        return numbers;
    }

private:
    qint64 before_ = 0;
    qint64 after_ = 0;
    int before_left_ = 0;
    int after_left_ = 0;
};

QStringView paired_patch_path(QStringView patch, QStringView line) {
    if (!line.startsWith(u"--- a/")) return {};
    const auto next = (line.data() - patch.data()) + line.size() + 1;
    if (next >= patch.size()) return {};
    const auto following = patch.sliced(next);
    const auto end = following.indexOf(u'\n');
    const auto header = end < 0 ? following : following.first(end);
    return header.startsWith(u"+++ b/") && header.sliced(6) == line.sliced(6) ? line.sliced(6) : QStringView{};
}

QStringView saved_file_diff(QStringView patch, QStringView relative_path) {
    DiffHunk hunk;
    qsizetype start = -1;
    bool found_hunk = false;
    for (const QStringView line : patch.tokenize(u'\n')) {
        if (hunk.has_remaining_lines()) {
            hunk.consume(line);
            continue;
        }
        if (line.startsWith(u"@@ ")) {
            if (hunk.advance_to_header(line) && start >= 0) found_hunk = true;
            continue;
        }
        const auto path = paired_patch_path(patch, line);
        if (path.isEmpty()) continue;
        const qsizetype offset = line.data() - patch.data();
        if (start >= 0) return found_hunk ? patch.sliced(start, offset - start) : QStringView{};
        if (path == relative_path) start = offset;
    }
    return start >= 0 && found_hunk && !hunk.has_remaining_lines() ? patch.sliced(start) : QStringView{};
}

} // namespace

class ProjectCodeView final : public QPlainTextEdit {
public:
    enum class Preview { Message, File, Diff };
    using ReferenceLine = std::function<void(const QString&, qint64, bool, const QString&)>;

    explicit ProjectCodeView(QWidget* parent) : QPlainTextEdit(parent), gutter_(new QWidget(this)) {
        gutter_->setObjectName("ProjectLineNumbers");
        gutter_->setMouseTracking(true);
        gutter_->installEventFilter(this);
        gutter_->hide();
        connect(this, &QPlainTextEdit::updateRequest, this, [this](const QRect&, int dy) {
            if (dy && reference_button_) reference_button_->hide();
            gutter_->update();
        });
        connect(this, &QPlainTextEdit::blockCountChanged, this, [this] { update_gutter(); });
    }

    void set_reference_action(ReferenceLine action) {
        reference_line_ = std::move(action);
        viewport()->setMouseTracking(true);
        viewport()->installEventFilter(this);
        reference_button_ = new QToolButton(gutter_);
        reference_button_->setObjectName("ReferenceDiffLine");
        reference_button_->setText(QStringLiteral("+"));
        reference_button_->setAutoRaise(true);
        reference_button_->setFocusPolicy(Qt::NoFocus);
        reference_button_->setAccessibleName(tr("Reference line in chat"));
        reference_button_->setToolTip(tr("Reference line in chat"));
        reference_button_->hide();
        connect(reference_button_, &QToolButton::clicked, this, [this] {
            reference_line_at(hovered_block_);
        });
    }

    void set_preview(QString text, Preview preview = Preview::Message,
                     QMap<int, QString> paths = {}, QString scope = {}) {
        if (!image_.isNull()) {
            image_ = {};
            setAccessibleDescription({});
            setToolTip({});
        }
        if (reference_button_) reference_button_->hide();
        ++preview_revision_;
        pending_position_ = {};
        preview_ = preview;
        diff_paths_ = std::move(paths);
        diff_scope_ = std::move(scope);
        lines_.clear();
        hunks_.clear();
        largest_diff_line_ = 0;
        if (preview_ == Preview::Diff) {
            text.replace("\r\n", "\n");
            // Keep text-document separators inside a patch line from shifting its gutter number.
            text.replace(u'\r', u'\u240D');
            text.replace(u'\u2028', u'\u2424');
            text.replace(u'\u2029', u'\u00B6');
            read_diff_lines(text);
        }
        setPlainText(text);
        if (preview_ == Preview::Diff && diff_paths_.size() == 1 && !hunks_.isEmpty())
            hide_diff_preamble();
        update_gutter();
    }

    void set_image_preview(QImage image, const QSize& original) {
        set_preview({});
        image_ = std::move(image);
        const auto description = tr("Image preview, %1 × %2 pixels").arg(original.width()).arg(original.height());
        setAccessibleDescription(description);
        setToolTip(description);
        viewport()->update();
    }

    DiffLines diff_lines(int block) const {
        return block >= 0 && block < lines_.size() ? lines_.at(block) : DiffLines{};
    }

    void select_line(const QTextBlock& block) {
        auto cursor = QTextCursor(block);
        cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
        setTextCursor(cursor);
        centerCursor();
    }

    bool select_original_line(int number) {
        const auto line = std::find_if(lines_.cbegin(), lines_.cend(), [number](const DiffLines& candidate) {
            return candidate.before == number;
        });
        if (line == lines_.cend()) return false;
        select_line(document()->findBlockByNumber(static_cast<int>(line - lines_.cbegin())));
        return true;
    }

    bool has_hunks() const { return !hunks_.isEmpty(); }

    QJsonObject reading_position() const {
        if (!pending_position_.isEmpty()) return pending_position_;
        return {{"top", verticalScrollBar()->value()}, {"left", horizontalScrollBar()->value()},
                {"cursor", textCursor().position()}};
    }

    void restore_reading_position(const QJsonObject& position) {
        pending_position_ = position;
        apply_reading_position();
    }

    int selected_hunk() const {
        const int block = textCursor().blockNumber();
        const auto after = std::upper_bound(hunks_.cbegin(), hunks_.cend(), block);
        if (after == hunks_.cbegin()) return -1;
        const auto lines = diff_lines(block);
        return block == *std::prev(after) || lines.before > 0 || lines.after > 0
            ? static_cast<int>(after - hunks_.cbegin()) - 1 : -1;
    }

    int adjacent_hunk(bool next) const {
        const int block = textCursor().blockNumber();
        if (next) {
            const auto target = std::upper_bound(hunks_.cbegin(), hunks_.cend(), block);
            return target == hunks_.cend() ? -1 : *target;
        }
        const auto target = std::lower_bound(hunks_.cbegin(), hunks_.cend(), block);
        return target == hunks_.cbegin() ? -1 : *std::prev(target);
    }

    void move_to_hunk(bool next) {
        const int block = adjacent_hunk(next);
        if (block < 0) return;
        setTextCursor(QTextCursor(document()->findBlockByNumber(block)));
        centerCursor();
        setFocus(Qt::ShortcutFocusReason);
    }

protected:
    void paintEvent(QPaintEvent* event) override {
        QPlainTextEdit::paintEvent(event);
        if (image_.isNull()) return;
        const QRect available = viewport()->rect().adjusted(8, 8, -8, -8);
        if (available.isEmpty()) return;
        const auto size = image_.size();
        const auto fitted = size.width() > available.width() || size.height() > available.height()
            ? size.scaled(available.size(), Qt::KeepAspectRatio) : size;
        const QPoint origin(available.x() + (available.width() - fitted.width()) / 2,
                            available.y() + (available.height() - fitted.height()) / 2);
        QPainter painter(viewport());
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.drawImage(QRect(origin, fitted), image_);
    }

    void showEvent(QShowEvent* event) override {
        QPlainTextEdit::showEvent(event);
        apply_reading_position();
    }

    void resizeEvent(QResizeEvent* event) override {
        QPlainTextEdit::resizeEvent(event);
        if (reference_button_) reference_button_->hide();
        position_gutter();
    }

    void changeEvent(QEvent* event) override {
        QPlainTextEdit::changeEvent(event);
        if (gutter_ && (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange))
            update_gutter();
    }

    bool eventFilter(QObject* object, QEvent* event) override {
        if (object == gutter_ && event->type() == QEvent::Paint) {
            paint_gutter();
            return true;
        }
        if (object == gutter_ || object == viewport()) {
            if (reference_button_ && event->type() == QEvent::MouseMove)
                place_reference_button(static_cast<QMouseEvent*>(event)->position().toPoint().y());
            if (reference_button_ && event->type() == QEvent::Leave) reference_button_->hide();
        }
        return QPlainTextEdit::eventFilter(object, event);
    }

    void contextMenuEvent(QContextMenuEvent* event) override {
        const int block = event->reason() == QContextMenuEvent::Keyboard ? textCursor().blockNumber()
                                                                         : block_at_y(event->pos().y()).blockNumber();
        if (!reference_line_ || path_at(block).isEmpty()) {
            QPlainTextEdit::contextMenuEvent(event);
            return;
        }
        const auto revision = preview_revision_;
        std::unique_ptr<QMenu> menu(createStandardContextMenu());
        menu->addSeparator();
        auto* reference = menu->addAction(tr("Reference line in chat"));
        if (menu->exec(event->globalPos()) == reference && revision == preview_revision_) reference_line_at(block);
    }

private:
    void apply_reading_position() {
        if (pending_position_.isEmpty() || !isVisible()) return;
        QTimer::singleShot(0, this, [this, revision = preview_revision_] {
            if (revision != preview_revision_ || pending_position_.isEmpty() || !isVisible()) return;
            auto cursor = textCursor();
            cursor.setPosition(qBound(0, pending_position_.value("cursor").toInt(), document()->characterCount() - 1));
            setTextCursor(cursor);
            verticalScrollBar()->setValue(pending_position_.value("top").toInt());
            horizontalScrollBar()->setValue(pending_position_.value("left").toInt());
            pending_position_ = {};
        });
    }

    QString path_at(int block) const {
        const auto lines = diff_lines(block);
        if (lines.after <= 0 && lines.before <= 0) return {};
        const auto next = diff_paths_.upperBound(block);
        return next == diff_paths_.cbegin() ? QString{} : std::prev(next).value();
    }

    void reference_line_at(int block) {
        const auto path = path_at(block);
        if (path.isEmpty()) return;
        const auto lines = diff_lines(block);
        const bool before = lines.after <= 0;
        reference_line_(path, before ? lines.before : lines.after, before, diff_scope_);
    }

    QTextBlock block_at_y(int y) const {
        const auto block = cursorForPosition(QPoint(0, y)).block();
        if (!block.isValid()) return {};
        const auto area = blockBoundingGeometry(block).translated(contentOffset());
        return y >= area.top() && y < area.bottom() ? block : QTextBlock{};
    }

    void place_reference_button(int y) {
        const auto block = block_at_y(y);
        if (!block.isValid() || path_at(block.blockNumber()).isEmpty()) {
            reference_button_->hide();
            return;
        }
        const auto area = blockBoundingGeometry(block).translated(contentOffset());
        hovered_block_ = block.blockNumber();
        reference_button_->setGeometry(0, qRound(area.top()), kReferenceWidth, qRound(area.height()));
        reference_button_->show();
    }

    void hide_diff_preamble() {
        // Keep the full patch and block numbers for copying, line references and hunk staging.
        const auto first_hunk = document()->findBlockByNumber(hunks_.first());
        for (auto block = document()->begin(); block != first_hunk; block = block.next()) {
            const QString text = block.text();
            if (!text.startsWith("diff --git ") && !text.startsWith("index ") &&
                !text.startsWith("--- ") && !text.startsWith("+++ ")) continue;
            block.setVisible(false);
            block.setLineCount(0);
        }
        document()->markContentsDirty(0, first_hunk.position());
    }

    void read_diff_lines(const QString& text) {
        DiffHunk hunk;
        for (const QStringView line : QStringView(text).tokenize(u'\n')) {
            if (line.startsWith(u"@@ ") && hunk.advance_to_header(line))
                hunks_.append(static_cast<int>(lines_.size()));
            const DiffLines numbers = hunk.consume(line);
            largest_diff_line_ = qMax(largest_diff_line_, qMax(numbers.before, numbers.after));
            lines_.append(numbers);
        }
    }

    void update_gutter() {
        const qint64 last = preview_ == Preview::Diff ? largest_diff_line_ : blockCount();
        const int columns = preview_ == Preview::Diff ? 2 : 1;
        column_width_ = fontMetrics().horizontalAdvance(QString(QString::number(last).size(), u'9')) + 12;
        const int width = preview_ == Preview::Message || last == 0 ? 0 : columns * column_width_ + reference_width();
        if (viewportMargins().left() != width) setViewportMargins(width, 0, 0, 0);
        gutter_->setVisible(width > 0);
        position_gutter();
        gutter_->update();
    }

    int reference_width() const { return reference_button_ && !diff_paths_.isEmpty() ? kReferenceWidth : 0; }

    void position_gutter() {
        const auto area = viewport()->geometry();
        const int width = viewportMargins().left();
        gutter_->setGeometry(area.left() - width, area.top(), width, area.height());
    }

    void paint_gutter() {
        QPainter painter(gutter_);
        painter.fillRect(gutter_->rect(), palette().base());
        const QColor ink = palette().color(QPalette::Text);
        QColor rule = ink;
        rule.setAlpha(35);
        painter.setPen(rule);
        painter.drawLine(gutter_->width() - 1, 0, gutter_->width() - 1, gutter_->height());
        QColor number = ink;
        number.setAlpha(150);
        painter.setPen(number);
        painter.setFont(font());
        const int line_height = fontMetrics().height();
        for (auto block = firstVisibleBlock(); block.isValid(); block = block.next()) {
            const int top = qRound(blockBoundingGeometry(block).translated(contentOffset()).top());
            if (top >= gutter_->height()) break;
            if (top + line_height <= 0 || !block.isVisible()) continue;
            const auto draw = [&](qint64 value, int offset) {
                if (value > 0)
                    painter.drawText(QRect(offset, top, column_width_ - 6, line_height),
                                     Qt::AlignRight | Qt::AlignVCenter, QString::number(value));
            };
            if (preview_ == Preview::Diff) {
                const auto numbers = diff_lines(block.blockNumber());
                draw(numbers.before, reference_width());
                draw(numbers.after, reference_width() + column_width_);
            } else {
                draw(block.blockNumber() + 1, 0);
            }
        }
    }

    static constexpr int kReferenceWidth = 18;
    QWidget* gutter_;
    QToolButton* reference_button_ = nullptr;
    ReferenceLine reference_line_;
    Preview preview_ = Preview::Message;
    QList<DiffLines> lines_;
    QList<int> hunks_;
    QMap<int, QString> diff_paths_;
    QString diff_scope_;
    quint64 preview_revision_ = 0;
    QImage image_;
    QJsonObject pending_position_;
    int hovered_block_ = -1;
    qint64 largest_diff_line_ = 0;
    int column_width_ = 0;
};

namespace {
constexpr qint64 kMaxFileBytes = 2'000'000;
constexpr qint64 kMaxImageBytes = 16 * 1024 * 1024;
constexpr qint64 kMaxImagePixels = 12'000'000;
constexpr int kMaxPreviewSide = 1600;
constexpr qsizetype kMaxDiffBytes = 256 * 1024;
constexpr qsizetype kMaxScannedEntries = 50'000;
constexpr qsizetype kMaxIndexedPathChars = 4 * 1024 * 1024;
constexpr qsizetype kMaxSearchResults = 80;
constexpr int kFreshFileIndexMs = 1200;

const QStringList staged_commit_status{"diff", "--cached", "--raw", "-z", "--no-abbrev", "--no-relative",
                                       "--no-renames", "--ignore-submodules=none", "--"};

class DiffHighlighter final : public QSyntaxHighlighter {
public:
    explicit DiffHighlighter(ProjectCodeView* view)
        : QSyntaxHighlighter(view->document()), view_(view) {}

protected:
    void highlightBlock(const QString& line) override {
        const bool hunk_header = line.startsWith("@@ ");
        const auto numbers = view_->diff_lines(currentBlock().blockNumber());
        const bool change = (numbers.before > 0) != (numbers.after > 0);
        const auto palette = view_->palette();
        const bool light = palette.color(QPalette::Base).lightness() > 128;
        QTextCharFormat format;
        if (hunk_header) {
            format.setForeground(QColor(light ? "#3E5A87" : "#9CB4DD"));
        } else if (change) {
            const bool added = numbers.after > 0;
            format.setForeground(QColor(added ? (light ? "#1B622E" : "#B9E7B9")
                                             : (light ? "#902530" : "#F8BBBE")));
            format.setBackground(QColor(added ? (light ? "#E4F2E4" : "#273C2D")
                                             : (light ? "#FAE5E6" : "#492F35")));
        } else if (numbers.before == 0 && numbers.after == 0) {
            format.setForeground(palette.color(QPalette::PlaceholderText));
        } else {
            return;
        }
        setFormat(0, static_cast<int>(line.size()), format);
    }

private:
    const ProjectCodeView* view_;
};

bool private_part(const QString& part) {
    const QString name = part.toCaseFolded();
    static const QStringList exact = {".netrc", ".npmrc", ".pypirc", ".git-credentials", ".dockerconfigjson"};
    static const QStringList marks = {"secret", "credential", "api_key", "apikey", "api-key", "api_token",
                                      "access_token", "refresh_token", "bot_token", "private_key", "recovery",
                                      "key_rotation", "telegram_bot_state"};
    static const QStringList suffixes = {".pem", ".key", ".p12", ".pfx", ".gguf", ".safetensors"};
    if (exact.contains(name) || name.startsWith(".env")) return true;
    for (const auto& mark : marks) if (name.contains(mark)) return true;
    for (const auto& suffix : suffixes) if (name.endsWith(suffix)) return true;
    return false;
}

bool protected_part(const QString& part) {
    const QString name = part.toCaseFolded();
    static const QStringList names = {".git", ".hg", ".svn", ".obsidian", "vendor", "__pycache__", "logs",
                                      "backups", "results", "storage", "venv", ".venv", "node_modules", "qt-sdk",
                                      ".night_workspace", "gemini_workspace", ".pytest_cache", "build", "dist", "bin"};
    return names.contains(name) || name.startsWith("venv_") || name.startsWith(".venv-") ||
           name.startsWith("build-") || name.startsWith("build_") || name.startsWith("bin-");
}

bool within_root(const QString& root, const QString& candidate) {
    const auto cs =
#ifdef _WIN32
        Qt::CaseInsensitive;
#else
        Qt::CaseSensitive;
#endif
    const QString normalized = QDir::fromNativeSeparators(candidate);
    return normalized.startsWith(root.endsWith('/') ? root : root + '/', cs) && normalized.compare(root, cs) != 0;
}

bool is_link_or_reparse(const QString& path) {
    if (QFileInfo(path).isSymLink()) return true;
#ifdef _WIN32
    const DWORD attrs = GetFileAttributesW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(path).utf16()));
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT);
#else
    return false;
#endif
}

bool valid_part(const QString& part, const QString& previous) {
    static const QRegularExpression invalid_chars(QStringLiteral("[<>\"|?*]"));
    const QString lower = part.toCaseFolded();
    const QString base = lower.section('.', 0, 0);
    bool reserved = base == "con" || base == "prn" || base == "aux" || base == "nul";
    if ((base.startsWith("com") || base.startsWith("lpt")) && base.size() == 4 &&
        base[3] >= '1' && base[3] <= '9') reserved = true;
    return part != ".." && !part.endsWith(' ') && !part.endsWith('.') && !reserved &&
           !part.contains(invalid_chars) && !private_part(part) && !protected_part(part) &&
           !(previous == "var" && lower == "state");
}

// Keep the browser restricted to the same names and links as the file preview.
bool permitted_browser_path(const QString& root, const QString& path) {
    if (!within_root(root, path)) return false;
    QString previous;
    QString current = root;
    for (const QString& part : QDir(root).relativeFilePath(path).split('/')) {
        if (part.isEmpty() || !valid_part(part, previous)) return false;
        current += '/' + part;
        if (is_link_or_reparse(current)) return false;
        previous = part.toCaseFolded();
    }
    return true;
}

class ProjectFileFilter final : public QSortFilterProxyModel {
public:
    ProjectFileFilter(const QString& root, QObject* parent) : QSortFilterProxyModel(parent), root_(root) {}
protected:
    bool filterAcceptsRow(int row, const QModelIndex& parent) const override {
        const auto* model = qobject_cast<const QFileSystemModel*>(sourceModel());
        if (!model) return false;
        const QModelIndex index = model->index(row, 0, parent);
        const QFileInfo info = model->fileInfo(index);
        const QString path = QDir::fromNativeSeparators(info.absoluteFilePath());
        const auto cs =
#ifdef _WIN32
            Qt::CaseInsensitive;
#else
            Qt::CaseSensitive;
#endif
        // QFileSystemModel needs the root's ancestor chain to map the root index.
        if (path.compare(root_, cs) == 0 || root_.startsWith(path.endsWith('/') ? path : path + '/', cs)) return true;
        return permitted_browser_path(root_, path);
    }
private:
    QString root_;
};

class ProjectSearchResults final : public QListWidget {
public:
    using QListWidget::QListWidget;

protected:
    QStringList mimeTypes() const override { return {QStringLiteral("text/uri-list")}; }
    Qt::DropActions supportedDropActions() const override { return Qt::CopyAction; }
    QMimeData* mimeData(const QList<QListWidgetItem*>& items) const override {
        QList<QUrl> urls;
        for (auto* item : items) urls.append(QUrl::fromLocalFile(item->data(Qt::UserRole).toString()));
        auto* mime = new QMimeData;
        mime->setUrls(urls);
        return mime;
    }
};

QString scoped_path(const QString& root, const QString& input, QString& reason) {
    const QString relative = QDir::fromNativeSeparators(input.trimmed()).replace('\\', '/');
    if (root.isEmpty() || relative.isEmpty() || QDir::isAbsolutePath(relative) || relative.contains(':') ||
        relative.contains(QChar::Null)) {
        reason = "Choose a relative file path within the selected project.";
        return {};
    }
    const QStringList parts = relative.split('/');
    QString current = root;
    QString previous;
    for (const QString& part : parts) {
        if (part.isEmpty() || part == ".") continue;
        const QString lower = part.toCaseFolded();
        if (!valid_part(part, previous)) {
            reason = "This path is outside the permitted project files.";
            return {};
        }
        current += '/' + part;
        if (is_link_or_reparse(current)) {
            reason = "Links and junctions cannot be opened in the project inspector.";
            return {};
        }
        previous = lower;
    }
    const QFileInfo info(current);
    const QString canonical = QDir::fromNativeSeparators(info.canonicalFilePath());
    if (!info.isFile() || canonical.isEmpty() || !within_root(root, canonical)) {
        reason = "The selected file is unavailable or outside the project.";
        return {};
    }
    return canonical;
}

QString opened_handle_path(QFile& file) {
#ifdef _WIN32
    const intptr_t raw = _get_osfhandle(file.handle());
    if (raw == -1) return {};
    wchar_t path[32768];
    const DWORD n = GetFinalPathNameByHandleW(reinterpret_cast<HANDLE>(raw), path, 32768, FILE_NAME_NORMALIZED);
    if (!n || n >= 32768) return {};
    QString final = QString::fromWCharArray(path, static_cast<int>(n));
    if (final.startsWith("\\\\?\\UNC\\")) final = "\\\\" + final.mid(8);
    else if (final.startsWith("\\\\?\\")) final = final.mid(4);
    return QDir::fromNativeSeparators(final);
#elif defined(__linux__)
    return QDir::fromNativeSeparators(QFileInfo(QString("/proc/self/fd/%1").arg(file.handle())).canonicalFilePath());
#else
    return {};
#endif
}

QString task_change_path(const QString& root, const QString& input) {
    const QString relative = QDir::fromNativeSeparators(input).replace('\\', '/');
    if (root.isEmpty() || relative.isEmpty() || QDir::isAbsolutePath(relative) ||
        QDir::cleanPath(relative) != relative || relative.contains(':') ||
        relative.contains(QChar::Null) || relative.contains('\n') || relative.contains('\r') ||
        !permitted_browser_path(root, QDir(root).absoluteFilePath(relative))) return {};
    return relative;
}

bool is_git_object_id(const QByteArray& value) {
    static const QRegularExpression pattern(QStringLiteral("\\A(?:[a-f0-9]{40}|[a-f0-9]{64})\\z"));
    return pattern.match(QString::fromLatin1(value)).hasMatch();
}

QString read_task_patch(const QString& artifact_root, const QString& task_id, QString& reason) {
    reason = "Saved diff unavailable for this task.";
    static const QRegularExpression valid_task_id(QStringLiteral("\\A[0-9a-f]{12}\\z"));
    if (artifact_root.isEmpty() || !valid_task_id.match(task_id).hasMatch()) return {};
    const QString root = QDir::fromNativeSeparators(QFileInfo(artifact_root).canonicalFilePath());
    QString path_reason;
    QFile file(scoped_path(root, task_id + "/changes.diff", path_reason));
    if (file.fileName().isEmpty() || !file.open(QIODevice::ReadOnly) || !within_root(root, opened_handle_path(file)))
        return {};
    const QByteArray bytes = file.read(kMaxDiffBytes + 1);
    if (bytes.size() > kMaxDiffBytes) {
        reason = "Saved diff exceeds the 256 KB preview limit.";
        return {};
    }
    QStringDecoder decoder(QStringDecoder::Utf8);
    QString patch = decoder.decode(bytes);
    if (decoder.hasError() || bytes.contains('\0')) return {};
    return patch.replace("\r\n", "\n");
}
void configure_project_git(QProcess* process, const QString& root, const QStringList& arguments) {
    process->setWorkingDirectory(root);
#ifdef _WIN32
    process->setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* args) {
        args->flags |= CREATE_NO_WINDOW;
    });
#endif
    auto env = QProcessEnvironment::systemEnvironment();
    for (const auto* key : {"GIT_DIR", "GIT_WORK_TREE", "GIT_INDEX_FILE", "GIT_COMMON_DIR", "GIT_PREFIX"})
        env.remove(key);
    env.remove("GIT_GLOB_PATHSPECS");
    env.remove("GIT_NOGLOB_PATHSPECS");
    env.remove("GIT_ICASE_PATHSPECS");
    env.insert("GIT_LITERAL_PATHSPECS", "1");
    env.insert("GIT_OPTIONAL_LOCKS", "0");
    env.insert("GIT_TERMINAL_PROMPT", "0");
    env.insert("GIT_PAGER", "cat");
    process->setProcessEnvironment(env);
    process->setProgram("git");
    process->setArguments(QStringList{"--literal-pathspecs", "-c", "core.fsmonitor=false"} + arguments);
}

qsizetype text_patch_header_end(const QByteArray& patch) {
    const auto first = patch.indexOf('\n');
    if (first < 0 || !patch.startsWith("diff --git ")) return -1;
    const auto second = patch.indexOf('\n', first + 1);
    if (second < 0 || !patch.sliced(first + 1).startsWith("index ")) return -1;
    const auto third = patch.indexOf('\n', second + 1);
    if (third < 0 || !patch.sliced(second + 1).startsWith("--- ") ||
        patch.sliced(second + 1).startsWith("--- /dev/null")) return -1;
    const auto fourth = patch.indexOf('\n', third + 1);
    if (fourth < 0 || !patch.sliced(third + 1).startsWith("+++ ") ||
        patch.sliced(third + 1).startsWith("+++ /dev/null") ||
        !patch.sliced(fourth + 1).startsWith("@@ ") || patch.indexOf("\ndiff --git ", fourth) >= 0) return -1;
    return fourth + 1;
}

QByteArray single_hunk_patch(const QByteArray& patch, int hunk, bool reverse) {
    const auto header_end = text_patch_header_end(patch);
    if (hunk < 0 || header_end < 0) return {};
    auto start = header_end;
    while (hunk-- > 0) {
        const auto next = patch.indexOf("\n@@ ", start);
        if (next < 0) return {};
        start = next + 1;
    }
    const auto end = patch.indexOf("\n@@ ", start);
    const auto body = patch.indexOf('\n', start);
    if (body < 0) return {};
    static const QRegularExpression range(QStringLiteral("^@@ -(\\d+)(?:,(\\d+))? \\+(\\d+)(?:,(\\d+))? @@"));
    const auto match = range.match(QString::fromLatin1(patch.constData() + start, body - start));
    if (!match.hasMatch()) return {};
    const auto old_count = match.capturedStart(2) < 0 ? 1 : match.captured(2).toLongLong();
    const auto new_count = match.capturedStart(4) < 0 ? 1 : match.captured(4).toLongLong();
    auto old_start = match.captured(1).toLongLong();
    auto new_start = match.captured(3).toLongLong();
    // A single hunk has no shift from preceding changes. Zero-length ranges name a gap.
    const int shift = (old_count == 0 ? 1 : 0) - (new_count == 0 ? 1 : 0);
    if (reverse) old_start = new_start - shift;
    else new_start = old_start + shift;
    const auto header = QString("@@ -%1,%2 +%3,%4 @@").arg(old_start).arg(old_count).arg(new_start).arg(new_count);
    return patch.first(header_end) + header.toLatin1() +
           patch.sliced(body, end < 0 ? patch.size() - body : end + 1 - body);
}

} // namespace

bool permitted_mcp_entry(const QString& root, const QString& name) {
    return !name.contains('/') && !name.contains('\\') && valid_part(name, {}) &&
        name.compare("settings.ini", Qt::CaseInsensitive) != 0 &&
        name.compare("config.toml", Qt::CaseInsensitive) != 0 &&
        !is_link_or_reparse(QDir(root).filePath(name));
}

bool mcp_text_suffix(const QString& suffix) {
    static const QStringList textTypes = {"txt","md","rst","cpp","c","h","hpp","cs","py","js","mjs","tsx","ts",
        "jsx","go","java","rs","json","toml","yaml","yml","xml","html","css","csv","cmake","sql","sh","ps1"};
    return textTypes.contains(suffix.toLower());
}

QString scoped_mcp_text_file(const QString& root, const QString& absolute) {
    if (!QDir::isAbsolutePath(absolute)) return {};
    const auto relative = QDir(root).relativeFilePath(absolute);
    QString reason;
    const auto safe = scoped_path(root, relative, reason);
    const QFileInfo info(safe);
    if (safe.isEmpty() || !permitted_browser_path(root, safe) ||
        !permitted_mcp_entry(info.absolutePath(), info.fileName()) || info.size() > 128 * 1024) return {};
    if (!mcp_text_suffix(info.suffix())) return {};
    QFile file(safe);
    if (!file.open(QIODevice::ReadOnly) || !within_root(root, opened_handle_path(file))) return {};
    const auto bytes = file.read(128 * 1024 + 1);
    if (bytes.size() > 128 * 1024 || bytes.contains('\0') || !bytes.isValidUtf8()) return {};
    return safe;
}

struct ProjectFileSearch::Scan {
    std::atomic_bool cancelled{false};
    std::atomic_bool ready{false};
    QStringList paths;
    bool limited = false;

    void index(const QString& root) {
        QStringList folders{QString()};
        qsizetype entries = 0;
        qsizetype path_chars = 0;
        const QDir base(root);
        for (qsizetype i = 0; i < folders.size() && !cancelled.load(std::memory_order_relaxed); ++i) {
            const QString folder = folders.at(i);
            const QString absolute = folder.isEmpty() ? root : base.filePath(folder);
            if (!folder.isEmpty() && !permitted_browser_path(root, absolute)) continue;
            const QString parent = folder.section('/', -1).toCaseFolded();
            QDirIterator items(absolute, QDir::AllDirs | QDir::Files | QDir::Hidden | QDir::System |
                                            QDir::NoDotAndDotDot | QDir::NoSymLinks);
            while (!cancelled.load(std::memory_order_relaxed) && items.hasNext()) {
                const QFileInfo info = items.nextFileInfo();
                if (++entries > kMaxScannedEntries) {
                    limited = true;
                    return;
                }
                const auto name = info.fileName();
                if (!valid_part(name, parent) || name.contains(':') || name.contains('\\') || name.contains('\n') ||
                    name.contains('\r') || is_link_or_reparse(info.absoluteFilePath())) continue;
                const QString relative = folder.isEmpty() ? name : folder + '/' + name;
                path_chars += relative.size();
                if (path_chars > kMaxIndexedPathChars) {
                    limited = true;
                    return;
                }
                if (info.isDir()) folders.append(relative);
                else if (info.isFile()) paths.append(relative);
            }
        }
    }
};

struct ProjectFileSearch::Index {
    void set_root(const QString& next_root) {
        if (root == next_root) return;
        root = next_root;
        snapshot.reset();
        age.invalidate();
    }

    QString root;
    std::shared_ptr<const Scan> snapshot;
    QElapsedTimer age;
};

ProjectFileSearch::ProjectFileSearch(QLineEdit* input, QListWidget* results, QLabel* status, QObject* parent,
                                     std::shared_ptr<Index> index)
    : QObject(parent), input_(input), results_(results), status_(status), scan_timer_(new QTimer(this)),
      index_(index ? std::move(index) : std::make_shared<Index>()) {
    results_->setUniformItemSizes(true);
    results_->hide();
    status_->hide();
    input_->installEventFilter(this);
    scan_timer_->setInterval(35);
    connect(scan_timer_, &QTimer::timeout, this, [this] {
        if (scan_ && scan_->ready.load(std::memory_order_acquire)) refresh();
    });
    connect(input_, &QLineEdit::textChanged, this, &ProjectFileSearch::refresh);
    connect(input_, &QLineEdit::returnPressed, this, &ProjectFileSearch::open_match);
    connect(results_, &QListWidget::itemClicked, this, &ProjectFileSearch::open_match);
    connect(results_, &QListWidget::itemActivated, this, &ProjectFileSearch::open_match);
}

ProjectFileSearch::~ProjectFileSearch() { cancel_scan(); }

void ProjectFileSearch::set_project_root(const QString& root) {
    const auto canonical = QDir::fromNativeSeparators(QFileInfo(root).canonicalFilePath());
    if (canonical == root_) return;
    reset_results();
    root_ = QFileInfo(canonical).isDir() ? canonical : QString{};
    index_->set_root(root_);
    refresh();
}

void ProjectFileSearch::set_enabled(bool enabled) {
    if (enabled_ == enabled) return;
    enabled_ = enabled;
    refresh();
}

bool ProjectFileSearch::eventFilter(QObject* watched, QEvent* event) {
    if (watched == input_) {
        if (event->type() == QEvent::Show) refresh();
        else if (event->type() == QEvent::Hide) reset_results();
        else if (event->type() == QEvent::KeyPress) {
            const auto* key = static_cast<QKeyEvent*>(event);
            if (key->key() == Qt::Key_Escape && !input_->text().isEmpty()) {
                input_->clear();
                return true;
            }
            if (results_->isVisible() && results_->count() > 0 &&
                (key->key() == Qt::Key_Up || key->key() == Qt::Key_Down)) {
                const int step = key->key() == Qt::Key_Up ? -1 : 1;
                results_->setCurrentRow(qBound(0, results_->currentRow() + step, results_->count() - 1));
                return true;
            }
        }
    }
    return QObject::eventFilter(watched, event);
}

void ProjectFileSearch::cancel_scan() {
    scan_timer_->stop();
    if (!scan_) return;
    scan_->cancelled.store(true, std::memory_order_relaxed);
    scan_.reset();
}

void ProjectFileSearch::reset_results() {
    collect_scan();
    cancel_scan();
    rendered_query_.clear();
    results_->hide();
    results_->clear();
    status_->hide();
}

void ProjectFileSearch::collect_scan() {
    if (!scan_ || !scan_->ready.load(std::memory_order_acquire)) return;
    scan_timer_->stop();
    if (index_->root == root_) {
        index_->snapshot = std::move(scan_);
        index_->age.start();
    } else {
        scan_.reset();
    }
}

void ProjectFileSearch::open_match() {
    if (!enabled_ || !input_->isVisible() || root_.isEmpty()) return;
    if (const auto* item = results_->currentItem(); results_->isVisible() && item) {
        emit file_selected(item->text());
        return;
    }

    // An exact path should still work while the index is warming or out of date.
    const auto query = input_->text().trimmed();
    if (query.isEmpty()) return;
    QString reason;
    const auto path = scoped_path(root_, query, reason);
    if (!path.isEmpty()) emit file_selected(QDir(root_).relativeFilePath(path));
}

ProjectInspector::ProjectInspector(QWidget* parent, std::shared_ptr<ProjectFileSearch::Index> index) : QWidget(parent) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);
    auto* toolbar = new QFrame(this);
    toolbar->setObjectName("ProjectReviewBar");
    auto* row = new QHBoxLayout(toolbar);
    row->setContentsMargins(10, 3, 7, 4);
    row->setSpacing(4);
    path_input_ = new QLineEdit(this);
    path_input_->setObjectName("projectInspectorPath");
    path_input_->setAccessibleName("Project file path");
    path_input_->setPlaceholderText("File");
    path_input_->setReadOnly(true);
    const QColor icon_color("#858A94");
    browse_button_ = new QPushButton(IconLibrary::icon("folder", icon_color, 15), {}, toolbar);
    browse_button_->setObjectName("projectBrowserToggle");
    browse_button_->setCheckable(true);
    browse_button_->setProperty("toolbarAction", true);
    browse_button_->setAccessibleName(tr("Browse project files"));
    browse_button_->setToolTip(tr("Browse project files"));
    browse_button_->setFixedSize(28, 28);
    review_scope_ = new ReviewScopeComboBox(this);
    review_scope_->setObjectName("projectReviewScope");
    review_scope_->setAccessibleName(tr("Compare changes"));
    review_scope_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    review_scope_->setMinimumContentsLength(10);
    review_scope_->addItem(tr("Working tree"));
    review_scope_->hide();
    refresh_changes_ = new QPushButton(tr("Refresh"), this);
    refresh_changes_->setObjectName("projectChangesRefresh");
    refresh_changes_->setProperty("toolbarAction", true);
    refresh_changes_->setIcon(IconLibrary::icon("refresh", icon_color, 14));
    refresh_changes_->setText({});
    refresh_changes_->setToolTip(tr("Refresh changes"));
    refresh_changes_->setAccessibleName(tr("Refresh changes"));
    refresh_changes_->setFixedSize(28, 28);
    refresh_changes_->hide();
    index_action_ = new QPushButton(this);
    index_action_->setObjectName("ProjectIndexAction");
    index_action_->setProperty("toolbarAction", true);
    index_action_->hide();
    commit_action_ = new QPushButton(tr("Commit"), this);
    commit_action_->setObjectName("ProjectCommitAction");
    commit_action_->setProperty("toolbarAction", true);
    commit_action_->setToolTip(tr("Review and commit staged changes"));
    commit_action_->hide();
    row->addWidget(path_input_, 1);
    row->addWidget(review_scope_, 1);
    row->addWidget(index_action_);
    row->addWidget(commit_action_);
    row->addWidget(refresh_changes_);
    row->addWidget(browse_button_);
    layout->addWidget(toolbar);
    browser_ = new QWidget(this);
    browser_->setObjectName("projectBrowser");
    auto* browser_layout = new QVBoxLayout(browser_);
    browser_layout->setContentsMargins(10, 0, 8, 0);
    filter_input_ = new QLineEdit(browser_);
    filter_input_->setObjectName("projectBrowserFilter");
    filter_input_->setMinimumWidth(0);
    filter_input_->setPlaceholderText(tr("Search files or enter a path"));
    filter_input_->setAccessibleName(tr("Search files or enter a project-relative path"));
    filter_input_->setClearButtonEnabled(true);
    tree_ = new QTreeView(browser_);
    tree_->setObjectName("projectBrowserTree");
    tree_->setHeaderHidden(true);
    tree_->setMinimumWidth(0);
    tree_->setUniformRowHeights(true);
    tree_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    tree_->setDragDropMode(QAbstractItemView::DragOnly);
    tree_->setDefaultDropAction(Qt::CopyAction);
    browser_layout->addWidget(filter_input_);
    browser_layout->addWidget(tree_, 1);
    auto* search_status = new QLabel(browser_);
    search_status->setObjectName("Muted");
    search_status->setWordWrap(true);
    browser_layout->addWidget(search_status);
    auto* search_results = new ProjectSearchResults(browser_);
    search_results->setObjectName("projectBrowserResults");
    search_results->setAccessibleName(tr("Project file search results"));
    search_results->setSelectionMode(QAbstractItemView::ExtendedSelection);
    search_results->setDragDropMode(QAbstractItemView::DragOnly);
    search_results->setDefaultDropAction(Qt::CopyAction);
    browser_layout->addWidget(search_results, 1);
    file_search_ = new ProjectFileSearch(filter_input_, search_results, search_status, this, std::move(index));
    file_search_->set_enabled(false);
    connect(file_search_, &ProjectFileSearch::file_selected, this, [this](const QString& path) {
        open_relative_path(path);
    });
    browser_->setMinimumHeight(100);
    browser_->hide();
    layout->addWidget(browser_, 1);
    changes_ = new QTreeWidget(this);
    changes_->setObjectName("projectChanges");
    changes_->setAccessibleName(tr("Project changes"));
    changes_->setHeaderHidden(true);
    changes_->setUniformRowHeights(true);
    changes_->setIndentation(15);
    changes_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    update_change_list_height();
    changes_->hide();
    layout->addWidget(changes_);
    status_ = new QLabel("Select a project file to inspect.", this);
    status_->setObjectName("projectInspectorStatus");
    status_->setTextFormat(Qt::PlainText);
    status_->setWordWrap(true);
    status_->setContentsMargins(10, 0, 8, 0);
    status_->hide();
    layout->addWidget(status_);
    tabs_ = new QTabWidget(this);
    tabs_->setObjectName("projectInspectorTabs");
    tabs_->setDocumentMode(true);
    tabs_->tabBar()->setDrawBase(false);
    diff_ = new ProjectCodeView(tabs_);
    diff_->setObjectName("projectInspectorDiff");
    diff_->setReadOnly(true);
    diff_->set_reference_action([this](const QString& path, qint64 line, bool before, const QString& scope) {
        emit diff_line_referenced(path, line, before, scope);
    });
    content_ = new ProjectCodeView(tabs_);
    content_->setObjectName("projectInspectorFile");
    content_->setReadOnly(true);
    const QFont code_font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    for (auto* editor : {diff_, content_}) {
        editor->setFont(code_font);
        editor->setLineWrapMode(QPlainTextEdit::NoWrap);
    }
    diff_highlighter_ = new DiffHighlighter(diff_);
    tabs_->addTab(diff_, "Diff");
    tabs_->addTab(content_, "File");
    auto* navigation = new QWidget(tabs_);
    auto* navigation_row = new QHBoxLayout(navigation);
    navigation_row->setContentsMargins(0, 0, 0, 0);
    navigation_row->setSpacing(2);
    hunk_action_ = new QPushButton(navigation);
    hunk_action_->setObjectName("ProjectHunkAction");
    hunk_action_->setProperty("toolbarAction", true);
    navigation_row->addWidget(hunk_action_);
    const auto arrow = [this, navigation, navigation_row](bool next, const QString& name, const QString& label) {
        auto* button = new QToolButton(navigation);
        button->setObjectName(name);
        button->setArrowType(next ? Qt::DownArrow : Qt::UpArrow);
        button->setAutoRaise(true);
        button->setAccessibleName(label);
        button->setToolTip(label);
        navigation_row->addWidget(button);
        connect(button, &QToolButton::clicked, this, [this, next] { diff_->move_to_hunk(next); });
        return button;
    };
    auto* previous = arrow(false, "PreviousDiffHunk", tr("Previous change"));
    auto* next = arrow(true, "NextDiffHunk", tr("Next change"));
    navigation->setMinimumWidth(hunk_action_->fontMetrics().horizontalAdvance(tr("Unstage hunk")) +
                                previous->sizeHint().width() + next->sizeHint().width() + 24);
    navigation_row->setAlignment(Qt::AlignRight);
    tabs_->setCornerWidget(navigation);
    const auto update_navigation = [this, previous, next] {
        const bool show_arrows = tabs_->currentWidget() == diff_ && diff_->has_hunks();
        previous->setVisible(show_arrows);
        next->setVisible(show_arrows);
        previous->setEnabled(diff_->adjacent_hunk(false) >= 0);
        next->setEnabled(diff_->adjacent_hunk(true) >= 0);
        update_index_action();
    };
    connect(tabs_, &QTabWidget::currentChanged, this, update_navigation);
    connect(diff_, &QPlainTextEdit::textChanged, this, update_navigation);
    connect(diff_, &QPlainTextEdit::cursorPositionChanged, this, update_navigation);
    update_navigation();
    layout->addWidget(tabs_, 1);
    connect(browse_button_, &QPushButton::toggled, this, [this](bool visible) {
        if (visible && browse_action_) {
            const QSignalBlocker blocker(browse_button_);
            browse_button_->setChecked(false);
            browse_action_();
            return;
        }
        if (visible && working_changes_) {
            stop_diff();
            set_working_changes_visible(false);
            changes_->clear();
            diff_->set_preview({});
            content_->set_preview({});
            set_status({});
        }
        path_input_->setPlaceholderText(visible ? tr("Files") : tr("File"));
        browser_->setVisible(visible);
        update_browser_layout();
        reset_browser();
        if (!opened_file_.isEmpty()) emit file_preview_changed();
    });
    connect(tabs_, &QTabWidget::currentChanged, this, [this] {
        if (!opened_file_.isEmpty()) emit file_preview_changed();
    });
    connect(filter_input_, &QLineEdit::textChanged, this, [this] {
        tree_->setVisible(tree_->rootIndex().isValid() && filter_input_->text().trimmed().isEmpty());
    });
    connect(refresh_changes_, &QPushButton::clicked, this, [this] { refresh_review(); });
    connect(review_scope_, &QComboBox::activated, this, [this] { load_review(); });
    connect(index_action_, &QPushButton::clicked, this, [this] { change_index(false); });
    connect(commit_action_, &QPushButton::clicked, this, &ProjectInspector::commit_staged);
    connect(hunk_action_, &QPushButton::clicked, this, [this] { change_index(true); });
    connect(changes_, &QTreeWidget::currentItemChanged, this, &ProjectInspector::show_change);
    connect(changes_, &QTreeWidget::itemSelectionChanged, this, &ProjectInspector::update_index_action);
    connect(changes_, &QTreeWidget::itemExpanded, this, &ProjectInspector::update_change_list_height);
    connect(changes_, &QTreeWidget::itemCollapsed, this, &ProjectInspector::update_change_list_height);
}

ProjectInspector::~ProjectInspector() {
    stop_diff();
}

void ProjectInspector::changeEvent(QEvent* event) {
    QWidget::changeEvent(event);
    if (diff_highlighter_ && (event->type() == QEvent::StyleChange || event->type() == QEvent::PaletteChange))
        diff_highlighter_->rehighlight();
    if (changes_ && (event->type() == QEvent::StyleChange || event->type() == QEvent::FontChange))
        update_change_list_height();
}

void ProjectInspector::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    if (is_browsing() && !files_model_) reset_browser();
}

void ProjectInspector::hideEvent(QHideEvent* event) {
    release_browser();
    QWidget::hideEvent(event);
}

void ProjectInspector::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    if (is_browsing()) update_browser_layout();
}

void ProjectInspector::update_browser_layout() {
    const bool browsing_only = is_browsing() && opened_file_.isEmpty();
    tabs_->setVisible(!browsing_only);
    browser_->setMaximumHeight(browsing_only ? QWIDGETSIZE_MAX : qBound(100, height() / 3, 190));
}

void ProjectInspector::set_status(const QString& text) {
    status_->setText(text);
    status_->setVisible(!text.isEmpty());
}

bool ProjectInspector::is_browsing() const { return browse_button_->isChecked(); }
void ProjectInspector::show_browser() { browse_button_->setChecked(true); }
void ProjectInspector::hide_browser() { browse_button_->setChecked(false); }

void ProjectInspector::set_browse_action(std::function<void()> action) { browse_action_ = std::move(action); }

void ProjectInspector::focus_file_search(const QString& query) {
    show_browser();
    if (!query.isEmpty()) filter_input_->setText(query);
    filter_input_->setFocus(Qt::ShortcutFocusReason);
    filter_input_->selectAll();
}

QString ProjectInspector::reference_path(const QString& project_root, const QString& absolute_path) {
    if (project_root.isEmpty() || !QDir::isAbsolutePath(absolute_path)) return {};
    const QString root = QDir::fromNativeSeparators(QFileInfo(project_root).canonicalFilePath());
    if (root.isEmpty()) return {};
    const auto path = task_change_path(root, QDir(root).relativeFilePath(absolute_path));
    QString reason;
    return !path.isEmpty() && !scoped_path(root, path, reason).isEmpty() ? path : QString{};
}

QHash<QString, DiffStat> ProjectInspector::task_diff_stats(const QString& artifact_root, const QString& task_id) {
    QString reason;
    const QString patch = read_task_patch(artifact_root, task_id, reason);
    QHash<QString, DiffStat> stats;
    QStringView path;
    DiffHunk hunk;
    DiffStat current;
    const auto record_file = [&] {
        if (!path.isEmpty() && !hunk.has_remaining_lines() && (current.added || current.removed)) {
            auto& total = stats[path.toString()];
            total.added += current.added;
            total.removed += current.removed;
        }
    };
    for (const auto line : QStringView(patch).tokenize(u'\n')) {
        if (line.startsWith(u"@@ ")) {
            if (hunk.has_remaining_lines() || !hunk.advance_to_header(line)) {
                path = {};
                hunk = {};
            }
        } else if (hunk.has_remaining_lines()) {
            const auto lines = hunk.consume(line);
            if (lines.after > 0 && line.startsWith(u'+')) ++current.added;
            if (lines.before > 0 && line.startsWith(u'-')) ++current.removed;
        } else {
            const auto next_path = paired_patch_path(patch, line);
            if (next_path.isEmpty() && !line.startsWith(u"diff --git ")) continue;
            record_file();
            path = next_path;
            current = {};
        }
    }
    record_file();
    return stats;
}

void ProjectInspector::stop_diff() {
    ++generation_;
    if (!diff_process_) return;
    diff_process_->disconnect(this);
    if (diff_process_->state() != QProcess::NotRunning) {
        diff_process_->kill();
        diff_process_->waitForFinished(1000);
    }
    diff_process_->deleteLater();
    diff_process_ = nullptr;
}

void ProjectInspector::set_project_root(const QString& root) {
    stop_diff();
    opened_file_.clear();
    task_preview_ = false;
    task_review_ = {};
    branch_range_.clear();
    set_working_changes_visible(false);
    review_scope_->clear();
    review_scope_->addItem(tr("Working tree"));
    changes_->clear();
    const QString previous_root = root_;
    root_ = QDir::fromNativeSeparators(QFileInfo(root).canonicalFilePath());
    if (!QFileInfo(root_).isDir()) root_.clear();
    if (root_ != previous_root) commit_message_.clear();
    path_input_->clear();
    path_input_->setToolTip({});
    if (!is_browsing()) path_input_->setPlaceholderText("File");
    filter_input_->clear();
    diff_->set_preview({});
    content_->set_preview({});
    tabs_->setTabText(tabs_->indexOf(diff_), "Diff");
    tabs_->setTabText(tabs_->indexOf(content_), "File");
    tabs_->setTabVisible(tabs_->indexOf(content_), true);
    set_status(root_.isEmpty() ? "Project folder unavailable." : QString());
    update_browser_layout();
    reset_browser();
}

void ProjectInspector::release_browser() {
    file_search_->set_enabled(false);
    tree_->hide();
    tree_->setModel(nullptr);
    if (files_filter_) files_filter_->deleteLater();
    if (files_model_) files_model_->deleteLater();
    files_filter_ = nullptr;
    files_model_ = nullptr;
}

void ProjectInspector::reset_browser() {
    release_browser();
    if (!isVisible() || !is_browsing() || root_.isEmpty()) return;
    files_model_ = new QFileSystemModel(this);
    files_model_->setReadOnly(true);
    files_model_->setResolveSymlinks(false);
    files_model_->setOption(QFileSystemModel::DontUseCustomDirectoryIcons, true);
    files_model_->setFilter(QDir::AllDirs | QDir::Files | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    auto* filter = new ProjectFileFilter(root_, this);
    files_filter_ = filter;
    filter->setSourceModel(files_model_);
    connect(files_model_, &QFileSystemModel::directoryLoaded, this, [this](const QString& path) {
        if (sender() != files_model_ || !files_filter_ || QDir::cleanPath(path) != QDir::cleanPath(root_)) return;
        if (!tree_->rootIndex().isValid()) {
            const QModelIndex mapped = files_filter_->mapFromSource(files_model_->index(root_));
            if (mapped.isValid()) tree_->setRootIndex(mapped);
        }
        tree_->setVisible(tree_->rootIndex().isValid() && filter_input_->text().trimmed().isEmpty());
    });
    const QModelIndex root_index = files_model_->setRootPath(root_);
    tree_->setModel(filter);
    const QModelIndex mapped_root = filter->mapFromSource(root_index);
    if (mapped_root.isValid()) tree_->setRootIndex(mapped_root);
    connect(tree_->selectionModel(), &QItemSelectionModel::currentChanged, this, [this](const QModelIndex& index) {
        if (!files_model_ || !files_filter_) return;
        const QModelIndex source = files_filter_->mapToSource(index);
        const QString path = QDir::fromNativeSeparators(files_model_->filePath(source));
        if (!permitted_browser_path(root_, path) || files_model_->isDir(source)) return;
        open_relative_path(QDir(root_).relativeFilePath(path));
    });
    for (int column = 1; column < files_model_->columnCount(); ++column) tree_->hideColumn(column);
    tree_->setVisible(tree_->rootIndex().isValid() && filter_input_->text().trimmed().isEmpty());
    file_search_->set_project_root(root_);
    file_search_->set_enabled(true);
}

void ProjectFileSearch::refresh() {
    const auto query = input_->text().trimmed().replace('\\', '/');
    if (!enabled_ || !input_->isVisible() || query.isEmpty()) {
        reset_results();
        return;
    }
    if (root_.isEmpty()) {
        reset_results();
        status_->setText(tr("Project folder unavailable."));
        status_->show();
        return;
    }

    index_->set_root(root_);
    collect_scan();
    const bool query_changed = rendered_query_ != query;
    if (!scan_ && (!index_->snapshot || (query_changed && index_->age.hasExpired(kFreshFileIndexMs)))) {
        scan_ = std::make_shared<Scan>();
        QThreadPool::globalInstance()->start([scan = scan_, root = root_] {
            scan->index(root);
            scan->ready.store(true, std::memory_order_release);
        });
        scan_timer_->start();
    }
    const auto* selected = results_->currentItem();
    const auto selected_path = selected && !query_changed ? selected->text() : QString{};
    rendered_query_ = query;
    results_->clear();
    const auto snapshot = index_->snapshot;
    if (!snapshot) {
        results_->hide();
        status_->setText(tr("Indexing project files…"));
        status_->show();
        return;
    }

    struct Match {
        int rank;
        QString path;
    };
    QList<Match> matches;
    const auto terms = query.simplified().split(' ', Qt::SkipEmptyParts);
    for (const auto& path : snapshot->paths) {
        if (!std::all_of(terms.cbegin(), terms.cend(), [&path](const QString& term) {
                return path.contains(term, Qt::CaseInsensitive);
            })) continue;
        const auto basename = QStringView(path).sliced(path.lastIndexOf('/') + 1);
        const int rank = path == query ? 0 : path.compare(query, Qt::CaseInsensitive) == 0 ? 1 :
                         basename.startsWith(query, Qt::CaseInsensitive) ? 2 :
                         basename.contains(query, Qt::CaseInsensitive) ? 3 : 4;
        matches.append({rank, path});
    }
    const auto visible = qMin(kMaxSearchResults, matches.size());
    std::partial_sort(matches.begin(), matches.begin() + visible, matches.end(), [](const Match& a, const Match& b) {
        if (a.rank != b.rank) return a.rank < b.rank;
        const int folded = a.path.compare(b.path, Qt::CaseInsensitive);
        return folded == 0 ? a.path < b.path : folded < 0;
    });
    const QDir root(root_);
    int selected_row = 0;
    for (qsizetype i = 0; i < visible; ++i) {
        const QString& path = matches.at(i).path;
        if (path == selected_path) selected_row = static_cast<int>(i);
        auto* item = new QListWidgetItem(path, results_);
        item->setToolTip(path);
        item->setData(Qt::UserRole, root.filePath(path));
    }
    results_->setVisible(visible > 0);
    if (visible > 0) results_->setCurrentRow(selected_row);
    QString message;
    if (scan_ && visible == 0) message = tr("Indexing project files…");
    else if (snapshot->limited) message = visible == 0 ? tr("No matches in the scanned files. Search limit reached.")
                                                       : tr("Showing matches from the scanned files. Search limit reached.");
    else if (matches.isEmpty()) message = tr("No matching files.");
    else if (matches.size() > visible) message = tr("Showing %1 of %2 files. Refine the search.").arg(visible).arg(matches.size());
    status_->setText(message);
    status_->setVisible(!message.isEmpty());
}

QString ProjectInspector::load_project_file(const QString& relative_path) {
    QString reason;
    const QString path = scoped_path(root_, relative_path, reason);
    if (path.isEmpty()) { set_status(reason); return {}; }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) { set_status("Unable to open the selected file."); return {}; }
    const QString opened = opened_handle_path(file);
    if (opened.isEmpty() || !within_root(root_, opened)) {
        set_status(tr("The file is outside the permitted project files."));
        return {};
    }
    static const QList<QByteArray> raster_formats{"png", "jpeg", "bmp", "gif", "webp"};
    const auto suffix = QFileInfo(path).suffix().toLower().toLatin1();
    const bool raster = suffix == "jpg" || raster_formats.contains(suffix);
    const auto max_size = raster ? kMaxImageBytes : kMaxFileBytes;
    const auto size_warning = raster ? tr("Images above 16 MiB cannot be previewed.")
                                     : tr("Files above 2 MB cannot be previewed.");
    if (file.size() > max_size) {
        set_status(size_warning);
        return {};
    }
    auto bytes = file.read(max_size + 1);
    if (bytes.size() > max_size) {
        set_status(size_warning);
        return {};
    }
    if (raster) {
        QBuffer buffer(&bytes);
        buffer.open(QIODevice::ReadOnly);
        QImageReader reader(&buffer);
        reader.setDecideFormatFromContent(true);
        if (!raster_formats.contains(reader.format())) {
            set_status(tr("This image format is unavailable for preview."));
            return {};
        }
        const QSize original = reader.size();
        if (original.isEmpty() || qint64(original.width()) * original.height() > kMaxImagePixels) {
            set_status(tr("Image dimensions are invalid or exceed 12 megapixels."));
            return {};
        }
        if (original.width() > kMaxPreviewSide || original.height() > kMaxPreviewSide)
            reader.setScaledSize(original.scaled(kMaxPreviewSide, kMaxPreviewSide, Qt::KeepAspectRatio));
        reader.setAutoTransform(true);
        auto image = reader.read();
        if (image.isNull()) {
            set_status(tr("Unable to decode the selected image."));
            return {};
        }
        content_->set_image_preview(std::move(image), original);
    } else {
        if (bytes.contains('\0')) { set_status(tr("This binary file cannot be previewed.")); return {}; }
        QStringDecoder decoder(QStringDecoder::Utf8);
        const QString text = decoder.decode(bytes);
        if (decoder.hasError()) { set_status(tr("Only UTF-8 text files can be previewed.")); return {}; }
        content_->set_preview(text, ProjectCodeView::Preview::File);
    }
    const QString rel = QDir(root_).relativeFilePath(path);
    path_input_->setText(rel);
    path_input_->setToolTip(rel);
    set_status({});
    return rel;
}

void ProjectInspector::open_task_change(const QString& artifact_root, const QString& task_id,
                                       const QString& relative_path) {
    set_working_changes_visible(false);
    task_preview_ = true;
    task_review_ = {};
    hide_browser();
    stop_diff();
    diff_->set_preview({});
    content_->set_preview({});
    tabs_->setTabText(tabs_->indexOf(diff_), "Task diff");
    tabs_->setTabText(tabs_->indexOf(content_), tr("File"));
    tabs_->setTabVisible(tabs_->indexOf(content_), true);
    tabs_->setCurrentWidget(diff_);
    if (!is_browsing()) path_input_->setPlaceholderText("File");

    const QString relative = task_change_path(root_, relative_path);
    if (relative.isEmpty()) {
        path_input_->clear();
        path_input_->setToolTip({});
        set_status("This path is outside the permitted project files.");
        return;
    }

    path_input_->setText(relative);
    path_input_->setToolTip(relative);
    if (load_project_file(relative).isEmpty()) content_->set_preview(status_->text());
    set_status({});
    QString reason;
    const QString patch = read_task_patch(artifact_root, task_id, reason);
    const QStringView change = saved_file_diff(patch, relative);
    if (change.isEmpty()) {
        diff_->set_preview(reason);
    } else {
        task_review_ = {{"task_id", task_id}, {"file", relative}};
        diff_->set_preview(change.toString(), ProjectCodeView::Preview::Diff, {{0, relative}},
                           tr("saved task %1").arg(task_id));
    }
}

void ProjectInspector::open_task_patch(const QString& artifact_root, const QString& task_id,
                                       const QStringList& changed_paths) {
    set_working_changes_visible(false);
    task_preview_ = true;
    task_review_ = {};
    hide_browser();
    stop_diff();
    content_->set_preview({});
    path_input_->clear();
    path_input_->setToolTip({});
    if (!is_browsing()) path_input_->setPlaceholderText("Task changes");
    tabs_->setTabText(tabs_->indexOf(diff_), "Task diff");
    tabs_->setTabVisible(tabs_->indexOf(content_), false);
    tabs_->setCurrentWidget(diff_);
    set_status({});

    QString reason;
    const QString patch = read_task_patch(artifact_root, task_id, reason);
    QString preview;
    QMap<int, QString> paths;
    int start_block = 0;
    if (!patch.isEmpty()) {
        for (const auto& path : changed_paths) {
            const QString relative = task_change_path(root_, path);
            if (relative.isEmpty()) continue;
            const QStringView change = saved_file_diff(patch, relative);
            if (change.isEmpty()) continue;
            if (!preview.isEmpty() && !preview.endsWith('\n')) {
                preview += '\n';
                ++start_block;
            }
            paths.insert(start_block, relative);
            preview += change;
            start_block += static_cast<int>(change.count(u'\n'));
        }
    }
    if (preview.isEmpty()) {
        diff_->set_preview(reason);
        return;
    }
    if (paths.size() < changed_paths.size()) set_status("Some saved file changes are unavailable.");
    task_review_ = {{"task_id", task_id}, {"files", QJsonArray::fromStringList(paths.values())}};
    diff_->set_preview(std::move(preview), ProjectCodeView::Preview::Diff, std::move(paths),
                       tr("saved task %1").arg(task_id));
}

QJsonObject ProjectInspector::task_review_state() const {
    if (working_changes_) {
        if (!pending_working_review_.isEmpty()) return pending_working_review_;
        const auto* selected = changes_->currentItem();
        const bool has_file = selected && selected->parent();
        return {
            {"working", true},
            {"ref", review_scope_->currentData(Qt::UserRole + 1).toString()},
            {"file", has_file ? selected->text(0) : QString{}},
            {"kind", has_file ? selected->data(0, Qt::UserRole).toString() : QString{}},
            {"show_file", tabs_->currentWidget() == content_},
        };
    }
    if (!task_preview_ || task_review_.isEmpty() || is_browsing()) return {};
    auto state = task_review_;
    state.insert("diff_position", diff_->reading_position());
    if (tabs_->isTabVisible(tabs_->indexOf(content_))) {
        state.insert("file_position", content_->reading_position());
        state.insert("show_file", tabs_->currentWidget() == content_);
    }
    return state;
}

bool ProjectInspector::restore_task_review(const QString& artifact_root, const QJsonObject& state) {
    if (state.value("working").toBool()) {
        if (root_.isEmpty()) return false;
        hide_browser();
        task_preview_ = false;
        set_working_changes_visible(true);
        refresh_review(state);
        return true;
    }
    const auto task = state.value("task_id").toString();
    const auto file = state.value("file").toString();
    const auto saved_paths = state.value("files").toArray();
    if (task.isEmpty() || (file.isEmpty() && saved_paths.isEmpty())) return false;
    const auto root = root_;
    if (!file.isEmpty()) {
        open_task_change(artifact_root, task, file);
    } else {
        QStringList paths;
        for (const auto& value : saved_paths) {
            const auto path = value.toString();
            if (!path.isEmpty()) paths.append(path);
        }
        open_task_patch(artifact_root, task, paths);
    }
    if (task_review_.isEmpty()) {
        set_project_root(root);
        return false;
    }
    if (state.value("show_file").toBool() && tabs_->isTabVisible(tabs_->indexOf(content_)))
        tabs_->setCurrentWidget(content_);
    diff_->restore_reading_position(state.value("diff_position").toObject());
    content_->restore_reading_position(state.value("file_position").toObject());
    return true;
}

QJsonObject ProjectInspector::file_preview_state() const {
    if (opened_file_.isEmpty() || has_review()) return {};
    QJsonObject state{{"file", opened_file_}, {"show_diff", tabs_->currentWidget() == diff_},
                      {"browse", is_browsing()}, {"file_position", content_->reading_position()}};
    if (original_line_ > 0) {
        state.insert("original_line", original_line_);
        state.insert("against_index", diff_against_index_);
    }
    return state;
}

bool ProjectInspector::restore_file_preview(const QJsonObject& state) {
    const auto file = state.value("file").toString();
    if (file.isEmpty()) return false;
    browse_button_->setChecked(state.value("browse").toBool());
    open_file_preview(file, state.value("show_diff").toBool(), state.value("original_line").toInt(),
                      state.value("against_index").toBool());
    if (opened_file_.isEmpty()) return false;
    content_->restore_reading_position(state.value("file_position").toObject());
    return true;
}

void ProjectInspector::open_relative_path(const QString& relative_path, bool show_diff) {
    open_file_preview(relative_path, show_diff);
}

bool ProjectInspector::open_original_diff_line(const QString& relative_path, int line, bool against_index) {
    if (line < 1 || task_change_path(root_, relative_path) != relative_path || relative_path.isEmpty()) return false;
    hide_browser();
    open_file_preview(relative_path, true, line, against_index);
    return !opened_file_.isEmpty();
}

void ProjectInspector::open_file_preview(const QString& relative_path, bool show_diff, int original_line,
                                         bool against_index) {
    stop_diff();
    opened_file_.clear();
    original_line_ = 0;
    diff_against_index_ = false;
    set_working_changes_visible(false);
    task_preview_ = false;
    diff_->set_preview({});
    content_->set_preview({});
    tabs_->setTabText(tabs_->indexOf(diff_), "Diff");
    tabs_->setTabText(tabs_->indexOf(content_), "File");
    path_input_->clear();
    path_input_->setToolTip({});
    const bool original_diff = original_line > 0;
    const auto path = original_diff ? task_change_path(root_, relative_path) : relative_path;
    const auto preview = load_project_file(path);
    opened_file_ = original_diff ? path : preview;
    tabs_->setTabVisible(tabs_->indexOf(content_), !original_diff || !preview.isEmpty());
    update_browser_layout();
    if (!opened_file_.isEmpty()) {
        original_line_ = original_line;
        diff_against_index_ = original_diff && against_index;
        tabs_->setCurrentWidget(show_diff || preview.isEmpty() ? diff_ : content_);
        path_input_->setText(opened_file_);
        path_input_->setToolTip(opened_file_);
        set_status({});
        QStringList arguments{"--", opened_file_};
        if (!diff_against_index_) arguments.prepend("HEAD");
        show_git_diff(arguments, opened_file_, diff_against_index_ ? tr("unstaged changes") : tr("working tree"),
                      false, original_line_);
    }
    emit file_preview_changed();
}

void ProjectInspector::focus_file_line(int line) {
    if (opened_file_.isEmpty() || line < 1) return;
    const auto block = content_->document()->findBlockByNumber(line - 1);
    if (!block.isValid()) {
        set_status(tr("Line %1 is unavailable in this version of the file.").arg(line));
        return;
    }
    content_->select_line(block);
    emit file_preview_changed();
}

void ProjectInspector::set_working_changes_visible(bool visible) {
    working_changes_ = visible;
    if (!visible) pending_working_review_ = {};
    path_input_->setVisible(!visible);
    changes_->setVisible(visible);
    refresh_changes_->setVisible(visible);
    review_scope_->setVisible(visible);
    update_index_action();
}

void ProjectInspector::show_working_changes() {
    opened_file_.clear();
    hide_browser();
    task_preview_ = false;
    set_working_changes_visible(true);
    pending_working_review_ = {};
    review_scope_->setCurrentIndex(0);
    refresh_review();
}

void ProjectInspector::refresh_review(const QJsonObject& restore) {
    if (root_.isEmpty()) {
        set_status(tr("Project folder unavailable."));
        return;
    }
    const auto selection = restore.isEmpty() ? task_review_state() : restore;
    pending_working_review_ = selection;
    const auto prior_ref = selection.value("ref").toString();
    set_status(tr("Loading Git changes…"));
    changes_->setEnabled(false);
    update_index_action();
    review_scope_->setEnabled(false);
    read_git({"for-each-ref", "--format=%(refname)%09%(objectname)%09%(symref)", "refs/heads", "refs/remotes"},
             [this, prior_ref, selection](const QByteArray& output, bool ok, bool partial) {
        const QSignalBlocker block(review_scope_);
        review_scope_->clear();
        review_scope_->addItem(tr("Working tree"));
        if (ok || partial) {
            auto rows = output.split('\n');
            rows.removeLast();
            for (const auto& row : rows) {
                const auto fields = row.trimmed().split('\t');
                if (fields.size() != 2 || !is_git_object_id(fields[1])) continue;
                const auto ref = QString::fromUtf8(fields[0]);
                const auto branch = ref.startsWith("refs/heads/") ? ref.mid(11) : ref.mid(13);
                review_scope_->addItem(tr("Compare with %1").arg(branch), QString::fromLatin1(fields[1]));
                review_scope_->setItemData(review_scope_->count() - 1, ref, Qt::UserRole + 1);
            }
        }
        const int prior = prior_ref.isEmpty() ? 0 : review_scope_->findData(prior_ref, Qt::UserRole + 1);
        review_scope_->setCurrentIndex(qMax(0, prior));
        review_scope_->setEnabled(review_scope_->count() > 1);
        load_review(selection.value("file").toString(), selection.value("kind").toString(), {},
                    selection.value("show_file").toBool());
    });
}

void ProjectInspector::load_review(const QString& selected_path, const QString& selected_kind,
                                   const QSet<QString>& selected_files, bool show_file) {
    stop_diff();
    pending_working_review_ = {
        {"working", true},
        {"ref", review_scope_->currentData(Qt::UserRole + 1).toString()},
        {"file", selected_path},
        {"kind", selected_kind},
        {"show_file", show_file},
    };
    branch_range_.clear();
    review_scope_->setToolTip(review_scope_->currentText());
    changes_->setEnabled(false);
    staged_files_available_ = false;
    changes_->clear();
    update_index_action();
    update_change_list_height();
    path_input_->clear();
    path_input_->setToolTip({});
    path_input_->setPlaceholderText(tr("Working changes"));
    diff_->set_preview({});
    content_->set_preview({});
    tabs_->setTabVisible(tabs_->indexOf(content_), false);
    tabs_->setCurrentWidget(diff_);
    tabs_->setTabText(tabs_->indexOf(diff_), tr("Diff"));
    if (root_.isEmpty()) {
        set_status(tr("Project folder unavailable."));
        return;
    }
    const auto base = review_scope_->currentData().toString();
    if (!base.isEmpty()) {
        load_branch_changes(base, selected_path);
        return;
    }
    set_status(tr("Loading working changes…"));
    read_git({"rev-parse", "--show-prefix"}, [this, selected_path, selected_kind, selected_files, show_file]
             (QByteArray prefix, bool ok, bool truncated) {
        if (!ok || truncated) {
            set_status(tr("Git working changes are unavailable for this folder."));
            return;
        }
        if (prefix.endsWith('\n')) prefix.chop(1);
        if (prefix.endsWith('\r')) prefix.chop(1);
        read_git({"status", "--porcelain=v1", "-z", "--no-renames", "--untracked-files=all",
                  "--ignore-submodules=all", "--", "."},
                 [this, prefix, selected_path, selected_kind, selected_files, show_file]
                 (const QByteArray& status, bool status_ok, bool partial) {
            if (!status_ok && !partial) {
                set_status(tr("Could not read Git working changes."));
                return;
            }
            auto* staged = new QTreeWidgetItem({tr("Staged")});
            auto* unstaged = new QTreeWidgetItem({tr("Unstaged")});
            auto* untracked = new QTreeWidgetItem({tr("Untracked")});
            QTreeWidgetItem* preferred = nullptr;
            QTreeWidgetItem* same_file = nullptr;
            QHash<QString, QTreeWidgetItem*> restored;
            QList<QByteArray> entries = status.split('\0');
            // A final unterminated record can be cut off by the output limit.
            entries.removeLast();
            int listed_files = 0;
            bool limit_reached = false;
            for (const auto& entry : entries) {
                if (entry.size() < 4 || entry[2] != ' ' || !entry.sliced(3).startsWith(prefix)) continue;
                QStringDecoder decoder(QStringDecoder::Utf8);
                const auto path = task_change_path(root_, decoder.decode(entry.sliced(3 + prefix.size())));
                if (decoder.hasError() || path.isEmpty()) continue;
                if (++listed_files > 1000) {
                    limit_reached = true;
                    break;
                }
                const auto xy = entry.first(2);
                const bool conflicted = xy.contains('U') || xy == "AA" || xy == "DD";
                const auto add = [&](QTreeWidgetItem* group, const QString& kind) {
                    auto* item = new QTreeWidgetItem(group, {path});
                    item->setData(0, Qt::UserRole, kind);
                    item->setData(0, Qt::UserRole + 1, !conflicted);
                    item->setToolTip(0, path);
                    if (path == selected_path) {
                        if (!same_file) same_file = item;
                        if (kind == selected_kind) preferred = item;
                    }
                    if (selected_files.contains(path) && (!restored.contains(path) || kind == selected_kind))
                        restored.insert(path, item);
                };
                if (entry.startsWith("??")) add(untracked, "untracked");
                else {
                    if (entry[0] != ' ') add(staged, "staged");
                    if (entry[1] != ' ') add(unstaged, "unstaged");
                }
            }
            staged_files_available_ = staged->childCount() > 0;
            for (auto* group : {staged, unstaged, untracked}) {
                add_change_group(group);
            }
            if (!preferred) preferred = same_file;
            changes_->setEnabled(true);
            pending_working_review_ = {};
            if (auto* group = changes_->topLevelItem(0)) {
                if (!preferred && !restored.isEmpty()) preferred = restored.constBegin().value();
                changes_->setCurrentItem(preferred ? preferred : group->child(0));
                if (show_file && preferred && tabs_->isTabVisible(tabs_->indexOf(content_)))
                    tabs_->setCurrentWidget(content_);
                for (auto* item : restored) item->setSelected(true);
            } else {
                set_status(tr("No working changes in this project."));
            }
            if (partial || limit_reached) set_status(tr("Only part of the working changes is shown."));
        });
    });
}

void ProjectInspector::add_change_group(QTreeWidgetItem* group) {
    if (group->childCount() == 0) { delete group; return; }
    group->setFlags(group->flags() & ~Qt::ItemIsSelectable);
    const QColor label_color = palette().color(QPalette::PlaceholderText);
    group->setForeground(0, label_color);
    const auto file_icon = IconLibrary::icon("file", label_color, 14);
    for (int i = 0; i < group->childCount(); ++i) group->child(i)->setIcon(0, file_icon);
    changes_->addTopLevelItem(group);
    group->setExpanded(true);
}

void ProjectInspector::update_change_list_height() {
    int rows = 0;
    for (int i = 0; i < changes_->topLevelItemCount(); ++i) {
        const auto* group = changes_->topLevelItem(i);
        rows += 1 + (group->isExpanded() ? group->childCount() : 0);
    }
    const int row_height = qMax(changes_->fontMetrics().height() + 4, changes_->sizeHintForRow(0));
    changes_->setMaximumHeight(qBound(40, rows * row_height + 2 * changes_->frameWidth() + 4, 170));
}

void ProjectInspector::load_branch_changes(const QString& base, const QString& selected_path) {
    set_status(tr("Loading branch changes…"));
    read_git({"rev-parse", "--verify", "HEAD^{commit}"}, [this, base, selected_path](const QByteArray& output, bool ok, bool) {
        const auto head = output.trimmed();
        if (!ok || !is_git_object_id(head)) {
            set_status(tr("The current branch has no commit to compare."));
            return;
        }
        branch_range_ = base + "..." + QString::fromLatin1(head);
        read_git({"diff", "--relative", "--name-only", "-z", "--no-renames", "--no-ext-diff", "--no-textconv",
                  "--ignore-submodules=all", branch_range_, "--", "."},
                 [this, selected_path](const QByteArray& output, bool ok, bool partial) {
            if (!ok && !partial) {
                set_status(tr("Could not compare these branches. Check that they share history."));
                return;
            }
            auto* group = new QTreeWidgetItem({tr("Branch changes")});
            QTreeWidgetItem* preferred = nullptr;
            auto paths = output.split('\0');
            paths.removeLast();
            for (const auto& entry : paths) {
                QStringDecoder decoder(QStringDecoder::Utf8);
                const auto path = task_change_path(root_, decoder.decode(entry));
                if (decoder.hasError() || path.isEmpty()) continue;
                if (group->childCount() >= 1000) { partial = true; break; }
                auto* item = new QTreeWidgetItem(group, {path});
                item->setData(0, Qt::UserRole, "branch");
                item->setToolTip(0, path);
                if (path == selected_path) preferred = item;
            }
            add_change_group(group);
            changes_->setEnabled(true);
            pending_working_review_ = {};
            if (auto* first = changes_->topLevelItem(0)) changes_->setCurrentItem(preferred ? preferred : first->child(0));
            else set_status(tr("No committed changes since the common base in this project."));
            if (partial) set_status(tr("Only part of the branch changes is shown."));
        });
    });
}

void ProjectInspector::show_change(QTreeWidgetItem* item) {
    update_index_action();
    if (!item || !item->parent()) return;
    const auto path = task_change_path(root_, item->text(0));
    if (path.isEmpty()) return;
    stop_diff();
    const auto kind = item->data(0, Qt::UserRole).toString();
    path_input_->setText(path);
    path_input_->setToolTip(path);
    content_->set_preview({});
    diff_->set_preview({});
    if (kind == "branch") {
        set_status({});
        tabs_->setTabVisible(tabs_->indexOf(content_), false);
        tabs_->setTabText(tabs_->indexOf(diff_), tr("Diff"));
        tabs_->setCurrentWidget(diff_);
        show_git_diff({branch_range_, "--", path}, path,
                      tr("branch comparison %1…%2").arg(branch_range_.section("...", 0, 0).left(12),
                                                        branch_range_.section("...", 1, 1).left(12)));
        return;
    }
    tabs_->setTabText(tabs_->indexOf(content_), tr("File"));
    const bool available = !load_project_file(path).isEmpty();
    tabs_->setTabVisible(tabs_->indexOf(content_), available || kind == "untracked");
    if (kind == "untracked") {
        if (!available) content_->set_preview(status_->text());
        tabs_->setCurrentWidget(content_);
        return;
    }
    set_status({});
    tabs_->setTabText(tabs_->indexOf(diff_), tr("Diff"));
    tabs_->setCurrentWidget(diff_);
    auto args = QStringList{"--", path};
    if (kind == "staged") args.prepend("--cached");
    show_git_diff(args, path, kind == "staged" ? tr("staged changes") : tr("unstaged changes"),
                  item->data(0, Qt::UserRole + 1).toBool());
}

ProjectInspector::IndexSelection ProjectInspector::index_selection() const {
    const auto items = changes_->selectedItems();
    if (items.isEmpty()) return {};
    IndexSelection result;
    result.unstage = items.first()->data(0, Qt::UserRole).toString() == "staged";
    for (const auto* item : items) {
        const auto kind = item->data(0, Qt::UserRole).toString();
        if ((kind != "staged" && kind != "unstaged" && kind != "untracked") ||
            !item->data(0, Qt::UserRole + 1).toBool() || (kind == "staged") != result.unstage) return {};
        result.paths.append(item->text(0));
    }
    return result;
}

void ProjectInspector::update_index_action() {
    const bool working = working_changes_ && review_scope_->currentData().toString().isEmpty();
    const auto selection = working ? index_selection() : IndexSelection{};
    const auto count = selection.paths.size();
    const bool applicable = count > 0;
    index_action_->setVisible(working && (applicable || changes_->selectedItems().size() > 1));
    index_action_->setEnabled(applicable && changes_->isEnabled() && !index_process_);
    commit_action_->setVisible(working && staged_files_available_);
    commit_action_->setEnabled(working && staged_files_available_ && changes_->isEnabled() && !index_process_);
    const auto* current = changes_->currentItem();
    const bool hunk_applicable = count == 1 && current && current->text(0) == selection.paths.first() &&
                                 current->isSelected() && diff_->has_hunks() && !index_diff_.isEmpty() &&
                                 tabs_->currentWidget() == diff_;
    hunk_action_->setVisible(hunk_applicable);
    hunk_action_->setEnabled(hunk_applicable && index_action_->isEnabled() && diff_->selected_hunk() >= 0);
    if (!applicable) {
        index_action_->setText(tr("Stage"));
        index_action_->setToolTip(tr("Select staged files or select unstaged and untracked files."));
        return;
    }
    index_action_->setText(count == 1 ? (selection.unstage ? tr("Unstage") : tr("Stage"))
                                      : (selection.unstage ? tr("Unstage %1") : tr("Stage %1")).arg(count));
    index_action_->setToolTip(selection.unstage ? tr("Remove the selected files from the Git index")
                                                : tr("Stage working changes for the selected files"));
    hunk_action_->setText(selection.unstage ? tr("Unstage hunk") : tr("Stage hunk"));
    hunk_action_->setToolTip(tr("Select a line or use the arrows to choose a hunk."));
}

void ProjectInspector::change_index(bool hunk_only) {
    if (index_process_ || !working_changes_ || !changes_->isEnabled() || !review_scope_->currentData().toString().isEmpty())
        return;
    const auto selection = index_selection();
    if (selection.paths.isEmpty() || (hunk_only && !hunk_action_->isEnabled())) return;
    const QString root = root_;
    QByteArray pathspecs;
    for (const auto& path : selection.paths) {
        const auto verified = task_change_path(root, path);
        if (verified.isEmpty() || verified != path) {
            set_status(tr("A selected path is outside the permitted project files. Refresh the list."));
            return;
        }
        pathspecs.append(path.toUtf8());
        pathspecs.append('\0');
    }
    const bool unstage = selection.unstage;
    const auto finish = [this, root, selection](bool ok, const QByteArray&, const QString& detail) {
        if (!working_changes_ || root_ != root || !review_scope_->currentData().toString().isEmpty()) return;
        if (!ok) {
            set_status(detail.isEmpty() ? tr("Git could not update the index.") : detail);
            return;
        }
        const auto* selected = changes_->currentItem();
        const QString file = selected && selected->parent() ? selected->text(0) : selection.paths.first();
        const bool affected = selection.paths.contains(file);
        const QString kind = affected ? (selection.unstage ? QStringLiteral("unstaged") : QStringLiteral("staged"))
                                      : selected->data(0, Qt::UserRole).toString();
        const bool same_selection = selection.paths.size() > 1 && index_selection().paths == selection.paths;
        const auto restore = same_selection ? QSet<QString>(selection.paths.cbegin(), selection.paths.cend()) : QSet<QString>{};
        load_review(file, kind, restore);
    };
    if (!hunk_only) {
        const auto count = selection.paths.size();
        set_status(count == 1 ? (unstage ? tr("Unstaging file…") : tr("Staging file…"))
                              : (unstage ? tr("Unstaging %1 files…") : tr("Staging %1 files…")).arg(count));
        auto arguments = unstage ? QStringList{"reset", "-q"} : QStringList{"add", "-A"};
        arguments.append({"--pathspec-from-file=-", "--pathspec-file-nul"});
        run_index_git(root, arguments, pathspecs, finish);
        return;
    }
    const auto patch = single_hunk_patch(index_diff_, diff_->selected_hunk(), unstage);
    if (patch.isEmpty()) return;
    set_status(unstage ? tr("Unstaging hunk…") : tr("Staging hunk…"));
    run_index_git(root, index_diff_arguments_, {},
                  [this, root, snapshot = index_diff_, patch, unstage, finish]
                  (bool ok, const QByteArray& current, const QString& detail) {
        if (!ok || current != snapshot) {
            if (index_diff_ == snapshot && root_ == root) {
                index_diff_.clear();
                update_index_action();
            }
            finish(false, {}, !ok && !detail.isEmpty() ? detail : tr("The diff changed. Refresh and select the hunk again."));
            return;
        }
        QStringList args{"-c", "apply.ignoreWhitespace=no", "apply", "--cached", "--whitespace=nowarn"};
        if (unstage) args.append("--reverse");
        args.append("-");
        run_index_git(root, args, patch, finish);
    });
}

void ProjectInspector::commit_staged() {
    if (!commit_action_->isEnabled() || !commit_action_->isVisible()) return;
    const QString root = root_;
    set_status(tr("Reading staged changes…"));
    run_index_git(root, {"rev-parse", "--show-prefix"}, {},
                  [this, root](bool ok, const QByteArray& output, const QString& detail) {
        if (root_ != root || !commit_action_->isVisible()) return;
        if (!ok) {
            set_status(detail.isEmpty() ? tr("Could not resolve the Git project folder.") : detail);
            return;
        }
        auto prefix = output;
        if (prefix.endsWith('\n')) prefix.chop(1);
        if (prefix.endsWith('\r')) prefix.chop(1);
        run_index_git(root, staged_commit_status, {},
                      [this, root, prefix](bool read, const QByteArray& snapshot, const QString& error) {
            if (root_ != root || !commit_action_->isVisible()) return;
            if (!read) {
                set_status(error.isEmpty() ? tr("Could not read the full staged file list.") : error);
                return;
            }
            review_commit(root, prefix, snapshot);
        });
    });
}

void ProjectInspector::review_commit(const QString& root, const QByteArray& prefix, const QByteArray& snapshot) {
    if (snapshot.isEmpty()) {
        load_review();
        return;
    }
    const auto records = snapshot.split('\0');
    if (!records.last().isEmpty() || records.size() % 2 != 1) {
        set_status(tr("Could not verify the staged file list."));
        return;
    }
    QStringList files;
    for (qsizetype i = 0; i + 1 < records.size(); i += 2) {
        const auto& header = records.at(i);
        const auto& path = records.at(i + 1);
        if (!header.startsWith(':') || header.endsWith(" U")) {
            set_status(tr("Resolve the unmerged files before committing."));
            return;
        }
        QStringDecoder decoder(QStringDecoder::Utf8);
        const auto relative = path.startsWith(prefix) ? decoder.decode(path.sliced(prefix.size())) : QString{};
        if (decoder.hasError() || task_change_path(root, relative).isEmpty()) {
            set_status(tr("The index includes staged files outside this project’s review."));
            return;
        }
        files.append(relative);
    }
    if (files.isEmpty()) return;
    set_status({});

    QDialog dialog(this);
    dialog.setObjectName("ProjectCommitDialog");
    dialog.setWindowTitle(tr("Commit staged changes"));
    dialog.resize(470, 330);
    auto* layout = new QVBoxLayout(&dialog);
    auto* summary = new QLabel(files.size() == 1 ? tr("1 staged file") : tr("%1 staged files").arg(files.size()), &dialog);
    layout->addWidget(summary);
    auto* list = new QListWidget(&dialog);
    list->setObjectName("ProjectCommitFiles");
    list->setAccessibleName(tr("Staged files"));
    list->addItems(files);
    layout->addWidget(list, 1);
    auto* message = new QPlainTextEdit(&dialog);
    message->setObjectName("ProjectCommitMessage");
    message->setAccessibleName(tr("Commit message"));
    message->setPlaceholderText(tr("Commit message"));
    message->setPlainText(commit_message_);
    layout->addWidget(message, 1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, &dialog);
    auto* confirm = buttons->addButton(tr("Commit"), QDialogButtonBox::AcceptRole);
    const auto update = [message, confirm] { confirm->setEnabled(!message->toPlainText().trimmed().isEmpty()); };
    connect(message, &QPlainTextEdit::textChanged, &dialog, update);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    update();
    message->setFocus(Qt::OtherFocusReason);

    const bool accepted = dialog.exec() == QDialog::Accepted;
    if (root_ != root || !commit_action_->isVisible()) return;
    commit_message_ = message->toPlainText().trimmed();
    if (!accepted || commit_message_.isEmpty() || index_process_) return;
    set_status(tr("Checking staged changes…"));
    run_index_git(root, staged_commit_status, {},
                  [this, root, snapshot, message = commit_message_](bool ok, const QByteArray& now, const QString& detail) {
        if (root_ != root || !commit_action_->isVisible()) return;
        if (!ok || now != snapshot) {
            set_status(!ok && !detail.isEmpty() ? detail : tr("Staged changes have changed. Review them again before committing."));
            return;
        }
        set_status(tr("Creating local commit…"));
        run_index_git(root, {"commit", "--no-status", "-F", "-"}, message.toUtf8() + '\n',
                      [this, root](bool committed, const QByteArray&, const QString& error) {
            if (root_ != root) return;
            if (committed) commit_message_.clear();
            if (!working_changes_ || !review_scope_->currentData().toString().isEmpty()) return;
            if (!committed) {
                set_status(error.isEmpty() ? tr("Git could not create the commit.") : error);
                return;
            }
            load_review();
            set_status(tr("Local commit created."));
        });
    });
}

void ProjectInspector::run_index_git(const QString& root, const QStringList& arguments, const QByteArray& input,
                                     std::function<void(bool, const QByteArray&, const QString&)> completed) {
    auto* process = new QProcess(this);
    index_process_ = process;
    update_index_action();
    configure_project_git(process, root, arguments);
    auto error = std::make_shared<QByteArray>();
    auto output = std::make_shared<QByteArray>();
    const auto drain = [process, error, output] {
        const auto bytes = process->readAllStandardError();
        if (error->size() < 512) error->append(bytes.first(qMin<qsizetype>(512 - error->size(), bytes.size())));
        const auto stdout_chunk = process->readAllStandardOutput();
        if (output->size() <= kMaxDiffBytes)
            output->append(stdout_chunk.first(qMin<qsizetype>(kMaxDiffBytes + 1 - output->size(), stdout_chunk.size())));
    };
    const auto finish = [this, process, error, output, drain, completed](bool ok) {
        drain();
        index_process_ = nullptr;
        process->deleteLater();
        update_index_action();
        completed(ok && output->size() <= kMaxDiffBytes, *output, QString::fromUtf8(*error).simplified().left(240));
    };
    connect(process, &QProcess::readyReadStandardError, this, drain);
    connect(process, &QProcess::readyReadStandardOutput, this, drain);
    connect(process, &QProcess::started, this, [process, input] {
        if (!input.isEmpty()) process->write(input);
        process->closeWriteChannel();
    });
    connect(process, &QProcess::finished, this, [finish](int code, QProcess::ExitStatus status) {
        finish(code == 0 && status == QProcess::NormalExit);
    });
    connect(process, &QProcess::errorOccurred, this, [finish](QProcess::ProcessError error_code) {
        if (error_code == QProcess::FailedToStart) finish(false);
    });
    if (arguments.value(0) == "diff") {
        QTimer::singleShot(5000, process, [process] {
            if (process->state() != QProcess::NotRunning) process->kill();
        });
    }
    process->start();
}

void ProjectInspector::show_git_diff(const QStringList& arguments, const QString& path, const QString& scope,
                                     bool indexable, int original_line) {
    index_diff_.clear();
    diff_->set_preview("Loading Git diff…");
    const auto command = QStringList{"diff", "--no-ext-diff", "--no-textconv", "--no-renames",
                                     "--no-color", "--no-relative", "--src-prefix=a/", "--dst-prefix=b/"} + arguments;
    read_git(command, [this, path, scope, command, indexable, original_line](const QByteArray& output, bool ok, bool truncated) {
        if (truncated) set_status(tr("Diff truncated at 256 KB."));
        if (output.isEmpty() && ok) {
            diff_->set_preview(tr("No tracked changes for this file."));
        } else if (ok || truncated) {
            QStringDecoder decode(QStringDecoder::Utf8);
            const QString display = decode.decode(output);
            if (ok && !truncated && !decode.hasError() && indexable && text_patch_header_end(output) >= 0) {
                index_diff_ = output;
                index_diff_arguments_ = command;
            }
            diff_->set_preview(display, ProjectCodeView::Preview::Diff, {{0, path}}, scope);
            if (original_line > 0 && !diff_->select_original_line(original_line)) {
                set_status(tr("Original line %1 is unavailable in this diff.").arg(original_line));
            }
        } else {
            diff_->set_preview({});
            set_status(tr("Git diff is unavailable."));
        }
    });
}

void ProjectInspector::read_git(const QStringList& arguments, std::function<void(QByteArray, bool, bool)> completed) {
    stop_diff();
    auto* proc = new QProcess(this);
    diff_process_ = proc;
    const quint64 generation = generation_;
    configure_project_git(proc, root_, arguments);
    auto captured = std::make_shared<QByteArray>();
    auto truncated = std::make_shared<bool>(false);
    auto drain = [proc, captured, truncated]() {
        const QByteArray next = proc->readAllStandardOutput();
        const qsizetype available = kMaxDiffBytes - captured->size();
        if (available > 0) captured->append(next.constData(), qMin(available, next.size()));
        proc->readAllStandardError();
        if (next.size() > available) {
            *truncated = true;
            proc->kill();
        }
    };
    connect(proc, &QProcess::readyReadStandardOutput, this, drain);
    connect(proc, &QProcess::readyReadStandardError, this, [proc]() { proc->readAllStandardError(); });
    connect(proc, &QProcess::finished, this, [this, proc, captured, drain, truncated, generation, completed]
            (int code, QProcess::ExitStatus state) {
        drain();
        if (generation == generation_ && diff_process_ == proc) {
            diff_process_ = nullptr;
            completed(*captured, state == QProcess::NormalExit && code == 0, *truncated);
        }
        proc->deleteLater();
    });
    connect(proc, &QProcess::errorOccurred, this, [this, proc, generation, completed](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart) return;
        if (generation == generation_ && diff_process_ == proc) {
            diff_process_ = nullptr;
            completed({}, false, false);
        }
        proc->deleteLater();
    });
    QTimer::singleShot(5000, proc, [proc]() { if (proc->state() != QProcess::NotRunning) proc->kill(); });
    proc->start();
}

} // namespace aidu::ui
