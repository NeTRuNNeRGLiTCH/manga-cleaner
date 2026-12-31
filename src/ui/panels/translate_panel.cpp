#include "translate_panel.h"
#include "src/storage/config_mgr.h"
#include "src/ui/theme/icons.h"
#include "src/ui/theme/theme_manager.h"

#include <QApplication>
#include <QClipboard>
#include <QFontMetrics>
#include <QFrame>
#include <QHBoxLayout>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QTextBlock>
#include <QTextBlockFormat>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextEdit>
#include <QTextFrame>
#include <QTextFrameFormat>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <functional>

namespace {

constexpr int kGutterWidth = 30;
constexpr qreal kRowHeight = 24.0;
constexpr qreal kDocMargin = 4.0;

QString normalize_newlines(QString text) {
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    text.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    text.replace(QChar(0x2028), QLatin1Char('\n'));
    text.replace(QChar(0x2029), QLatin1Char('\n'));
    return text;
}

QStringList split_clipboard_lines(const QString& raw) {
    if (raw.isEmpty()) return {};
    return normalize_newlines(raw).split(QLatin1Char('\n'));
}

} // namespace

// ============================================================================
// Synced Read-Only Line-Number Gutter (purely visual — never part of clipboard)
// ============================================================================
class ClipboardLineGutter final : public QWidget {
public:
    using LineClickFn = std::function<void(int line_zero_based)>;
    using WheelLinesFn = std::function<void(int delta_lines)>;

    explicit ClipboardLineGutter(QWidget* parent = nullptr) : QWidget(parent) {
        setFixedWidth(kGutterWidth);
        setCursor(Qt::PointingHandCursor);
    }

    void set_state(int top_line, int total_lines, int active_line) {
        if (m_top_line == top_line && m_total_lines == total_lines && m_active_line == active_line) {
            return;
        }
        m_top_line = std::max(0, top_line);
        m_total_lines = std::max(0, total_lines);
        m_active_line = active_line;
        update();
    }

    void set_callbacks(LineClickFn on_click, WheelLinesFn on_wheel) {
        m_on_click = std::move(on_click);
        m_on_wheel = std::move(on_wheel);
    }

protected:
    void paintEvent(QPaintEvent*) override {
        const StudioTheme& t = theme_manager::instance().current();
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, false);
        p.fillRect(rect(), t.bg_surface);

        // Right structural hairline
        p.setPen(QPen(t.border, 1.0));
        p.drawLine(width() - 1, 0, width() - 1, height());

        const int visible_rows = static_cast<int>(std::ceil(height() / kRowHeight)) + 1;
        const int max_lines = std::max(1, m_total_lines);

        QColor dot_line_col = t.border_strong;
        dot_line_col.setAlpha(t.is_light ? 140 : 120);

        QFont mf(QStringLiteral("Cascadia Mono"));
        mf.setPixelSize(10);
        mf.setStyleHint(QFont::Monospace);

        for (int i = 0; i < visible_rows; ++i) {
            const int line_idx = m_top_line + i;
            if (line_idx >= max_lines) break;

            const qreal y_top = kDocMargin + i * kRowHeight;
            const qreal y_bot = y_top + kRowHeight;
            if (y_top > height()) break;

            const bool active = (line_idx == m_active_line);
            if (active) {
                QColor sel_bg = t.accent_redraw;
                sel_bg.setAlpha(t.is_light ? 26 : 36);
                p.fillRect(QRectF(0.0, y_top, width() - 1.0, kRowHeight), sel_bg);
            }

            // Dotted horizontal guide line matching both editors
            p.setPen(QPen(dot_line_col, 1.0, Qt::DotLine));
            p.drawLine(QPointF(0.0, y_bot - 0.5), QPointF(width() - 1.0, y_bot - 0.5));

            // Tiny leading dot
            p.save();
            p.setRenderHint(QPainter::Antialiasing, true);
            p.setPen(Qt::NoPen);
            p.setBrush(active ? t.accent_redraw : t.border_strong);
            p.drawEllipse(QPointF(4.5, y_top + kRowHeight * 0.5), 1.8, 1.8);
            p.restore();

            // Muted monospace line number (1-based)
            mf.setWeight(active ? QFont::DemiBold : QFont::Normal);
            p.setFont(mf);
            p.setPen(active ? t.text_primary : t.text_muted);
            p.drawText(QRectF(7.0, y_top, width() - 11.0, kRowHeight),
                       Qt::AlignRight | Qt::AlignVCenter,
                       QString::number(line_idx + 1));
        }
    }

    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton && m_on_click) {
            const int rel = static_cast<int>(std::floor((event->position().y() - kDocMargin) / kRowHeight));
            if (rel >= 0) {
                m_on_click(m_top_line + rel);
            }
        }
        QWidget::mousePressEvent(event);
    }

    void wheelEvent(QWheelEvent* event) override {
        const int dy = event->angleDelta().y();
        if (dy != 0 && m_on_wheel) {
            const int step = (dy > 0) ? -3 : 3;
            m_on_wheel(step);
            event->accept();
            return;
        }
        QWidget::wheelEvent(event);
    }

private:
    int m_top_line = 0;
    int m_total_lines = 0;
    int m_active_line = -1;
    LineClickFn m_on_click;
    WheelLinesFn m_on_wheel;
};

// ============================================================================
// Dotted-Guide Fixed-Line-Height Plain-Text Clipboard Pane (OCR or Translation)
// Uses QTextEdit (acceptRichText=false, NoWrap) so Qt 6 honors QTextBlockFormat::FixedHeight
// identically across CJK, Arabic, and Latin scripts for pixel-exact line alignment.
// ============================================================================
class ClipboardPaneEdit final : public QTextEdit {
public:
    using WheelLinesFn = std::function<void(int delta_lines)>;
    using LineFocusFn = std::function<void(int line_zero_based)>;

    explicit ClipboardPaneEdit(bool is_ocr_pane, QWidget* parent = nullptr)
        : QTextEdit(parent), m_is_ocr(is_ocr_pane) {
        setFrameShape(QFrame::NoFrame);
        setAcceptRichText(false);
        setLineWrapMode(QTextEdit::NoWrap);
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        setTabChangesFocus(false);
        viewport()->setAutoFillBackground(false);

        QFont f = font();
        f.setPixelSize(12);
        setFont(f);

        document()->setDocumentMargin(kDocMargin);
        apply_uniform_line_heights(false);

        connect(this, &QTextEdit::textChanged, this, [this]() {
            if (!m_applying_fmt) {
                apply_uniform_line_heights(true);
            }
            viewport()->update();
        });
        connect(this, &QTextEdit::cursorPositionChanged, this, [this]() {
            const int ln = textCursor().blockNumber();
            if (m_on_line_focus) m_on_line_focus(ln);
            viewport()->update();
        });
    }

    int blockCount() const {
        return document() ? document()->blockCount() : 1;
    }

    void set_callbacks(WheelLinesFn on_wheel, LineFocusFn on_focus) {
        m_on_wheel = std::move(on_wheel);
        m_on_line_focus = std::move(on_focus);
    }

    void set_placeholder_hint(const QString& hint) {
        m_placeholder = hint;
        viewport()->update();
    }

    void set_sync_view(int shared_top_line, int max_partner_lines, int active_line) {
        m_shared_top_line = std::max(0, shared_top_line);
        m_partner_lines = std::max(0, max_partner_lines);
        m_active_line = active_line;

        ensure_scroll_padding(std::max({ 1, blockCount(), m_partner_lines }));

        const int target_px = static_cast<int>(std::round(m_shared_top_line * kRowHeight));
        const int clamped_px = std::clamp(target_px, 0, verticalScrollBar()->maximum());
        if (verticalScrollBar()->value() != clamped_px) {
            const QSignalBlocker blk(verticalScrollBar());
            verticalScrollBar()->setValue(clamped_px);
        }
        viewport()->update();
    }

    void ensure_scroll_padding(int total_lines) {
        if (!document() || !document()->rootFrame()) return;
        const int extra_lines = std::max(0, total_lines - blockCount());
        // Add extra bottom margin matching partner pane's excess lines plus small horizontal-scrollbar cushion
        // so verticalScrollBar()->maximum() always accommodates shared_top_line * kRowHeight identically in both panes.
        const qreal desired_bottom = kDocMargin + static_cast<qreal>(extra_lines) * kRowHeight + 24.0;
        QTextFrameFormat ff = document()->rootFrame()->frameFormat();
        if (std::abs(ff.bottomMargin() - desired_bottom) > 0.5) {
            const bool prev_flag = m_applying_fmt;
            m_applying_fmt = true;
            const QSignalBlocker blk(this);
            ff.setTopMargin(kDocMargin);
            ff.setLeftMargin(kDocMargin);
            ff.setRightMargin(kDocMargin);
            ff.setBottomMargin(desired_bottom);
            document()->rootFrame()->setFrameFormat(ff);
            m_applying_fmt = prev_flag;
        }
    }

    void set_text_programmatic(const QString& text) {
        {
            const QSignalBlocker blk(this);
            m_applying_fmt = true;
            setPlainText(normalize_newlines(text));
            m_applying_fmt = false;
        }
        apply_uniform_line_heights(false);
        ensure_scroll_padding(std::max({ 1, blockCount(), m_partner_lines }));
        viewport()->update();
    }

    void ensure_line_exists_and_focus(int line_zero_based) {
        if (line_zero_based < 0) return;
        const int saved_vscroll = verticalScrollBar()->value();
        const int blocks = blockCount();
        if (line_zero_based >= blocks) {
            QTextCursor c = textCursor();
            c.movePosition(QTextCursor::End);
            c.beginEditBlock();
            const int need = line_zero_based - blocks + 1;
            c.insertText(QString(need, QLatin1Char('\n')));
            c.endEditBlock();
            apply_uniform_line_heights(true);
        }
        ensure_scroll_padding(std::max({ 1, blockCount(), m_partner_lines }));
        const QTextBlock blk = document()->findBlockByNumber(line_zero_based);
        if (blk.isValid()) {
            QTextCursor c(blk);
            setTextCursor(c);
        }
        {
            const QSignalBlocker sb(verticalScrollBar());
            verticalScrollBar()->setValue(std::clamp(saved_vscroll, 0, verticalScrollBar()->maximum()));
        }
        setFocus(Qt::MouseFocusReason);
    }

    void apply_uniform_line_heights(bool join_prev_undo) {
        if (m_applying_fmt) return;
        m_applying_fmt = true;

        bool any_needed = false;
        for (QTextBlock b = document()->begin(); b.isValid(); b = b.next()) {
            const QTextBlockFormat bf = b.blockFormat();
            if (bf.lineHeightType() != QTextBlockFormat::FixedHeight
                || std::abs(bf.lineHeight() - kRowHeight) > 0.1) {
                any_needed = true;
                break;
            }
        }

        if (any_needed) {
            QTextCursor c(document());
            if (join_prev_undo) c.joinPreviousEditBlock();
            else c.beginEditBlock();

            QTextBlockFormat fmt;
            fmt.setLineHeight(kRowHeight, QTextBlockFormat::FixedHeight);

            for (QTextBlock b = document()->begin(); b.isValid(); b = b.next()) {
                const QTextBlockFormat bf = b.blockFormat();
                if (bf.lineHeightType() != QTextBlockFormat::FixedHeight
                    || std::abs(bf.lineHeight() - kRowHeight) > 0.1) {
                    c.setPosition(b.position());
                    c.mergeBlockFormat(fmt);
                }
            }
            c.endEditBlock();
        }

        m_applying_fmt = false;
    }

protected:
    void insertFromMimeData(const QMimeData* source) override {
        if (!source || !source->hasText()) return;
        const QString plain = normalize_newlines(source->text());
        QTextCursor c = textCursor();
        c.beginEditBlock();
        c.insertText(plain, QTextCharFormat());
        c.endEditBlock();
        setTextCursor(c);
        apply_uniform_line_heights(true);
    }

    void paintEvent(QPaintEvent* event) override {
        const StudioTheme& t = theme_manager::instance().current();
        const QRect vr = viewport()->rect();

        {
            QPainter bg(viewport());
            bg.setRenderHint(QPainter::Antialiasing, false);
            bg.fillRect(event->rect(), t.bg_base);

            const int total_guide_lines = std::max({ 1, blockCount(), m_partner_lines });
            const int visible_rows = static_cast<int>(std::ceil(vr.height() / kRowHeight)) + 2;

            QColor dot_col = t.border_strong;
            dot_col.setAlpha(t.is_light ? 165 : 150);
            const QPen dot_pen(dot_col, 1.0, Qt::DotLine);

            // Exact top Y aligned with QTextEdit's pixel scroll position and FixedHeight blocks
            const qreal scroll_y = static_cast<qreal>(verticalScrollBar()->value());
            const int first_vis_line = std::max(0, static_cast<int>(std::floor((scroll_y - kDocMargin) / kRowHeight)));

            for (int i = 0; i < visible_rows; ++i) {
                const int line_idx = first_vis_line + i;
                if (line_idx >= total_guide_lines) break;

                const qreal y_top = kDocMargin + line_idx * kRowHeight - scroll_y;
                const qreal y_bot = y_top + kRowHeight;
                if (y_bot < 0.0) continue;
                if (y_top > vr.bottom()) break;

                if (line_idx == m_active_line) {
                    QColor sel_bg = t.accent_redraw;
                    sel_bg.setAlpha(t.is_light ? 20 : 28);
                    bg.fillRect(QRectF(0.0, y_top, vr.width(), kRowHeight), sel_bg);
                }

                bg.setPen(dot_pen);
                bg.drawLine(QPointF(0.0, y_bot - 0.5), QPointF(vr.width(), y_bot - 0.5));
            }

            // Muted placeholder hint when completely empty and row 0 is visible
            if (document()->isEmpty() && !m_placeholder.isEmpty() && scroll_y < kRowHeight) {
                QColor ph = t.text_muted;
                ph.setAlpha(130);
                bg.setPen(ph);
                bg.setFont(font());
                bg.drawText(QRectF(kDocMargin + 2.0, kDocMargin - scroll_y, std::max(10.0, vr.width() - 12.0), kRowHeight),
                            Qt::AlignLeft | Qt::AlignVCenter,
                            m_placeholder);
            }
        }

        QTextEdit::paintEvent(event);
    }

    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton) {
            const qreal doc_y = event->position().y() + static_cast<qreal>(verticalScrollBar()->value()) - kDocMargin;
            const int clicked_line = static_cast<int>(std::floor(doc_y / kRowHeight));
            const int max_lines = std::max({ 1, blockCount(), m_partner_lines });
            if (clicked_line >= blockCount() && clicked_line < max_lines) {
                ensure_line_exists_and_focus(clicked_line);
                event->accept();
                return;
            }
        }
        QTextEdit::mousePressEvent(event);
    }

    void wheelEvent(QWheelEvent* event) override {
        const QPoint deg = event->angleDelta();
        const bool horiz = (event->modifiers() & Qt::ShiftModifier) || (deg.x() != 0 && deg.y() == 0);
        if (!horiz && deg.y() != 0 && m_on_wheel) {
            const int step = (deg.y() > 0) ? -3 : 3;
            m_on_wheel(step);
            event->accept();
            return;
        }
        QTextEdit::wheelEvent(event);
    }

private:
    bool m_is_ocr = false;
    bool m_applying_fmt = false;
    int m_shared_top_line = 0;
    int m_partner_lines = 0;
    int m_active_line = -1;
    QString m_placeholder;
    WheelLinesFn m_on_wheel;
    LineFocusFn m_on_line_focus;
};

// ============================================================================
// translate_panel
// ============================================================================
translate_panel::translate_panel(scanlation_doc* doc, QWidget* parent)
    : QWidget(parent), m_doc(doc) {
    build_ui();

    if (m_doc) {
        connect(m_doc, &scanlation_doc::items_changed, this, &translate_panel::sync_from_doc_items);
        connect(m_doc, &scanlation_doc::selection_changed, this, [this](int) { sync_selection_from_doc(); });
    }
    connect(&theme_manager::instance(), &theme_manager::theme_changed, this, [this]() {
        apply_theme();
        if (m_gutter) m_gutter->update();
        if (m_ocr_edit) m_ocr_edit->viewport()->update();
        if (m_tr_edit) m_tr_edit->viewport()->update();
    });

    apply_theme();
    sync_from_doc_items();
}

void translate_panel::build_ui() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    const AppSettings s = config_mgr::instance().get_settings();

    // === 1. COMPACT FLAT TOP TOOLBAR ===
    auto* toolbar = new QWidget(this);
    toolbar->setObjectName("TranslateToolbar");
    auto* tb = new QVBoxLayout(toolbar);
    tb->setContentsMargins(14, 12, 14, 12);
    tb->setSpacing(8);

    // Row 1: Source Lang -> Target Lang
    auto* lang_row = new QHBoxLayout();
    lang_row->setSpacing(6);

    m_src_lang = new QComboBox(toolbar);
    m_src_lang->addItem("Auto",     "auto");
    m_src_lang->addItem("Japanese", "ja");
    m_src_lang->addItem("Korean",   "ko");
    m_src_lang->addItem("Chinese",  "zh");
    m_src_lang->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);

    auto* arrow = new QLabel(QString(QChar(0x2192)), toolbar);
    arrow->setObjectName("MutedArrow");
    arrow->setAlignment(Qt::AlignCenter);
    arrow->setFixedWidth(16);

    m_dst_lang = new QComboBox(toolbar);
    m_dst_lang->addItem("English",    "en");
    m_dst_lang->addItem("Arabic",     "ar");
    m_dst_lang->addItem("Spanish",    "es");
    m_dst_lang->addItem("French",     "fr");
    m_dst_lang->addItem("Portuguese", "pt");
    m_dst_lang->addItem("Indonesian", "id");
    m_dst_lang->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);

    const int src_i = m_src_lang->findData(s.trans_source_lang);
    if (src_i >= 0) m_src_lang->setCurrentIndex(src_i);
    const int dst_i = m_dst_lang->findData(s.trans_target_lang);
    if (dst_i >= 0) m_dst_lang->setCurrentIndex(dst_i);

    connect(m_src_lang, &QComboBox::currentIndexChanged, this, [this](int idx) {
        if (idx < 0) return;
        AppSettings st = config_mgr::instance().get_settings();
        st.trans_source_lang = m_src_lang->itemData(idx).toString();
        config_mgr::instance().update_settings(st);
    });
    connect(m_dst_lang, &QComboBox::currentIndexChanged, this, [this](int idx) {
        if (idx < 0) return;
        AppSettings st = config_mgr::instance().get_settings();
        st.trans_target_lang = m_dst_lang->itemData(idx).toString();
        config_mgr::instance().update_settings(st);
    });

    lang_row->addWidget(m_src_lang, 1);
    lang_row->addWidget(arrow);
    lang_row->addWidget(m_dst_lang, 1);
    tb->addLayout(lang_row);

    // Row 2: Translate (sends left OCR pane to API) | Copy (copies right Translation pane cleanly)
    auto* act_row = new QHBoxLayout();
    act_row->setSpacing(6);

    m_btn_translate = new QPushButton("  Translate", toolbar);
    m_btn_translate->setObjectName("PrimaryFlatBtn");
    m_btn_translate->setFixedHeight(32);
    m_btn_translate->setCursor(Qt::PointingHandCursor);
    m_btn_translate->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    m_btn_translate->setToolTip("Translate all lines in the left OCR clipboard via API");
    connect(m_btn_translate, &QPushButton::clicked, this, &translate_panel::translate_page_requested);

    m_btn_copy = new QPushButton(" Copy", toolbar);
    m_btn_copy->setObjectName("TactileBtn");
    m_btn_copy->setFixedHeight(32);
    m_btn_copy->setFixedWidth(74);
    m_btn_copy->setCursor(Qt::PointingHandCursor);
    m_btn_copy->setToolTip("Copy full translated chapter script (newline-separated, no numbers)");
    connect(m_btn_copy, &QPushButton::clicked, this, [this]() {
        const QString txt = translation_text();
        if (QClipboard* cb = QApplication::clipboard()) {
            cb->setText(txt);
        }
        emit copy_script_requested(txt);
    });

    act_row->addWidget(m_btn_translate, 1);
    act_row->addWidget(m_btn_copy);
    tb->addLayout(act_row);

    root->addWidget(toolbar);

    // === 2. QUIET SCRIPT HEADER ===
    auto* script_bar = new QWidget(this);
    script_bar->setObjectName("ScriptMetaBar");
    auto* sb = new QHBoxLayout(script_bar);
    sb->setContentsMargins(14, 7, 14, 7);
    sb->setSpacing(8);

    auto* title = new QLabel("CLIPBOARD", script_bar);
    title->setObjectName("SectionKicker");

    m_lbl_count = new QLabel("0 lines", script_bar);
    m_lbl_count->setObjectName("MonoCount");

    sb->addWidget(title);
    sb->addStretch(1);
    sb->addWidget(m_lbl_count);
    root->addWidget(script_bar);

    // === 3. COLUMN HEADERS (# | OCR | Translation) ===
    m_col_header = new QWidget(this);
    m_col_header->setObjectName("ClipboardColHeader");
    m_col_header->setFixedHeight(24);
    auto* hl = new QHBoxLayout(m_col_header);
    hl->setContentsMargins(0, 0, 0, 0);
    hl->setSpacing(0);

    auto* h_num = new QLabel("#", m_col_header);
    h_num->setObjectName("ColHdrNum");
    h_num->setFixedWidth(kGutterWidth);
    h_num->setAlignment(Qt::AlignCenter);

    auto* h_ocr = new QLabel("OCR", m_col_header);
    h_ocr->setObjectName("ColHdrPane");
    h_ocr->setToolTip("Source chapter text (one line per bubble)");

    auto* h_tr = new QLabel("Translation", m_col_header);
    h_tr->setObjectName("ColHdrPaneLast");
    h_tr->setToolTip("Translated chapter text (paste or edit continuously)");

    hl->addWidget(h_num);
    hl->addWidget(h_ocr, 1);
    hl->addWidget(h_tr, 1);
    root->addWidget(m_col_header);

    // === 4. CONTINUOUS TWO-SIDED SYNCHRONIZED CLIPBOARD ===
    auto* body = new QWidget(this);
    auto* bl = new QHBoxLayout(body);
    bl->setContentsMargins(0, 0, 0, 0);
    bl->setSpacing(0);

    m_gutter = new ClipboardLineGutter(body);

    m_splitter = new QSplitter(Qt::Horizontal, body);
    m_splitter->setObjectName("ClipboardSplitter");
    m_splitter->setHandleWidth(3);
    m_splitter->setChildrenCollapsible(false);

    m_ocr_edit = new ClipboardPaneEdit(true, m_splitter);
    m_ocr_edit->setObjectName("ClipboardOcrEdit");
    m_ocr_edit->set_placeholder_hint("OCR text...");

    m_tr_edit = new ClipboardPaneEdit(false, m_splitter);
    m_tr_edit->setObjectName("ClipboardTrEdit");
    m_tr_edit->set_placeholder_hint("Translate or paste...");

    m_splitter->addWidget(m_ocr_edit);
    m_splitter->addWidget(m_tr_edit);
    m_splitter->setStretchFactor(0, 1);
    m_splitter->setStretchFactor(1, 1);

    m_shared_vscroll = new QScrollBar(Qt::Vertical, body);
    m_shared_vscroll->setObjectName("ClipboardVScroll");
    m_shared_vscroll->setRange(0, 0);
    m_shared_vscroll->setSingleStep(1);

    bl->addWidget(m_gutter);
    bl->addWidget(m_splitter, 1);
    bl->addWidget(m_shared_vscroll);
    root->addWidget(body, 1);

    // Wheel & Scrollbar lockstep synchronization
    auto wheel_handler = [this](int delta_lines) {
        if (!m_shared_vscroll) return;
        const int next = std::clamp(m_shared_vscroll->value() + delta_lines,
                                    m_shared_vscroll->minimum(),
                                    m_shared_vscroll->maximum());
        m_shared_vscroll->setValue(next);
    };

    m_gutter->set_callbacks(
        [this](int line_idx) {
            on_line_focused(line_idx);
            if (m_tr_edit && line_idx < m_tr_edit->blockCount()) {
                QTextCursor c(m_tr_edit->document()->findBlockByNumber(line_idx));
                m_tr_edit->setTextCursor(c);
                m_tr_edit->setFocus(Qt::MouseFocusReason);
            }
            else if (m_ocr_edit && line_idx < m_ocr_edit->blockCount()) {
                QTextCursor c(m_ocr_edit->document()->findBlockByNumber(line_idx));
                m_ocr_edit->setTextCursor(c);
                m_ocr_edit->setFocus(Qt::MouseFocusReason);
            }
        },
        wheel_handler);

    m_ocr_edit->set_callbacks(wheel_handler, [this](int ln) { on_line_focused(ln); });
    m_tr_edit->set_callbacks(wheel_handler, [this](int ln) { on_line_focused(ln); });

    connect(m_shared_vscroll, &QScrollBar::valueChanged, this, [this](int val) {
        apply_shared_scroll(val);
    });

    // If keyboard navigation / selection scrolls either pane internally, mirror to shared scrollbar
    connect(m_ocr_edit->verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int val_px) {
        if (m_syncing_scroll || !m_shared_vscroll) return;
        const int line = static_cast<int>(std::round(static_cast<qreal>(val_px) / kRowHeight));
        m_shared_vscroll->setValue(std::clamp(line, m_shared_vscroll->minimum(), m_shared_vscroll->maximum()));
    });
    connect(m_tr_edit->verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int val_px) {
        if (m_syncing_scroll || !m_shared_vscroll) return;
        const int line = static_cast<int>(std::round(static_cast<qreal>(val_px) / kRowHeight));
        m_shared_vscroll->setValue(std::clamp(line, m_shared_vscroll->minimum(), m_shared_vscroll->maximum()));
    });

    // Live edit propagation
    connect(m_ocr_edit, &QTextEdit::textChanged, this, [this]() {
        if (m_programmatic) return;
        update_counts_and_scroll();
        emit ocr_clipboard_changed(ocr_lines());
    });

    connect(m_tr_edit, &QTextEdit::textChanged, this, [this]() {
        if (m_programmatic) return;
        update_counts_and_scroll();
        const QStringList lines = translation_lines();
        push_translations_to_active_doc(lines);
        emit translation_clipboard_changed(lines);
    });
}

void translate_panel::reload_settings() {
    const AppSettings s = config_mgr::instance().get_settings();
    {
        const QSignalBlocker b(m_src_lang);
        const int idx = m_src_lang->findData(s.trans_source_lang);
        if (idx >= 0) m_src_lang->setCurrentIndex(idx);
    }
    {
        const QSignalBlocker b(m_dst_lang);
        const int idx = m_dst_lang->findData(s.trans_target_lang);
        if (idx >= 0) m_dst_lang->setCurrentIndex(idx);
    }
}

QString translate_panel::ocr_text() const {
    return m_ocr_edit ? normalize_newlines(m_ocr_edit->toPlainText()) : QString();
}

QString translate_panel::translation_text() const {
    return m_tr_edit ? normalize_newlines(m_tr_edit->toPlainText()) : QString();
}

QStringList translate_panel::ocr_lines() const {
    return split_clipboard_lines(ocr_text());
}

QStringList translate_panel::translation_lines() const {
    return split_clipboard_lines(translation_text());
}

void translate_panel::set_ocr_text(const QString& text, bool emit_change) {
    if (!m_ocr_edit) return;
    const QString norm = normalize_newlines(text);
    if (ocr_text() == norm) return;

    m_programmatic = true;
    m_ocr_edit->set_text_programmatic(norm);
    m_programmatic = false;

    update_counts_and_scroll();
    if (emit_change) {
        emit ocr_clipboard_changed(ocr_lines());
    }
}

void translate_panel::set_translation_text(const QString& text, bool emit_change) {
    if (!m_tr_edit) return;
    const QString norm = normalize_newlines(text);
    if (translation_text() == norm) return;

    m_programmatic = true;
    m_tr_edit->set_text_programmatic(norm);
    m_programmatic = false;

    update_counts_and_scroll();
    const QStringList lines = translation_lines();
    push_translations_to_active_doc(lines);
    if (emit_change) {
        emit translation_clipboard_changed(lines);
    }
}

void translate_panel::set_ocr_lines(const QStringList& lines, bool emit_change) {
    QStringList cleaned;
    cleaned.reserve(lines.size());
    for (QString ln : lines) {
        ln = normalize_newlines(ln);
        ln.replace(QLatin1Char('\n'), QLatin1Char(' '));
        cleaned << ln;
    }
    set_ocr_text(cleaned.join(QLatin1Char('\n')), emit_change);
}

void translate_panel::set_translation_lines(const QStringList& lines, bool emit_change) {
    QStringList cleaned;
    cleaned.reserve(lines.size());
    for (QString ln : lines) {
        ln = normalize_newlines(ln);
        ln.replace(QLatin1Char('\n'), QLatin1Char(' '));
        cleaned << ln;
    }
    set_translation_text(cleaned.join(QLatin1Char('\n')), emit_change);
}

void translate_panel::append_ocr_lines(const QStringList& lines) {
    if (lines.isEmpty()) return;
    QStringList cur = ocr_lines();
    for (QString ln : lines) {
        ln = normalize_newlines(ln);
        ln.replace(QLatin1Char('\n'), QLatin1Char(' '));
        cur << ln;
    }
    set_ocr_text(cur.join(QLatin1Char('\n')), true);
}

void translate_panel::clear() {
    m_programmatic = true;
    m_active_line = -1;
    if (m_ocr_edit) {
        m_ocr_edit->set_text_programmatic(QString());
        if (m_ocr_edit->document()) m_ocr_edit->document()->clearUndoRedoStacks();
    }
    if (m_tr_edit) {
        m_tr_edit->set_text_programmatic(QString());
        if (m_tr_edit->document()) m_tr_edit->document()->clearUndoRedoStacks();
    }
    if (m_shared_vscroll) {
        const QSignalBlocker blk(m_shared_vscroll);
        m_shared_vscroll->setValue(0);
    }
    m_programmatic = false;
    update_counts_and_scroll();
}

void translate_panel::update_counts_and_scroll() {
    if (!m_ocr_edit || !m_tr_edit || !m_shared_vscroll) return;

    const QStringList o_lines = ocr_lines();
    const QStringList t_lines = translation_lines();
    const int oc = static_cast<int>(o_lines.size());
    const int tc = static_cast<int>(t_lines.size());

    if (m_lbl_count) {
        if (oc == 0 && tc == 0) {
            m_lbl_count->setText("0 lines");
        }
        else {
            m_lbl_count->setText(QString("%1 OCR %2 %3 TR").arg(oc).arg(QChar(0x00B7)).arg(tc));
        }
    }

    const int max_lines = std::max({ 1, oc, tc, m_ocr_edit->blockCount(), m_tr_edit->blockCount() });
    const int page_step = std::max(1, static_cast<int>(std::floor(m_ocr_edit->viewport()->height() / kRowHeight)));
    const int max_scroll = std::max(0, max_lines - page_step);

    {
        const QSignalBlocker blk(m_shared_vscroll);
        m_shared_vscroll->setRange(0, max_scroll);
        m_shared_vscroll->setPageStep(page_step);
        if (m_shared_vscroll->value() > max_scroll) {
            m_shared_vscroll->setValue(max_scroll);
        }
    }

    apply_shared_scroll(m_shared_vscroll->value());
}

void translate_panel::apply_shared_scroll(int top_line) {
    if (m_syncing_scroll || !m_ocr_edit || !m_tr_edit) return;
    m_syncing_scroll = true;

    const int max_lines = std::max({
        1,
        static_cast<int>(ocr_lines().size()),
        static_cast<int>(translation_lines().size()),
        m_ocr_edit->blockCount(),
        m_tr_edit->blockCount()
    });
    const int page_step = std::max(1, static_cast<int>(std::floor(m_ocr_edit->viewport()->height() / kRowHeight)));
    const int max_scroll = std::max(0, max_lines - page_step);

    const int clamped = std::clamp(top_line, 0, max_scroll);
    m_ocr_edit->set_sync_view(clamped, max_lines, m_active_line);
    m_tr_edit->set_sync_view(clamped, max_lines, m_active_line);
    if (m_gutter) {
        m_gutter->set_state(clamped, max_lines, m_active_line);
    }

    m_syncing_scroll = false;
}

void translate_panel::push_translations_to_active_doc(const QStringList& tr_lines) {
    if (!m_doc || m_syncing_doc) return;

    const QVector<BubbleItem> items = m_doc->items();
    QVector<BubbleItem> script_items;
    script_items.reserve(items.size());
    for (const BubbleItem& b : items) {
        if (b.region_class != RegionClass::Watermark) {
            script_items.push_back(b);
        }
    }
    if (script_items.isEmpty()) return;

    m_syncing_doc = true;
    const int n = std::min(static_cast<int>(script_items.size()), static_cast<int>(tr_lines.size()));
    for (int i = 0; i < n; ++i) {
        if (script_items[i].translated_text != tr_lines[i]) {
            BubbleItem upd = script_items[i];
            upd.translated_text = tr_lines[i];
            m_doc->update_item(upd);
        }
    }
    m_syncing_doc = false;
}

void translate_panel::sync_from_doc_items() {
    if (m_syncing_doc || !m_doc || !m_ocr_edit || !m_tr_edit) return;

    const QVector<BubbleItem> items = m_doc->items();
    QStringList doc_ocr;
    QStringList doc_tr;
    for (const BubbleItem& b : items) {
        if (b.region_class == RegionClass::Watermark) continue;
        QString o = normalize_newlines(b.ocr_text);
        o.replace(QLatin1Char('\n'), QLatin1Char(' '));
        QString tr = normalize_newlines(b.translated_text);
        tr.replace(QLatin1Char('\n'), QLatin1Char(' '));
        doc_ocr << o;
        doc_tr << tr;
    }

    // Never wipe or truncate an already-populated chapter clipboard when switching
    // to an empty page or a page with fewer bubbles.
    if (doc_ocr.isEmpty()) {
        update_counts_and_scroll();
        return;
    }

    const QStringList cur_ocr = ocr_lines();
    const QStringList cur_tr = translation_lines();

    bool any_doc_ocr = false;
    for (const QString& s : doc_ocr) {
        if (!s.trimmed().isEmpty()) { any_doc_ocr = true; break; }
    }
    bool any_doc_tr = false;
    for (const QString& s : doc_tr) {
        if (!s.trimmed().isEmpty()) { any_doc_tr = true; break; }
    }

    // Populate OCR only when clipboard is empty or holds at most this page's count
    if (any_doc_ocr && cur_ocr.size() <= doc_ocr.size()) {
        const QString next_ocr = doc_ocr.join(QLatin1Char('\n'));
        if (ocr_text() != next_ocr) {
            m_programmatic = true;
            m_ocr_edit->set_text_programmatic(next_ocr);
            m_programmatic = false;
        }
    }

    // Populate Translation only when clipboard has <= this page's count (never truncate chapter lines)
    if (any_doc_tr && cur_tr.size() <= doc_tr.size()) {
        const QString next_tr = doc_tr.join(QLatin1Char('\n'));
        if (translation_text() != next_tr) {
            m_programmatic = true;
            m_tr_edit->set_text_programmatic(next_tr);
            m_programmatic = false;
            emit translation_clipboard_changed(doc_tr);
        }
    }

    update_counts_and_scroll();
    sync_selection_from_doc();
}

void translate_panel::sync_selection_from_doc() {
    if (!m_doc || m_syncing_doc) return;
    const int sel_id = m_doc->selected_id();
    if (sel_id < 0) {
        if (m_active_line != -1) {
            m_active_line = -1;
            apply_shared_scroll(m_shared_vscroll ? m_shared_vscroll->value() : 0);
        }
        return;
    }

    int idx = 0;
    for (const BubbleItem& b : m_doc->items()) {
        if (b.region_class == RegionClass::Watermark) continue;
        if (b.id == sel_id) {
            m_active_line = idx;
            if (m_shared_vscroll) {
                const int page_rows = std::max(1, static_cast<int>(std::floor(m_ocr_edit->viewport()->height() / kRowHeight)));
                const int cur_top = m_shared_vscroll->value();
                if (idx < cur_top) {
                    m_shared_vscroll->setValue(idx);
                }
                else if (idx >= cur_top + page_rows) {
                    m_shared_vscroll->setValue(std::max(0, idx - page_rows + 1));
                }
                else {
                    apply_shared_scroll(cur_top);
                }
            }
            return;
        }
        ++idx;
    }
}

void translate_panel::on_line_focused(int line_zero_based) {
    if (line_zero_based == m_active_line) return;
    m_active_line = line_zero_based;
    apply_shared_scroll(m_shared_vscroll ? m_shared_vscroll->value() : 0);

    if (m_doc && !m_syncing_doc && line_zero_based >= 0) {
        int idx = 0;
        for (const BubbleItem& b : m_doc->items()) {
            if (b.region_class == RegionClass::Watermark) continue;
            if (idx == line_zero_based) {
                if (m_doc->selected_id() != b.id) {
                    m_syncing_doc = true;
                    m_doc->select_item(b.id, true);
                    m_syncing_doc = false;
                }
                break;
            }
            ++idx;
        }
    }
}

void translate_panel::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    update_counts_and_scroll();
}

void translate_panel::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    update_counts_and_scroll();
}

void translate_panel::apply_theme() {
    const StudioTheme& t = theme_manager::instance().current();
    const QColor primary_bottom = t.accent_redraw_alt.darker(118);

    setStyleSheet(QString(
        "QWidget#TranslateToolbar { background: %1; border-bottom: 1px solid %2; }"
        "QWidget#ScriptMetaBar { background: %3; border-bottom: 1px solid %2; }"
        "QWidget#ClipboardColHeader { background: %3; border-bottom: 1px solid %2; }"
        "QLabel#ColHdrNum { color: %4; font-size: 10px; font-weight: 700; border-right: 1px solid %2; background: transparent; }"
        "QLabel#ColHdrPane { color: %4; font-size: 10px; font-weight: 700; letter-spacing: 0.5px; padding-left: 7px; border-right: 1px solid %2; background: transparent; }"
        "QLabel#ColHdrPaneLast { color: %4; font-size: 10px; font-weight: 700; letter-spacing: 0.5px; padding-left: 7px; background: transparent; }"
        "QLabel#SectionKicker { color: %4; font-size: 10px; font-weight: 700; letter-spacing: 1.0px; background: transparent; }"
        "QLabel#MutedArrow { color: %4; font-size: 13px; font-weight: 600; background: transparent; }"
        "QLabel#MonoCount { color: %4; font-family: 'Cascadia Mono', Consolas, monospace; font-size: 10px; font-weight: 600; background: transparent; }"
        "QPushButton#PrimaryFlatBtn { background: %5; color: %6; border: 1px solid %7; border-bottom: 2px solid %8; border-radius: 6px; font-size: 12px; font-weight: 600; padding: 0 10px; }"
        "QPushButton#PrimaryFlatBtn:hover { background: %9; }"
        "QPushButton#PrimaryFlatBtn:pressed { background: %7; border-bottom: 1px solid %7; padding-top: 1px; }"
        "QPushButton#TactileBtn { background: %10; color: %11; border: 1px solid %2; border-bottom: 2px solid %12; border-radius: 6px; font-size: 11px; font-weight: 600; padding: 0 8px; }"
        "QPushButton#TactileBtn:hover { background: %13; border-color: %12; }"
        "QPushButton#TactileBtn:pressed { background: %14; border-bottom: 1px solid %2; padding-top: 1px; }"
        "QSplitter#ClipboardSplitter::handle { background: %2; }"
        "QTextEdit#ClipboardOcrEdit { background: transparent; color: %15; border: none; selection-background-color: %5; selection-color: %6; }"
        "QTextEdit#ClipboardTrEdit { background: transparent; color: %11; border: none; selection-background-color: %5; selection-color: %6; }")
        .arg(t.bg_base.name(),                    // %1
             t.border.name(),                     // %2
             t.bg_surface.name(),                 // %3
             t.text_muted.name(),                 // %4
             t.accent_redraw.name(),              // %5
             t.text_on_accent.name(),             // %6
             t.accent_redraw_alt.name(),          // %7
             primary_bottom.name(),               // %8
             t.accent_redraw.lighter(108).name(), // %9
             t.bg_elevated.name(),                // %10
             t.text_primary.name(),               // %11
             t.border_strong.name(),              // %12
             t.bg_hover.name(),                   // %13
             t.bg_pressed.name(),                 // %14
             t.text_secondary.name()));           // %15

    m_btn_translate->setIcon(ui_icons::icon("translate", t.text_on_accent, 13));
    m_btn_translate->setIconSize(QSize(13, 13));
    m_btn_copy->setIcon(ui_icons::icon("copy", t.text_secondary, 12));
    m_btn_copy->setIconSize(QSize(12, 12));
}
