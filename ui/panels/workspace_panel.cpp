#include "ui/panels/workspace_panel.hpp"
#include "ui/panels/chat_provider_panel.hpp"
#include <QDateTime>
#include "ui/ipc/git_mcp.hpp"
#include "ui/shell/project_profile.hpp"
#include <QMessageBox>
#include "ui/animation/animation_engine.hpp"
#include <QVariantAnimation>
#include "ui/theme/icon_library.hpp"
#include "ui/theme/theme_tokens.hpp"
#ifdef AIDU_HAS_MULTIMEDIA
#include "ui/audio/voice_audio.hpp"
#endif

#include <QAbstractTextDocumentLayout>
#include <QAction>
#include <QApplication>
#include <QBuffer>
#include <QCheckBox>
#include <QClipboard>
#include <QCryptographicHash>
#include <QDir>
#include <QEvent>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QHideEvent>
#include <QImageReader>
#include <QMimeDatabase>
#include <QFrame>
#include <QFormLayout>
#include <QProgressBar>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPainter>
#include <QPaintEvent>
#include <QPointer>
#include <QResizeEvent>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScrollBar>
#include <QScopedValueRollback>
#include <QShortcut>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSet>
#include <QStackedWidget>
#include <QStyle>
#include <QStringDecoder>
#include <QTabBar>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextFragment>
#include <QTextTable>
#include <QTimer>
#include <QToolTip>
#include <QToolButton>
#include <QUrl>
#include <QUuid>
#include <QVBoxLayout>
#include <QtCore/qmimedata.h>
#include <QtGui/qevent.h>
#include <QtWidgets/qslider.h>
#include <algorithm>
#include <functional>
#include <iterator>
#ifdef _WIN32
#include <qt_windows.h>
#endif

namespace aidu::ui {

class ProjectComposer final : public QPlainTextEdit {
public:
    ProjectComposer(QWidget* parent, std::function<void(const QStringList&)> add_files,
                    std::function<void(const QImage&)> add_image, std::function<bool()> can_add_images)
        : QPlainTextEdit(parent), add_files_(std::move(add_files)), add_image_(std::move(add_image)),
          can_add_images_(std::move(can_add_images)) {}

protected:
    bool canInsertFromMimeData(const QMimeData* source) const override {
        return contains_attachment(source) || QPlainTextEdit::canInsertFromMimeData(source);
    }

    void insertFromMimeData(const QMimeData* source) override {
        QStringList local;
        for (const auto& url : source->urls()) {
            if (url.isLocalFile()) local.append(url.toLocalFile());
        }
        if (!local.isEmpty()) {
            add_files_(local);
        } else if (source->hasImage() && can_add_images_()) {
            const auto image_data = source->imageData();
            if (image_data.canConvert<QImage>()) add_image_(qvariant_cast<QImage>(image_data));
            else if (image_data.canConvert<QPixmap>()) add_image_(qvariant_cast<QPixmap>(image_data).toImage());
        } else {
            QPlainTextEdit::insertFromMimeData(source);
        }
    }

    void dragEnterEvent(QDragEnterEvent* event) override {
        if (!handle_file_drag(event)) QPlainTextEdit::dragEnterEvent(event);
    }

    void dragMoveEvent(QDragMoveEvent* event) override {
        if (!handle_file_drag(event)) QPlainTextEdit::dragMoveEvent(event);
    }

    void dragLeaveEvent(QDragLeaveEvent* event) override {
        set_file_hover(false);
        QPlainTextEdit::dragLeaveEvent(event);
    }

    void dropEvent(QDropEvent* event) override {
        set_file_hover(false);
        if (!contains_attachment(event->mimeData())) {
            QPlainTextEdit::dropEvent(event);
        } else if (accept_file_copy(event)) {
            insertFromMimeData(event->mimeData());
        }
    }

private:
    bool contains_attachment(const QMimeData* source) const {
        if (source->hasImage() && can_add_images_()) return true;
        const auto urls = source->urls();
        return std::any_of(urls.cbegin(), urls.cend(), [](const QUrl& url) { return url.isLocalFile(); });
    }

    static bool accept_file_copy(QDropEvent* event) {
        if (!event->possibleActions().testFlag(Qt::CopyAction)) {
            event->ignore();
            return false;
        }
        event->setDropAction(Qt::CopyAction);
        event->accept();
        return true;
    }

    bool handle_file_drag(QDragMoveEvent* event) {
        if (!contains_attachment(event->mimeData())) return false;
        set_file_hover(accept_file_copy(event));
        return true;
    }

    void set_file_hover(bool active) {
        auto* card = parentWidget();
        if (card->property("fileHover").toBool() == active) return;
        card->setProperty("fileHover", active);
        card->style()->unpolish(card);
        card->style()->polish(card);
        card->update();
    }

    std::function<void(const QStringList&)> add_files_;
    std::function<void(const QImage&)> add_image_;
    std::function<bool()> can_add_images_;
};

class ConversationOutline final : public QSlider {
public:
    explicit ConversationOutline(QWidget* parent) : QSlider(Qt::Vertical, parent) {
        setObjectName("ConversationOutline");
        setAccessibleName(tr("Jump to a prompt"));
        setFocusPolicy(Qt::StrongFocus);
        setInvertedAppearance(true);
        setInvertedControls(true);
        setMouseTracking(true);
        setPageStep(5);
        preview_delay_.setSingleShot(true);
        preview_delay_.setInterval(200);
        connect(&preview_delay_, &QTimer::timeout, this, [this] { show_preview(); });
        hover_.setEasingCurve(QEasingCurve::OutCubic);
        hover_.setStartValue(0.0);
        hover_.setEndValue(1.0);
        connect(&hover_, &QVariantAnimation::valueChanged, this, [this] { invalidate(hovered_); });
        hide();
    }

    void set_motion(int duration) {
        hover_.setDuration(duration);
        if (!duration) hover_.stop();
    }

    void set_prompts(QStringList prompts, QStringList summaries) {
        if (prompts == prompts_ && summaries == summaries_) return;
        clear_hover();
        prompts_ = std::move(prompts);
        summaries_ = std::move(summaries);
        setRange(0, qMax(0, static_cast<int>(prompts_.size()) - 1));
        setAccessibleDescription(prompts_.value(value()));
        update();
    }

    void highlight_prompt(int index) {
        if (value() == index && accessibleDescription() == prompts_.value(index)) return;
        const QSignalBlocker blocker(this);
        setValue(index);
        setAccessibleDescription(prompts_.value(index));
    }

protected:
    void mouseMoveEvent(QMouseEvent* event) override {
        const int index = index_at(qRound(event->position().y()));
        if (index == hovered_) return;
        clear_hover();
        hovered_ = index;
        if (hover_.duration()) hover_.start();
        invalidate(index);
        if (parentWidget()->width() >= 600) preview_delay_.start();
    }

    void leaveEvent(QEvent*) override { clear_hover(); }
    void hideEvent(QHideEvent* event) override {
        clear_hover();
        QSlider::hideEvent(event);
    }

    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() != Qt::LeftButton) return QSlider::mousePressEvent(event);
        const int index = index_at(qRound(event->position().y()));
        setFocus(Qt::MouseFocusReason);
        clear_hover();
        if (value() == index) emit valueChanged(index);
        else setValue(index);
        if (parentWidget()->width() < 600) {
            hovered_ = index;
            show_preview();
            preview_hide_.start(1400);
        }
        event->accept();
    }

    void wheelEvent(QWheelEvent* event) override { event->ignore(); }

    void paintEvent(QPaintEvent* event) override {
        if (!maximum()) return;
        QPainter painter(this);
        painter.setPen(Qt::NoPen);
        const int span = height() - 2 * padding_;
        const int intervals = qMin(maximum(), qMax(1, span / 10));
        const auto mark = [&](int y, int length, int opacity) {
            auto color = palette().color(QPalette::Text);
            color.setAlpha(opacity);
            painter.fillRect(2, y - 1, length, 2, color);
        };
        const auto damage = event->rect().adjusted(0, -2, 0, 2);
        for (int i = 0; i <= intervals; ++i) {
            const int y = padding_ + qRound(qreal(i) * span / intervals);
            if (y < damage.top() || y > damage.bottom()) continue;
            const int distance = hovered_ < 0 ? 50 : qAbs(y - position(hovered_));
            mark(y, distance < 20 ? 11 : 6, distance < 20 ? 115 : 65);
        }
        mark(position(value()), 15, 190);
        if (hovered_ >= 0) {
            const qreal progress = hover_.duration() ? hover_.currentValue().toReal() : 1.;
            mark(position(hovered_), 12 + qRound(12 * progress), 160 + qRound(95 * progress));
        }
        if (hasFocus()) {
            painter.setPen(palette().color(QPalette::Text));
            painter.drawRoundedRect(QRect(0, position(value()) - 4, width() - 1, 8), 3, 3);
        }
    }

private:
    int index_at(int y) const {
        return QStyle::sliderValueFromPosition(minimum(), maximum(), y - padding_,
                                               qMax(1, height() - 2 * padding_));
    }

    int position(int index) const {
        return padding_ + QStyle::sliderPositionFromValue(minimum(), maximum(), index,
                                                          qMax(1, height() - 2 * padding_));
    }

    void invalidate(int index) {
        if (index >= 0) update(0, position(index) - 23, width(), 46);
    }

    void clear_hover() {
        preview_delay_.stop();
        preview_hide_.stop();
        hover_.stop();
        invalidate(hovered_);
        hovered_ = -1;
        if (preview_) preview_->hide();
    }

    void show_preview() {
        if (hovered_ < 0 || !isVisible()) return;
        auto* host = parentWidget();
        if (!preview_) {
            preview_ = new QLabel(host);
            preview_->setObjectName("PromptPreview");
            preview_hide_.setSingleShot(true);
            connect(&preview_hide_, &QTimer::timeout, preview_.data(), &QLabel::hide);
            preview_->setAttribute(Qt::WA_TransparentForMouseEvents);
            preview_->setTextFormat(Qt::RichText);
        }
        const int left = geometry().right() + 12;
        const int available = qBound(90, host->width() - left - 6, 310);
        const auto elide = [&](QString text, bool bold) {
            QFont type = font();
            type.setBold(bold);
            return QFontMetrics(type).elidedText(text.simplified(), Qt::ElideRight, available - 28).toHtmlEscaped();
        };
        QString html = "<b>" + elide(prompts_.value(hovered_), true) + "</b>";
        const auto detail = summaries_.value(hovered_);
        if (!detail.isEmpty()) html += "<br>" + elide(detail, false);
        preview_->setText(html);
        preview_->setFixedWidth(available);
        preview_->setFixedHeight(preview_->sizeHint().height());
        const int top = y() + position(hovered_) - preview_->height() / 2;
        preview_->move(left, qBound(0, top, qMax(0, host->height() - preview_->height())));
        preview_->raise();
        preview_->show();
    }

    static constexpr int padding_ = 8;
    QStringList prompts_;
    QStringList summaries_;
    int hovered_ = -1;
    QPointer<QLabel> preview_;
    QTimer preview_delay_;
    QTimer preview_hide_;
    QVariantAnimation hover_;
};

class ConversationTranscript final : public QTextBrowser {
public:
    explicit ConversationTranscript(QWidget* parent) : QTextBrowser(parent) {
        document()->setUndoRedoEnabled(false);
        latest_button_ = new QPushButton(this);
        latest_button_->setObjectName("ConversationLatest");
        latest_button_->setAccessibleName("Jump to latest message");
        latest_button_->setToolTip("Jump to latest message");
        latest_button_->setFixedSize(32, 32);
        latest_button_->setIcon(IconLibrary::icon("chevron_down", palette().color(QPalette::Text), 16));
        latest_button_->hide();
        connect(latest_button_, &QPushButton::clicked, this, [this] {
            if (latest_button_->hasFocus()) setFocus(Qt::OtherFocusReason);
            jump_to_latest();
        });
        outline_ = new ConversationOutline(this);
        scroll_motion_.setEasingCurve(QEasingCurve::OutCubic);
        connect(&scroll_motion_, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
            const QScopedValueRollback jumping(jumping_to_prompt_, true);
            verticalScrollBar()->setValue(value.toInt());
        });
        connect(verticalScrollBar(), &QScrollBar::actionTriggered, this, [this] { scroll_motion_.stop(); });
        connect(verticalScrollBar(), &QScrollBar::sliderPressed, &scroll_motion_, &QVariantAnimation::stop);
        connect(outline_, &QSlider::valueChanged, this, [this](int index) {
            if (index < 0 || index >= prompt_tables_.size()) return;
            scroll_motion_.stop();
            outline_->highlight_prompt(index);
            auto* scroll = verticalScrollBar();
            const int target = qBound(0, qFloor(prompt_top(prompt_tables_.at(index))) - 12, scroll->maximum());
            if (scroll_motion_.duration() && scroll->value() != target) {
                scroll_motion_.setStartValue(scroll->value());
                scroll_motion_.setEndValue(target);
                scroll_motion_.start();
            } else {
                const QScopedValueRollback jumping(jumping_to_prompt_, true);
                scroll->setValue(target);
            }
        });
        connect(verticalScrollBar(), &QScrollBar::valueChanged, this, [this] {
            update_latest_button();
            update_outline_selection();
        });
        connect(verticalScrollBar(), &QScrollBar::rangeChanged, this, [this](int, int maximum) {
            // Qt can finish laying out long documents after setHtml() has returned.
            auto* bar = verticalScrollBar();
            const int previous = std::exchange(last_maximum_, maximum);
            if (maximum > previous && bar->value() == previous && !bar->isSliderDown() &&
                !replacing_document_ && scroll_motion_.state() != QAbstractAnimation::Running)
                bar->setValue(maximum);
            update_latest_button();
            update_outline_geometry();
        });
    }

    void attach_outline(QWidget* host) {
        outline_->setParent(host);
        outline_->raise();
    }

    void set_motion(const AnimationSettings& settings) {
        const auto scale = settings.allows_motion() ? qBound(0.1, settings.duration_scale, 3.0) : 0.;
        if (!scale) scroll_motion_.stop();
        scroll_motion_.setDuration(qRound(210 * scale));
        outline_->set_motion(qRound(135 * scale));
    }

    bool at_latest() const {
        const auto* scroll = verticalScrollBar();
        return scroll->maximum() - scroll->value() <= 24;
    }

    void jump_to_latest() {
        scroll_motion_.stop();
        document()->documentLayout()->documentSize();
        verticalScrollBar()->setValue(verticalScrollBar()->maximum());
    }

    struct CardStyle {
        QColor fill;
        qreal radius;
        bool contains_message_bubble = false;
        QString prompt{};
        QString summary{};
    };

    void set_conversation_html(const QString& html, QList<CardStyle> cards, const QString& progress = {}) {
        scroll_motion_.stop();
        progress_start_ = -1;
        reply_start_ = -1;
        {
            const QScopedValueRollback replacing(replacing_document_, true);
            prompt_tables_.clear();
            painted_cards_.clear();
            setHtml(html);
        }
        QStringList prompts, summaries;
        qsizetype index = 0;
        for (auto* frame : document()->rootFrame()->childFrames()) {
            auto* table = qobject_cast<QTextTable*>(frame);
            if (!table || table->format().border() > 0) continue;
            if (index == cards.size()) break;
            const auto& card = cards.at(index++);
            if (card.contains_message_bubble) {
                prompt_tables_.append(table);
                prompts.append(card.prompt);
                summaries.append(card.summary);
                table = qobject_cast<QTextTable*>(frame->childFrames().value(0));
            }
            if (table) painted_cards_.append({table, card.fill, card.radius});
        }
        {
            const QSignalBlocker blocker(outline_);
            auto* row = outline_->parentWidget()->layout();
            auto margins = row->contentsMargins();
            margins.setLeft(prompts.size() > 1 ? 36 : 0);
            row->setContentsMargins(margins);
            outline_->set_prompts(std::move(prompts), std::move(summaries));
        }
        set_progress_text(progress);
        update_outline_geometry();
    }

    void set_streamed_reply_html(const QString& html, const QString& progress) {
        QTextCursor cursor(document());
        cursor.movePosition(QTextCursor::End);
        cursor.beginEditBlock();
        if (reply_start_ < 0) {
            if (!cursor.atBlockStart()) cursor.insertBlock();
            reply_start_ = cursor.position();
        } else {
            cursor.setPosition(reply_start_, QTextCursor::KeepAnchor);
            cursor.removeSelectedText();
        }
        cursor.setBlockFormat(QTextBlockFormat{});
        cursor.setCharFormat(QTextCharFormat{});
        cursor.insertHtml(html);
        cursor.endEditBlock();
        progress_start_ = -1;
        set_progress_text(progress);
    }

    void set_progress_text(const QString& text) {
        if (progress_start_ < 0 ? text.isEmpty() : document()->lastBlock().text() == text) return;

        auto* scroll = verticalScrollBar();
        const int old_position = scroll->value();
        const bool following = at_latest();
        QTextCursor cursor(document());
        cursor.movePosition(QTextCursor::End);
        cursor.beginEditBlock();
        if (progress_start_ >= 0) {
            cursor.setPosition(progress_start_, QTextCursor::KeepAnchor);
            cursor.removeSelectedText();
            progress_start_ = -1;
        }
        if (!text.isEmpty()) {
            progress_start_ = cursor.position();
            QTextBlockFormat block_format;
            block_format.setTopMargin(12);
            block_format.setBottomMargin(6);
            QTextCharFormat text_format;
            auto color = palette().color(QPalette::Text);
            color.setAlpha(170);
            text_format.setForeground(color);
            cursor.insertBlock(block_format, text_format);
            cursor.insertText(text, text_format);
        }
        cursor.endEditBlock();
        scroll->setValue(following ? scroll->maximum() : old_position);
    }

protected:
    void wheelEvent(QWheelEvent* event) override {
        scroll_motion_.stop();
        QTextBrowser::wheelEvent(event);
    }

    void resizeEvent(QResizeEvent* event) override {
        scroll_motion_.stop();
        const bool following = at_latest() && !replacing_document_;
        QTextBrowser::resizeEvent(event);
        if (following) jump_to_latest();
        update_latest_button();
        update_outline_geometry();
    }

    void changeEvent(QEvent* event) override {
        QTextBrowser::changeEvent(event);
        if (latest_button_ && (event->type() == QEvent::StyleChange || event->type() == QEvent::PaletteChange)) {
            latest_button_->setIcon(IconLibrary::icon("chevron_down", palette().color(QPalette::Text), 16));
        }
    }

    void paintEvent(QPaintEvent* event) override {
        if (!painted_cards_.isEmpty()) {
            QPainter painter(viewport());
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setPen(Qt::NoPen);
            const int scroll = verticalScrollBar()->value();
            painter.translate(0, -scroll);
            const QRectF damage = event->rect().translated(0, scroll);
            const auto* layout = document()->documentLayout();
            const auto first = std::lower_bound(painted_cards_.cbegin(), painted_cards_.cend(), damage.top(),
                                                [layout](const PaintedCard& card, qreal y) {
                return card.bounds(layout).bottom() < y;
            });
            for (auto it = first; it != painted_cards_.cend(); ++it) {
                const QRectF bounds = it->bounds(layout);
                if (bounds.top() > damage.bottom()) break;
                if (bounds.intersects(damage)) {
                    painter.setBrush(it->fill);
                    painter.drawRoundedRect(bounds, it->radius, it->radius);
                }
            }
        }
        QTextBrowser::paintEvent(event);
    }

private:
    struct PaintedCard {
        QTextTable* table;
        QColor fill;
        qreal radius;

        QRectF bounds(const QAbstractTextDocumentLayout* layout) const {
            const qreal padding = table->format().cellPadding();
            return layout->frameBoundingRect(table).translated(-padding, -padding);
        }
    };

    qreal prompt_top(QTextTable* table) const {
        return document()->documentLayout()->frameBoundingRect(table).top();
    }

    void update_outline_selection() {
        if (jumping_to_prompt_ || replacing_document_ || prompt_tables_.isEmpty()) return;
        if (at_latest()) {
            outline_->highlight_prompt(static_cast<int>(prompt_tables_.size()) - 1);
            return;
        }
        const auto top = verticalScrollBar()->value() + 24.0;
        const auto next = std::upper_bound(prompt_tables_.cbegin(), prompt_tables_.cend(), top,
                                           [this](qreal y, QTextTable* table) { return y < prompt_top(table); });
        outline_->highlight_prompt(qMax(0, static_cast<int>(next - prompt_tables_.cbegin()) - 1));
    }

    void update_outline_geometry() {
        if (!outline_ || replacing_document_) return;
        const QRect area = viewport()->geometry();
        const bool visible = prompt_tables_.size() > 1 && verticalScrollBar()->maximum() > 0 &&
                             area.height() >= 64 && area.width() >= 120;
        if (visible) {
            const int height = static_cast<int>(qMin<qsizetype>(area.height() - 12, 12 * prompt_tables_.size() + 10));
            const auto top = viewport()->mapTo(outline_->parentWidget(), QPoint()).y();
            outline_->setGeometry(0, top + (area.height() - height) / 2, 28, height);
            update_outline_selection();
        }
        if (!visible && outline_->hasFocus()) setFocus(Qt::OtherFocusReason);
        outline_->setVisible(visible);
    }

    void update_latest_button() {
        if (!latest_button_) return;
        const QRect area = viewport()->geometry();
        const int size = latest_button_->width();
        const bool visible = !at_latest() && area.width() >= size && area.height() >= size * 2;
        if (visible) {
            latest_button_->move(area.x() + (area.width() - size) / 2, area.bottom() - size - 7);
            if (latest_button_->isHidden()) latest_button_->raise();
        }
        latest_button_->setVisible(visible);
    }

    QPushButton* latest_button_ = nullptr;
    ConversationOutline* outline_ = nullptr;
    QList<QTextTable*> prompt_tables_;
    QVariantAnimation scroll_motion_;
    int last_maximum_ = 0;
    bool jumping_to_prompt_ = false;
    bool replacing_document_ = false;
    QList<PaintedCard> painted_cards_;
    int progress_start_ = -1;
    int reply_start_ = -1;
};

class ConversationFindBar final : public QWidget {
public:
    ConversationFindBar(ConversationTranscript& transcript, QWidget* parent)
        : QWidget(parent), transcript_(transcript) {
        setObjectName("ConversationFind");
        auto* row = new QHBoxLayout(this);
        row->setContentsMargins(16, 2, 16, 2);
        row->setSpacing(5);
        query_ = new QLineEdit(this);
        query_->setObjectName("FindInChatInput");
        query_->setPlaceholderText(tr("Find in chat"));
        query_->setAccessibleName(tr("Find in chat"));
        query_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        query_->setMaxLength(1024);
        query_->installEventFilter(this);
        row->addWidget(query_, 1);
        count_ = new QLabel(this);
        count_->setObjectName("FindInChatCount");
        count_->setAlignment(Qt::AlignCenter);
        count_->setMinimumWidth(count_->fontMetrics().horizontalAdvance(tr("No matches")) + 4);
        row->addWidget(count_);
        const auto button = [&](const QString& name, const QString& label) {
            auto* control = new QToolButton(this);
            control->setObjectName(name);
            control->setAutoRaise(true);
            control->setAccessibleName(label);
            control->setToolTip(label);
            control->setFixedSize(26, 26);
            row->addWidget(control);
            return control;
        };
        previous_ = button("FindInChatPrevious", tr("Previous match"));
        previous_->setArrowType(Qt::UpArrow);
        next_ = button("FindInChatNext", tr("Next match"));
        next_->setArrowType(Qt::DownArrow);
        auto* close = button("FindInChatClose", tr("Close find (Esc)"));
        close->setText(QStringLiteral("×"));
        connect(previous_, &QToolButton::clicked, this, [this] { step(-1); });
        connect(next_, &QToolButton::clicked, this, [this] { step(1); });
        connect(close, &QToolButton::clicked, this, [this] { close_find(true); });
        connect(query_, &QLineEdit::textChanged, this, [this] { if (is_open()) rebuild_matches(true); });
        refresh_.setSingleShot(true);
        refresh_.setInterval(50);
        connect(&refresh_, &QTimer::timeout, this, [this] { rebuild_matches(false); });
        connect(transcript_.document(), &QTextDocument::contentsChanged, this, [this] {
            if (is_open() && !query_->text().trimmed().isEmpty() && !refresh_.isActive()) refresh_.start();
        });
        hide();
    }

    bool is_open() const { return !isHidden(); }

    void open_find() {
        if (!is_open()) {
            prior_focus_ = QApplication::focusWidget();
            const auto selection = transcript_.textCursor().selectedText();
            if (!selection.trimmed().isEmpty() && selection.size() <= query_->maxLength() &&
                !selection.contains(QChar::ParagraphSeparator) && !selection.contains(QChar::LineSeparator))
                query_->setText(selection);
            show();
            rebuild_matches(true);
        }
        query_->setFocus(Qt::ShortcutFocusReason);
        query_->selectAll();
    }

    void reset() {
        close_find(false);
        query_->clear();
    }

    void step(int direction) {
        if (!is_open()) return;
        if (refresh_.isActive()) rebuild_matches(false);
        if (matches_.isEmpty()) return;
        active_ = (active_ + direction + matches_.size()) % matches_.size();
        present_matches(true);
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (watched == query_ && event->type() == QEvent::KeyPress) {
            const auto* key = static_cast<QKeyEvent*>(event);
            if (key->key() == Qt::Key_Escape) { close_find(true); return true; }
            if (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) {
                step(key->modifiers().testFlag(Qt::ShiftModifier) ? -1 : 1);
                return true;
            }
        }
        return QWidget::eventFilter(watched, event);
    }

private:
    void close_find(bool restore_focus) {
        if (!is_open()) return;
        hide();
        refresh_.stop();
        matches_.clear();
        active_ = -1;
        transcript_.setExtraSelections({});
        if (restore_focus) {
            QWidget* target = prior_focus_ && prior_focus_->isVisible() ? prior_focus_.data() : &transcript_;
            target->setFocus(Qt::OtherFocusReason);
        }
        prior_focus_.clear();
    }

    void rebuild_matches(bool reveal) {
        refresh_.stop();
        const QString needle = query_->text();
        const auto* document = transcript_.document();
        const int anchor = active_ >= 0 ? matches_.at(active_).first
                                       : transcript_.cursorForPosition(QPoint(16, 0)).position();
        matches_.clear();
        active_ = -1;
        if (!needle.trimmed().isEmpty()) {
            for (auto match = document->find(needle); !match.isNull(); match = document->find(needle, match)) {
                if (active_ < 0 && match.selectionStart() >= anchor) active_ = matches_.size();
                matches_.append({match.selectionStart(), match.selectionEnd()});
            }
            if (active_ < 0 && !matches_.isEmpty()) active_ = 0;
        }
        present_matches(reveal);
    }

    void present_matches(bool reveal) {
        previous_->setEnabled(matches_.size() > 1);
        next_->setEnabled(matches_.size() > 1);
        QString count;
        if (active_ >= 0) count = tr("%1 / %2").arg(active_ + 1).arg(matches_.size());
        else if (!query_->text().trimmed().isEmpty()) count = tr("No matches");
        count_->setText(count);
        QList<QTextEdit::ExtraSelection> highlights;
        if (active_ >= 0) {
            const auto first = qMax<qsizetype>(0, active_ - 64);
            const auto last = qMin<qsizetype>(matches_.size(), active_ + 65);
            for (auto i = first; i < last; ++i) {
                QTextEdit::ExtraSelection highlight;
                highlight.cursor = QTextCursor(transcript_.document());
                highlight.cursor.setPosition(matches_.at(i).first);
                highlight.cursor.setPosition(matches_.at(i).second, QTextCursor::KeepAnchor);
                auto color = palette().color(QPalette::Highlight);
                color.setAlpha(i == active_ ? 165 : 70);
                highlight.format.setBackground(color);
                highlights.append(highlight);
            }
            if (reveal) {
                const auto viewport = transcript_.viewport()->rect();
                const auto match = transcript_.cursorRect(highlights.at(active_ - first).cursor);
                if (!viewport.contains(match.center())) {
                    auto* scroll = transcript_.verticalScrollBar();
                    scroll->setValue(scroll->value() + match.center().y() - viewport.center().y());
                }
            }
        }
        transcript_.setExtraSelections(highlights);
    }

    ConversationTranscript& transcript_;
    QLineEdit* query_ = nullptr;
    QLabel* count_ = nullptr;
    QToolButton* previous_ = nullptr;
    QToolButton* next_ = nullptr;
    QPointer<QWidget> prior_focus_;
    QTimer refresh_;
    QList<QPair<int, int>> matches_;
    qsizetype active_ = -1;
};

namespace {

constexpr auto kGeneratedCopyLink = QTextFormat::UserProperty;
constexpr int kMaxProjectFileReferences = 12;
constexpr int kMaxAttachments = 8;
constexpr qsizetype kMaxPromptBytes = 256 * 1024;
constexpr qsizetype kMaxMediaBytes = 12 * 1024 * 1024;
constexpr qsizetype kMaxImageBytes = 2 * 1024 * 1024;
constexpr qsizetype kMaxImagePayload = 6 * 1024 * 1024;
constexpr qsizetype kMaxSystemBytes = 16 * 1024;

const QStringList kProjectTools{"list_files", "search_text", "read_file", "create_file", "edit_file", "run_tests"};

QString attachment_text(QString prompt, const QJsonArray& attachments, bool describe_images = false) {
    for (const auto& value : attachments) {
        const auto file = value.toObject();
        if (file.contains("media_id")) {
            if (describe_images) prompt += WorkspacePanel::tr("\n\nPrevious media attachment · %1").arg(file["name"].toString());
            continue;
        }
        if (file.value("image_url").isString()) {
            if (describe_images) prompt += WorkspacePanel::tr("\n\nImage attached: %1").arg(file.value("name").toString());
            continue;
        }
        prompt += WorkspacePanel::tr("\n\nFile: %1\n").arg(file.value("name").toString());
        prompt += file.value("text").toString();
    }
    return prompt.trimmed();
}

QJsonValue profile_content(const QString& prompt, const QJsonArray& attachments, bool images_supported,
                           const QCache<QString, QByteArray>* media = nullptr,
                           const QHash<QString,QJsonObject>* uploads = nullptr) {
    auto files = attachments;
    QJsonArray content;
    for (qsizetype i = files.size(); i-- > 0;) {
        const auto file = files[i].toObject();
        if (!file.contains("media_id")) continue;
        if (media) {
            const auto id = file["media_id"].toString();
            if (uploads && uploads->contains(id))
                content.prepend(uploads->value(id));
            else if (const auto* bytes = media->object(id))
                content.prepend(QJsonObject{{"type","input_media"}, {"mime",file["mime"]},
                                           {"data",QString::fromLatin1(bytes->toBase64())}});
            files.removeAt(i);
        } else {
            files[i] = QJsonObject{{"name",file["name"]}, {"text","[Media omitted from history]"}};
        }
    }
    const QString text = attachment_text(prompt, files, !images_supported);
    if (images_supported) {
        for (const auto& value : attachments) {
            const auto url = value.toObject().value("image_url").toString();
            if (!url.isEmpty()) content.append(QJsonObject{{"type", "image_url"}, {"image_url", QJsonObject{{"url", url}}}});
        }
    }
    if (content.isEmpty()) return text;
    if (!text.isEmpty()) content.prepend(QJsonObject{{"type", "text"}, {"text", text}});
    return content;
}

QImage attachment_image(const QJsonObject& file) {
    const auto url = file.value("image_url").toString();
    const auto prefix = QStringLiteral("data:image/jpeg;base64,");
    if (!url.startsWith(prefix)) return {};
    return QImage::fromData(QByteArray::fromBase64(url.mid(prefix.size()).toLatin1()), "JPEG");
}

constexpr QLatin1StringView kProjectFileFooter("\n\nProject files:\n");

QString draft_checkout_key(const QString& path) {
    if (path.isEmpty()) return {};
    QString key = QDir::cleanPath(QDir::fromNativeSeparators(path));
#ifdef _WIN32
    key = key.toCaseFolded();
#endif
    return key;
}

QString conversation_link_color(const ThemeTokens& theme) {
    return theme.name == "graphite_light" ? "#35547C" : "#A8BEDB";
}

QString user_text_html(QStringView text, const ThemeTokens& theme) {
    if (!text.contains(u"change)")) return text.toString().toHtmlEscaped().replace("\n", "<br>");
    static const QRegularExpression file_line(QStringLiteral(
        R"(^([^:]+):([1-9][0-9]*) \((working tree|unstaged changes), (after change|before change)\)$)"));
    QStringList html;
    for (const auto line : text.tokenize(u'\n')) {
        const auto match = file_line.matchView(line);
        if (match.hasMatch() && !QDir::isAbsolutePath(match.captured(1))) {
            const auto path = match.captured(1);
            const auto number = match.captured(2);
            const auto encoded = QString::fromLatin1(QUrl::toPercentEncoding(path));
            const bool before = match.capturedView(4) == u"before change";
            const auto href = before ? QString("aidu-original-line:/%1?%2#%3").arg(encoded,
                                           match.capturedView(3) == u"unstaged changes" ? "index" : "head", number)
                                     : QString("aidu-project-file:/%1#%2").arg(encoded, number);
            html.append(QString("<a style='color:%1;' href='%2'>%3:%4</a>%5")
                            .arg(conversation_link_color(theme), href, path.toHtmlEscaped(), number,
                                 line.sliced(match.capturedEnd(2)).toString().toHtmlEscaped()));
        } else {
            html.append(line.toString().toHtmlEscaped());
        }
    }
    return html.join("<br>");
}

QString plain_turn_html(const QString& raw, const ThemeTokens& theme, bool link_project_lines = false) {
    const auto render_text = [&](QStringView text) {
        return link_project_lines ? user_text_html(text, theme) : text.toString().toHtmlEscaped().replace("\n", "<br>");
    };
    // Simple fenced code blocks ```...```
    QString out;
    qsizetype pos = 0;
    while (true) {
        const auto start = raw.indexOf("```", pos);
        if (start < 0) {
            out += render_text(QStringView(raw).sliced(pos));
            break;
        }
        out += render_text(QStringView(raw).sliced(pos, start - pos));
        const auto nl = raw.indexOf('\n', start + 3);
        const auto body = nl >= 0 ? nl + 1 : start + 3;
        const auto end = raw.indexOf("```", nl >= 0 ? nl : body);
        if (end < 0) {
            out += raw.mid(start).toHtmlEscaped().replace("\n", "<br>");
            break;
        }
        const QString code = raw.mid(body, end - body).toHtmlEscaped();
        out += QString("<pre style='background:%1;font-family:monospace;white-space:pre-wrap;'>%2</pre>")
                   .arg(theme.bg_surface.name(), code);
        pos = end + 3;
    }
    return out;
}

bool is_web_link(const QUrl& url) {
    return url.isValid() && !url.host().isEmpty() &&
           (url.scheme() == "https" || url.scheme() == "http");
}

QString user_turn_html(const QString& text, const ThemeTokens& theme) {
    const auto footer = text.lastIndexOf(kProjectFileFooter);
    if (footer < 0) return plain_turn_html(text, theme, true);
    const auto paths = text.mid(footer + kProjectFileFooter.size()).split('\n');
    if (paths.size() > kMaxProjectFileReferences) return plain_turn_html(text, theme, true);

    const QString color = conversation_link_color(theme);
    QString files;
    for (const auto& line : paths) {
        if (!line.startsWith("- ") || line.size() <= 2) return plain_turn_html(text, theme, true);
        const auto path = line.mid(2);
        files += QString("<br>- <a style='color:%1;' href='aidu-project-file:/%2'>%3</a>")
                     .arg(color, QString::fromLatin1(QUrl::toPercentEncoding(path)), path.toHtmlEscaped());
    }
    return plain_turn_html(text.left(footer), theme, true) + "<br><br>Project files:" + files;
}

QString mark_code_fences(QStringView text, const QString& prefix, QStringList& languages) {
    static const QRegularExpression fence(QStringLiteral("^([ ]{0,3})(`{3,}|~{3,})([^\\r\\n]*)\\r?$"));
    QStringList lines;
    QChar open;
    qsizetype length = 0;
    for (const QStringView line : text.tokenize(u'\n')) {
        const auto match = fence.matchView(line);
        if (match.hasMatch()) {
            const auto delimiter = match.capturedView(2);
            const auto info = match.capturedView(3).trimmed();
            const QChar marker = delimiter.front();
            if (open.isNull() && !(marker == u'`' && info.contains(u'`'))) {
                open = marker;
                length = delimiter.size();
                const QString language = info.toString().simplified().section(u' ', 0, 0).left(32);
                lines.append(match.captured(1) + match.captured(2) + ' ' + prefix + QString::number(languages.size()));
                languages.append(language);
                continue;
            }
            if (marker == open && delimiter.size() >= length && info.isEmpty()) open = {};
        }
        lines.append(line.toString());
    }
    return lines.join(u'\n');
}

void add_code_actions(QTextDocument& document, const QString& text, const ThemeTokens& theme,
                      const QString& link_color, QHash<QString, QString>& code_blocks) {
    if (!text.contains("```") && !text.contains("~~~")) return;
    // Distinguish adjacent fences with the same language, which Qt represents as consecutive code lines.
    const QString prefix = "aidu-fence-" + QUuid::createUuid().toString(QUuid::WithoutBraces) + '-';
    QStringList languages;
    const QString marked = mark_code_fences(text, prefix, languages);
    if (languages.isEmpty()) return;
    QTextDocument fences;
    fences.setMarkdown(marked, QTextDocument::MarkdownFeatures(QTextDocument::MarkdownDialectGitHub) |
                              QTextDocument::MarkdownNoHTML);
    if (fences.toRawText() != document.toRawText()) return;

    struct CodeAction {
        int start;
        QString language;
        QString id;
    };
    QList<CodeAction> actions;
    for (auto block = fences.begin(); block.isValid();) {
        const QString tag = block.blockFormat().stringProperty(QTextFormat::BlockCodeLanguage);
        bool valid = false;
        const int index = tag.startsWith(prefix) ? tag.mid(prefix.size()).toInt(&valid) : -1;
        if (!valid || index < 0 || index >= languages.size()) {
            block = block.next();
            continue;
        }
        const int start = block.position();
        QString code;
        do {
            code += block.text() + '\n';
            block = block.next();
        } while (block.isValid() && block.blockFormat().stringProperty(QTextFormat::BlockCodeLanguage) == tag);
        if (code == "\n") continue;
        const QString id = QString::fromLatin1(QCryptographicHash::hash(code.toUtf8(), QCryptographicHash::Sha256).toHex());
        code_blocks.insert(id, code);
        actions.append({start, languages.at(index), id});
    }

    QTextCursor cursor(&document);
    for (auto it = actions.rbegin(); it != actions.rend(); ++it) {
        cursor.setPosition(it->start);
        const auto code_format = cursor.blockFormat();
        cursor.insertBlock(code_format, cursor.charFormat());
        cursor.movePosition(QTextCursor::PreviousBlock);
        auto header_format = code_format;
        header_format.clearProperty(QTextFormat::BlockCodeFence);
        header_format.clearProperty(QTextFormat::BlockCodeLanguage);
        header_format.setNonBreakableLines(false);
        header_format.setTopMargin(5);
        header_format.setBackground(theme.bg_surface);
        cursor.setBlockFormat(header_format);
        QTextCharFormat label;
        label.setForeground(theme.text_muted);
        label.setFontPointSize(9);
        if (!it->language.isEmpty()) cursor.insertText(it->language + "  ", label);
        label.setAnchor(true);
        label.setAnchorHref("aidu-copy-code:/" + it->id);
        label.setProperty(kGeneratedCopyLink, true);
        label.setForeground(QColor(link_color));
        cursor.insertText("Copy code", label);
    }
}

QString markdown_reply_html(const QString& text, const ThemeTokens& theme, const QString& link_color,
                            QHash<QString, QString>& code_blocks) {
    QTextDocument markdown;
    markdown.setMarkdown(text, QTextDocument::MarkdownFeatures(QTextDocument::MarkdownDialectGitHub) |
                               QTextDocument::MarkdownNoHTML);
    add_code_actions(markdown, text, theme, link_color, code_blocks);
    struct InlineEdit {
        int start;
        int length;
        QTextCharFormat format;
    };
    QList<InlineEdit> edits;
    for (auto block = markdown.begin(); block.isValid(); block = block.next()) {
        auto paragraph = block.blockFormat();
        if (!paragraph.hasProperty(QTextFormat::BlockCodeFence)) {
            paragraph.setLineHeight(125, QTextBlockFormat::ProportionalHeight);
            paragraph.setTopMargin(qMax(6., paragraph.topMargin()));
            paragraph.setBottomMargin(qMax(5., paragraph.bottomMargin()));
            QTextCursor(block).setBlockFormat(paragraph);
        } else {
            paragraph.setBackground(theme.bg_surface);
            QTextCursor(block).setBlockFormat(paragraph);
        }
        for (auto it = block.begin(); !it.atEnd(); ++it) {
            const auto fragment = it.fragment();
            const auto format = fragment.charFormat();
            if (format.isImageFormat() || (format.isAnchor() && !format.boolProperty(kGeneratedCopyLink)))
                edits.append({fragment.position(), fragment.length(), format});
        }
    }
    QTextCursor cursor(&markdown);
    for (auto it = edits.rbegin(); it != edits.rend(); ++it) {
        cursor.setPosition(it->start);
        cursor.setPosition(it->start + it->length, QTextCursor::KeepAnchor);
        auto format = it->format;
        if (format.isImageFormat()) {
            const QString label = format.stringProperty(QTextFormat::ImageAltText);
            cursor.insertText(label.isEmpty() ? QStringLiteral("[Image]") : label, QTextCharFormat{});
        } else if (is_web_link(QUrl(format.anchorHref()))) {
            format.setForeground(QColor(link_color));
            cursor.setCharFormat(format);
        } else {
            format.setAnchor(false);
            format.setAnchorHref({});
            format.setAnchorNames({});
            format.setFontUnderline(false);
            format.clearForeground();
            cursor.setCharFormat(format);
        }
    }
    // Data tables have a border so transcript layout cards can be matched independently.
    for (auto* frame : markdown.rootFrame()->childFrames()) {
        if (auto* table = qobject_cast<QTextTable*>(frame)) {
            auto format = table->format();
            format.setBorder(1);
            format.setBorderBrush(theme.border_hairline);
            format.setCellPadding(6);
            format.setCellSpacing(0);
            format.setWidth(QTextLength(QTextLength::PercentageLength, 100));
            table->setFormat(format);
        }
    }
    const QString rendered = markdown.toHtml();
    const qsizetype body = rendered.indexOf("<body");
    const qsizetype start = body < 0 ? -1 : rendered.indexOf('>', body);
    const qsizetype end = rendered.lastIndexOf("</body>");
    return start >= 0 && end > start ? rendered.mid(start + 1, end - start - 1) : plain_turn_html(text, theme);
}

QString assistant_turn_html(const ChatTurn& turn, const QString& message, const ThemeTokens& theme,
                            const QString& actions = {}) {
    QString html;
    if (actions.isEmpty() && turn.usage.isEmpty() && (!turn.model.isEmpty() || !turn.meta.isEmpty())) {
        QString label = turn.model;
        if (!label.isEmpty() && !turn.meta.isEmpty()) label += " · ";
        label += turn.meta;
        html += QString("<p style='margin-top:9px;margin-bottom:5px;color:%1;font-size:9pt;'>%2</p>")
                    .arg(theme.text_muted.name(), label.toHtmlEscaped());
    }
    const bool error = turn.role == "error" || turn.role == "vram";
    html += QString("<div style='margin-top:4px;margin-bottom:10px;color:%1;'>%2</div>")
                .arg(error ? theme.danger.name() : theme.text_primary.name(), message);
    if (!turn.usage.isEmpty() || !actions.isEmpty()) {
        QStringList details{turn.model.toHtmlEscaped()};
        const auto& usage = turn.usage;
        const auto elapsed = usage.value("elapsed_ms").toDouble();

        if (usage.contains("completion_tokens"))
            details << WorkspacePanel::tr("%1 output tokens").arg(usage.value("completion_tokens").toInt());
        if (usage.contains("total_tokens"))
            details << WorkspacePanel::tr("%1 total").arg(usage.value("total_tokens").toInt());
        if (const auto thinking = usage.value("reasoning_tokens").toInt(); thinking > 0)
            details << WorkspacePanel::tr("%1 reasoning").arg(thinking);
        if (usage.contains("predicted_ms"))
            details << WorkspacePanel::tr("%1 s").arg(usage.value("predicted_ms").toDouble() / 1000., 0, 'f', 1);
        if (usage.contains("predicted_per_second"))
            details << WorkspacePanel::tr("%1 t/s").arg(usage.value("predicted_per_second").toDouble(), 0, 'f', 1);
        if (const auto tool = usage.value("tool_tokens").toInt(); tool > 0)
            details << WorkspacePanel::tr("%1 tool tokens").arg(tool);
        if (usage.contains("elapsed_ms") && !usage.contains("total_tokens") &&
            !usage.contains("completion_tokens") && !usage.contains("prompt_tokens"))
            details << WorkspacePanel::tr("Token usage unavailable");
        if (elapsed >= 100) details << WorkspacePanel::tr("%1 s").arg(elapsed / 1000., 0, 'f', 1);
        else if (elapsed > 0) details << WorkspacePanel::tr("%1 ms").arg(qRound(elapsed));
        if (usage.value("finish") == "length") details << WorkspacePanel::tr("Token limit reached");
        html += QString("<p style='margin-top:8px;margin-bottom:16px;color:%1;font-size:9pt;'>%2</p>")
                    .arg(theme.text_muted.name(), details.join(" &nbsp;·&nbsp; ") + actions);
    }
    return html;
}

QJsonArray serialize_turns(const std::vector<ChatTurn>& turns) {
    QJsonArray result;
    for (const auto& turn : turns) {
        QJsonObject item{{"role", turn.role}, {"model", turn.model}, {"text", turn.text},
                         {"meta", turn.meta}, {"task_id", turn.task_id}};
        if (!turn.usage.isEmpty()) item.insert("usage", turn.usage);
        if (!turn.attachments.isEmpty()) item.insert("attachments", turn.attachments);
        result.append(item);
    }
    return result;
}

QString project_test_summary(const QJsonArray& checks) {
    for (const auto& value : checks) {
        const auto check = value.toObject();
        const auto status = check.value("status").toString();
        if (status == "passed" && check.value("exit_code").toInt(-1) == 0) return WorkspacePanel::tr("Tests passed");
        if (status == "failed") return WorkspacePanel::tr("Tests failed");
        if (status == "timeout") return WorkspacePanel::tr("Tests timed out");
        if (status == "cancelled") return WorkspacePanel::tr("Tests cancelled");
        if (status == "error") return WorkspacePanel::tr("Test error");
        if (status == "not_found") return WorkspacePanel::tr("No tests found");
        if (status == "unavailable") return WorkspacePanel::tr("Tests unavailable");
        if (status == "skipped") return WorkspacePanel::tr("Tests skipped");
    }
    return {};
}

bool append_streamed_text(std::vector<ChatTurn>& turns, int& reply_index, const QString& model,
                          const QString& text, const QString& task_id) {
    if (reply_index < 0) {
        reply_index = static_cast<int>(turns.size());
        turns.push_back({"ai", model, text, {}, task_id, {}, {}});
        return true;
    }
    turns.at(static_cast<size_t>(reply_index)).text += text;
    return false;
}

} // namespace

WorkspacePanel::WorkspacePanel(config::ConfigSync& cfg, UiIpcClient& ipc, QWidget* parent,
                               const QString& workspace_root)
    : QWidget(parent), cfg_(cfg), ipc_(ipc),
      task_artifact_directory_(workspace_root.isEmpty() ? QString{}
          : QDir(workspace_root).filePath("var/state/task_artifacts")) {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(16, 12, 16, 16);
    root->setSpacing(10);

    const auto theme = ThemeTokens::from_config(cfg_.snapshot());
    conversation_header_ = new QWidget(this);
    conversation_header_->setObjectName("ConversationHeader");
    auto* header_layout = new QHBoxLayout(conversation_header_);
    header_layout->setContentsMargins(0, 0, 0, 0);
    header_layout->setSpacing(8);
    project_context_icon_ = new QLabel(conversation_header_);
    project_context_icon_->setObjectName("ConversationProject");
    project_context_icon_->setAccessibleName(tr("Project"));
    project_context_icon_->setPixmap(IconLibrary::pixmap("folder", theme.text_muted, 15));
    project_context_icon_->hide();
    header_layout->addWidget(project_context_icon_, 0, Qt::AlignVCenter);
    thread_title_lbl_ = new QLabel(thread_title_, conversation_header_);
    thread_title_lbl_->setObjectName("ConversationHeading");
    thread_title_lbl_->setTextFormat(Qt::PlainText);
    thread_title_lbl_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    thread_title_lbl_->installEventFilter(this);
    activity_action_ = new QAction(IconLibrary::icon("activity", theme.text_muted, 16), "Activity", this);
    activity_action_->setObjectName("WorkspaceActivity");
    activity_action_->setCheckable(true);
    activity_action_->setToolTip("Show saved task activity for this conversation");
    files_button_ = new QPushButton(this);
    files_button_->setObjectName("WorkspaceFiles");
    files_button_->setCheckable(true);
    files_button_->hide();
    dock_button_ = new QPushButton(conversation_header_);
    dock_button_->setObjectName("WorkspaceDockToggle");
    dock_button_->setProperty("toolbarAction", true);
    dock_button_->setFixedSize(32, 30);
    dock_button_->setIcon(IconLibrary::icon("panel_right", theme.text_muted, 16));
    dock_button_->setCheckable(true);
    dock_button_->setAccessibleName(tr("Right pane"));
    dock_button_->setToolTip(tr("Toggle right pane"));
    header_layout->addWidget(thread_title_lbl_, 1);
    header_layout->addWidget(dock_button_);
    root->addWidget(conversation_header_);

    transcript_ = new ConversationTranscript(this);
    transcript_->setObjectName("ConversationTranscript");
    transcript_->setOpenLinks(false);
    transcript_->setOpenExternalLinks(false);
    transcript_->setFrameShape(QFrame::NoFrame);
    transcript_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    transcript_->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    transcript_->document()->setDocumentMargin(16);
    connect(transcript_, &QTextBrowser::anchorClicked, this, [this](const QUrl& url) {
        if (url.scheme() == "aidu-message" && profile_thread_) {
            bool ok = false;
            const int index = url.path().mid(1).toInt(&ok);
            if (!ok || index < 0 || size_t(index) >= turns_.size()) return;
            const auto& turn = turns_[index];
            if (turn.role != "user" && turn.role != "ai") return;
            auto* menu = new QMenu(transcript_);
            menu->setObjectName("ChatMessageActions");
            menu->setAttribute(Qt::WA_DeleteOnClose);
            menu->addAction(tr("Copy message"), this, [text = turn.text] {
                QApplication::clipboard()->setText(text);
            });
            if (!streaming_) {
                const bool editing = turn.role == "user";
                auto* branch = menu->addAction(editing ? tr("Edit in new chat") : tr("Branch from here"),
                    this, [this, id = thread_id_, index, editing] {
                        if (id != thread_id_ || streaming_ || size_t(index) >= turns_.size()) return;
                        const auto& turn = turns_[index];
                        const auto draft = editing && turn.meta != "attachments_only" ? turn.text : QString{};
                        const auto files = editing ? turn.attachments : QJsonArray{};
                        emit chat_branch_requested(id, chat_profile_id_, editing ? index : index + 1, draft);
                        if (id != thread_id_) {
                            if (!files.isEmpty()) {
                                composer_attachments_ = files;
                                update_composer_files();
                                emit composer_draft_changed();
                            }
                            composer_->setFocus(Qt::OtherFocusReason);
                        }
                    });
                branch->setObjectName("ChatBranch");
            }
            const auto cursor = transcript_->viewport()->mapFromGlobal(QCursor::pos());
            const auto position = transcript_->anchorAt(cursor) == url.toString()
                ? cursor : transcript_->cursorRect().bottomLeft();
            menu->popup(transcript_->viewport()->mapToGlobal(position));
            return;
        }
        if (url.scheme() == "aidu-reasoning") {
            bool ok = false;
            const int index = url.path().mid(1).toInt(&ok);
            if (ok && index >= 0 && index < int(turns_.size())) {
                expanded_reasoning_ = expanded_reasoning_ == index ? -1 : index;
                render_transcript(true);
            }
            return;
        }
        if (url.scheme() == "aidu-attachment") {
            const auto parts = url.path().split('/', Qt::SkipEmptyParts);
            if (parts.size() != 2) return;
            bool valid_turn = false, valid_file = false;
            const auto turn = parts.at(0).toULongLong(&valid_turn);
            const auto file = parts.at(1).toLongLong(&valid_file);
            if (valid_turn && valid_file && turn < turns_.size() && file >= 0 && file < turns_.at(turn).attachments.size())
                preview_attachment(turns_.at(turn).attachments.at(file).toObject());
            return;
        }
        if (url.scheme() == "aidu-retry" && uses_profile() && !streaming_) {
            bool valid = false;
            int index = url.path().mid(1).toInt(&valid);
            if (!valid || index <= 0 || size_t(index) >= turns_.size() || turns_[index].role != "error") return;
            while (index > 0 && turns_[index].role != "user") --index;
            if (turns_[index].role != "user") return;
            if (!composer_->toPlainText().isEmpty() || !composer_attachments_.isEmpty() || !composer_project_files_.isEmpty()) {
                set_interim_status(tr("Finish your draft before retrying."));
                return;
            }
            const auto& turn = turns_[index];
            composer_attachments_ = turn.attachments;
            set_draft_text(turn.meta == "attachments_only" ? QString{} : turn.text);
            update_composer_files();
            submit_current_prompt();
            return;
        }
        if (url.scheme() == "aidu-copy-code") {
            const auto key = url.path().mid(1);
            const auto code = streamed_code_blocks_.value(key, displayed_code_blocks_.value(key));
            if (!code.isNull()) {
                QApplication::clipboard()->setText(code);
                QToolTip::showText(transcript_->viewport()->mapToGlobal(transcript_->cursorRect().bottomLeft()),
                                   "Code copied", transcript_);
            }
            return;
        }
        if (is_web_link(url)) {
            QDesktopServices::openUrl(url);
            return;
        }
        if (project_cwd_.isEmpty() || thread_id_.isEmpty()) return;
        if (url.scheme() == "aidu-original-line") {
            const auto path = url.path(QUrl::FullyDecoded).mid(1);
            const int line = url.fragment().toInt();
            auto* browser = ensure_file_browser();
            if (browser->open_original_diff_line(path, line, url.query() == "index")) {
                set_side_panel_visible(browser, true);
            } else {
                set_interim_status(tr("Project diff unavailable: %1").arg(path));
            }
            return;
        }
        if (url.scheme() == "aidu-project-file") {
            const auto path = url.path(QUrl::FullyDecoded).mid(1);
            const auto absolute = QDir(project_cwd_).absoluteFilePath(path);
            if (!path.isEmpty() && ProjectInspector::reference_path(project_cwd_, absolute) == path) {
                open_project_file(path, url.fragment().toInt());
            } else {
                set_interim_status(tr("Project file unavailable: %1").arg(path));
            }
            return;
        }
        if (url.scheme() == "aidu-change") {
            const QString route = url.path().mid(1);
            const QString task_id = route.section('/', 0, 0);
            const QString selection = route.section('/', 1, 1);
            const auto turn = std::find_if(turns_.begin(), turns_.end(), [&task_id](const ChatTurn& item) {
                return item.task_id == task_id && !item.changed_files.isEmpty();
            });
            if (turn == turns_.end()) return;
            if (selection == "all") {
                expanded_changes_task_ = expanded_changes_task_ == task_id ? QString() : task_id;
                render_transcript();
                return;
            }
            if (selection == "patch" && turn->changed_files.size() > 1) {
                change_preview_path_.clear();
            } else {
                bool ok = false;
                const int index = selection.toInt(&ok);
                if (!ok || index < 0 || index >= turn->changed_files.size()) return;
                change_preview_path_ = turn->changed_files[index].toString();
                if (change_preview_path_.isEmpty()) return;
            }
            workspace_notice_.clear();
            change_preview_request_ = ipc_.load_task_events(thread_id_, project_cwd_, turn->task_id);
            refresh_workspace_notice();
            return;
        }
        if (url.scheme() != "aidu-activity") return;
        const QString route = url.path().mid(1);
        const QString id = route.section('/', 0, 0);
        const QString action = route.section('/', 1, 1);
        const auto matches = [&id](const ChatTurn& turn) { return turn.role == "user" && turn.task_id == id; };
        if (id.isEmpty() || std::none_of(turns_.begin(), turns_.end(), matches)) return;
        if (action.isEmpty()) {
            select_inline_activity(inline_activity_task_ == id ? QString() : id);
        } else {
            if (inline_activity_task_ != id) return;
            const auto older = inline_activity_.value("next_before_index").toInteger();
            const auto current = inline_activity_cursors_.last();
            if (action == "older" && older > 0 && (current == 0 || older < current)) {
                inline_activity_cursors_.append(older);
            } else if (action == "newer" && inline_activity_cursors_.size() > 1) {
                inline_activity_cursors_.removeLast();
            } else if (action != "retry" || !inline_activity_.contains("error")) {
                return;
            }
            inline_activity_ = {};
            inline_activity_request_ = 0;
            inline_activity_dirty_ = false;
            follow_inline_activity_ = false;
            request_inline_activity();
        }
        render_transcript(true);
    });
    content_splitter_ = new QSplitter(Qt::Horizontal, this);
    content_splitter_->setObjectName("WorkspaceContentSplit");
    content_splitter_->setHandleWidth(2);
    content_splitter_->setChildrenCollapsible(false);
    content_splitter_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
    auto* conversation = new QWidget(content_splitter_);
    auto* centering = new QHBoxLayout(conversation);
    centering->setContentsMargins(0, 0, 0, 0);
    auto* column = new QWidget(conversation);
    column->setObjectName("ConversationColumn");
    column->setMaximumWidth(752);
    auto* column_layout = new QVBoxLayout(column);
    column_layout->setContentsMargins(0, 0, 0, 0);
    column_layout->setSpacing(6);
    find_bar_ = new ConversationFindBar(*transcript_, column);
    column_layout->addWidget(find_bar_);
    column_layout->addWidget(transcript_, 1);
    centering->addStretch(1);
    centering->addWidget(column, 100);
    transcript_->attach_outline(conversation);
    centering->addStretch(1);
    content_splitter_->addWidget(conversation);
    build_side_dock(theme);
    activity_panel_ = new QWidget(side_panels_);
    activity_panel_->hide();
    auto* activity_layout = new QVBoxLayout(activity_panel_);
    activity_layout->setContentsMargins(0, 0, 0, 0);
    activity_status_ = new QLabel("Task activity", activity_panel_);
    activity_status_->setWordWrap(true);
    activity_tree_ = new QTreeWidget(activity_panel_);
    activity_tree_->setObjectName("TaskActivityTree");
    activity_tree_->setHeaderHidden(true);
    activity_tree_->setWordWrap(true);
    activity_layout->addWidget(activity_status_);
    auto* activity_navigation = new QHBoxLayout();
    activity_newer_ = new QPushButton("Newer", activity_panel_);
    activity_older_ = new QPushButton("Older", activity_panel_);
    activity_newer_->setObjectName("ActivityNewer");
    activity_older_->setObjectName("ActivityOlder");
    set_activity_pagination(false, false);
    activity_navigation->addWidget(activity_newer_);
    activity_navigation->addWidget(activity_older_);
    activity_back_ = new QPushButton("Tasks", activity_panel_);
    activity_back_->setObjectName("ActivityBackToTasks");
    activity_back_->hide();
    activity_navigation->addWidget(activity_back_);
    activity_navigation->addStretch();
    activity_layout->addLayout(activity_navigation);
    connect(activity_newer_, &QPushButton::clicked, this, [this] {
        if (!event_task_id_.isEmpty()) {
            if (event_inflight_ || event_cursors_.size() <= 1) return;
            event_cursors_.removeLast();
            request_task_events();
            return;
        }
        if (activity_inflight_ || activity_cursors_.size() <= 1) return;
        activity_cursors_.removeLast();
        request_activity();
    });
    connect(activity_older_, &QPushButton::clicked, this, [this] {
        if (!event_task_id_.isEmpty()) {
            if (event_inflight_ || event_next_cursor_ <= 0) return;
            event_cursors_.append(event_next_cursor_);
            request_task_events();
            return;
        }
        if (activity_inflight_ || activity_next_cursor_.isEmpty()) return;
        activity_cursors_.append(activity_next_cursor_);
        request_activity();
    });
    connect(activity_back_, &QPushButton::clicked, this, [this] {
        ++event_generation_;
        event_task_id_.clear();
        event_dirty_ = false;
        activity_back_->hide();
        request_activity();
    });
    auto* activity_split = new QSplitter(Qt::Vertical, activity_panel_);
    activity_split->addWidget(activity_tree_);
    inspector_ = new ProjectInspector(activity_split);
    inspector_->set_browse_action([this] { browse_project_files(); });
    inspector_->hide();
    activity_split->addWidget(inspector_);
    activity_layout->addWidget(activity_split, 1);
    connect(activity_tree_, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem* item, int) {
        const QString task_id = item->data(0, Qt::UserRole + 2).toString();
        if (!task_id.isEmpty()) {
            ++event_generation_;
            event_task_id_ = task_id;
            event_task_project_root_ = item->data(0, Qt::UserRole + 3).toString();
            event_cursors_ = {0};
            event_next_cursor_ = 0;
            activity_back_->show();
            request_task_events();
            return;
        }
        const QString path = item->data(0, Qt::UserRole + 1).toString();
        if (path.isEmpty()) return;
        cancel_change_preview();
        const QString origin = item->data(0, Qt::UserRole + 3).toString();
        const QString checkout = origin.isEmpty() ? project_cwd_ : origin;
        if (checkout != inspector_project_root_) {
            inspector_project_root_ = checkout;
            inspector_->set_project_root(checkout);
        }
        inspector_->show();
        const QString changed_by_task = item->data(0, Qt::UserRole + 4).toString();
        if (changed_by_task.isEmpty()) {
            inspector_->hide_browser();
            inspector_->open_relative_path(path, true);
        } else {
            inspector_->open_task_change(task_artifact_directory_, changed_by_task, path);
        }
    });
    side_panels_->addWidget(activity_panel_);
    root->addWidget(content_splitter_, 1);
    connect(content_splitter_, &QSplitter::splitterMoved, this, [this] {
        const auto sizes = content_splitter_->sizes();
        if (!side_dock_->isHidden() && sizes.value(0) > 0 && sizes.value(1) > 0) {
            side_panel_share() = qreal(sizes[1]) / (sizes[0] + sizes[1]);
            emit split_layout_changed();
        }
    });
    activity_timer_ = new QTimer(this);
    activity_timer_->setSingleShot(true);
    activity_timer_->setInterval(350);
    connect(activity_timer_, &QTimer::timeout, this, [this] {
        if (activity_action_->isChecked()) request_activity();
        if (!inline_activity_task_.isEmpty() && inline_activity_cursors_.last() == 0)
            request_inline_activity();
    });
    auto select_pane = [this](bool files, bool visible) {
        cancel_change_preview();
        if (!visible) {
            set_side_panel_visible(activity_panel_, false);
            return;
        }
        if (files) {
            const QSignalBlocker blocker(activity_action_);
            activity_action_->setChecked(false);
        } else {
            const QSignalBlocker blocker(files_button_);
            files_button_->setChecked(false);
        }
        activity_status_->setVisible(!files);
        activity_tree_->setVisible(!files);
        set_activity_pagination(activity_newer_->isEnabled(), activity_older_->isEnabled());
        activity_back_->setVisible(!files && !event_task_id_.isEmpty());
        set_side_panel_visible(activity_panel_, true);
        if (files) {
            if (!inspector_->has_review() && inspector_project_root_ != project_cwd_) {
                inspector_project_root_ = project_cwd_;
                inspector_->set_project_root(project_cwd_);
            }
            inspector_->show();
        } else {
            inspector_->hide();
            request_activity();
        }
    };
    connect(files_button_, &QPushButton::toggled, this,
            [select_pane](bool visible) { select_pane(true, visible); });
    connect(activity_action_, &QAction::toggled, this,
            [select_pane](bool visible) { select_pane(false, visible); });
    connect(&ipc_, &UiIpcClient::thread_activity_received, this,
            [this](const QString& id, quint64 request_id, const QJsonObject& payload) {
                activity_inflight_ = false;
                if (event_task_id_.isEmpty() && id == thread_id_ && activity_request_generation_ == activity_generation_ && request_id >= latest_activity_request_) {
                    latest_activity_request_ = request_id;
                    render_activity(payload);
                }
                if (activity_dirty_) {
                    activity_dirty_ = false;
                    if (activity_action_->isChecked()) activity_timer_->start();
                }
            });
    connect(&ipc_, &UiIpcClient::task_events_received, this,
            [this](const QString& id, const QString& task_id, quint64 request_id, const QJsonObject& payload) {
                if (change_preview_request_ != 0 && request_id == change_preview_request_) {
                    cancel_change_preview();
                    if (id != thread_id_) return;
                    if (payload.contains("error")) {
                        set_interim_status(tr("Could not load saved changes. Try View changes again."));
                        return;
                    }
                    const QString origin = payload.value("task_project_root").toString();
                    if (origin.isEmpty()) {
                        set_interim_status("This task’s checkout is unavailable.");
                        return;
                    }
                    if (inspector_project_root_ != origin) {
                        inspector_project_root_ = origin;
                        inspector_->set_project_root(origin);
                    }
                    if (change_preview_path_.isEmpty()) {
                        const auto turn = std::find_if(turns_.begin(), turns_.end(), [&task_id](const ChatTurn& item) {
                            return item.task_id == task_id && !item.changed_files.isEmpty();
                        });
                        if (turn == turns_.end()) return;
                        QStringList paths;
                        for (const auto& path : turn->changed_files) paths.append(path.toString());
                        inspector_->open_task_patch(task_artifact_directory_, task_id, paths);
                    } else {
                        inspector_->open_task_change(task_artifact_directory_, task_id, change_preview_path_);
                    }
                    files_button_->setChecked(true);
                    set_side_panel_visible(activity_panel_, true);
                    return;
                }
                if (request_id == inline_activity_request_) {
                    inline_activity_request_ = 0;
                    if (id == thread_id_ && task_id == inline_activity_task_) {
                        inline_activity_ = payload;
                        render_transcript(!follow_inline_activity_);
                    }
                    if (inline_activity_dirty_) {
                        inline_activity_dirty_ = false;
                        request_inline_activity();
                    }
                    return;
                }
                if (request_id != latest_event_request_) return;
                event_inflight_ = false;
                if (id == thread_id_ && task_id == event_task_id_ && event_request_generation_ == event_generation_) {
                    render_task_events(payload);
                }
                if (event_dirty_) {
                    event_dirty_ = false;
                    if (activity_action_->isChecked() && !event_task_id_.isEmpty()) activity_timer_->start();
                }
            });

    interim_banner_ = new QLabel(column);
    interim_banner_->setObjectName("Muted");
    interim_banner_->setAccessibleName("Conversation status");
    interim_banner_->setTextFormat(Qt::PlainText);
    interim_banner_->setContentsMargins(16, 0, 16, 0);
    interim_banner_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    column_layout->addWidget(interim_banner_);
    interim_banner_->hide();

    // Unified Composer Card
    auto* composer_card = new QFrame(column);
    composer_card->setObjectName("ComposerCard");
    auto* cl = new QVBoxLayout(composer_card);
    cl->setContentsMargins(10, 6, 10, 7);
    cl->setSpacing(3);

    composer_file_strip_ = new QScrollArea(composer_card);
    composer_file_strip_->setObjectName("ComposerFileReferences");
    composer_file_strip_->setFrameShape(QFrame::NoFrame);
    composer_file_strip_->setWidgetResizable(true);
    composer_file_strip_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    composer_file_strip_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    composer_file_strip_->setFixedHeight(40);
    composer_file_strip_->viewport()->setObjectName("ComposerFileViewport");
    auto* file_strip_content = new QWidget(composer_file_strip_);
    file_strip_content->setObjectName("ComposerFileContent");
    composer_file_row_ = new QHBoxLayout(file_strip_content);
    composer_file_row_->setContentsMargins(0, 0, 0, 0);
    composer_file_row_->setSpacing(5);
    composer_file_row_->addStretch();
    composer_file_strip_->setWidget(file_strip_content);
    composer_file_strip_->hide();
    cl->addWidget(composer_file_strip_);

    composer_ = new ProjectComposer(composer_card, [this](const QStringList& files) { add_composer_files(files); },
                                   [this](const QImage& image) { add_composer_image(image); },
                                   [this] { return accepts_images(); });
    composer_->setObjectName("ComposerInput");
    composer_->setAccessibleName("Message");
    composer_->setPlaceholderText("Ask about this project");
    composer_->setToolTip(tr("Enter to send, Shift+Enter for a new line."));
    composer_->setFixedHeight(48);
    composer_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    composer_->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    composer_->installEventFilter(this);
    composer_->viewport()->installEventFilter(this);
    setFocusProxy(composer_);
    cl->addWidget(composer_);
    connect(inspector_, &ProjectInspector::diff_line_referenced, this,
            [this](const QString& relative, qint64 line, bool before, const QString& scope) {
        if (inspector_->isVisible()) insert_diff_reference(inspector_project_root_, relative, line, before, scope);
    });

    auto* bar = new QHBoxLayout();
    bar->setSpacing(8);

    composer_add_files_ = new QPushButton(composer_card);
    composer_add_files_->setObjectName("ComposerAddFiles");
    composer_add_files_->setProperty("toolbarAction", true);
    composer_add_files_->setFixedSize(30, 30);
    composer_add_files_->setIcon(IconLibrary::icon("plus", theme.text_muted, 16));
    composer_add_files_->setAccessibleName(tr("Composer options"));
    connect(composer_add_files_, &QPushButton::clicked, this, &WorkspacePanel::open_composer_menu);

    model_btn_ = new QPushButton(active_model_label(), composer_card);
    model_btn_->setObjectName("ComposerModel");
    model_btn_->setProperty("toolbarAction", true);
    model_btn_->setMaximumWidth(220);
    model_btn_->setFixedHeight(30);
    model_btn_->setIcon(IconLibrary::icon("sliders", theme.text_muted, 14));

    send_btn_ = new QPushButton(composer_card);
    send_btn_->setObjectName("ConversationSend");
    send_btn_->setFixedSize(32, 32);
    send_btn_->setAccessibleName("Send");
    send_btn_->setToolTip("Send (Enter)");
    send_btn_->setIcon(IconLibrary::icon("send", theme.accent_text, 14));
    auto* voice_button = new QPushButton(composer_card);
    voice_button->setObjectName("ConversationAudio");
    voice_button->setProperty("toolbarAction", true);
    voice_button->setFixedSize(32, 30);
    const QIcon audio_icon = IconLibrary::icon("mic_hub", theme.text_muted, 16);
    voice_button->setIcon(audio_icon);
    voice_button->setAccessibleName("Audio");
    voice_button->setToolTip("Audio");
    auto* voice_menu = new QMenu(voice_button);
#ifdef AIDU_HAS_MULTIMEDIA
    voice_audio_ = new VoiceAudio(this);
    auto toggle_recording = [this] {
        if (voice_audio_->recording()) { voice_audio_->finish_capture(); return; }
        if (voice_pending_) { set_interim_status("Wait for the current audio request or stop it first."); return; }
        if (thread_id_.isEmpty() || project_cwd_.isEmpty()) { set_interim_status("Open a project conversation first."); return; }
        voice_audio_->start_capture();
    };
    auto* record_action = voice_menu->addAction("Record microphone (F8)", this, toggle_recording);
    record_action->setObjectName("VoiceRecordMicrophone");
    auto* record_shortcut = new QShortcut(QKeySequence(Qt::Key_F8), this);
    record_shortcut->setContext(Qt::WidgetWithChildrenShortcut);
    record_shortcut->setAutoRepeat(false);
    connect(record_shortcut, &QShortcut::activated, this, toggle_recording);
    auto* cancel_recording = new QShortcut(QKeySequence(Qt::Key_Escape), this);
    cancel_recording->setContext(Qt::WidgetWithChildrenShortcut);
    cancel_recording->setEnabled(false);
    connect(cancel_recording, &QShortcut::activated, this, [this] {
        stop_voice();
        set_interim_status("Recording discarded.");
    });
    connect(voice_button, &QPushButton::clicked, this, [this] {
        if (voice_audio_->recording()) voice_audio_->finish_capture();
    });
    connect(voice_audio_, &VoiceAudio::recording_changed, this, [this, voice_button, voice_menu, cancel_recording, audio_icon](bool recording) {
        cancel_recording->setEnabled(recording);
        const QString label = recording ? "Finish recording" : "Audio";
        voice_button->setAccessibleName(label);
        voice_button->setToolTip(label);
        voice_button->setIcon(recording ? IconLibrary::icon("stop", QColor("#E26D63"), 16) : audio_icon);
        voice_button->setMenu(recording ? nullptr : voice_menu);
        if (recording) set_interim_status("Recording microphone. F8 to transcribe, Esc to discard.");
    });
    connect(voice_audio_, &VoiceAudio::recording_ready, this, [this] {
        request_recorded_voice(voice_audio_->take_recording());
    });
    connect(voice_audio_, &VoiceAudio::audio_error, this, [this](const QString& message) { set_interim_status(message); });
#endif
    auto* transcribe = voice_menu->addAction("Transcribe WAV…", this, [this] {
        const quint64 generation = voice_generation_;
        const QString wav = QFileDialog::getOpenFileName(this, "Choose voice audio", {}, "PCM audio (*.wav)");
        if (!wav.isEmpty() && generation == voice_generation_) request_voice_draft(wav);
    });
    transcribe->setObjectName("VoiceTranscribeWav");
    voice_menu->addAction("Read latest reply", this, [this] { request_voice({}); });
    voice_menu->addAction(voice_audio_ ? "Stop audio" : "Dismiss audio request", this, [this] {
        stop_voice();
        set_interim_status("Audio stopped.");
    });
    voice_button->setMenu(voice_menu);

    bar->addWidget(composer_add_files_);
    bar->addStretch();
    context_button_ = new QToolButton(composer_card);
    context_button_->setObjectName("ChatContext");
    context_button_->setAutoRaise(true);
    context_button_->setAccessibleName(tr("Context and model information"));
    context_button_->hide();
    bar->addWidget(context_button_);
    connect(context_button_, &QToolButton::clicked, this, &WorkspacePanel::show_model_info);
    context_timer_.setSingleShot(true);
    context_timer_.setInterval(320);
    connect(&context_timer_, &QTimer::timeout, this, [this] {
        measure_context(profile_messages(composer_->toPlainText().trimmed()));
    });
    bar->addWidget(model_btn_);
    bar->addWidget(voice_button);
    bar->addWidget(send_btn_);
    cl->addLayout(bar);
    column_layout->addWidget(composer_card);
    composer_layout_timer_ = new QTimer(this);
    composer_layout_timer_->setSingleShot(true);
    connect(composer_layout_timer_, &QTimer::timeout, this, &WorkspacePanel::update_composer_height);
    connect(composer_, &QPlainTextEdit::textChanged, this, [this] {
        update_send_available();
        composer_layout_timer_->start();
        if (uses_profile()) {
            if (workspace_notice_ == tr("Too little context left for an answer. Shorten this message or increase the context.") ||
                workspace_notice_ == tr("Message exceeds the input limit. Your draft is saved.") ||
                workspace_notice_ == tr("Could not count tokens. Check the local server and chat template."))
                set_interim_status({});
            refresh_context();
        }
        if (!restoring_draft_ && !thread_id_.isEmpty()) emit composer_draft_changed();
    });
    update_send_available();

    connect(&ipc_, &UiIpcClient::conversation_voice_finished, this,
            [this](quint64 token, const QString& thread, const QString& project, const QJsonObject& result, const QString& error) {
        voice_recordings_.remove(token);
        const auto is_current = [&] { return token == voice_generation_ && thread == thread_id_ && project == project_cwd_; };
        if (!is_current()) return;
        voice_pending_ = false;
        if (!error.isEmpty()) { set_interim_status("Audio unavailable: " + error); return; }
        if (result.value("draft_only").toBool()) {
            const QString draft = result.value("text").toString().trimmed();
            if (draft.isEmpty()) { set_interim_status("No transcript was returned."); return; }
            QDialog dialog(this);
            dialog.setObjectName("VoiceDraftReview");
            dialog.setWindowTitle("Review voice draft");
            auto* layout = new QVBoxLayout(&dialog);
            auto* text = new QPlainTextEdit(draft, &dialog);
            layout->addWidget(text);
            auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
            buttons->button(QDialogButtonBox::Ok)->setText("Insert into composer");
            connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
            connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
            layout->addWidget(buttons);
            dialog.resize(qMin(width(), 540), 240);
            voice_draft_review_ = &dialog;
            const int decision = dialog.exec();
            voice_draft_review_ = nullptr;
            if (decision == QDialog::Accepted && is_current()) {
                if (!composer_->toPlainText().isEmpty()) composer_->appendPlainText(text->toPlainText());
                else composer_->setPlainText(text->toPlainText());
                composer_->setFocus();
            }
            return;
        }
        const QString output = result.value("output").toString();
#ifdef AIDU_HAS_MULTIMEDIA
        if (voice_audio_->play(output))
            set_interim_status(result.value("truncated").toBool() ? "Playing the first part of the saved reply." : "Playing saved reply audio.");
#else
        if (QFileInfo(output).isFile() && QDesktopServices::openUrl(QUrl::fromLocalFile(output)))
            set_interim_status(result.value("truncated").toBool() ? "Opened audio for the first part of the saved reply." : "Opened saved reply audio.");
        else set_interim_status("Could not open the saved reply audio.");
#endif
    });

    // In-place ModelPickerPopup (overlay child of WorkspacePanel so zero context/terminal loss & clean grabs)
    picker_ = new ModelPickerPopup(this);
    picker_->hide();
    connect(model_btn_, &QPushButton::clicked, this, [this]() {
        if (picker_->isVisible()) close_model_picker();
        else open_model_picker();
    });

    connect(send_btn_, &QPushButton::clicked, this, [this]() {
        if (streaming_) {
            if (!is_streaming_thread(thread_id_) || stop_pending_) return;
            if (profile_chat_inflight_ && running_provider_) {
                running_provider_->cancel_chat();
                return;
            }
            stop_pending_ = ipc_.cancel_chat();
            if (stop_pending_) {
                set_task_progress(tr("Stopping…"));
                refresh_send_button();
            } else {
                set_streaming_ui(false);
                set_interim_status(tr("Stop could not be confirmed."));
            }
            return;
        }
        submit_current_prompt();
    });

    connect(picker_, &ModelPickerPopup::model_selected, this, [this](const QString& model) {
        if (streaming_ || uses_profile()) return;
        override_model_name_ = model;
        reload_from_config();
        set_interim_status({});
        emit model_route_changed();
        close_model_picker();
    });
    connect(picker_, &ModelPickerPopup::profile_selected, this, [this](const QString& profile_id) {
        if (streaming_) return;
        auto* provider = provider_for(profile_id);
        if (!provider) return;
        if (mcp_busy_ && chat_profile_id_ != profile_id) stop_mcp_tool();
        selected_provider_ = provider;
        chat_profile_id_ = profile_id;
        if (!thread_id_.isEmpty()) {
            profile_thread_ = true;
            emit profile_thread_started(thread_id_, profile_id);
        }
        reload_from_config();
        set_interim_status(selected_provider_->chat_blocker(profile_id));
        emit model_route_changed();
        close_model_picker();
    });

    stream_render_timer_ = new QTimer(this);
    stream_render_timer_->setSingleShot(true);
    stream_render_timer_->setInterval(33);
    connect(stream_render_timer_, &QTimer::timeout, this, [this] {
        if (has_streamed_reply()) {
            auto* scroll = transcript_->verticalScrollBar();
            const int old_value = scroll->value();
            const bool following = !find_bar_->is_open() && transcript_->at_latest();
            render_streamed_reply(ThemeTokens::from_config(cfg_.snapshot()));
            scroll->setValue(following ? scroll->maximum() : old_value);
        } else {
            render_transcript();
        }
        if (!stream_snapshot_.isValid() || stream_snapshot_.elapsed() >= 400) {
            stream_snapshot_.start();
            emit thread_updated();
        }
    });

    connect(&ipc_, &UiIpcClient::chat_stop_finished, this,
            [this](const QString& source_thread, bool terminal_received) {
                if (!stop_pending_ || !is_streaming_thread(source_thread)) return;
                const bool from_current = source_thread == thread_id_;
                if (!from_current && background_stream_)
                    emit background_thread_updated(source_thread, serialize_turns(background_stream_->turns));
                set_streaming_ui(false);
                if (from_current) {
                    if (activity_action_->isChecked() || !inline_activity_task_.isEmpty())
                        activity_timer_->start();
                    if (!terminal_received)
                        set_interim_status(tr("Stop could not be confirmed."));
                }
            });

    connect(&ipc_, &UiIpcClient::chat_chunk_received, this,
            [this](const QString& kind, const QString& model, const QString& text, bool is_final, int, const QString&,
                   const QString& source_thread, const QString& task_id) {
                const bool from_current = source_thread.isEmpty() || source_thread == thread_id_;
                const bool from_running = streaming_ &&
                    (source_thread.isEmpty() ? is_streaming_thread(thread_id_) : source_thread == streaming_thread_id_);
                const bool tool_event = kind == "tool_call" || kind == "tool_result";
                if (from_running && tool_event)
                    emit terminal_tool_event(streaming_thread_id_, kind + " · " + text);
                if (from_current && from_running && tool_event && !task_id.isEmpty() && task_id == activity_candidate_task_) {
                    activity_candidate_task_.clear();
                    if (inline_activity_task_.isEmpty() || follow_inline_activity_) {
                        select_inline_activity(task_id, true);
                        render_transcript();
                    }
                }
                if ((activity_action_->isChecked() || (!task_id.isEmpty() && task_id == inline_activity_task_)) &&
                    from_current &&
                    (kind == "task_started" || tool_event || is_final))
                    activity_timer_->start();
                if (from_running && !is_final) {
                    if (kind == "interim_status") {
                        set_task_progress(text.simplified().left(180));
                    } else if (kind == "task_started") {
                        set_task_progress("Working on the task…");
                    } else if (kind == "tool_call") {
                        set_task_progress(QString("Using %1…").arg(text.simplified().replace('_', ' ').left(90)));
                    }
                }
                if (!from_current) {
                    if (!from_running || !background_stream_) return;
                    auto& stream = *background_stream_;
                    if (kind == "task_started" && !task_id.isEmpty() && !stream.turns.empty() &&
                        stream.turns.back().role == "user") {
                        stream.turns.back().task_id = task_id;
                    } else if (kind == "error") {
                        stream.turns.push_back({"error", model, text, {}, task_id, {}, {}});
                    } else if ((kind == "delta" || kind == "done") && !text.isEmpty()) {
                        append_streamed_text(stream.turns, stream.reply_index, model, text, task_id);
                    }
                    if (is_final) {
                        emit background_thread_updated(streaming_thread_id_, serialize_turns(stream.turns));
                        set_streaming_ui(false);
                    }
                    return;
                }
                if (kind == "task_started") {
                    if (!task_id.isEmpty() && !turns_.empty() && turns_.back().role == "user" &&
                        is_streaming_thread(thread_id_)) {
                        turns_.back().task_id = task_id;
                        activity_candidate_task_ = task_id;
                        render_transcript();
                    }
                } else if (kind == "interim_status" || kind == "tool_call" || kind == "tool_result") {
                    return;
                } else if (kind == "error") {
                    stream_render_timer_->stop();
                    append_turn("error", model, text);
                    set_streaming_ui(false);
                } else {
                    if (!text.isEmpty()) {
                        append_chat_delta(model, text, task_id);
                    }
                    if (is_final) set_streaming_ui(false);
                }
            });

    reload_from_config();
    render_transcript();
}

QString WorkspacePanel::active_model_label() const {
    if (uses_profile()) {
        if (!selected_provider_) return tr("Missing model");
        for (const auto& [id, name] : selected_provider_->chat_models())
            if (id == chat_profile_id_) return name;
        return tr("Missing model");
    }
    if (!override_model_name_.isEmpty()) return override_model_name_;
    auto snap = cfg_.snapshot();
    std::string slot_key = "routing.sub_models.api.heavy_coding";
    QString slot_id = "gemini_heavy_coding";
    if (const auto* v = config::get_by_dotted_key(snap, slot_key); v && v->is_string()) {
        slot_id = QString::fromStdString(std::get<std::string>(v->data));
    }
    if (const auto* ov = config::get_by_dotted_key(snap, "routing.single_model_override.enabled");
        ov && ov->is_bool() && std::get<bool>(ov->data)) {
        if (const auto* om = config::get_by_dotted_key(snap, "routing.single_model_override.model_id");
            om && om->is_string()) {
            slot_id = QString::fromStdString(std::get<std::string>(om->data));
        }
    }
    std::string mkey = "models." + slot_id.toStdString() + ".model_name";
    if (const auto* mn = config::get_by_dotted_key(snap, mkey); mn && mn->is_string()) {
        return QString::fromStdString(std::get<std::string>(mn->data));
    }
    return "Model";
}

void WorkspacePanel::reload_from_config() {
    auto snap = cfg_.snapshot();
    if (const auto* e = config::get_by_dotted_key(snap, "ui.workspace.default_effort"); e && e->is_string()) {
        active_effort_ = QString::fromStdString(std::get<std::string>(e->data));
    }
    transcript_->set_motion(AnimationSettings::from_config(snap));
    refresh_context();
    const QString mlabel = active_model_label();
    model_btn_->setText(mlabel);
    model_btn_->setToolTip("Choose chat model (Ctrl+M)");
    const bool ranking = selected_provider_ && chat_profile_id_.startsWith("weights:") &&
                         selected_provider_->model_info(chat_profile_id_).value("protocol") == "reranker";
    const auto project = project_cwd_.isEmpty() ? QString{} : QDir(project_cwd_).dirName();
    composer_->setPlaceholderText(ranking ? tr("Query on the first line, passage below (Shift+Enter)") :
                                  project.isEmpty() ? tr("Send a message") : tr("Ask about %1").arg(project));
    update_composer_actions();
    if (picker_->isVisible()) refresh_model_picker();
}

void WorkspacePanel::set_streaming_ui(bool active) {
    const bool changed = streaming_ != active;
    const bool finish_reply = !active && (has_streamed_reply() || stream_render_timer_->isActive());
    streaming_ = active;
    if (!active) {
        stop_pending_ = false;
        stream_render_timer_->stop();
        streaming_turn_ = -1;
        background_stream_.reset();
        streaming_thread_id_.clear();
        task_progress_.clear();
        activity_candidate_task_.clear();
    }
    refresh_send_button();
    if (finish_reply) {
        render_transcript();
        emit thread_updated();
    } else {
        transcript_->set_progress_text(visible_task_progress());
    }
    if (changed) emit active_request_changed(streaming_thread_id_);
}

void WorkspacePanel::refresh_send_button() {
    const bool stoppable = is_streaming_thread(thread_id_);
    const auto theme = ThemeTokens::from_config(cfg_.snapshot());
    send_btn_->setProperty("stopping", stoppable);
    send_btn_->setAccessibleName(stoppable ? (stop_pending_ ? tr("Stopping…") : tr("Stop")) : tr("Send"));
    send_btn_->setToolTip(stoppable ? (stop_pending_ ? tr("Waiting for the task to finish") : tr("Stop task"))
                                    : streaming_ ? tr("A task is running in another chat.") : tr("Send (Enter)"));
    send_btn_->setIcon(IconLibrary::icon(stoppable ? "stop" : "send",
                                       stoppable ? QColor(Qt::white) : theme.accent_text, 14));
    send_btn_->style()->unpolish(send_btn_);
    send_btn_->style()->polish(send_btn_);
    update_send_available();
}

void WorkspacePanel::update_send_available() {
    const bool waiting_for_checkout = !handoff_thread_id_.isEmpty() && handoff_thread_id_ == thread_id_;
    send_btn_->setEnabled((is_streaming_thread(thread_id_) && !stop_pending_) ||
                          (!streaming_ && !mcp_busy_ && !waiting_for_checkout &&
                           (!composer_->toPlainText().trimmed().isEmpty() || !composer_attachments_.isEmpty())));
}

void WorkspacePanel::update_composer_height() {
    const int insets = qMax(0, composer_->height() - composer_->viewport()->height());
    const int minimum = qMax(48, 2 * composer_->fontMetrics().lineSpacing() + insets);
    const int maximum = qMax(minimum, qMin(height() / 3, 196));
    const auto* document = composer_->document();
    const auto* layout = document->documentLayout();
    qreal needed = insets + 2 * document->documentMargin();
    for (auto block = document->begin(); block.isValid() && needed < maximum; block = block.next())
        needed += layout->blockBoundingRect(block).height();

    const int input_height = qBound(minimum, qCeil(needed), maximum);
    if (composer_->height() == input_height) return;
    auto* scroll = transcript_->verticalScrollBar();
    const bool following = scroll->maximum() - scroll->value() <= 24;
    composer_->setFixedHeight(input_height);
    composer_->parentWidget()->layout()->activate();
    composer_->parentWidget()->parentWidget()->layout()->activate();
    if (following) scroll->setValue(scroll->maximum());
}

void WorkspacePanel::submit_current_prompt() {
    if (streaming_ || mcp_busy_) return;
    if (!handoff_thread_id_.isEmpty() && handoff_thread_id_ == thread_id_) return;
    const QString txt = composer_->toPlainText().trimmed();
    if (txt.isEmpty() && composer_attachments_.isEmpty()) return;
    if (attachment_failed_) {
        const auto thread = thread_id_;
        if (QMessageBox::question(this, tr("Missing attachment"),
            tr("Some files could not be attached. Send without those files?"),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes ||
            thread != thread_id_ || streaming_) return;
        attachment_failed_ = false;
    }
    if (!uses_profile() && !has_project_context() && override_model_name_.isEmpty()) {
        set_interim_status(tr("Choose a chat model to send this message."));
        open_model_picker();
        return;
    }
    if (uses_project_tools() && !runtime_online_) {
        set_interim_status(tr("Project tools are offline. Reconnect the coding runtime or turn off project tools in Composer options."));
        ipc_.ping_services();
        return;
    }
    if (const auto blocker = attachments_blocker(); !blocker.isEmpty()) { set_interim_status(blocker); return; }
    const QString coding_profile = tools_available() && uses_project_tools() ? chat_profile_id_ : QString{};
    const bool run_project_tools = !coding_profile.isEmpty();
    const QStringList tools = run_project_tools ? enabled_tools_ : QStringList{};
    const QString system = accepts_system_message() ? system_message_ : QString{};
    const auto attachments = composer_attachments_;
    QString prompt = txt;
    if (!composer_project_files_.isEmpty()) {
        const auto command = txt.section(QRegularExpression("\\s+"), 0, 0);
        if (command == "/news" || command == "/extract") {
            set_interim_status(tr("Remove project file references to run this command."));
            return;
        }
        QStringList paths;
        for (const auto& path : composer_project_files_) {
            const auto absolute = QDir(project_cwd_).absoluteFilePath(path);
            if (ProjectInspector::reference_path(project_cwd_, absolute) != path) {
                set_interim_status(tr("Project file unavailable: %1").arg(path));
                return;
            }
            paths.append("- " + path);
        }
        prompt += kProjectFileFooter;
        prompt += paths.join('\n');
    }
    const auto submitted_prompt = run_project_tools ? attachment_text(prompt, attachments) : prompt;
    if (run_project_tools && (submitted_prompt.toUcs4().size() > 12000 || system.toUcs4().size() > 12000)) {
        set_interim_status(tr("Project requests allow up to 12,000 characters each in the message with attachments and in the system message."));
        return;
    }
    QJsonArray local_messages;
    if (uses_profile()) {
        if (!selected_provider_) { set_interim_status(tr("This model profile is unavailable.")); return; }
        const auto blocker = selected_provider_->chat_blocker(chat_profile_id_);
        if (!blocker.isEmpty()) { set_interim_status(blocker); return; }
        if (!run_project_tools) {
            if (attachment_text(prompt, attachments).toUtf8().size() + system.toUtf8().size() > prompt_limit()) {
                set_interim_status(tr("Message exceeds the input limit. Your draft is saved."));
                return;
            }
            if (measured_tokens_ < 0 || !composer_project_files_.isEmpty()) {
                const auto messages = profile_messages(prompt);
                if (measured_tokens_ < 0 || measured_messages_.isEmpty() || measured_messages_.last() != messages.last()) {
                    if (submit_when_measured_) return;
                    submit_when_measured_ = true;
                    context_timer_.stop();
                    measure_context(messages);
                    return;
                }
            }
            const auto context = selected_provider_->chat_context(chat_profile_id_);
            if (context > 0 && measured_tokens_ + 16 > context && prompt_limit() > kMaxPromptBytes &&
                !remote_measured_ && !submit_when_measured_ &&
                std::none_of(attachments.begin(), attachments.end(), [](const QJsonValue& v){ return v.toObject()["upload"].toBool(); })) {
                const QPointer<WorkspacePanel> guard(this);
                submit_when_measured_ = true;
                set_interim_status(tr("Checking the context with Gemini…"));
                selected_provider_->count_remote(chat_profile_id_, measured_messages_, [guard, rev = context_revision_](int count) {
                    if (!guard || guard->context_revision_ != rev) return;
                    guard->submit_when_measured_ = false;
                    if (count < 0) { guard->set_interim_status(tr("Gemini token count failed. Your draft is saved.")); return; }
                    guard->measured_tokens_ = count;
                    guard->remote_measured_ = true;
                    guard->submit_current_prompt();
                });
                return;
            }
            if (context > 0 && measured_tokens_ + 16 > context) {
                set_interim_status(tr("Too little context left for an answer. Shorten this message or increase the context."));
                return;
            }
            local_messages = measured_messages_;
        }
    }
    bool allow_write = false;
    bool allow_test = false;
    if (run_project_tools) {
        const QString thread = thread_id_;
        const QString project = project_cwd_;
        QDialog dialog(this);
        dialog.setObjectName("ProjectTaskPermissions");
        dialog.setWindowTitle(tr("Project task permissions"));
        auto* layout = new QVBoxLayout(&dialog);
        auto* location = new QLabel(tr("Project folder: %1").arg(QDir::toNativeSeparators(project)), &dialog);
        location->setTextFormat(Qt::PlainText);
        location->setWordWrap(true);
        layout->addWidget(location);
        auto* write = new QCheckBox(tr("Allow project file edits for this request"), &dialog);
        write->setObjectName("ProjectTaskAllowWrite");
        const bool can_write = tools.contains("create_file") || tools.contains("edit_file");
        write->setVisible(can_write);
        layout->addWidget(write);
        auto* test = new QCheckBox(tr("Allow running project tests after edits for this request"), &dialog);
        test->setObjectName("ProjectTaskAllowTest");
        test->setVisible(can_write && tools.contains("run_tests"));
        test->setEnabled(false);
        connect(write, &QCheckBox::toggled, test, [test](bool allowed) {
            test->setEnabled(allowed);
            if (!allowed) test->setChecked(false);
        });
        layout->addWidget(test);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
        buttons->button(QDialogButtonBox::Ok)->setText(tr("Send request"));
        connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        layout->addWidget(buttons);
        if (dialog.exec() != QDialog::Accepted || streaming_ || thread_id_ != thread || project_cwd_ != project ||
            chat_profile_id_ != coding_profile || enabled_tools_ != tools || !tools_available()) return;
        allow_write = !write->isHidden() && write->isChecked();
        allow_test = allow_write && !test->isHidden() && test->isChecked();
    }
    const auto history = run_project_tools ? coding_history() : QJsonArray{};
    if (uses_profile()) {
        profile_thread_ = true;
        emit profile_thread_started(thread_id_, chat_profile_id_);
    }
    if (run_project_tools && coding_profile_id_ != coding_profile) {
        coding_profile_id_ = coding_profile;
        emit coding_profile_changed(thread_id_, coding_profile_id_);
    }
    const int input_tokens = measured_tokens_;
    composer_project_files_.clear();
    composer_attachments_ = {};
    update_composer_files();
    composer_->clear();
    emit composer_draft_changed();
    update_composer_height();
    if (!attachments.isEmpty()) {
        // The visible turn keeps filenames while its structured attachments carry the payload.
        const QString display = prompt.isEmpty() ? tr("Attachments") : prompt;
        turns_.push_back({"user", "you", display});
        turns_.back().attachments = attachments;
        if (display != prompt) turns_.back().meta = "attachments_only";
        render_transcript();
        emit thread_updated();
    } else {
        append_turn("user", "you", prompt);
    }
    transcript_->jump_to_latest();
    set_interim_status({});
    task_progress_ = "Submitting request…";
    streaming_thread_id_ = thread_id_;
    set_streaming_ui(true);
    emit prompt_submitted(txt.isEmpty() ? attachments.first().toObject().value("name").toString() : txt);
    if (local_messages.isEmpty()) {
        ipc_.send_chat(submitted_prompt, active_effort_,
                       run_project_tools ? coding_profile : override_model_name_, "text_reasoning",
                       project_cwd_, thread_id_, allow_write, allow_test, tools, system, history);
    } else {
        profile_chat_inflight_ = true;
        running_provider_ = selected_provider_;
        set_task_progress(tr("Waiting for a response…"));
        const auto model = active_model_label();
        const QPointer<WorkspacePanel> panel(this);
        selected_provider_->send_chat(chat_profile_id_, local_messages, input_tokens,
            [panel, model](const QString& chunk, bool reasoning) {
                if (!panel || !panel->profile_chat_inflight_) return;
                if (!chunk.isEmpty()) {
                    if (!panel->task_progress_.isEmpty()) panel->set_task_progress({});
                    panel->append_chat_delta(model, chunk);
                } else if (reasoning && !panel->task_progress_.isEmpty() && !panel->task_progress_.startsWith(tr("Reasoning"))) {
                    panel->set_task_progress(tr("Reasoning…"));
                }
            },
            [panel, model](const QJsonObject& usage, const QString& error) {
                if (panel) panel->finish_profile_chat(model, usage, error);
            });
    }
}

qsizetype WorkspacePanel::prompt_limit() const {
    return selected_provider_ && chat_profile_id_.startsWith("api:") &&
        selected_provider_->model_info(chat_profile_id_)["protocol"] == "gemini" ? 8 * 1024 * 1024 : kMaxPromptBytes;
}

QJsonArray WorkspacePanel::profile_messages(const QString& prompt) const {
    const auto limit = prompt_limit();
    const bool images = accepts_images();
    QJsonArray messages{QJsonObject{{"role", "user"}, {"content", profile_content(prompt, composer_attachments_, images, &media_cache_, &upload_files_)}}};
    if (selected_provider_ && selected_provider_->capabilities(chat_profile_id_).value("reranking") == "supported")
        return messages;
    const QString system = accepts_system_message() ? system_message_ : QString{};
    qsizetype bytes = attachment_text(prompt, composer_attachments_).toUtf8().size() + system.toUtf8().size();
    qsizetype media_bytes = 0;
    for (const auto& entry : composer_attachments_) media_bytes += entry.toObject().value("image_url").toString().size();
    const ChatTurn* reply = nullptr;
    for (auto it = turns_.crbegin(); it != turns_.crend() && messages.size() < (limit > kMaxPromptBytes ? 2049 : 65); ++it) {
        if (it->role == "ai" && !it->usage.value("interrupted").toBool() && !it->text.trimmed().isEmpty()) {
            reply = &*it;
        } else if (it->role == "user" && reply) {
            const auto text = it->meta == "attachments_only" ? QString{} : it->text;
            bytes += attachment_text(text, it->attachments).toUtf8().size() + reply->text.toUtf8().size();
            if (bytes > limit) break;
            qsizetype turn_media = 0;
            for (const auto& entry : it->attachments) turn_media += entry.toObject().value("image_url").toString().size();
            // Keep the previous exchange as text when including its image would exceed the media budget.
            const bool include_images = images && media_bytes + turn_media <= kMaxImagePayload;
            if (include_images) media_bytes += turn_media;
            messages.prepend(QJsonObject{{"role", "assistant"}, {"content", reply->text}});
            messages.prepend(QJsonObject{{"role", "user"}, {"content", profile_content(text, it->attachments, include_images)}});
            reply = nullptr;
        }
    }
    if (!system.isEmpty()) messages.prepend(QJsonObject{{"role", "system"}, {"content", system}});
    return messages;
}

QJsonArray WorkspacePanel::coding_history() const {
    QJsonArray history;
    qsizetype bytes = 0;
    for (auto it = turns_.crbegin(); it != turns_.crend() && history.size() < 300; ++it) {
        if (it->role != "user" && it->role != "ai" && it->role != "error") continue;
        const auto source = it->meta == "attachments_only" ? QString{} : it->text;
        const auto content = attachment_text(source, it->attachments, true).left(200000);
        bytes += content.toUtf8().size();
        if (bytes > 128 * 1024) break;
        QJsonObject turn{{"role", it->role == "ai" ? QStringLiteral("assistant") : it->role}, {"content", content}};
        if (!it->task_id.isEmpty()) turn.insert("task_id", it->task_id);
        history.prepend(turn);
    }
    return history;
}

void WorkspacePanel::append_chat_delta(const QString& model, const QString& text, const QString& task_id) {
    if (background_stream_) {
        auto& stream = *background_stream_;
        append_streamed_text(stream.turns, stream.reply_index, model, text, task_id);
    } else if (append_streamed_text(turns_, streaming_turn_, model, text, task_id)) {
        render_transcript();
        emit thread_updated();
    } else if (!stream_render_timer_->isActive()) {
        stream_render_timer_->start();
    }
}

void WorkspacePanel::finish_profile_chat(const QString& model, const QJsonObject& usage, const QString& error) {
    if (!profile_chat_inflight_) return;
    profile_chat_inflight_ = false;
    running_provider_.clear();
    auto& turns = background_stream_ ? background_stream_->turns : turns_;
    const int index = background_stream_ ? background_stream_->reply_index : streaming_turn_;
    if (index >= 0) {
        auto& answer = turns.at(static_cast<size_t>(index));
        answer.usage = usage;
        if (!error.isEmpty()) answer.usage.insert("interrupted", true);
        if (answer.text.trimmed().isEmpty()) turns.pop_back();
    }
    if (!error.isEmpty()) turns.push_back({"error", model, error, {}, {}, {}, {}});
    const bool visible = !background_stream_;
    const bool following = visible && !find_bar_->is_open() && transcript_->at_latest();
    if (!visible) emit background_thread_updated(streaming_thread_id_, serialize_turns(turns));
    stream_render_timer_->stop();
    streaming_turn_ = -1;
    set_streaming_ui(false);
    if (visible) {
        render_transcript();
        if (following) transcript_->jump_to_latest();
        emit thread_updated();
        refresh_context();
    }
}

void WorkspacePanel::refresh_context() {
    context_timer_.stop();
    submit_when_measured_ = false;
    measured_tokens_ = -1;
    remote_measured_ = false;
    measured_messages_ = {};
    ++context_revision_;
    for (const auto& provider : providers_)
        if (provider) provider->cancel_count();
    const bool available = selected_provider_ && uses_profile();
    context_button_->setVisible(available);
    if (!available) return;
    const int size = selected_provider_->chat_context(chat_profile_id_);
    const auto last = !turns_.empty() && turns_.back().model == active_model_label()
        ? turns_.back().usage : QJsonObject{};
    const int used = last.value("total_tokens").toInt(-1);
    const int last_size = last.value("context").toInt(size);
    const auto draft = composer_->toPlainText().trimmed();
    const auto input = attachment_text(draft, composer_attachments_).toUtf8().size() + system_message_.toUtf8().size();
    if (size != 0 && !streaming_ && !(tools_available() && uses_project_tools()) &&
        (!draft.isEmpty() || !composer_attachments_.isEmpty()) && input <= prompt_limit() &&
        attachments_blocker().isEmpty()) {
        context_button_->setText("…");
        context_button_->setToolTip(tr("Counting the prompt and history…"));
        context_timer_.start();
    } else if (last_size > 0 && used >= 0) {
        context_button_->setText(tr("%1%").arg(qRound(100.0 * used / last_size)));
        context_button_->setToolTip(tr("Last request · %1 / %2 tokens · %3 remaining")
                                     .arg(used).arg(last_size).arg(qMax(0, last_size - used)));
    } else if (used >= 0) {
        context_button_->setText(QString::number(used));
        context_button_->setToolTip(tr("Last request · %1 total tokens reported by provider").arg(used));
    } else {
        context_button_->setText("ⓘ");
        context_button_->setToolTip(tr("Model information"));
    }
}

void WorkspacePanel::measure_context(QJsonArray messages) {
    if (!selected_provider_ || !uses_profile() || streaming_) return;
    const int size = selected_provider_->chat_context(chat_profile_id_);
    if (!size) return;
    const QPointer<WorkspacePanel> panel(this);
    selected_provider_->count_tokens(messages, [panel, messages, size, revision = context_revision_](int tokens) mutable {
        if (!panel || revision != panel->context_revision_) return;
        if (tokens < 0) {
            panel->context_button_->setText("?");
            panel->context_button_->setToolTip(tr("Token count unavailable"));
            if (panel->submit_when_measured_)
                panel->set_interim_status(tr("Could not count tokens. Check the local server and chat template."));
            panel->submit_when_measured_ = false;
            return;
        }
        const int reserve = qBound(32, size / 5, 1024);
        const int first = messages.first().toObject().value("role") == "system" ? 1 : 0;
        const auto pairs = (messages.size() - 1 - first) / 2;
        if (size > 0 && tokens + reserve > size && pairs > 0 && panel->prompt_limit() == kMaxPromptBytes) {
            const int skip = qBound(1, qCeil(pairs * (tokens + reserve - size) / double(tokens)), int(pairs));
            for (int i = 0; i < skip * 2; ++i) messages.removeAt(first);
            panel->measure_context(messages);
            return;
        }
        panel->measured_messages_ = std::move(messages);
        panel->measured_tokens_ = tokens;
        const auto prefix = panel->selected_provider_->exact_count() ? QString{} : QStringLiteral("≈");
        const auto attachments = panel->composer_attachments_;
        if (std::any_of(attachments.begin(), attachments.end(), [](const QJsonValue& v) { return v.toObject().contains("media_id"); })) {
            panel->context_button_->setText("ⓘ");
            panel->context_button_->setToolTip(tr("Audio and video usage is reported after sending."));
        } else if (size > 0) {
            panel->context_button_->setText(prefix + tr("%1%").arg(qRound(100.0 * tokens / size)));
            panel->context_button_->setToolTip(prefix + tr("Prompt and history · %1 / %2 tokens · %3 remaining")
                                                 .arg(tokens).arg(size).arg(qMax(0, size - tokens)));
        } else {
            panel->context_button_->setText(prefix + QString::number(tokens));
            panel->context_button_->setToolTip(prefix + tr("%1 input tokens · Provider default").arg(tokens));
        }
        if (panel->submit_when_measured_) {
            panel->submit_when_measured_ = false;
            panel->submit_current_prompt();
        }
    });
}

void WorkspacePanel::show_model_info() {
    if (!selected_provider_ || !uses_profile()) return;
    const auto info = selected_provider_->model_info(chat_profile_id_);
    if (info.isEmpty()) { set_interim_status(tr("This profile is missing.")); return; }
    auto* dialog = new QDialog(this);
    dialog->setObjectName("ChatModelInfo");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(tr("Model information"));
    auto* layout = new QVBoxLayout(dialog);
    auto* fields = new QFormLayout();
    fields->setVerticalSpacing(10);
    fields->setHorizontalSpacing(24);
    layout->addLayout(fields);
    const auto add = [dialog, fields](const QString& label, const QString& text) {
        if (text.isEmpty()) return;
        auto* value = new QLabel(text, dialog);
        value->setTextFormat(Qt::PlainText);
        value->setWordWrap(true);
        value->setTextInteractionFlags(Qt::TextSelectableByMouse);
        fields->addRow(label, value);
    };
    add(tr("Model"), info.value("name").toString());
    add(tr("File"), info.value("path").toString());
    add(tr("Projector"), info.value("projector").toString());
    const auto features = selected_provider_->capabilities(chat_profile_id_);
    QStringList supported, failed, documented;
    const QList<QPair<QString, QString>> names{
        {"text", tr("Text")}, {"streaming", tr("Streaming")}, {"vision", tr("Vision")},
        {"structured", tr("Structured output")}, {"system", tr("System messages")},
        {"reasoning", tr("Reasoning output")}, {"reranking", tr("Reranking")},
        {"embeddings", tr("Embeddings")}, {"audio", tr("Audio")}, {"video", tr("Video")}, {"tools", tr("Tool calls")}
    };
    for (const auto& [key, title] : names) {
        if (features.value(key) == "documented") documented << title;
        if (features.value(key) == "supported") supported << title;
        if (features.value(key) == "failed") failed << title;
    }
    add(tr("Documented inputs"), documented.join(", "));
    add(tr("Verified"), supported.join(", "));
    add(tr("Failed checks"), failed.join(", "));
    if (supported.isEmpty() && failed.isEmpty())
        add(tr("Capabilities"), tr("Run Test in Settings → Models to check this profile."));
    add(tr("Protocol"), info.value("protocol").toString());
    add(tr("Model ID / folder"), info.value("model").toString());
    add(tr("Connection"), info.value("endpoint").toString());
    const auto number = [&](const QString& label, const char* key) {
        if (info.value(key).isDouble()) add(label, QLocale().toString(info.value(key).toInteger()));
    };
    const int active = selected_provider_->chat_context(chat_profile_id_);
    if (info.contains("n_ctx")) number(tr("Active context"), "n_ctx");
    else {
        const int configured = info.value("configured_context").toInt();
        if (configured > 0) number(tr("Configured context"), "configured_context");
        else add(tr("Configured context"), tr("Auto"));
        if (active > 0 && (!configured || active < configured))
            add(tr("Server limit"), QLocale().toString(active));
    }
    const auto last = !turns_.empty() && turns_.back().model == active_model_label()
        ? turns_.back().usage : QJsonObject{};
    const int size = measured_tokens_ < 0 ? last.value("context").toInt(active) : active;
    const int used = measured_tokens_ < 0 ? last.value("total_tokens").toInt(-1) : measured_tokens_;
    if (size > 0 && used >= 0) {
        auto* bar = new QProgressBar(dialog);
        bar->setAlignment(Qt::AlignCenter);
        bar->setRange(0, size);
        bar->setValue(qMin(size, used));
        bar->setFormat(tr("%1 / %2 tokens").arg(used).arg(size));
        const bool estimated = measured_tokens_ >= 0 && !remote_measured_ && !selected_provider_->exact_count();
        fields->addRow(measured_tokens_ < 0 ? tr("Last request") :
                        estimated ? tr("Estimated input") : tr("Prompt and history"), bar);
        add(tr("Remaining"), tr("%1 tokens").arg(qMax(0, size - used)));
    }
    if (last.contains("total_tokens")) {
        QStringList counts;
        for (const auto& [field, label] : QList<QPair<QString, QString>>{
                {"prompt_tokens", tr("input")}, {"completion_tokens", tr("output")},
                {"reasoning_tokens", tr("reasoning")}, {"tool_tokens", tr("tools")}, {"total_tokens", tr("total")}})
            if (last.contains(field)) counts << QString::number(last.value(field).toInt()) + " " + label;
        add(tr("Provider usage"), counts.join(" · "));
    }
    if (info.value("protocol") == "gemini") {
        if (info.value("model") == "gemini-3.1-flash-lite")
            add(tr("API support"), tr("Search, Maps, code execution, file search, URL context and function calling (not enabled here)"));
        if (!streaming_ && composer_project_files_.isEmpty() && attachments_blocker().isEmpty() &&
            (!composer_->toPlainText().trimmed().isEmpty() || !composer_attachments_.isEmpty())) {
            auto* count = new QPushButton(tr("Count tokens with Gemini"), dialog);
            count->setObjectName("CountWithGemini");
            auto* report = new QLabel(tr("Sends input, attachments and history to this API for counting."), dialog);
            report->setWordWrap(true);
            report->setObjectName("GeminiCountResult");
            layout->addWidget(report);
            layout->addWidget(count);
            for (const auto& item : composer_attachments_) {
                if (!item.toObject()["upload"].toBool()) continue;
                count->setEnabled(false);
                report->setText(tr("Gemini Files uploads on Send. Token usage will appear after the response."));
            }
            connect(count, &QPushButton::clicked, dialog, [this, count, report, revision = context_revision_] {
                if (revision != context_revision_ || !selected_provider_ || streaming_) return;
                const auto messages = profile_messages(composer_->toPlainText().trimmed());
                count->setEnabled(false);
                report->setText(tr("Counting with Gemini…"));
                const QPointer<QLabel> guard(report);
                const QPointer<WorkspacePanel> panel(this);
                selected_provider_->count_remote(chat_profile_id_, messages, [guard, panel, count, revision, messages](int tokens) {
                    if (!guard || !panel || revision != panel->context_revision_) return;
                    count->setEnabled(true);
                    if (tokens < 0) { guard->setText(tr("Gemini could not count this input.")); return; }
                    const auto text = tr("Gemini · %1 input tokens").arg(tokens);
                    guard->setText(text);
                    const auto limit = panel->selected_provider_->chat_context(panel->chat_profile_id_);
                    if (limit > 0 && tokens + 16 > limit) {
                        guard->setText(text + tr(" · Exceeds context before history trimming"));
                        return;
                    }
                    panel->context_timer_.stop();
                    panel->measured_tokens_ = tokens;
                    panel->measured_messages_ = messages;
                    panel->remote_measured_ = true;
                    panel->context_button_->setText(QString::number(tokens));
                    panel->context_button_->setToolTip(text);
                });
            });
        }
    }
    number(tr("Training context"), "n_ctx_train");
    if (info.contains("file_size"))
        add(tr("File size"), QLocale().formattedDataSize(info.value("file_size").toInteger(), 2));
    number(tr("Parameters"), "n_params");
    number(tr("Embedding size"), "n_embd");
    number(tr("Vocabulary"), "n_vocab");
    number(tr("Vocabulary type"), "vocab_type");
    number(tr("Parallel slots"), "total_slots");
    add(tr("Server build"), info.value("build_info").toString());
    if (const auto source = info.value("chat_template").toString(); !source.isEmpty()) {
        auto* toggle = new QPushButton(tr("Chat template"), dialog);
        toggle->setCheckable(true);
        auto* editor = new QPlainTextEdit(dialog);
        editor->setReadOnly(true);
        editor->setMaximumHeight(190);
        editor->hide();
        connect(toggle, &QPushButton::toggled, dialog, [editor, dialog, source](bool open) {
            if (open && editor->document()->isEmpty()) editor->setPlainText(source);
            editor->setVisible(open);
            dialog->adjustSize();
        });
        layout->addWidget(toggle);
        layout->addWidget(editor);
    }
    dialog->setMinimumWidth(qBound(280, width() - 24, 490));
    dialog->open();
}

bool WorkspacePanel::supports_project_tools() const {
    if (!has_project_context() || !uses_gguf() || !selected_provider_) return false;
    const auto capabilities = selected_provider_->capabilities(chat_profile_id_);
    return capabilities.value("structured") == "supported" || capabilities.value("tools") == "supported";
}

bool WorkspacePanel::uses_project_tools() const {
    return !enabled_tools_.isEmpty() && supports_project_tools();
}

bool WorkspacePanel::tools_available() const {
    return runtime_online_ && supports_project_tools() && selected_provider_->chat_blocker(chat_profile_id_).isEmpty();
}

bool WorkspacePanel::accepts_attachments() const {
    if (!selected_provider_) return false;
    const auto capabilities = selected_provider_->capabilities(chat_profile_id_);
    // Local text is inlined in the ordinary chat prompt. No provider upload API is involved.
    const auto text = capabilities.value("text").toString();
    return (text == "supported" || (text == "unknown" && selected_provider_->chat_context(chat_profile_id_) != 0)) &&
           capabilities.value("reranking") != "supported" && capabilities.value("embeddings") != "supported";
}

bool WorkspacePanel::accepts_media() const {
    return selected_provider_ && !uses_project_tools() &&
        selected_provider_->capabilities(chat_profile_id_).value("video") == "documented";
}

bool WorkspacePanel::accepts_images() const {
    return accepts_attachments() && !(tools_available() && uses_project_tools()) &&
           selected_provider_->capabilities(chat_profile_id_).value("vision") == "supported";
}

bool WorkspacePanel::accepts_system_message() const {
    return selected_provider_ && ((tools_available() && uses_project_tools()) ||
           selected_provider_->capabilities(chat_profile_id_).value("system") == "supported");
}

void WorkspacePanel::set_runtime_online(bool online) {
    if (runtime_online_ == online) return;
    runtime_online_ = online;
    refresh_context();
    update_composer_actions();
}

void WorkspacePanel::update_composer_actions() {
    const bool tools = tools_available();
    const bool references = has_project_context() && (!uses_profile() || (tools && uses_project_tools()));
    const bool tools_selected = uses_project_tools();
    const bool available = mcp_busy_ || tools || references || accepts_attachments() || accepts_system_message() || tools_selected;
    composer_add_files_->setVisible(available);
    composer_add_files_->setEnabled(available);
    const QString count = tools_selected ? QString::number(enabled_tools_.size()) : QString{};
    composer_add_files_->setText(count);
    composer_add_files_->setFixedWidth(count.isEmpty() ? 30 : 42);
    const auto name = count.isEmpty() ? tr("Composer options") : tr("Composer options · %n tool(s) enabled", nullptr, enabled_tools_.size());
    composer_add_files_->setAccessibleName(name);
    composer_add_files_->setToolTip(name);
}

void WorkspacePanel::set_enabled_tools(const QStringList& tools) {
    enabled_tools_ = tools;
    tools_configured_ = true;
    refresh_context();
    update_composer_actions();
    emit composer_draft_changed();
    emit model_route_changed();
}

bool WorkspacePanel::git_mcp_enabled() const {
    if (!has_project_context() || !accepts_attachments() || !ProjectMcp::repository(project_cwd_)) return false;
    return project_git_enabled(cfg_.snapshot(), project_cwd_);
}

void WorkspacePanel::stop_mcp_tool() {
    ++mcp_revision_;
    mcp_busy_ = false;
    if (mcp_request_) mcp_request_->cancel();
    mcp_request_ = nullptr;
    if (mcp_selector_) mcp_selector_->cancel_chat();
    mcp_selector_.clear();
    update_send_available();
    refresh_context();
    set_interim_status(tr("MCP stopped."));
}

bool WorkspacePanel::desktop_mcp_enabled() const {
    return has_project_context() && accepts_attachments() && project_desktop_enabled(cfg_.snapshot(), project_cwd_)
        && ProjectMcp::desktop_installed();
}

void WorkspacePanel::request_mcp_tool(const QString& tool, bool desktop) {
    if (mcp_busy_ || streaming_ || !(desktop ? desktop_mcp_enabled() : git_mcp_enabled())) return;
    if (composer_attachments_.size() >= kMaxAttachments) {
        set_interim_status(tr("Remove an attachment to add MCP output."));
        return;
    }
    const auto profile = chat_profile_id_;
    const auto root = project_cwd_;
    const auto thread = thread_id_;
    const auto draft = composer_->toPlainText().trimmed();
    QString file;
    if (desktop && tool == "read_file") {
        file = QFileDialog::getOpenFileName(this, tr("Desktop Commander · UTF-8 file up to 128 KiB"), root);
        if (file.isEmpty() || root != project_cwd_ || profile != chat_profile_id_ || thread != thread_id_ ||
            streaming_ || mcp_busy_ || !desktop_mcp_enabled()) return;
    }
    if (tool.isEmpty()) {
        if (draft.isEmpty() || !selected_provider_) return;
        const auto issue = selected_provider_->chat_blocker(profile);
        if (!issue.isEmpty()) { set_interim_status(issue); return; }
        if (QMessageBox::question(this, desktop ? tr("Desktop Commander") : tr("Choose Git tool"),
                desktop ? tr("Send the draft and up to 32 filenames from the project root to %1 to choose one file? "
                             "You can review its contents locally before sending.").arg(active_model_label()) :
                tr("Send only the draft text to %1 to select a read-only Git tool? "
                   "You can preview its result before sending it.").arg(active_model_label()),
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) return;
        if (profile != chat_profile_id_ || root != project_cwd_ || thread != thread_id_ ||
            streaming_ || mcp_busy_ || !(desktop ? desktop_mcp_enabled() : git_mcp_enabled()) || draft != composer_->toPlainText().trimmed()) return;
    }
    const quint64 revision = ++mcp_revision_;
    mcp_busy_ = true;
    update_send_available();
    const QPointer<WorkspacePanel> panel(this);
    const auto complete = [panel, revision, profile, root, thread, desktop](QString name, QString output, QString error) {
        if (!panel || panel->mcp_revision_ != revision) return;
        panel->mcp_request_ = nullptr;
        panel->mcp_selector_.clear();
        panel->mcp_busy_ = false;
        panel->update_send_available();
        panel->refresh_context();
        if (profile != panel->chat_profile_id_ || root != panel->project_cwd_ || thread != panel->thread_id_ ||
            !(desktop ? panel->desktop_mcp_enabled() : panel->git_mcp_enabled())) { panel->set_interim_status({}); return; }
        if (!error.isEmpty()) { panel->set_interim_status(error); return; }
        emit panel->terminal_tool_event(thread, (desktop ? "Desktop Commander · " : "Git MCP · ") + name + "\n" + output);
        const QJsonObject item{{"name", name.endsWith(".txt", Qt::CaseInsensitive) ? name : name + ".txt"}, {"text", output}, {"source", desktop ? "desktop_commander" : "git_mcp"}};
        auto proposed = panel->composer_attachments_;
        if (proposed.contains(item)) { panel->set_interim_status(tr("The same MCP result is already attached.")); return; }
        proposed.append(item);
        auto text = attachment_text(panel->composer_->toPlainText(), proposed);
        if (proposed.size() > kMaxAttachments || text.toUtf8().size() > panel->prompt_limit() ||
            (panel->uses_project_tools() && text.toUcs4().size() > 12000)) {
            panel->set_interim_status(tr("MCP output exceeds the current input limit."));
            return;
        }
        panel->composer_attachments_ = proposed;
        panel->update_composer_files();
        emit panel->composer_draft_changed();
        panel->set_interim_status(tr("%1 · %2 attached. Review it before sending.").arg(desktop ? "Desktop Commander" : "Git MCP", name));
    };
    if (desktop && tool.isEmpty()) {
        set_interim_status(tr("Desktop Commander · Listing project files…"));
        const auto current = [panel, revision, root, thread, profile, draft] {
            return panel && panel->mcp_revision_ == revision && root == panel->project_cwd_ &&
                thread == panel->thread_id_ && profile == panel->chat_profile_id_ &&
                panel->desktop_mcp_enabled() && panel->selected_provider_ &&
                draft == panel->composer_->toPlainText().trimmed();
        };
        mcp_request_ = new ProjectMcp(this);
        mcp_request_->run_desktop(root, "list_directory", {}, [=](QString listing, QString issue) {
            if (!panel || panel->mcp_revision_ != revision) return;
            panel->mcp_request_ = nullptr;
            if (!issue.isEmpty()) return complete({}, {}, issue);
            if (!current()) return complete({}, {}, tr("Draft or project changed. Choose again."));
            QStringList names;
            QString selection = tr("Select one file for the request. Reply with its number only, or 0 if none match.\n");
            for (const auto& line : listing.split('\n')) {
                if (!line.startsWith("[FILE] ")) continue;
                const auto name = line.mid(7);
                const QFileInfo info(QDir(root).filePath(name));
                if (!info.isFile() || !mcp_text_suffix(info.suffix()) || info.size() > 128 * 1024 || name.size() > 128) continue;
                names << name;
                selection += QString::number(names.size()) + ". " + name + '\n';
                if (names.size() == 32) break;
            }
            if (names.isEmpty()) return complete({}, {}, tr("No available files in the project root."));
            selection += "Request:\n" + draft;
            panel->set_interim_status(tr("Choosing a project file…"));
            panel->mcp_selector_ = panel->selected_provider_;
            auto answer = std::make_shared<QString>();
            panel->mcp_selector_->send_chat(profile, {QJsonObject{{"role", "user"}, {"content", selection}}},
                int(selection.toUtf8().size() / 3 + 8),
                [answer](const QString& text, bool) { if (answer->size() < 64) *answer += text; },
                [=](const QJsonObject&, const QString& error) {
                    if (!panel || panel->mcp_revision_ != revision) return;
                    panel->mcp_selector_.clear();
                    if (!error.isEmpty()) return complete({}, {}, error);
                    if (!current()) return complete({}, {}, tr("Draft or project changed. Choose again."));
                    const int choice = answer->trimmed().toInt();
                    if (choice < 1 || choice > names.size())
                        return complete({}, {}, tr("No matching file selected. Choose a text file manually."));
                    const auto name = names.at(choice - 1);
                    panel->set_interim_status(tr("Desktop Commander · Reading %1…").arg(name));
                    panel->mcp_request_ = new ProjectMcp(panel);
                    panel->mcp_request_->run_desktop(root, "read_file", QDir(root).filePath(name),
                        [=](QString text, QString failure) {
                            if (!current()) return complete({}, {}, tr("Draft or project changed. Choose again."));
                            complete(name, text, failure);
                        });
                });
        });
        return;
    }
    if (desktop) {
        set_interim_status(tr("Desktop Commander · Reading project…"));
        mcp_request_ = new ProjectMcp(this);
        mcp_request_->run_desktop(root, tool, file, [complete, tool, file](QString text, QString error) {
            complete(file.isEmpty() ? tool : QFileInfo(file).fileName(), text, error);
        });
        return;
    }
    const auto invoke = [panel, revision, root, profile, complete](const QString& name) {
        if (!panel || panel->mcp_revision_ != revision) return;
        panel->mcp_selector_.clear();
        if (panel->chat_profile_id_ != profile || !panel->git_mcp_enabled() || !ProjectMcp::tools().contains(name)) {
            complete({}, {}, tr("No valid Git tool selected. Choose a tool from the Git MCP menu."));
            return;
        }
        panel->set_interim_status(tr("Git MCP · Running %1…").arg(name));
        panel->mcp_request_ = new ProjectMcp(panel);
        panel->mcp_request_->run(root, name, [complete, name](QString text, QString error) { complete(name, text, error); });
    };
    if (!tool.isEmpty()) { invoke(tool); return; }

    // Text-only selection. The answer must match a single allowed identifier. It cannot supply arguments.
    set_interim_status(tr("Choosing a Git tool…"));
    mcp_selector_ = selected_provider_;
    const QString selection = QStringLiteral(
        "Select one Git tool for the request. Return only its exact name. No punctuation or explanation.\n"
        "git_status = current branch, file list or status\n"
        "git_diff_unstaged = changes not staged\n"
        "git_diff_staged = staged changes\n"
        "git_log = recent commits or history\nRequest:\n") + draft;
    auto answer = std::make_shared<QString>();
    mcp_selector_->send_chat(profile, {QJsonObject{{"role", "user"}, {"content", selection}}},
        int(selection.toUtf8().size() / 3 + 8),
        // ChatStream strips reasoning content. The flag stays true for subsequent answer chunks.
        [answer](const QString& text, bool) { if (answer->size() < 128) *answer += text; },
        [answer, invoke, complete](const QJsonObject&, const QString& error) {
            if (!error.isEmpty()) complete({}, {}, error);
            else {
                auto choice = answer->trimmed();
                if (choice.startsWith('`') && choice.endsWith('`')) choice = choice.mid(1, choice.size() - 2).trimmed();
                invoke(choice);
            }
        });
}

void WorkspacePanel::attach_terminal_output(const QString& text) {
    if (streaming_ || mcp_busy_ || !accepts_attachments()) {
        set_interim_status(tr("Choose a ready text model and wait for the current request to finish."));
        return;
    }
    if (text.isEmpty()) { set_interim_status(tr("No terminal output to attach.")); return; }
    auto proposed = composer_attachments_;
    const QJsonObject item{{"name","terminal.txt"}, {"source","terminal"}, {"text",text}};
    if (proposed.contains(item)) { set_interim_status(tr("Terminal output already attached.")); return; }
    proposed.append(item);
    const auto prompt = attachment_text(composer_->toPlainText(), proposed);
    if (proposed.size() > kMaxAttachments || prompt.toUtf8().size() > prompt_limit() ||
        (uses_project_tools() && prompt.toUcs4().size() > 12000)) {
        set_interim_status(tr("Select a shorter section in the terminal or remove another attachment."));
        return;
    }
    composer_attachments_ = proposed;
    update_composer_files();
    emit composer_draft_changed();
    set_interim_status(tr("Terminal output attached. Check for private data before sending."));
    composer_->setFocus();
}

void WorkspacePanel::choose_terminal_inspection() {
    const auto draft = composer_->toPlainText().trimmed();
    const auto thread = thread_id_;
    const auto profile = chat_profile_id_;
    if (!selected_provider_ || draft.isEmpty() || streaming_ || mcp_busy_) return;
    if (QMessageBox::question(this, tr("Ask model to choose a command"),
        tr("Send only the draft to %1 to choose a directory listing or current location? You will see the command before it runs.")
            .arg(active_model_label()), QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes ||
        thread != thread_id_ || profile != chat_profile_id_ || !selected_provider_ || streaming_ || mcp_busy_ ||
        composer_->toPlainText().trimmed() != draft) return;
    const auto revision = ++mcp_revision_;
    mcp_busy_ = true;
    mcp_selector_ = selected_provider_;
    update_send_available();
    set_interim_status(tr("Selecting a terminal command…"));
    const auto prompt = QStringLiteral("Return exactly one identifier, without explanations. list = list files in the current directory. "
        "pwd = show current directory. folder = ask user to pick another folder to list. none = anything else.\nRequest:\n") + draft;
    auto answer = std::make_shared<QString>();
    const QPointer<WorkspacePanel> panel(this);
    mcp_selector_->send_chat(profile, {QJsonObject{{"role","user"},{"content",prompt}}}, int(prompt.toUtf8().size()/3 + 8),
        [answer](QString text, bool) { if (answer->size() < 80) *answer += text; },
        [=](const QJsonObject&, const QString& error) {
            if (!panel || panel->mcp_revision_ != revision) return;
            panel->mcp_selector_.clear();
            panel->mcp_busy_ = false;
            panel->update_send_available();
            panel->refresh_context();
            panel->set_interim_status({});
            if (thread != panel->thread_id_ || profile != panel->chat_profile_id_ ||
                draft != panel->composer_->toPlainText().trimmed()) return;
            const auto choice = answer->trimmed();
            if (!error.isEmpty()) { panel->set_interim_status(error); return; }
            if (choice != "list" && choice != "pwd" && choice != "folder") {
                panel->set_interim_status(tr("No supported inspection selected. Choose a terminal action manually."));
                return;
            }
            panel->show_terminal(true);
            emit panel->terminal_inspection(choice);
        });
}

void WorkspacePanel::open_composer_menu() {
    if (!runtime_online_ && supports_project_tools()) ipc_.ping_services();
    auto* menu = new QMenu(composer_add_files_);
    menu->setObjectName("ComposerOptions");
    connect(menu, &QMenu::aboutToHide, menu, &QObject::deleteLater);
    const auto theme = ThemeTokens::from_config(cfg_.snapshot());
    const auto icon = [&theme](const QString& name) { return IconLibrary::icon(name, theme.text_muted, 16); };
    const bool tools = tools_available();
    if (accepts_attachments()) {
        auto* action = menu->addAction(icon("file"), accepts_media() ? tr("Add files, audio or video…") : accepts_images() ? tr("Add files or images…") : tr("Add text files…"),
                                       this, &WorkspacePanel::choose_attachments);
        action->setObjectName("ComposerAttachFiles");
    }
    if (mcp_busy_) {
        menu->addAction(tr("Stop tool"), this, &WorkspacePanel::stop_mcp_tool);
    } else if (!streaming_ && git_mcp_enabled()) {
        auto* git = menu->addMenu(icon("git_branch"), tr("Git MCP"));
        git->setObjectName("ComposerGitMcp");
        auto* choose = git->addAction(tr("Choose from draft…"), this, [this] { request_mcp_tool({}); });
        choose->setObjectName("ChooseGitMcpTool");
        choose->setEnabled(!composer_->toPlainText().trimmed().isEmpty() && selected_provider_->chat_blocker(chat_profile_id_).isEmpty());
        git->addSeparator();
        const QStringList labels{tr("Status"), tr("Unstaged changes"), tr("Staged changes"), tr("Recent commits")};
        const auto ids = ProjectMcp::tools();
        for (int i = 0; i < ids.size(); ++i) {
            const auto id = ids.at(i);
            auto* action = git->addAction(labels.at(i), this, [this, id] { request_mcp_tool(id); });
            action->setObjectName(id);
        }
    }
    if (terminal_panel_ && !mcp_busy_ && !streaming_) {
        auto* terminal = menu->addMenu(icon("terminal"), tr("Terminal"));
        terminal->setObjectName("ComposerTerminal");
        if (selected_provider_ && accepts_attachments()) {
            auto* ask = terminal->addAction(tr("Choose command from draft…"), this, &WorkspacePanel::choose_terminal_inspection);
            ask->setObjectName("ChooseTerminalCommand");
            ask->setEnabled(!composer_->toPlainText().trimmed().isEmpty() && selected_provider_->chat_blocker(chat_profile_id_).isEmpty());
        }
        const auto inspect = [this](const QString& action) {
            show_terminal(true);
            emit terminal_inspection(action);
        };
        terminal->addAction(tr("List current folder…"), this, [inspect] { inspect("list"); })->setObjectName("InspectList");
        terminal->addAction(tr("List another folder…"), this, [inspect] { inspect("folder"); });
        terminal->addAction(tr("Show current location…"), this, [inspect] { inspect("pwd"); });
    }
    if (!mcp_busy_ && !streaming_ && desktop_mcp_enabled()) {
        auto* dc = menu->addMenu(icon("folder"), tr("Desktop Commander"));
        dc->setObjectName("ComposerDesktopCommander");
        dc->addAction(tr("List project folder"), this, [this] { request_mcp_tool("list_directory", true); });
        dc->addAction(tr("Read text file… (first 300 lines)"), this, [this] { request_mcp_tool("read_file", true); });
        auto* choose = dc->addAction(tr("Choose file from draft…"), this, [this] { request_mcp_tool({}, true); });
        choose->setObjectName("DesktopChooseFile");
        choose->setEnabled(selected_provider_ && !composer_->toPlainText().trimmed().isEmpty());
    }
    if (has_project_context() && (!uses_profile() || (tools && uses_project_tools()))) {
        auto* action = menu->addAction(icon("folder"), tr("Reference project files…"), this, &WorkspacePanel::choose_project_files);
        action->setObjectName("ComposerReferenceFiles");
    }
    if (accepts_system_message()) {
        auto* action = menu->addAction(icon("sliders"), tr("System message…"), this, &WorkspacePanel::edit_system_message);
        action->setObjectName("ComposerSystemMessage");
        action->setCheckable(true);
        action->setChecked(!system_message_.isEmpty());
    }
    const auto still_current = [this, thread = thread_id_, profile = chat_profile_id_] {
        return thread_id_ == thread && chat_profile_id_ == profile;
    };
    if (tools) {
        auto* choices = menu->addMenu(icon("settings"), tr("Tools (%1/%2)").arg(enabled_tools_.size()).arg(kProjectTools.size()));
        choices->setObjectName("ComposerTools");
        auto* all = choices->addAction(tr("All"));
        all->setObjectName("ComposerToggleAllTools");
        all->setCheckable(true);
        all->setChecked(enabled_tools_.size() == kProjectTools.size());
        connect(all, &QAction::triggered, this, [this, still_current](bool active) {
            if (still_current() && tools_available()) set_enabled_tools(active ? kProjectTools : QStringList{});
        });
        choices->addSeparator();
        const QStringList names{tr("List files"), tr("Search text"), tr("Read files"), tr("Create files"),
                                tr("Edit files"), tr("Run tests after edits")};
        for (qsizetype i = 0; i < kProjectTools.size(); ++i) {
            const auto id = kProjectTools.at(i);
            auto* choice = choices->addAction(names.at(i));
            choice->setObjectName(id);
            choice->setCheckable(true);
            choice->setChecked(enabled_tools_.contains(id));
            if (id == "run_tests") choice->setEnabled(enabled_tools_.contains("create_file") || enabled_tools_.contains("edit_file"));
            connect(choice, &QAction::triggered, this, [this, id, still_current](bool active) {
                if (!still_current() || !tools_available()) return;
                auto selected = enabled_tools_;
                if (active && !selected.contains(id)) selected.append(id);
                else if (!active) selected.removeOne(id);
                if (active && id == "edit_file" && !selected.contains("read_file")) selected.append("read_file");
                if (!active && id == "read_file") selected.removeOne("edit_file");
                if (!selected.contains("create_file") && !selected.contains("edit_file")) selected.removeOne("run_tests");
                set_enabled_tools(selected);
            });
        }
    }
    if (!tools && uses_project_tools()) {
        auto* action = menu->addAction(tr("Turn off project tools"), this, [this, still_current] {
            if (still_current()) set_enabled_tools({});
        });
        action->setObjectName("ComposerDisableTools");
    }
    if (menu->isEmpty()) {
        menu->deleteLater();
        return;
    }
    menu->ensurePolished();
    menu->popup(composer_add_files_->mapToGlobal(QPoint(0, -menu->sizeHint().height())));
}

void WorkspacePanel::edit_system_message() {
    if (!accepts_system_message()) return;
    const auto thread = thread_id_;
    const auto project = project_cwd_;
    QDialog dialog(this);
    dialog.setObjectName("ComposerSystemMessageDialog");
    dialog.setWindowTitle(tr("System message"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* editor = new QPlainTextEdit(system_message_, &dialog);
    editor->setObjectName("ComposerSystemMessageInput");
    editor->setAccessibleName(tr("System message"));
    editor->setPlaceholderText(tr("Instructions for the model in this chat"));
    layout->addWidget(editor);
    auto* feedback = new QLabel(&dialog);
    layout->addWidget(feedback);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(editor, &QPlainTextEdit::textChanged, &dialog, [editor, feedback, buttons, this] {
        const bool within_limit = editor->toPlainText().toUtf8().size() <= kMaxSystemBytes;
        buttons->button(QDialogButtonBox::Save)->setEnabled(within_limit);
        feedback->setText(within_limit ? QString{} : tr("System message exceeds 16 KiB."));
    });
    dialog.resize(430, 245);
    if (dialog.exec() != QDialog::Accepted || thread != thread_id_ || project != project_cwd_ || !accepts_system_message()) return;
    system_message_ = editor->toPlainText().trimmed();
    refresh_context();
    emit composer_draft_changed();
}

void WorkspacePanel::choose_attachments() {
    if (!accepts_attachments()) return;
    const auto thread = thread_id_;
    const auto project = project_cwd_;
    const auto profile = chat_profile_id_;
    QFileDialog picker(this, accepts_media() ? tr("Add files, audio or video") :
                       accepts_images() ? tr("Add files or images") : tr("Add text files"), project);
    picker.setObjectName("ComposerAttachmentPicker");
    const QString texts = tr("Text and code (*.txt *.md *.csv *.tsv *.json *.jsonl *.log *.xml *.yaml *.yml *.toml *.ini *.py *.js *.ts *.html *.css *.cpp *.h *.rs *.go *.ps1 *.sh *.sql)");
    QStringList filters{tr("All files (*)"), texts};
    if (accepts_media()) {
        filters.append(tr("Audio (*.wav *.mp3 *.flac *.ogg *.aac *.m4a *.aiff *.opus)"));
        filters.append(tr("Video (*.mp4 *.mov *.webm *.mpeg *.mpg *.avi)"));
    }
    if (accepts_images()) filters.append(tr("Images (*.png *.jpg *.jpeg *.webp *.bmp)"));
    picker.setNameFilters(filters);
    picker.setFileMode(QFileDialog::ExistingFiles);
    if (picker.exec() == QDialog::Accepted && thread == thread_id_ && project == project_cwd_ && profile == chat_profile_id_ && accepts_attachments())
        add_attachment_files(picker.selectedFiles());
}

void WorkspacePanel::add_composer_files(const QStringList& files) {
    if (accepts_attachments()) add_attachment_files(files);
    else if (!uses_profile()) add_project_references(files);
    else set_interim_status(tr("File attachments are unavailable for this model."));
}

static QString decode_attachment(const QByteArray& bytes, const QString& suffix) {
    const auto encoding = QStringConverter::encodingForData(bytes);
    QStringDecoder decoder(encoding.value_or(QStringConverter::Utf8), QStringConverter::Flag::Stateless);
    QString body = decoder.decode(bytes);
    if (decoder.hasError()) {
#ifdef _WIN32
        // Limit legacy decoding to known text extensions, never arbitrary binary input.
        static const QStringList legacy{"txt","md","csv","tsv","log","ini","sql","srt","bat","cmd","ps1","py","cpp","h","xml"};
        if (encoding || !legacy.contains(suffix.toLower()) || bytes.contains('\0')) return {};
        const int length = MultiByteToWideChar(1251, MB_ERR_INVALID_CHARS, bytes.data(), int(bytes.size()), nullptr, 0);
        if (!length) return {};
        body.resize(length);
        if (MultiByteToWideChar(1251, MB_ERR_INVALID_CHARS, bytes.data(), int(bytes.size()),
                                reinterpret_cast<wchar_t*>(body.data()), length) != length) return {};
#else
        Q_UNUSED(suffix)
        return {};
#endif
    }
    for (auto ch : body)
        if (ch.category() == QChar::Other_Control && ch != '\t' && ch != '\r' && ch != '\n') return {};
    return body;
}

void WorkspacePanel::add_attachment_files(const QStringList& files) {
    const auto before = composer_attachments_.size();
    QStringList issues;
    for (const auto& path : files) {
        if (composer_attachments_.size() >= kMaxAttachments) {
            issues << tr("Attach up to %1 files at a time.").arg(kMaxAttachments);
            break;
        }
        const QFileInfo info(path);
        const auto reject = [&](const QString& why) { issues << info.fileName() + " — " + why; };
        if (!info.isFile() || !info.isReadable()) { reject(tr("Cannot read this file.")); continue; }
        if (!info.size()) { reject(tr("This file is empty.")); continue; }
        static const QHash<QString, QString> formats{
            {"m4a","audio/m4a"}, {"aiff","audio/aiff"}, {"opus","audio/opus"}, {"wav","audio/wav"}, {"mp3","audio/mp3"}, {"flac","audio/flac"}, {"ogg","audio/ogg"}, {"aac","audio/aac"},
            {"mp4","video/mp4"}, {"mov","video/mov"}, {"webm","video/webm"}, {"mpeg","video/mpeg"},
            {"mpg","video/mpg"}, {"avi","video/avi"}};
        const auto mime = formats.value(info.suffix().toLower());
        if (!mime.isEmpty()) {
            if (!accepts_media()) { reject(tr("Audio and video input is unavailable for this model.")); continue; }
            qint64 total = info.size();
            for (const auto& entry : composer_attachments_) total += entry.toObject()["media_bytes"].toInteger();
            if (info.size() > 2LL * 1024 * 1024 * 1024) { reject(tr("Gemini Files accepts up to 2 GB per file.")); continue; }
            const bool upload = total > kMaxMediaBytes;
            QFile media(path);
            if (!media.open(QIODevice::ReadOnly)) { reject(media.errorString()); continue; }
            const auto payload = media.read(upload ? 65536 : info.size() + 1);
            const auto detected = QMimeDatabase().mimeTypeForData(payload.left(65536)).name();
            if ((!upload && payload.size() != info.size()) || !(detected.startsWith(mime.section('/',0,0) + "/") ||
                (mime == "audio/ogg" && detected == "application/ogg") ||
                (mime == "video/mp4" && detected == "application/mp4"))) {
                reject(tr("File contents do not match the selected media format."));
                continue;
            }
            if (upload) {
                const auto path = info.canonicalFilePath();
                if (path.isEmpty()) { reject(tr("Cannot resolve this file.")); continue; }
                const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
                const auto modified = info.lastModified().toMSecsSinceEpoch();
                const auto duplicate = std::any_of(composer_attachments_.begin(), composer_attachments_.end(),
                    [&](const QJsonValue& v) { return upload_files_.value(v.toObject()["media_id"].toString())["path"] == path; });
                if (duplicate) { reject(tr("Already attached.")); continue; }
                upload_files_.insert(id, {{"type","input_media"}, {"local_media",true}, {"mime",mime},
                                          {"path",path}, {"mtime",modified}, {"size", info.size()}});
                composer_attachments_.append(QJsonObject{{"name",info.fileName()}, {"media_id", id}, {"upload",true},
                    {"media_bytes",info.size()}, {"mime",mime}, {"media_profile",chat_profile_id_}});
                continue;
            }
            const auto id = QString::fromLatin1(QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex());
            const QJsonObject item{{"name",info.fileName()}, {"media_id",id}, {"media_bytes",info.size()},
                                   {"mime",mime}, {"media_profile",chat_profile_id_}};
            if (composer_attachments_.contains(item)) { reject(tr("Already attached.")); continue; }
            media_cache_.insert(id, new QByteArray(payload), payload.size());
            composer_attachments_.append(item);
            continue;
        }
        if (info.size() > 32 * 1024 * 1024) { reject(tr("Image or text file exceeds 32 MiB.")); continue; }
        QImageReader reader(path);
        const auto size = reader.size();
        if (size.isValid() && info.suffix().compare("svg", Qt::CaseInsensitive) != 0) {
            if (!accepts_images()) { reject(tr("Image input is unavailable in this chat.")); continue; }
            if (size.width() > 16384 || size.height() > 16384 ||
                qint64(size.width()) * size.height() > 32 * 1024 * 1024) {
                reject(tr("Image dimensions exceed the limit."));
                continue;
            }
            reader.setAutoTransform(true);
            if (qMax(size.width(), size.height()) > 1600)
                reader.setScaledSize(size.scaled(1600, 1600, Qt::KeepAspectRatio));
            const auto image = reader.read();
            if (image.isNull()) { reject(tr("Cannot decode this image.")); continue; }
            add_composer_image(image, info.fileName());
            continue;
        }
        QFile file(path);
        if (info.size() > 4 * prompt_limit()) { reject(tr("Text exceeds the %1 input limit.").arg(QLocale().formattedDataSize(prompt_limit()))); continue; }
        if (!file.open(QIODevice::ReadOnly)) { reject(file.errorString()); continue; }
        const auto bytes = file.read(4 * prompt_limit() + 1);
        if (file.error() != QFileDevice::NoError || bytes.size() != info.size()) {
            reject(tr("Could not read the entire file."));
            continue;
        }
        const QString body = decode_attachment(bytes, info.suffix());
        if (body.isEmpty()) {
            reject(tr("Unsupported format. Choose a plain text file or save as UTF-8."));
            continue;
        }
        const QJsonObject attachment{{"name", info.fileName()}, {"text", body}};
        if (composer_attachments_.contains(attachment)) { reject(tr("Already attached.")); continue; }
        auto proposed = composer_attachments_;
        proposed.append(attachment);
        const auto combined = attachment_text(composer_->toPlainText(), proposed);
        if (combined.toUtf8().size() + (accepts_system_message() ? system_message_.toUtf8().size() : 0) > prompt_limit()) {
            reject(tr("Message and attachments exceed %1.").arg(QLocale().formattedDataSize(prompt_limit())));
            continue;
        }
        if (uses_project_tools() && combined.toUcs4().size() > 12000) {
            reject(tr("Project requests allow 12,000 characters. Use a project file reference or turn off tools."));
            continue;
        }
        composer_attachments_ = proposed;
    }
    attachment_failed_ = !issues.isEmpty();
    if (!issues.isEmpty()) set_interim_status(issues.join('\n'));
    else if (std::any_of(composer_attachments_.begin(), composer_attachments_.end(),
             [](const QJsonValue& item) { return item.toObject()["upload"].toBool(); }))
        set_interim_status(tr("Gemini Files · Upload starts on Send. Files expire after 48 hours."));
    else if (composer_attachments_.size() != before) set_interim_status({});
    if (composer_attachments_.size() != before) {
        update_composer_files();
        emit composer_draft_changed();
    }
    composer_->setFocus(Qt::OtherFocusReason);
}

void WorkspacePanel::add_composer_image(const QImage& source, const QString& name) {
    if (!accepts_images() || source.isNull()) return;
    if (composer_attachments_.size() >= kMaxAttachments) {
        set_interim_status(tr("You can attach up to %1 files.").arg(kMaxAttachments));
        return;
    }
    const QImage image = qMax(source.width(), source.height()) > 1600
        ? source.scaled(1600, 1600, Qt::KeepAspectRatio, Qt::SmoothTransformation) : source;
    QImage flattened(image.size(), QImage::Format_RGB32);
    flattened.fill(Qt::white);
    QPainter painter(&flattened);
    painter.drawImage(QPoint(), image);
    painter.end();
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    if (!flattened.save(&buffer, "JPEG", 90)) return;
    qsizetype total = 0;
    for (const auto& entry : composer_attachments_) total += entry.toObject().value("image_url").toString().size();
    const auto url = QStringLiteral("data:image/jpeg;base64,") + QString::fromLatin1(bytes.toBase64());
    if (bytes.size() > kMaxImageBytes || total + url.size() > kMaxImagePayload) {
        set_interim_status(tr("Image attachments exceed the size limit."));
        return;
    }
    const QJsonObject attachment{{"name", name.isEmpty() ? tr("Pasted image") : name}, {"image_url", url}};
    if (composer_attachments_.contains(attachment)) return;
    composer_attachments_.append(attachment);
    update_composer_files();
    emit composer_draft_changed();
}

void WorkspacePanel::preview_attachment(const QJsonObject& attachment) {
    auto* dialog = new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(attachment.value("name").toString());
    auto* layout = new QVBoxLayout(dialog);
    const auto image = attachment_image(attachment);
    if (attachment.contains("media_id")) {
        auto* info = new QLabel((attachment["upload"].toBool() ?
            tr("%1 · %2\nUploaded through Gemini Files on Send. Google retains files for up to 48 hours. Attach again after restart.") :
            tr("%1 · %2\nMedia is kept in memory for this session. Attach it again after restart."))
            .arg(attachment["mime"].toString(), QLocale().formattedDataSize(attachment["media_bytes"].toInteger())), dialog);
        info->setTextFormat(Qt::PlainText);
        info->setWordWrap(true);
        layout->addWidget(info);
    } else if (image.isNull()) {
        auto* viewer = new QPlainTextEdit(attachment.value("text").toString(), dialog);
        viewer->setReadOnly(true);
        layout->addWidget(viewer);
    } else {
        auto* viewer = new QLabel(dialog);
        viewer->setPixmap(QPixmap::fromImage(image.scaled(560, 420, Qt::KeepAspectRatio, Qt::SmoothTransformation)));
        viewer->setAlignment(Qt::AlignCenter);
        layout->addWidget(viewer);
    }
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::close);
    layout->addWidget(buttons);
    dialog->resize(460, 300);
    dialog->open();
}

QString WorkspacePanel::attachments_blocker() const {
    if (composer_attachments_.isEmpty()) return {};
    if (!accepts_attachments()) return tr("Remove the attachments or choose a model that accepts files.");
    for (const auto& entry : composer_attachments_) {
        const auto file = entry.toObject();
        if (!file.contains("media_id")) continue;
        if (!accepts_media() || file["media_profile"] != chat_profile_id_)
            return tr("Remove audio and video or return to their original model.");
        if (file["upload"].toBool()) {
            const auto ref = upload_files_.value(file["media_id"].toString());
            const QFileInfo source(ref["path"].toString());
            if (ref.isEmpty() || !source.isReadable() || source.size() != ref["size"].toInteger() ||
                source.lastModified().toMSecsSinceEpoch() != ref["mtime"].toInteger())
                return tr("Media unavailable or changed. Remove it and attach it again.");
            continue;
        }
        if (!media_cache_.contains(file["media_id"].toString()))
            return tr("Media is no longer in memory. Remove it and attach the file again.");
    }
    if (!accepts_images()) {
        for (const auto& entry : composer_attachments_)
            if (entry.toObject().value("image_url").isString())
                return tr("Remove the images or use a vision model with project tools off.");
    }
    return {};
}

void WorkspacePanel::choose_project_files() {
    if (thread_id_.isEmpty() || project_cwd_.isEmpty()) return;
    const auto thread = thread_id_;
    const auto root = project_cwd_;
    QFileDialog picker(this, tr("Reference project files"), root);
    picker.setObjectName("ReferenceProjectFiles");
    picker.setFileMode(QFileDialog::ExistingFiles);
    picker.setOption(QFileDialog::DontResolveSymlinks);
    if (picker.exec() != QDialog::Accepted || thread != thread_id_ || root != project_cwd_) return;
    add_project_references(picker.selectedFiles());
}

void WorkspacePanel::add_project_references(const QStringList& files) {
    if (thread_id_.isEmpty() || project_cwd_.isEmpty()) {
        set_interim_status(tr("Open a project chat to reference files."));
        return;
    }
    bool omitted = false;
    bool added = false;
    for (const auto& file : files) {
        const auto path = ProjectInspector::reference_path(project_cwd_, file);
        if (path.isEmpty()) { omitted = true; continue; }
        if (std::any_of(composer_project_files_.cbegin(), composer_project_files_.cend(), [&path](const QString& entry) {
                return draft_checkout_key(entry) == draft_checkout_key(path);
            })) continue;
        if (composer_project_files_.size() >= kMaxProjectFileReferences) {
            omitted = true;
            break;
        }
        composer_project_files_.append(path);
        added = true;
    }
    const auto warning = tr("Some references were skipped. Choose up to %1 files inside the project.")
                             .arg(kMaxProjectFileReferences);
    if (omitted) set_interim_status(warning);
    else if (added && workspace_notice_ == warning) set_interim_status({});
    if (added) {
        update_composer_files();
        emit composer_draft_changed();
    }
    composer_->setFocus(Qt::OtherFocusReason);
}

void WorkspacePanel::update_composer_files() {
    const bool has_files = !composer_project_files_.isEmpty() || !composer_attachments_.isEmpty();
    const bool keep_latest = !restoring_draft_ && composer_file_strip_->isHidden() == has_files && transcript_->at_latest();
    while (composer_file_row_->count() > 1) {
        auto* item = composer_file_row_->takeAt(0);
        item->widget()->hide();
        item->widget()->deleteLater();
        delete item;
    }
    for (const auto& path : composer_project_files_) {
        auto* chip = new QFrame(composer_file_strip_->widget());
        chip->setObjectName("ComposerFileChip");
        chip->setFixedHeight(28);
        auto* row = new QHBoxLayout(chip);
        row->setContentsMargins(2, 1, 2, 1);
        row->setSpacing(0);

        auto* preview = new QPushButton(chip);
        preview->setObjectName("ComposerFileReference");
        preview->setText(preview->fontMetrics().elidedText(QFileInfo(path).fileName(), Qt::ElideMiddle, 170));
        preview->setToolTip(path);
        preview->setAccessibleName(tr("Preview %1").arg(path));
        row->addWidget(preview);
        connect(preview, &QPushButton::clicked, this, [this, path] { open_project_file(path); });

        auto* remove = new QToolButton(chip);
        remove->setObjectName("ComposerRemoveFileReference");
        remove->setText(QStringLiteral("×"));
        remove->setFixedSize(21, 22);
        remove->setToolTip(tr("Remove reference"));
        remove->setAccessibleName(tr("Remove file reference %1").arg(path));
        row->addWidget(remove);
        composer_file_row_->insertWidget(composer_file_row_->count() - 1, chip);
        connect(remove, &QToolButton::clicked, this, [this, path] {
            if (!composer_project_files_.removeOne(path)) return;
            update_composer_files();
            emit composer_draft_changed();
            composer_->setFocus(Qt::OtherFocusReason);
        });
    }
    for (const auto& value : composer_attachments_) {
        const auto attachment = value.toObject();
        const auto name = attachment.value("name").toString();
        auto* chip = new QFrame(composer_file_strip_->widget());
        chip->setObjectName("ComposerFileChip");
        chip->setFixedHeight(28);
        auto* row = new QHBoxLayout(chip);
        row->setContentsMargins(2, 1, 2, 1);
        row->setSpacing(0);
        auto* preview = new QPushButton(chip);
        preview->setObjectName("ComposerAttachmentPreview");
        preview->setProperty("toolbarAction", true);
        preview->setText(preview->fontMetrics().elidedText(name, Qt::ElideMiddle, 155));
        preview->setToolTip(name);
        preview->setAccessibleName(tr("Preview %1").arg(name));
        const auto image = attachment_image(attachment);
        if (!image.isNull()) {
            preview->setIcon(QIcon(QPixmap::fromImage(image.scaled(22, 22, Qt::KeepAspectRatio, Qt::SmoothTransformation))));
            preview->setIconSize(QSize(22, 22));
        }
        row->addWidget(preview);
        connect(preview, &QPushButton::clicked, this, [this, attachment] { preview_attachment(attachment); });
        auto* remove = new QToolButton(chip);
        remove->setObjectName("ComposerRemoveAttachment");
        remove->setAutoRaise(true);
        remove->setText(QStringLiteral("×"));
        remove->setFixedSize(21, 22);
        remove->setAccessibleName(tr("Remove %1").arg(name));
        row->addWidget(remove);
        composer_file_row_->insertWidget(composer_file_row_->count() - 1, chip);
        connect(remove, &QToolButton::clicked, this, [this, attachment] {
            for (qsizetype i = 0; i < composer_attachments_.size(); ++i) {
                if (composer_attachments_.at(i) != attachment) continue;
                composer_attachments_.removeAt(i);
                update_composer_files();
                emit composer_draft_changed();
                composer_->setFocus(Qt::OtherFocusReason);
                break;
            }
        });
    }
    composer_file_strip_->setVisible(has_files);
    update_send_available();
    refresh_context();
    if (keep_latest) {
        QTimer::singleShot(0, this, [this, thread = thread_id_] {
            if (thread == thread_id_) transcript_->jump_to_latest();
        });
    }
}

bool WorkspacePanel::eventFilter(QObject* watched, QEvent* event) {
    if (watched == thread_title_lbl_ && event->type() == QEvent::Resize) update_thread_heading();
    if (watched == side_dock_ && event->type() == QEvent::Resize) position_dock_header();
    if (composer_layout_timer_ && composer_ && watched == composer_->viewport() && event->type() == QEvent::Resize) {
        const auto* changed = static_cast<QResizeEvent*>(event);
        if (changed->size().width() != changed->oldSize().width()) composer_layout_timer_->start();
    }
    if (watched == composer_ && (event->type() == QEvent::FocusIn || event->type() == QEvent::FocusOut)) {
        auto* card = composer_->parentWidget();
        card->setProperty("editing", event->type() == QEvent::FocusIn);
        card->style()->unpolish(card);
        card->style()->polish(card);
        card->update();
    }
    if (watched == composer_ && event->type() == QEvent::KeyPress) {
        auto* ke = static_cast<QKeyEvent*>(event);
        if ((ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter) &&
            !(ke->modifiers() & Qt::ShiftModifier)) {
            if (!streaming_ && send_btn_->isEnabled()) submit_current_prompt();
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void WorkspacePanel::open_model_picker() {
    refresh_model_picker();
    picker_->show();
    picker_->raise();
}

void WorkspacePanel::refresh_model_picker() {
    QList<QPair<QString, QString>> profiles;
    QSet<QString> seen;
    for (const auto& provider : providers_) {
        if (!provider) continue;
        for (const auto& profile : provider->chat_models()) {
            if (seen.contains(profile.first)) continue;
            seen.insert(profile.first);
            profiles.append(profile);
        }
    }
    picker_->update_models(cfg_.snapshot(), active_model_label(), profiles, chat_profile_id_, !uses_profile());
    position_picker();
}

void WorkspacePanel::close_model_picker() { picker_->hide(); }
bool WorkspacePanel::is_model_picker_open() const { return picker_->isVisible(); }

void WorkspacePanel::position_picker() {
    const int pw = qBound(240, picker_->sizeHint().width(), qMin(360, qMax(240, width() - 28)));
    const int ph = qBound(66, picker_->sizeHint().height(), qMax(66, height() - 36));
    picker_->resize(pw, ph);
    const QPoint anchor = model_btn_->mapTo(this, QPoint(0, 0));
    const int x = qBound(12, anchor.x() + model_btn_->width() - pw, qMax(12, width() - pw - 12));
    const int y = qMax(10, anchor.y() - ph - 8);
    picker_->move(x, y);
}

void WorkspacePanel::resizeEvent(QResizeEvent* ev) {
    QWidget::resizeEvent(ev);
    const auto orientation = ev->size().width() < 760 ? Qt::Vertical : Qt::Horizontal;
    if (orientation != content_splitter_->orientation()) {
        content_splitter_->setOrientation(orientation);
        QTimer::singleShot(0, this, &WorkspacePanel::apply_side_panel_split);
    }
    if (composer_layout_timer_) composer_layout_timer_->start();
    if (picker_ && picker_->isVisible()) position_picker();
}

void WorkspacePanel::append_stream_line(const QString& tag, const QString& text) {
    const QString role = (tag == "USER") ? "user" : ((tag.startsWith("ERR") || tag == "VRAM_GATE") ? "vram" : "ai");
    append_turn(role, tag, text);
}

void WorkspacePanel::append_turn(const QString& role, const QString& model, const QString& text, const QString& meta) {
    turns_.push_back({role, model, text, meta, {}, {}, {}});
    render_transcript();
    emit thread_updated();
}

void WorkspacePanel::changeEvent(QEvent* event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::StyleChange) {
        if (transcript_) render_transcript();
        if (composer_layout_timer_) composer_layout_timer_->start();
    }
}

void WorkspacePanel::set_interim_status(const QString& text) {
    workspace_notice_ = text;
    refresh_workspace_notice();
}

void WorkspacePanel::refresh_workspace_notice() {
    const QString text = change_preview_request_ != 0 ? tr("Loading saved changes…") : workspace_notice_;
    const bool visible = !text.isEmpty() && text != "Ready";
    const bool anchor_bottom = visible == interim_banner_->isHidden() && transcript_->at_latest();
    interim_banner_->setText(text);
    interim_banner_->setToolTip(text);
    interim_banner_->setVisible(visible);
    if (anchor_bottom) {
        QTimer::singleShot(0, this, [this, thread = thread_id_] {
            if (thread == thread_id_) transcript_->jump_to_latest();
        });
    }
}

void WorkspacePanel::cancel_change_preview() {
    if (change_preview_request_ == 0) return;
    change_preview_request_ = 0;
    refresh_workspace_notice();
}

void WorkspacePanel::set_task_progress(const QString& text) {
    task_progress_ = text;
    transcript_->set_progress_text(visible_task_progress());
}

QString WorkspacePanel::visible_task_progress() const {
    return is_streaming_thread(thread_id_) ? task_progress_ : QString{};
}

void WorkspacePanel::set_draft_text(const QString& text) { composer_->setPlainText(text); }

QJsonObject WorkspacePanel::composer_drafts(const QString& thread_id) const {
    auto drafts = composer_drafts_.value(thread_id);
    if (thread_id == thread_id_) {
        const QString checkout = draft_checkout_key(project_cwd_);
        if (!composer_project_files_.isEmpty() || !composer_attachments_.isEmpty() ||
            !system_message_.isEmpty() || tools_configured_) {
            QJsonObject state{{"text", composer_->toPlainText()}};
            if (!composer_project_files_.isEmpty()) state.insert("files", QJsonArray::fromStringList(composer_project_files_));
            if (!composer_attachments_.isEmpty()) state.insert("attachments", composer_attachments_);
            if (!system_message_.isEmpty()) state.insert("system_message", system_message_);
            if (tools_configured_) state.insert("enabled_tools", QJsonArray::fromStringList(enabled_tools_));
            drafts.insert(checkout, state);
        }
        else if (composer_->document()->isEmpty()) drafts.remove(checkout);
        else drafts.insert(checkout, composer_->toPlainText());
    }
    return drafts;
}

void WorkspacePanel::restore_composer_drafts(const QString& thread_id, const QJsonObject& drafts) {
    if (thread_id.isEmpty()) return;
    QJsonObject restored;
    for (auto it = drafts.constBegin(); it != drafts.constEnd(); ++it) {
        if ((it.value().isString() && !it.value().toString().isEmpty()) || it.value().isObject())
            restored.insert(draft_checkout_key(it.key()), it.value());
    }
    if (!restored.isEmpty()) composer_drafts_.insert(thread_id, restored);
}

QJsonObject WorkspacePanel::saved_task_reviews(const QString& thread_id) const {
    auto reviews = task_reviews_.value(thread_id);
    if (thread_id == thread_id_ && !project_cwd_.isEmpty()) {
        const auto checkout = draft_checkout_key(project_cwd_);
        auto review = draft_checkout_key(inspector_project_root_) == checkout
            ? inspector_->task_review_state() : QJsonObject{};
        if (review.isEmpty()) {
            reviews.remove(checkout);
        } else {
            review.insert("open", files_button_->isChecked() && !side_dock_->isHidden() &&
                                 side_panels_->currentWidget() == activity_panel_);
            reviews.insert(checkout, review);
        }
    }
    return reviews;
}

void WorkspacePanel::load_task_reviews(const QString& thread_id, const QJsonObject& reviews) {
    if (reviews.isEmpty()) task_reviews_.remove(thread_id);
    else task_reviews_.insert(thread_id, reviews);
}

QJsonObject WorkspacePanel::saved_file_previews(const QString& thread_id) const {
    auto previews = file_previews_.value(thread_id);
    if (thread_id != thread_id_ || !has_project_context()) return previews;
    const auto checkout = draft_checkout_key(project_cwd_);
    const auto preview = is_file_browser_open() ? file_browser_->file_preview_state() : QJsonObject{};
    if (preview.isEmpty()) previews.remove(checkout);
    else previews.insert(checkout, preview);
    return previews;
}

void WorkspacePanel::load_file_previews(const QString& thread_id, const QJsonObject& previews) {
    if (previews.isEmpty()) file_previews_.remove(thread_id);
    else file_previews_.insert(thread_id, previews);
}

void WorkspacePanel::request_voice_draft(const QString& wav_path) {
    if (!wav_path.isEmpty()) request_voice(wav_path);
}

void WorkspacePanel::request_recorded_voice(std::shared_ptr<QTemporaryFile> recording) {
    if (!recording) return;
    const QString path = recording->fileName();
    request_voice(path, std::move(recording));
}

void WorkspacePanel::request_voice(const QString& wav_path, std::shared_ptr<QTemporaryFile> recording) {
    if (voice_pending_) { set_interim_status("This conversation already has an audio request."); return; }
    if (thread_id_.isEmpty() || project_cwd_.isEmpty()) { set_interim_status("Open a project conversation first."); return; }
    voice_pending_ = true;
    set_interim_status(wav_path.isEmpty() ? "Preparing reply audio on CPU…" : "Transcribing WAV on CPU…");
    ++voice_generation_;
    if (recording) voice_recordings_.insert(voice_generation_, std::move(recording));
    ipc_.request_conversation_voice(voice_generation_, thread_id_, project_cwd_, wav_path);
}

void WorkspacePanel::stop_voice() {
    ++voice_generation_;
    voice_pending_ = false;
    if (voice_draft_review_) voice_draft_review_->reject();
#ifdef AIDU_HAS_MULTIMEDIA
    voice_audio_->stop();
#endif
}

void WorkspacePanel::hideEvent(QHideEvent* event) {
    stop_voice();
    if (dock_header_) dock_header_->hide();
    QWidget::hideEvent(event);
}

void WorkspacePanel::set_active_project_cwd(const QString& path) {
    if (!path.isEmpty()) set_thread_context(thread_id_, path);
}

void WorkspacePanel::set_thread_context(const QString& thread_id, const QString& project_root) {
    const bool different_thread = thread_id_ != thread_id;
    const bool different_project = project_root != project_cwd_;
    const bool changed = different_thread || different_project;
    if (changed && mcp_busy_) stop_mcp_tool();
    if (different_thread) {
        remember_reading_position();
        restore_reading_position_ = true;
        find_bar_->reset();
        if (is_streaming_thread(thread_id_)) {
            stream_render_timer_->stop();
            background_stream_.emplace(BackgroundStream{std::move(turns_), streaming_turn_});
            streaming_turn_ = -1;
        }
    }
    if (changed && !thread_id_.isEmpty()) {
        const auto drafts = composer_drafts(thread_id_);
        if (drafts.isEmpty()) composer_drafts_.remove(thread_id_);
        else composer_drafts_.insert(thread_id_, drafts);
        load_task_reviews(thread_id_, saved_task_reviews(thread_id_));
        load_file_previews(thread_id_, saved_file_previews(thread_id_));
    }
    if (changed) {
        cancel_change_preview();
        expanded_reasoning_ = -1;
        attachment_failed_ = false;
        set_interim_status({});
    }
    thread_id_ = thread_id;
    project_cwd_ = project_root;
    if (different_thread) {
        close_model_picker();
        coding_profile_id_.clear();
        restore_profile_thread({});
    }
    if (changed) {
        const bool project_open = has_project_context();
        if (different_project) {
            dock_file_search_->clear();
            dock_project_search_->set_project_root(project_cwd_);
        }
        for (auto* control : dock_project_controls_) control->setVisible(project_open);
        if (!project_open) activity_action_->setChecked(false);
        const QScopedValueRollback restoring(restoring_draft_, true);
        auto drafts = composer_drafts_.take(thread_id_);
        const auto draft = drafts.take(draft_checkout_key(project_cwd_));
        const auto document = draft.toObject();
        composer_attachments_ = document.value("attachments").toArray();
        system_message_ = document.value("system_message").toString();
        tools_configured_ = document.contains("enabled_tools");
        enabled_tools_.clear();
        const auto enabled_tools = project_open ? document.value("enabled_tools").toArray() : QJsonArray{};
        for (const auto& tool : kProjectTools)
            if (enabled_tools.contains(tool)) enabled_tools_.append(tool);
        if (!enabled_tools_.contains("read_file")) enabled_tools_.removeOne("edit_file");
        if (!enabled_tools_.contains("create_file") && !enabled_tools_.contains("edit_file")) enabled_tools_.removeOne("run_tests");
        composer_project_files_.clear();
        for (const auto& file : document.value("files").toArray()) {
            const QString path = file.toString();
            if (!path.isEmpty() && !composer_project_files_.contains(path)) composer_project_files_.append(path);
            if (composer_project_files_.size() >= kMaxProjectFileReferences) break;
        }
        update_composer_files();
        update_composer_actions();
        composer_->setPlainText(draft.isObject() ? document.value("text").toString() : draft.toString());
        if (!drafts.isEmpty()) composer_drafts_.insert(thread_id_, std::move(drafts));
        const QString project_name = project_cwd_.isEmpty() ? QString() : QDir(project_cwd_).dirName();
        const QString location = QDir::toNativeSeparators(project_cwd_);
        project_context_icon_->setVisible(!location.isEmpty());
        project_context_icon_->setAccessibleDescription(location);
        project_context_icon_->setToolTip(location);
        conversation_header_->setToolTip(location);
        composer_->setPlaceholderText(project_name.isEmpty() ? tr("Send a message")
                                                             : tr("Ask about %1").arg(project_name));
        stop_voice();
        ++activity_generation_;
        select_inline_activity({});
        activity_candidate_task_.clear();
        expanded_changes_task_.clear();
        ++event_generation_;
        event_task_id_.clear();
        event_task_project_root_.clear();
        event_dirty_ = false;
        activity_back_->hide();
        activity_cursors_ = {QString()};
        activity_next_cursor_.clear();
        set_activity_pagination(false, false);
        if (file_browser_) {
            set_side_panel_visible(file_browser_, false);
            file_browser_->set_project_root(project_cwd_);
        }
        files_button_->setChecked(false);
        inspector_project_root_ = project_cwd_;
        inspector_->set_project_root(project_cwd_);
        const auto review = task_reviews_.value(thread_id_).value(draft_checkout_key(project_cwd_)).toObject();
        if (!review.isEmpty() && inspector_->restore_task_review(task_artifact_directory_, review)) {
            files_button_->setChecked(review.value("open").toBool());
        }
        inspector_->setVisible(files_button_->isChecked());
        const auto preview = file_previews_.value(thread_id_).value(draft_checkout_key(project_cwd_)).toObject();
        if (project_open && !files_button_->isChecked() && !preview.isEmpty()) {
            auto* browser = ensure_file_browser();
            if (browser->restore_file_preview(preview)) set_side_panel_visible(browser, true);
        }
        activity_tree_->clear();
        activity_status_->setText("Task activity");
        if (activity_action_->isChecked()) activity_timer_->start();
    }
    refresh_send_button();
    transcript_->set_progress_text(visible_task_progress());
}

void WorkspacePanel::set_handoff_pending(const QString& thread_id, bool pending) {
    if (pending) handoff_thread_id_ = thread_id;
    else if (handoff_thread_id_ == thread_id) handoff_thread_id_.clear();
    update_send_available();
}

void WorkspacePanel::set_activity_pagination(bool newer, bool older) {
    const bool activity_visible = activity_action_->isChecked();
    activity_newer_->setEnabled(newer);
    activity_older_->setEnabled(older);
    activity_newer_->setVisible(activity_visible && newer);
    activity_older_->setVisible(activity_visible && older);
}

void WorkspacePanel::request_activity() {
    if (!event_task_id_.isEmpty()) { request_task_events(); return; }
    if (thread_id_.isEmpty() || project_cwd_.isEmpty()) return;
    if (activity_inflight_) {
        activity_dirty_ = true;
        return;
    }
    activity_inflight_ = true;
    activity_request_generation_ = activity_generation_;
    set_activity_pagination(false, false);
    activity_status_->setText("Loading activity…");
    ipc_.load_thread_activity(thread_id_, project_cwd_, activity_cursors_.last());
}

void WorkspacePanel::render_activity(const QJsonObject& activity) {
    if (activity.contains("error")) {
        activity_status_->setText("Activity unavailable: " + activity.value("error").toString());
        set_activity_pagination(activity_cursors_.size() > 1, false);
        return;
    }
    QSet<QString> expanded;
    for (int i = 0; i < activity_tree_->topLevelItemCount(); ++i) {
        auto* item = activity_tree_->topLevelItem(i);
        if (item->isExpanded()) expanded.insert(item->data(0, Qt::UserRole).toString());
        for (int j = 0; j < item->childCount(); ++j) {
            auto* child = item->child(j);
            if (child->isExpanded()) expanded.insert(child->data(0, Qt::UserRole).toString());
        }
    }
    activity_tree_->clear();
    const auto tasks = activity.value("tasks").toArray();
    activity_next_cursor_ = activity.value("next_before_task_id").toString();
    set_activity_pagination(activity_cursors_.size() > 1, !activity_next_cursor_.isEmpty());
    for (const auto& value : tasks) {
        const auto task = value.toObject();
        const QString id = task.value("task_id").toString();
        const QString origin = task.value("project_root").toString(project_cwd_);
        const QString status = task.value("status").toString();
        const QString prompt = task.value("prompt").toString().simplified();
        const QString label = prompt.isEmpty() ? QString("Task %1").arg(id) : prompt.left(100);
        auto* parent = new QTreeWidgetItem(activity_tree_, {QString("%1 · %2").arg(label, status)});
        parent->setData(0, Qt::UserRole, id);
        parent->setToolTip(0, QString("Task %1").arg(id));
        auto* history = new QTreeWidgetItem(parent, {"View event history…"});
        history->setData(0, Qt::UserRole + 2, id);
        history->setData(0, Qt::UserRole + 3, origin);
        const auto events = task.value("events").toArray();
        for (const auto& event_value : events) {
            const auto event = event_value.toObject();
            const QString kind = event.value("kind").toString();
            const QString text = event.value("text").toString();
            auto* child = new QTreeWidgetItem(parent, {QString("%1 · %2").arg(kind, text.left(150))});
            const QString event_key = id + ":" + QString::number(event.value("index").toInt());
            child->setData(0, Qt::UserRole, event_key);
            const QString path = event.value("data").toObject().value("path").toString();
            if (!path.isEmpty()) {
                child->setData(0, Qt::UserRole + 1, path);
                child->setData(0, Qt::UserRole + 3, origin);
                child->setToolTip(0, QString("Open %1").arg(path));
            }
            if (text.size() > 150) {
                auto* detail = new QTreeWidgetItem(child, {text});
                if (!path.isEmpty()) { detail->setData(0, Qt::UserRole + 1, path); detail->setData(0, Qt::UserRole + 3, origin); }
                child->setExpanded(expanded.contains(event_key));
            }
        }
        const auto result = task.value("result").toObject();
        for (const auto& file : result.value("changed_files").toArray()) {
            const QString path = file.toString();
            if (path.isEmpty()) continue;
            auto* child = new QTreeWidgetItem(parent, {QString("Changed file · %1").arg(path)});
            child->setData(0, Qt::UserRole + 1, path);
            child->setData(0, Qt::UserRole + 3, origin);
            child->setData(0, Qt::UserRole + 4, id);
            child->setToolTip(0, "Open saved diff");
        }
        for (const auto& check : result.value("checks").toArray()) {
            const auto object = check.toObject();
            const QString detail = object.isEmpty() ? check.toString()
                : QString("%1 %2").arg(object.value("status").toString(), object.value("reason").toString()).trimmed();
            if (!detail.isEmpty()) {
                auto* check_item = new QTreeWidgetItem(parent, {QString("Verification · %1").arg(detail.left(300))});
                const QString output = object.value("output").toString();
                if (!output.isEmpty()) new QTreeWidgetItem(check_item, {output});
            }
        }
        parent->setExpanded(expanded.contains(id));
    }
    const QString count = tasks.size() == 1 ? "1 task" : QString("%1 tasks").arg(tasks.size());
    activity_status_->setText(tasks.isEmpty() ? "No saved task activity for this conversation."
                                             : count + (activity.value("truncated").toBool() ? " · partial history" : ""));
}

void WorkspacePanel::request_task_events() {
    if (thread_id_.isEmpty() || project_cwd_.isEmpty() || event_task_id_.isEmpty()) return;
    if (event_inflight_) { event_dirty_ = true; return; }
    event_inflight_ = true;
    event_request_generation_ = event_generation_;
    set_activity_pagination(false, false);
    activity_status_->setText("Loading task events…");
    latest_event_request_ = ipc_.load_task_events(thread_id_, project_cwd_, event_task_id_, event_cursors_.last());
}

void WorkspacePanel::select_inline_activity(const QString& task, bool follow) {
    inline_activity_task_ = task;
    inline_activity_ = {};
    inline_activity_cursors_ = {0};
    inline_activity_request_ = 0;
    inline_activity_dirty_ = false;
    follow_inline_activity_ = follow;
    if (!task.isEmpty()) request_inline_activity();
}

void WorkspacePanel::request_inline_activity() {
    if (thread_id_.isEmpty() || project_cwd_.isEmpty() || inline_activity_task_.isEmpty()) return;
    if (inline_activity_request_ != 0) { inline_activity_dirty_ = true; return; }
    inline_activity_request_ = ipc_.load_task_events(thread_id_, project_cwd_, inline_activity_task_,
                                                      inline_activity_cursors_.last());
}

QString WorkspacePanel::inline_activity_html(const ThemeTokens& theme) const {
    const QString table = QString("<table width='100%' cellpadding='8' cellspacing='0'><tr>"
                                  "<td style='color:%1;font-size:9pt;'>").arg(theme.text_muted.name());
    const QString end_table = "</td></tr></table>";
    if (inline_activity_.isEmpty()) return table + "Loading activity…" + end_table;
    const QString base_link = "aidu-activity:/" + QString::fromLatin1(QUrl::toPercentEncoding(inline_activity_task_));
    const auto link = [&](const QString& action, const QString& label) {
        return QString("<a style='color:%1;' href='%2/%3'>%4</a>").arg(theme.text_primary.name(), base_link, action, label);
    };
    QStringList navigation;
    if (inline_activity_cursors_.size() > 1) navigation.append(link("newer", "Newer events"));
    if (inline_activity_.value("next_before_index").toInteger() > 0) navigation.append(link("older", "Older events"));
    if (inline_activity_.contains("error")) {
        navigation.append(link("retry", "Retry activity"));
        return table + navigation.join(" &nbsp; ") + "<br>Activity unavailable · " +
               inline_activity_.value("error").toString().toHtmlEscaped() + end_table;
    }
    const auto events = inline_activity_.value("events").toArray();
    if (events.isEmpty()) return table + "No saved events yet." + end_table;

    // A read's source and hash are available in the detailed log. In the chat, show its file once.
    QHash<qint64, QString> requested_reads;
    QSet<qint64> recorded_steps;
    for (const auto& value : events) {
        const auto event = value.toObject();
        if (event.value("kind") != "tool_call") continue;
        const auto metadata = event.value("data").toObject();
        const auto step = metadata.value("step").toInteger(-1);
        if (step < 0) continue;
        recorded_steps.insert(step);
        if (metadata.value("action") == "read_file")
            requested_reads.insert(step, metadata.value("path").toString());
    }

    QStringList rows;
    if (!navigation.isEmpty()) rows.append(navigation.join(" &nbsp; "));
    for (const auto& value : events) {
        const auto event = value.toObject();
        const auto metadata = event.value("data").toObject();
        const auto sources = metadata.value("sources").toArray();
        const QString kind = event.value("kind").toString();
        const QString raw = event.value("text").toString();
        QString label;
        QString detail = raw.simplified().left(240);
        QString path = metadata.value("path").toString();
        if (kind == "tool_call") {
            if (metadata.value("action") == "read_file") {
                label = "Read file";
                detail.clear();
            } else if (metadata.value("action") == "patch") {
                label = "Proposed patch";
                detail.clear();
            } else {
                label = "Tool";
            }
        } else if (kind == "tool_result") {
            label = "Result";
            if (metadata.value("action") == "read_file") {
                const auto result = QJsonDocument::fromJson(raw.toUtf8());
                const auto fields = result.object();
                const QString result_path = fields.value("path").toString();
                const QString requested_path = requested_reads.value(metadata.value("step").toInteger(-1));
                if (!fields.contains("error") && fields.value("content").isString() && !result_path.isEmpty()) {
                    if (result_path == requested_path) continue;
                    label = "File read";
                    path = result_path;
                    detail.clear();
                } else if (result.isNull() && detail.startsWith('{')) {
                    detail = "Open the Activity pane for read details.";
                }
            }
            if (!sources.isEmpty()) detail = QString("%1 sources").arg(sources.size());
        } else if (kind == "interim_status") {
            const QString inspecting = QStringLiteral("Inspecting project · ");
            if (detail.startsWith(inspecting)) {
                bool ok = false;
                const auto step = detail.mid(inspecting.size()).toLongLong(&ok);
                if (ok && recorded_steps.contains(step)) continue;
            }
            if (detail == "Independent patch review completed.") {
                const auto verdict = metadata.value("verdict");
                if (verdict == "accept") detail = "Patch review accepted";
                else if (verdict == "reject") detail = "Patch review rejected";
            }
        } else {
            label = kind;
            label.replace('_', ' ');
        }

        QString row;
        if (!label.isEmpty())
            row = QString("<b style='color:%1;'>%2</b>").arg(theme.text_primary.name(), label.toHtmlEscaped());
        if (!detail.isEmpty()) {
            if (!row.isEmpty()) row += " · ";
            row += detail.toHtmlEscaped();
        }
        if (!path.isEmpty()) {
            if (!row.isEmpty()) row += " · ";
            row += path.toHtmlEscaped();
        }
        for (const auto& source : sources) {
            const QString url = source.toObject().value("url").toString();
            if (!url.isEmpty()) row += "<br>" + url.toHtmlEscaped();
        }
        if (!row.isEmpty()) rows.append(row);
    }
    return table + rows.join("<br>") + end_table;
}

void WorkspacePanel::render_task_events(const QJsonObject& payload) {
    if (payload.contains("error")) {
        activity_status_->setText("Events unavailable: " + payload.value("error").toString());
        set_activity_pagination(event_cursors_.size() > 1, false);
        return;
    }
    activity_tree_->clear();
    const auto events = payload.value("events").toArray();
    const QString origin = payload.value("task_project_root").toString(event_task_project_root_);
    event_next_cursor_ = payload.value("next_before_index").toInteger(0);
    set_activity_pagination(event_cursors_.size() > 1, event_next_cursor_ > 0);
    for (const auto& value : events) {
        const auto event = value.toObject();
        const QString text = event.value("text").toString();
        auto* item = new QTreeWidgetItem(activity_tree_, {QString("%1 · %2").arg(event.value("kind").toString(), text.left(150))});
        const QString path = event.value("data").toObject().value("path").toString();
        if (!path.isEmpty()) {
            item->setData(0, Qt::UserRole + 1, path);
            item->setData(0, Qt::UserRole + 3, origin);
            item->setToolTip(0, QString("Open %1").arg(path));
        }
        if (text.size() > 150) {
            auto* detail = new QTreeWidgetItem(item, {text});
            if (!path.isEmpty()) { detail->setData(0, Qt::UserRole + 1, path); detail->setData(0, Qt::UserRole + 3, origin); }
        }
    }
    const QString count = events.size() == 1 ? "1 event" : QString("%1 events").arg(events.size());
    activity_status_->setText(count + (event_next_cursor_ > 0 ? " · older events available" : ""));
}

bool WorkspacePanel::is_streaming_thread(const QString& thread_id) const {
    return streaming_ && streaming_thread_id_ == thread_id;
}

void WorkspacePanel::set_thread_title(const QString& title) {
    thread_title_ = title;
    thread_title_lbl_->setAccessibleName(title);
    update_thread_heading();
}

void WorkspacePanel::load_thread(const QString& title, const QJsonArray& turns, const QJsonArray& tasks) {
    set_thread_title(title);
    stream_render_timer_->stop();
    if (is_streaming_thread(thread_id_) && background_stream_) {
        turns_ = std::move(background_stream_->turns);
        streaming_turn_ = background_stream_->reply_index;
        background_stream_.reset();
        render_transcript();
        return;
    }
    streaming_turn_ = -1;
    turns_.clear();
    QHash<QString, QJsonObject> results;
    for (const auto& value : tasks) {
        const auto task = value.toObject();
        const auto result = task.value("result").toObject();
        if (!result.value("changed_files").toArray().isEmpty()) results.insert(task.value("task_id").toString(), result);
    }
    for (const auto& v : turns) {
        const auto turn = v.toObject();
        QString role = turn.value("role").toString();
        if (role == "assistant") role = "ai";
        const QString task_id = turn.value("task_id").toString();
        const auto result = role == "user" ? QJsonObject{} : results.value(task_id);
        auto& entry = turns_.emplace_back(role, turn.value("model").toString(), turn.value("text").toString(),
                                         turn.value("meta").toString(), task_id,
                                         result.value("changed_files").toArray(),
                                         QHash<QString, DiffStat>{});
        entry.usage = turn.value("usage").toObject();
        entry.attachments = turn.value("attachments").toArray();
        if (entry.changed_files.isEmpty()) continue;
        entry.test_summary = project_test_summary(result.value("checks").toArray());
        if (const auto* cached = task_diff_stats_cache_.object(task_id)) {
            entry.diff_stats = *cached;
        } else {
            entry.diff_stats = ProjectInspector::task_diff_stats(task_artifact_directory_, task_id);
            if (!entry.diff_stats.isEmpty())
                task_diff_stats_cache_.insert(task_id, new QHash<QString, DiffStat>(entry.diff_stats),
                                              entry.diff_stats.size() + 1);
        }
    }
    if (is_streaming_thread(thread_id_) && !turns_.empty() && turns_.back().role == "ai")
        streaming_turn_ = static_cast<int>(turns_.size()) - 1;
    render_transcript();
    refresh_context();
}

QJsonArray WorkspacePanel::export_turns() const {
    return serialize_turns(turns_);
}

void WorkspacePanel::clear_for_new_thread(const QString& title) {
    set_thread_title(title);
    stream_render_timer_->stop();
    streaming_turn_ = -1;
    turns_.clear();
    select_inline_activity({});
    activity_candidate_task_.clear();
    expanded_changes_task_.clear();
    cancel_change_preview();
    render_transcript();
}

void WorkspacePanel::focus_new_chat() {
    files_button_->setChecked(false);
    activity_action_->setChecked(false);
    close_model_picker();
    setFocus(Qt::OtherFocusReason);
}

void WorkspacePanel::focus_find_in_chat() { find_bar_->open_find(); }

void WorkspacePanel::insert_diff_reference(const QString& checkout, const QString& relative, qint64 line,
                                           bool before, const QString& scope) {
    if (thread_id_.isEmpty() || project_cwd_.isEmpty()) return;
    const auto path = draft_checkout_key(checkout) == draft_checkout_key(project_cwd_)
        ? relative : QDir(checkout).absoluteFilePath(relative);
    const auto reference = tr("%1:%2 (%3, %4)\n").arg(path, QString::number(line), scope,
                                                        before ? tr("before change") : tr("after change"));
    auto cursor = composer_->textCursor();
    cursor.movePosition(QTextCursor::End);
    cursor.beginEditBlock();
    if (!composer_->document()->isEmpty()) cursor.insertText(QStringLiteral("\n\n"));
    cursor.insertText(reference);
    cursor.endEditBlock();
    composer_->setTextCursor(cursor);
    composer_->setFocus(Qt::OtherFocusReason);
}

void WorkspacePanel::focus_project_search() {
    if (!has_project_context()) return;
    dock_workspace_pages_->setCurrentWidget(dock_launcher_);
    dock_tabs_->setCurrentIndex(0);
    dock_button_->setChecked(true);
    dock_file_search_->setFocus(Qt::ShortcutFocusReason);
    dock_file_search_->selectAll();
}

ProjectInspector* WorkspacePanel::ensure_file_browser() {
    if (!file_browser_) {
        file_browser_ = new ProjectInspector(dock_workspace_pages_, dock_project_search_->index());
        file_browser_->setObjectName("WorkspaceFileBrowser");
        dock_workspace_pages_->addWidget(file_browser_);
        file_browser_->set_project_root(project_cwd_);
        connect(file_browser_, &ProjectInspector::diff_line_referenced, this,
                [this](const QString& path, qint64 line, bool before, const QString& scope) {
            if (file_browser_->isVisible()) insert_diff_reference(project_cwd_, path, line, before, scope);
        });
        connect(file_browser_, &ProjectInspector::file_preview_changed, this, &WorkspacePanel::file_preview_changed);
    }
    return file_browser_;
}

void WorkspacePanel::browse_project_files() {
    if (!has_project_context()) return;
    auto* browser = ensure_file_browser();
    set_side_panel_visible(browser, true);
    browser->focus_file_search();
}

void WorkspacePanel::open_project_file(const QString& path, int line) {
    if (!has_project_context()) return;
    auto* browser = ensure_file_browser();
    set_side_panel_visible(browser, true);
    browser->hide_browser();
    browser->open_relative_path(path);
    if (line > 0) browser->focus_file_line(line);
}

bool WorkspacePanel::is_file_browser_open() const {
    return file_browser_ && !side_dock_->isHidden() &&
           side_panels_->currentWidget() == dock_workspace_pages_ &&
           dock_workspace_pages_->currentWidget() == file_browser_;
}

void WorkspacePanel::toggle_file_browser() {
    if (is_file_browser_open()) set_side_panel_visible(file_browser_, false);
    else browse_project_files();
}

void WorkspacePanel::move_to_chat_match(bool next) { find_bar_->step(next ? 1 : -1); }

void WorkspacePanel::build_side_dock(const ThemeTokens& theme) {
    side_dock_ = new QWidget(content_splitter_);
    side_dock_->setObjectName("WorkspaceDock");
    dock_layout_ = new QVBoxLayout(side_dock_);
    dock_layout_->setContentsMargins(0, 0, 0, 0);
    dock_layout_->setSpacing(0);

    auto* toolbar = new QFrame(side_dock_);
    dock_header_ = toolbar;
    toolbar->setObjectName("WorkspaceDockBar");
    auto* toolbar_layout = new QHBoxLayout(toolbar);
    toolbar_layout->setContentsMargins(7, 3, 6, 4);
    toolbar_layout->setSpacing(3);
    auto* back = new QPushButton(IconLibrary::icon("arrow_left", theme.text_muted, 15), {}, toolbar);
    back->setObjectName("WorkspaceDockBack");
    back->setProperty("toolbarAction", true);
    back->setFixedSize(28, 28);
    back->setAccessibleName(tr("Back to workspace"));
    back->setToolTip(tr("Back to workspace"));
    back->hide();
    toolbar_layout->addWidget(back);
    dock_tabs_ = new QTabBar(toolbar);
    dock_tabs_->setObjectName("WorkspaceDockTabs");
    dock_tabs_->setAccessibleName(tr("Open tools"));
    dock_tabs_->setDrawBase(false);
    dock_tabs_->setExpanding(false);
    dock_tabs_->setElideMode(Qt::ElideRight);
    dock_tabs_->setMinimumWidth(0);
    toolbar_layout->addWidget(dock_tabs_, 1);
    dock_expand_button_ = new QPushButton(toolbar);
    dock_expand_button_->setObjectName("WorkspaceDockExpand");
    dock_expand_button_->setProperty("toolbarAction", true);
    dock_expand_button_->setFixedSize(28, 28);
    dock_expand_button_->setCheckable(true);
    dock_expand_button_->setIcon(IconLibrary::icon("expand", theme.text_muted, 15));
    dock_expand_button_->setAccessibleName(tr("Expand right pane"));
    dock_expand_button_->setToolTip(tr("Expand right pane"));
    toolbar_layout->addWidget(dock_expand_button_);
    dock_layout_->addWidget(toolbar);

    side_panels_ = new QStackedWidget(side_dock_);
    side_panels_->setObjectName("WorkspaceSidePanels");
    dock_layout_->addWidget(side_panels_, 1);
    dock_workspace_pages_ = new QStackedWidget(side_panels_);
    dock_launcher_ = new QWidget(dock_workspace_pages_);
    dock_launcher_->setObjectName("WorkspaceDockLauncher");
    auto* launcher = new QVBoxLayout(dock_launcher_);
    launcher->setContentsMargins(16, 8, 16, 8);
    launcher->addStretch(1);
    auto* choices = new QWidget(dock_launcher_);
    choices->setMaximumWidth(430);
    auto* choice_layout = new QVBoxLayout(choices);
    choice_layout->setContentsMargins(0, 0, 0, 0);
    choice_layout->setSpacing(10);
    auto* search = new QLineEdit(choices);
    dock_file_search_ = search;
    search->setObjectName("WorkspaceDockSearch");
    search->setMinimumHeight(40);
    search->setPlaceholderText(tr("Search files or enter a path"));
    search->setAccessibleName(tr("Search files or enter a project-relative path"));
    search->setClearButtonEnabled(true);
    search->addAction(IconLibrary::icon("search", theme.text_muted, 14), QLineEdit::LeadingPosition);
    choice_layout->addWidget(search);
    dock_project_controls_.append(search);
    auto* search_results = new QListWidget(choices);
    search_results->setObjectName("WorkspaceDockSearchResults");
    search_results->setAccessibleName(tr("Project file search results"));
    search_results->setSelectionMode(QAbstractItemView::SingleSelection);
    search_results->setTextElideMode(Qt::ElideMiddle);
    search_results->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    search_results->setSizeAdjustPolicy(QAbstractScrollArea::AdjustToContents);
    search_results->setMaximumHeight(148);
    choice_layout->addWidget(search_results);
    auto* search_status = new QLabel(choices);
    search_status->setObjectName("Muted");
    search_status->setWordWrap(true);
    choice_layout->addWidget(search_status);
    dock_project_search_ = new ProjectFileSearch(search, search_results, search_status, this);
    auto* tools = new QFrame(choices);
    tools->setObjectName("WorkspaceDockActions");
    auto* actions = new QVBoxLayout(tools);
    actions->setContentsMargins(4, 4, 4, 4);
    actions->setSpacing(1);
    const auto add_tool = [&](const QString& label, const QString& icon, auto action) {
        auto* button = new QPushButton(IconLibrary::icon(icon, theme.text_muted, 17), label, tools);
        button->setObjectName("WorkspaceDockTool");
        button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        button->setMinimumHeight(36);
        actions->addWidget(button);
        connect(button, &QPushButton::clicked, this, action);
        return button;
    };
    dock_project_controls_.append(add_tool(tr("Files"), "folder", [this] { browse_project_files(); }));
    dock_project_controls_.append(add_tool(tr("Changes"), "git_branch", [this] { show_working_changes(); }));
    add_tool(tr("Terminal"), "terminal", [this] { show_terminal(true); });
    for (auto* control : dock_project_controls_) control->hide();
    choice_layout->addWidget(tools);
    auto* center = new QHBoxLayout;
    center->setContentsMargins(0, 0, 0, 0);
    center->addStretch(1);
    center->addWidget(choices, 8);
    center->addStretch(1);
    launcher->addLayout(center);
    launcher->addStretch(2);
    dock_workspace_pages_->addWidget(dock_launcher_);
    side_panels_->addWidget(dock_workspace_pages_);
    add_dock_tab(tr("Workspace"), dock_workspace_pages_);
    const auto update_back = [this, back] {
        back->setVisible(side_panels_->currentWidget() == dock_workspace_pages_ &&
                         dock_workspace_pages_->currentWidget() != dock_launcher_);
    };
    connect(dock_workspace_pages_, &QStackedWidget::currentChanged, this, [this, update_back] {
        update_back();
        emit file_preview_changed();
        if (dock_workspace_pages_->isVisible()) emit dock_view_changed(side_panels_);
    });
    connect(side_panels_, &QStackedWidget::currentChanged, this, update_back);
    connect(back, &QPushButton::clicked, this, &WorkspacePanel::focus_project_search);

    connect(search, &QLineEdit::textChanged, tools, [tools, search] {
        tools->setVisible(search->text().trimmed().isEmpty());
    });
    connect(dock_project_search_, &ProjectFileSearch::file_selected, this, [this](const QString& path) {
        open_project_file(path);
    });
    const auto expand_icon = dock_expand_button_->icon();
    const auto restore_icon = IconLibrary::icon("restore", theme.text_muted, 15);
    connect(dock_expand_button_, &QPushButton::toggled, this, [this, expand_icon, restore_icon](bool expanded) {
        const bool at_latest = transcript_->at_latest();
        const bool expand_had_focus = dock_expand_button_->hasFocus();
        content_splitter_->widget(0)->setVisible(!expanded);
        dock_expand_button_->setIcon(expanded ? restore_icon : expand_icon);
        const auto label = expanded ? tr("Restore split view") : tr("Expand right pane");
        dock_expand_button_->setAccessibleName(label);
        dock_expand_button_->setToolTip(label);
        apply_side_panel_split();
        if (expand_had_focus && dock_expand_button_->isVisible())
            dock_expand_button_->setFocus(Qt::OtherFocusReason);
        if (!expanded && at_latest) {
            QTimer::singleShot(0, this, [this, thread = thread_id_] {
                if (thread == thread_id_) transcript_->jump_to_latest();
            });
        }
    });
    connect(dock_tabs_, &QTabBar::currentChanged, this, [this](int index) {
        const auto page = dock_tabs_->tabData(index);
        if (page.isValid()) side_panels_->setCurrentIndex(page.toInt());
    });
    connect(side_panels_, &QStackedWidget::currentChanged, this, [this] {
        if (file_browser_) emit file_preview_changed();
        if (side_panels_->isVisible()) emit dock_view_changed(side_panels_);
    });
    const auto dock_shortcut = [this](const QKeySequence& keys, auto run) {
        auto* action = new QAction(this);
        action->setShortcut(keys);
        action->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        side_dock_->addAction(action);
        dock_header_->addAction(action);
        connect(action, &QAction::triggered, this, run);
    };
    const auto switch_tab = [this](int step) {
        const int count = dock_tabs_->count();
        dock_tabs_->setCurrentIndex((dock_tabs_->currentIndex() + step + count) % count);
        dock_tabs_->setFocus(Qt::ShortcutFocusReason);
    };
    dock_shortcut(QKeySequence(QStringLiteral("Ctrl+Tab")), [switch_tab] { switch_tab(1); });
    dock_shortcut(QKeySequence(QStringLiteral("Ctrl+Shift+Tab")), [switch_tab] { switch_tab(-1); });
    dock_shortcut(QKeySequence(QStringLiteral("Ctrl+W")), [this] {
        close_dock_page(side_panels_->currentWidget());
        if (dock_tabs_->isVisible()) dock_tabs_->setFocus(Qt::ShortcutFocusReason);
        else composer_->setFocus(Qt::ShortcutFocusReason);
    });
    connect(dock_button_, &QPushButton::toggled, this, [this](bool visible) {
        side_dock_->setVisible(visible);
        if (!visible) dock_expand_button_->setChecked(false);
        apply_side_panel_split();
        if (file_browser_) emit file_preview_changed();
        emit dock_view_changed(visible && isVisible() ? side_panels_ : nullptr);
    });
    connect(dock_button_, &QPushButton::clicked, this, [this](bool visible) {
        if (visible) dock_tabs_->setFocus(Qt::ShortcutFocusReason);
        else composer_->setFocus(Qt::OtherFocusReason);
    });
    content_splitter_->addWidget(side_dock_);
    side_dock_->installEventFilter(this);
    side_dock_->hide();
}

void WorkspacePanel::set_dock_header_layout(QHBoxLayout* layout) {
    dock_header_layout_ = layout;
    position_dock_header();
}

void WorkspacePanel::position_dock_header() {
    const bool visible = isVisible() && !side_dock_->isHidden();
    const bool inline_header = dock_header_layout_ && !dock_expand_button_->isChecked() &&
                               content_splitter_->orientation() == Qt::Horizontal;
    if (inline_header) {
        const int right_controls = dock_header_layout_->contentsMargins().right() + dock_button_->width() +
                                   dock_header_layout_->spacing() - layout()->contentsMargins().right();
        dock_header_->setFixedWidth(qMax(0, side_dock_->width() - right_controls));
        if (dock_header_layout_->indexOf(dock_header_) < 0)
            dock_header_layout_->insertWidget(dock_header_layout_->indexOf(dock_button_), dock_header_);
    } else if (dock_layout_->indexOf(dock_header_) < 0) {
        dock_header_->setMinimumWidth(0);
        dock_header_->setMaximumWidth(QWIDGETSIZE_MAX);
        dock_layout_->insertWidget(0, dock_header_);
    }
    if (dock_header_->property("inlineHeader").toBool() != inline_header) {
        dock_header_->setProperty("inlineHeader", inline_header);
        dock_header_->style()->unpolish(dock_header_);
        dock_header_->style()->polish(dock_header_);
    }
    dock_header_->setVisible(visible);
}

int WorkspacePanel::add_dock_tab(const QString& title, QWidget* page) {
    const int index = dock_tabs_->addTab(title);
    dock_tabs_->setTabData(index, side_panels_->indexOf(page));
    auto* close = new QToolButton(dock_tabs_);
    close->setText(QStringLiteral("×"));
    close->setObjectName("WorkspaceDockTabClose");
    close->setFixedSize(19, 19);
    close->setToolTip(tr("Close tab"));
    close->setAccessibleName(tr("Close tab"));
    dock_tabs_->setTabButton(index, QTabBar::RightSide, close);
    connect(close, &QToolButton::clicked, this, [this, page] { close_dock_page(page); });
    return index;
}

void WorkspacePanel::close_dock_page(QWidget* page) {
    if (page == dock_workspace_pages_) {
        if (is_file_browser_open()) focus_project_search();
        else dock_button_->setChecked(false);
    } else if (page == terminal_panel_) show_terminal(false);
    else if (files_button_->isChecked()) files_button_->setChecked(false);
    else activity_action_->setChecked(false);
}

void WorkspacePanel::attach_terminal(QWidget* panel, QAction* action) {
    terminal_panel_ = panel;
    terminal_action_ = action;
    side_panels_->addWidget(panel);
}

void WorkspacePanel::attach_conversation_alert(QWidget* alert) {
    auto* column = static_cast<QVBoxLayout*>(interim_banner_->parentWidget()->layout());
    column->insertWidget(column->indexOf(interim_banner_), alert);
}

ChatProviderPanel* WorkspacePanel::provider_for(const QString& id) const {
    if (id.isEmpty()) return nullptr;
    for (const auto& provider : providers_) {
        if (!provider) continue;
        for (const auto& model : provider->chat_models())
            if (model.first == id) return provider.data();
    }
    return nullptr;
}

void WorkspacePanel::attach_chat_providers(const QList<ChatProviderPanel*>& panels) {
    for (auto* panel : panels) {
        providers_.append(panel);
        connect(panel, &ChatProviderPanel::reasoning_updated, this, [this, panel](const QString& text) {
            if (profile_chat_inflight_ && running_provider_ == panel && !text.isEmpty())
                set_task_progress(tr("Reasoning · %1").arg(text.right(540).simplified()));
        });
        connect(panel, &ChatProviderPanel::transfer_progress, this, [this, panel](const QString& text) {
            if (profile_chat_inflight_ && running_provider_ == panel) set_task_progress(text);
        });
        connect(panel, &ChatProviderPanel::chat_models_changed, this, [this] {
            selected_provider_ = provider_for(chat_profile_id_);
            reload_from_config();
        });
    }
    selected_provider_ = provider_for(chat_profile_id_);
    reload_from_config();
}

void WorkspacePanel::restore_profile_thread(const QString& profile_id) {
    chat_profile_id_ = profile_id;
    selected_provider_ = provider_for(profile_id);
    profile_thread_ = !profile_id.isEmpty();
    reload_from_config();
    emit model_route_changed();
}

void WorkspacePanel::restore_coding_profile(const QString& profile_id) {
    if (profile_id.isEmpty() || coding_profile_id_ == profile_id) return;
    coding_profile_id_ = profile_id;
    if (chat_profile_id_.isEmpty()) {
        chat_profile_id_ = profile_id;
        selected_provider_ = provider_for(profile_id);
        profile_thread_ = true;
        // Restoring a conversation must never grant project tools.
    }
    reload_from_config();
    emit model_route_changed();
}

void WorkspacePanel::show_working_changes() {
    cancel_change_preview();
    if (inspector_project_root_ != project_cwd_) {
        inspector_project_root_ = project_cwd_;
        inspector_->set_project_root(project_cwd_);
    }
    inspector_->show_working_changes();
    files_button_->setChecked(true);
    set_side_panel_visible(activity_panel_, true);
}

void WorkspacePanel::show_terminal(bool visible) {
    if (!terminal_panel_) return;
    terminal_action_->setChecked(visible);
    set_side_panel_visible(terminal_panel_, visible);
    if (visible) terminal_panel_->setFocus(Qt::OtherFocusReason);
}

void WorkspacePanel::set_side_panel_visible(QWidget* panel, bool visible) {
    if (panel && panel == file_browser_) {
        dock_workspace_pages_->setCurrentWidget(visible ? panel : dock_launcher_);
        if (visible) {
            dock_tabs_->setCurrentIndex(0);
            dock_button_->setChecked(true);
        }
        return;
    }
    const int page = side_panels_->indexOf(panel);
    if (page < 0) return;
    int tab = 1;
    while (tab < dock_tabs_->count() && dock_tabs_->tabData(tab).toInt() != page) ++tab;
    const bool at_bottom = transcript_->at_latest();
    if (visible) {
        const auto label = panel == terminal_panel_ ? tr("Terminal")
                           : files_button_->isChecked() ? (inspector_->has_review() ? tr("Review") : tr("Files"))
                           : tr("Activity");
        if (tab == dock_tabs_->count()) {
            tab = add_dock_tab(label, panel);
        } else {
            dock_tabs_->setTabText(tab, label);
        }
        dock_tabs_->setCurrentIndex(tab);
        side_panels_->setCurrentWidget(panel);
        dock_button_->setChecked(true);
    } else if (tab < dock_tabs_->count()) {
        dock_tabs_->removeTab(tab);
        const int next_page = dock_tabs_->tabData(dock_tabs_->currentIndex()).toInt();
        side_panels_->setCurrentIndex(next_page);
    }
    if (at_bottom) {
        QTimer::singleShot(0, this, [this, thread = thread_id_] {
            if (thread == thread_id_) transcript_->jump_to_latest();
        });
    }
}

qreal& WorkspacePanel::side_panel_share() {
    return content_splitter_->orientation() == Qt::Horizontal ? side_panel_width_share_ : side_panel_height_share_;
}

QJsonObject WorkspacePanel::split_layout() const {
    return {{"right_share", side_panel_width_share_}, {"bottom_share", side_panel_height_share_}};
}

void WorkspacePanel::restore_split_layout(const QJsonObject& layout) {
    const double right = layout.value("right_share").toDouble();
    const double bottom = layout.value("bottom_share").toDouble();
    if (right > 0 && right < 1) side_panel_width_share_ = right;
    if (bottom > 0 && bottom < 1) side_panel_height_share_ = bottom;
    apply_side_panel_split();
}

void WorkspacePanel::apply_side_panel_split() {
    const bool dock_visible = !side_dock_->isHidden();
    const bool expanded = dock_expand_button_->isChecked();
    const bool horizontal = content_splitter_->orientation() == Qt::Horizontal;
    const int gutter = dock_visible && horizontal && !expanded ? layout()->contentsMargins().right() : 0;
    auto* row = content_splitter_->widget(0)->layout();
    auto margins = row->contentsMargins();
    margins.setRight(gutter);
    row->setContentsMargins(margins);
    if (!dock_visible || expanded) {
        position_dock_header();
        return;
    }
    const auto rect = content_splitter_->contentsRect();
    const int extent = horizontal ? rect.width() : rect.height();
    const int available = qMax(0, extent - content_splitter_->handleWidth());
    const int side = qRound(available * side_panel_share());
    const QSignalBlocker blocker(content_splitter_);
    content_splitter_->setSizes({available - side, side});
    position_dock_header();
}

void WorkspacePanel::update_thread_heading() {
    const auto title = thread_title_lbl_->fontMetrics().elidedText(
        thread_title_, Qt::ElideRight, thread_title_lbl_->contentsRect().width());
    thread_title_lbl_->setText(title);
    thread_title_lbl_->setToolTip(title == thread_title_ ? QString{} :
                                 QString("<qt>%1</qt>").arg(thread_title_.toHtmlEscaped()));
}

WorkspacePanel::FormattedReply WorkspacePanel::render_reply(const QString& text, const ThemeTokens& theme,
                                                            const QString& link_color, bool cache) {
    static const QRegularExpression markup(QStringLiteral(
        "(?:^|\\n)[ \\t]{0,3}(?:#{1,6}[ \\t]|>|[-+*][ \\t]|\\d{1,9}[.)][ \\t]|~{3}|-{3})|[`*_\\[<|]"));
    if (!text.contains(markup)) return {plain_turn_html(text, theme), {}};
    const QString key = cache ? theme.name + '\n' + text : QString{};
    if (cache) {
        if (const auto* cached = reply_html_cache_.object(key)) return *cached;
    }
    FormattedReply reply;
    reply.html = markdown_reply_html(text, theme, link_color, reply.code_blocks);
    if (!cache) return reply;
    qsizetype cost = key.size() + reply.html.size();
    for (auto it = reply.code_blocks.cbegin(); it != reply.code_blocks.cend(); ++it)
        cost += it.key().size() + it.value().size();
    reply_html_cache_.insert(key, new FormattedReply(reply), cost);
    return reply;
}

void WorkspacePanel::remember_reading_position() {
    if (thread_id_.isEmpty() || restore_reading_position_ || transcript_->document()->isEmpty()) return;
    const auto position = current_reading_position();
    if (position) reading_positions_.insert(thread_id_, *position);
    else reading_positions_.remove(thread_id_);
}

std::optional<WorkspacePanel::ReadingPosition> WorkspacePanel::current_reading_position() const {
    if (transcript_->at_latest()) return std::nullopt;
    const auto cursor = transcript_->cursorForPosition(QPoint(transcript_->document()->documentMargin(), 0));
    return ReadingPosition{transcript_->verticalScrollBar()->value(), transcript_->viewport()->width(),
                           cursor.position(), transcript_->cursorRect(cursor).top()};
}

QJsonObject WorkspacePanel::saved_reading_position(const QString& thread_id) const {
    std::optional<ReadingPosition> position;
    if (thread_id == thread_id_ && !restore_reading_position_ && !transcript_->document()->isEmpty()) {
        position = current_reading_position();
    } else if (const auto cached = reading_positions_.constFind(thread_id); cached != reading_positions_.cend()) {
        position = cached.value();
    }
    if (!position) return {};
    return {{"scroll", position->scroll_value}, {"width", position->viewport_width},
            {"cursor", position->cursor_position}, {"y", position->cursor_y}};
}

void WorkspacePanel::load_reading_position(const QString& thread_id, const QJsonObject& document) {
    const ReadingPosition position{document.value("scroll").toInt(-1), document.value("width").toInt(-1),
                                   document.value("cursor").toInt(-1), document.value("y").toInt()};
    if (position.scroll_value >= 0 && position.viewport_width > 0 && position.cursor_position >= 0 &&
        position.cursor_y >= -100000 && position.cursor_y <= 100000)
        reading_positions_.insert(thread_id, position);
}

void WorkspacePanel::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    if (!side_dock_->isHidden()) {
        QTimer::singleShot(0, this, [this] {
            if (!isVisible()) return;
            apply_side_panel_split();
        });
    }
    if (restore_reading_position_ && !turns_.empty()) {
        QTimer::singleShot(0, this, [this, thread = thread_id_] {
            if (thread == thread_id_ && isVisible() && restore_reading_position_ && !turns_.empty())
                restore_transcript_position();
        });
    }
}

bool WorkspacePanel::has_streamed_reply() const {
    return streaming_turn_ >= 0 && static_cast<size_t>(streaming_turn_) + 1 == turns_.size() &&
           turns_.back().role == "ai" && turns_.back().changed_files.isEmpty();
}

void WorkspacePanel::render_streamed_reply(const ThemeTokens& theme) {
    const auto& turn = turns_.back();
    auto reply = render_reply(turn.text, theme, conversation_link_color(theme), false);
    streamed_code_blocks_ = std::move(reply.code_blocks);
    transcript_->set_streamed_reply_html(
        QString("<body style='color:%1;font-size:%2pt;'>%3</body>")
            .arg(theme.text_primary.name(), QString::number(theme.base_font_pt),
                 assistant_turn_html(turn, reply.html, theme)),
        visible_task_progress());
}

void WorkspacePanel::render_transcript(bool preserve_scroll) {
    displayed_code_blocks_.clear();
    streamed_code_blocks_.clear();
    if (turns_.empty()) {
        transcript_->set_conversation_html({}, {});
        return;
    }

    const ThemeTokens theme = ThemeTokens::from_config(cfg_.snapshot());
    const QString muted = theme.text_muted.name();
    const QString ink = theme.text_primary.name();
    const QString emphasis = conversation_link_color(theme);
    const auto diff_stat_html = [&theme](const DiffStat& stats) {
        return QString("<span style='color:%1;'>+%2</span>&nbsp;<span style='color:%3;'>−%4</span>")
            .arg(theme.success.name(), QString::number(stats.added), theme.danger.name(), QString::number(stats.removed));
    };
    QString html = QString("<body style='color:%1;font-size:%2pt;'>").arg(ink, QString::number(theme.base_font_pt));
    QList<ConversationTranscript::CardStyle> cards;
    const bool has_tail = has_streamed_reply();
    const auto end = has_tail ? std::prev(turns_.cend()) : turns_.cend();
    for (auto it = turns_.cbegin(); it != end; ++it) {
        const auto& t = *it;
        const bool is_user = (t.role == "user");
        QString message;
        static const QRegularExpression structured_prompt(QStringLiteral(
            "(?:^|\\n)[ \\t]{0,3}(?:#{1,6}[ \\t]|[-+*][ \\t]|\\d{1,9}[.)][ \\t]|\\|)"));
        if (t.role == "ai" || (is_user && !t.text.contains(kProjectFileFooter) && t.text.contains(structured_prompt))) {
            const auto reply = render_reply(t.text, theme, emphasis);
            message = reply.html;
            for (auto code = reply.code_blocks.cbegin(); code != reply.code_blocks.cend(); ++code)
                displayed_code_blocks_.insert(code.key(), code.value());
        } else if (is_user && has_project_context()) {
            message = user_turn_html(t.text, theme);
        } else {
            message = plain_turn_html(t.text, theme);
        }
        const auto actions = profile_thread_ && (is_user || t.role == "ai")
            ? QString(" &nbsp; <a title='Message actions' style='color:%1;text-decoration:none;font-size:12pt;' "
                      "href='aidu-message:/%2'>&#x22EF;</a>").arg(muted, QString::number(it - turns_.cbegin()))
            : QString{};
        if (is_user) {
            if (!t.attachments.isEmpty()) {
                if (t.meta == "attachments_only") message.clear();
                QStringList links;
                for (qsizetype i = 0; i < t.attachments.size(); ++i) {
                    const auto name = t.attachments.at(i).toObject().value("name").toString();
                    links.append(QString("<a style='color:%1;' href='aidu-attachment:/%2/%3'>%4</a>")
                        .arg(emphasis).arg(it - turns_.cbegin()).arg(i).arg(name.toHtmlEscaped()));
                }
                message += QString("<p style='margin:4px 0;'>%1</p>").arg(links.join(" &nbsp;·&nbsp; "));
            }
            if (it != turns_.cbegin()) html += "<p style='margin:0;font-size:9pt;'>&nbsp;</p>";
            const auto prompt = t.text.left(320).simplified();
            const auto next = std::next(it);
            const auto summary = next != end && next->role == "ai" ? next->text.left(180).simplified() : QString{};
            cards.append({theme.bg_elevated, 13, true,
                          prompt.size() <= 160 ? prompt : prompt.left(159) + QChar(0x2026), summary});
            html += QString("<table align='right' width='80%' cellpadding='0' cellspacing='0'><tr><td>"
                            "<table align='right' cellpadding='12' cellspacing='0'><tr><td>%1</td></tr></table>"
                            "</td></tr></table>").arg(message);
            const bool counted = next != end && next->usage.contains("prompt_tokens");
            if (counted || !actions.isEmpty()) {
                const auto usage = counted ? next->usage : QJsonObject{};
                QStringList details;
                if (counted) details << tr("%1 input tokens").arg(usage.value("prompt_tokens").toInt());
                for (const auto* kind : {"cached", "audio", "video", "image"}) {
                    const auto count = usage.value(QString::fromLatin1(kind) + "_tokens").toInt();
                    if (count > 0) details << QString::number(count) + " " + QString::fromLatin1(kind);
                }
                if (usage.contains("prompt_ms"))
                    details << tr("%1 s").arg(usage.value("prompt_ms").toDouble() / 1000., 0, 'f', 1);
                if (usage.contains("prompt_per_second"))
                    details << tr("%1 t/s").arg(usage.value("prompt_per_second").toDouble(), 0, 'f', 1);
                html += QString("<p align='right' style='color:%1;font-size:9pt;margin-top:6px;margin-bottom:15px;'>%2</p>")
                            .arg(muted, details.join(" &nbsp;·&nbsp; ") + actions);
            }
        } else if (profile_thread_ && t.role == "error") {
            html += QString("<p align='right' style='color:%1;margin-top:6px;margin-bottom:18px;'>%2"
                            " &nbsp; <a style='color:%3;' href='aidu-retry:/%4'>%5</a></p>")
                        .arg(muted, message, emphasis, QString::number(it - turns_.cbegin()), tr("Retry"));
        } else {
            const auto reasoning = t.usage.value("reasoning_text").toString();
            if (!reasoning.isEmpty()) {
                const auto index = it - turns_.cbegin();
                const bool expanded = expanded_reasoning_ == index;
                html += QString("<p style='margin:6px 0;'><a style='color:%1;text-decoration:none;' href='aidu-reasoning:/%2'>%3</a></p>")
                    .arg(muted).arg(index).arg(expanded ? tr("⌄ Hide reasoning") : tr("› Reasoning"));
                if (expanded) html += QString("<p style='color:%1;'>%2</p>")
                    .arg(muted, reasoning.toHtmlEscaped().replace('\n', "<br>"));
            }
            html += assistant_turn_html(t, message, theme, actions);
        }
        if (is_user && !t.task_id.isEmpty() && !project_cwd_.isEmpty()) {
            const bool expanded = inline_activity_task_ == t.task_id;
            html += QString("<p style='margin-top:10px;margin-bottom:7px;'>"
                            "<a style='color:%1;text-decoration:none;' href='aidu-activity:/%2'>%3</a></p>")
                        .arg(muted, QString::fromLatin1(QUrl::toPercentEncoding(t.task_id)),
                             expanded ? QStringLiteral("⌄&nbsp; Hide activity") : QStringLiteral("›&nbsp; Show activity"));
            if (expanded) {
                cards.append({theme.bg_surface, 8});
                html += inline_activity_html(theme);
            }
        }
        if (!is_user && !t.changed_files.isEmpty()) {
            const QString id = QString::fromLatin1(QUrl::toPercentEncoding(t.task_id));
            const int count = static_cast<int>(t.changed_files.size());
            const bool expanded = expanded_changes_task_ == t.task_id;
            const int visible = expanded ? count : qMin(4, count);
            DiffStat total;
            bool all_counted = true;
            QSet<QString> counted_files;
            for (const auto& file : t.changed_files) {
                const auto path = file.toString();
                if (counted_files.contains(path)) continue;
                const auto stat = t.diff_stats.constFind(path);
                if (stat == t.diff_stats.cend()) {
                    all_counted = false;
                    break;
                }
                total.added += stat->added;
                total.removed += stat->removed;
                counted_files.insert(path);
            }
            cards.append({theme.bg_surface, 8});
            QString details = all_counted ? "&nbsp;&nbsp;" + diff_stat_html(total) : QString{};
            if (!t.test_summary.isEmpty()) {
                const auto test_label = t.test_summary.toHtmlEscaped().replace(QLatin1Char(' '), QStringLiteral("&nbsp;"));
                details += " &middot;&nbsp;" + test_label;
            }
            html += QString("<table width='100%' cellpadding='8' cellspacing='0'>"
                            "<tr><td style='color:%1;font-size:9pt;'><b>%2</b>%3</td><td align='right'>")
                        .arg(muted, count == 1 ? "1 changed file" : QString("%1 changed files").arg(count), details);
            html += QString("<a style='color:%1;text-decoration:none;' href='aidu-change:/%2/%3'>View changes</a>")
                        .arg(emphasis, id, count == 1 ? QStringLiteral("0") : QStringLiteral("patch"));
            html += "</td></tr>";
            for (int i = 0; i < visible; ++i) {
                const auto path = t.changed_files[i].toString();
                const auto stat = t.diff_stats.constFind(path);
                html += QString("<tr><td><a style='color:%1;text-decoration:none;' href='aidu-change:/%2/%3'>%4</a>"
                                "</td><td align='right' style='font-size:9pt;'>%5</td></tr>")
                            .arg(emphasis, id, QString::number(i), path.toHtmlEscaped(),
                                 stat != t.diff_stats.cend() ? diff_stat_html(*stat) : QString{});
            }
            if (count > 4) {
                html += QString("<tr><td colspan='2'><a style='color:%1;' href='aidu-change:/%2/all'>%3</a></td></tr>")
                            .arg(emphasis, id, expanded ? "Show fewer files" : QString("Show %1 more").arg(count - 4));
            }
            html += "</table><p style='margin-top:0;margin-bottom:3px;font-size:6pt;'>&nbsp;</p>";
        }
    }
    html += "</body>";
    auto* scroll = transcript_->verticalScrollBar();
    const int old_value = scroll->value();
    const bool following = !preserve_scroll && !find_bar_->is_open() && transcript_->at_latest();
    transcript_->set_conversation_html(html, std::move(cards), has_tail ? QString{} : visible_task_progress());
    if (has_tail) render_streamed_reply(theme);
    if (!restore_reading_position_) {
        if (following) transcript_->jump_to_latest();
        else scroll->setValue(old_value);
        return;
    }
    if (transcript_->isVisible()) restore_transcript_position();
}

void WorkspacePanel::restore_transcript_position() {
    restore_reading_position_ = false;
    auto* scroll = transcript_->verticalScrollBar();
    const auto saved = reading_positions_.constFind(thread_id_);
    if (saved == reading_positions_.cend()) {
        transcript_->jump_to_latest();
    } else if (transcript_->viewport()->width() == saved->viewport_width) {
        scroll->setValue(saved->scroll_value);
    } else {
        QTextCursor cursor(transcript_->document());
        cursor.setPosition(qMin(saved->cursor_position, transcript_->document()->characterCount() - 1));
        const int anchor = scroll->value() + transcript_->cursorRect(cursor).top();
        scroll->setValue(anchor - saved->cursor_y);
    }
}

QString WorkspacePanel::transcript_text() const { return transcript_->toPlainText(); }

} // namespace aidu::ui
