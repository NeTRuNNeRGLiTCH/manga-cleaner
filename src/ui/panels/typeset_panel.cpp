#include "typeset_panel.h"
#include "src/ui/models/font_vault.h"
#include "src/ui/theme/icons.h"
#include "src/ui/theme/theme_manager.h"

#include <QApplication>
#include <QClipboard>
#include <QColorDialog>
#include <QEvent>
#include <QFontMetrics>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QKeyEvent>
#include <QKeySequence>
#include <QPainter>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QResizeEvent>
#include <QScrollArea>
#include <QShortcut>
#include <QSignalBlocker>
#include <QStyleFactory>
#include <QStyledItemDelegate>
#include <QTextCursor>
#include <QTextOption>
#include <QVBoxLayout>
#include <algorithm>
#include <functional>

namespace {

constexpr int kTypesetIndexColWidth = 32;
constexpr int kTypesetCellPadX = 7;
constexpr int kTypesetCellPadY = 5;
constexpr int kTypesetMinRowHeight = 30;
constexpr int kTypesetScriptListHeight = 176;

// Custom delegate mirroring translate_panel's dotted script rows (# | Translation).
// Intentionally omits Q_OBJECT so it compiles cleanly without extra MOC rules.
class TypesetScriptDelegate final : public QStyledItemDelegate {
public:
    using LiveEditFn = std::function<void(int row, int bubble_id, const QString& text)>;

    explicit TypesetScriptDelegate(LiveEditFn on_live_edit, QObject* parent = nullptr)
        : QStyledItemDelegate(parent), m_on_live_edit(std::move(on_live_edit)) {}

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        const StudioTheme& t = theme_manager::instance().current();
        const bool selected = (option.state & QStyle::State_Selected);
        const bool hovered  = (option.state & QStyle::State_MouseOver);
        const QRect r = option.rect;

        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, false);

        // Row background
        if (selected) {
            QColor sel_bg = t.accent_redraw;
            sel_bg.setAlpha(t.is_light ? 24 : 34);
            painter->fillRect(r, sel_bg);
        }
        else if (hovered) {
            QColor hov_bg = t.bg_hover;
            hov_bg.setAlpha(t.is_light ? 130 : 90);
            painter->fillRect(r, hov_bg);
        }
        else {
            painter->fillRect(r, t.bg_base);
        }

        // Crisp dotted horizontal divider at bottom of every row
        QColor dot_col = t.border_strong;
        dot_col.setAlpha(t.is_light ? 190 : 175);
        painter->setPen(QPen(dot_col, 1.0, Qt::DotLine));
        painter->drawLine(r.left(), r.bottom(), r.right(), r.bottom());

        // Subtle vertical column divider between # and Translation
        if (index.column() == 0) {
            QColor vcol = t.border;
            vcol.setAlpha(210);
            painter->setPen(QPen(vcol, 1.0, Qt::SolidLine));
            painter->drawLine(r.right(), r.top(), r.right(), r.bottom() - 1);
        }

        const QString text = index.data(Qt::DisplayRole).toString();

        if (index.column() == 0) {
            if (selected) {
                painter->fillRect(QRect(r.left(), r.top() + 3, 2, std::max(4, r.height() - 6)), t.accent_redraw);
            }
            QFont mf("Cascadia Mono");
            mf.setPixelSize(10);
            mf.setStyleHint(QFont::Monospace);
            mf.setWeight(selected ? QFont::DemiBold : QFont::Normal);
            painter->setFont(mf);
            painter->setPen(selected ? t.accent_redraw : t.text_muted);
            const QRect num_rect(r.left() + 3, r.top() + kTypesetCellPadY,
                                 std::max(10, r.width() - 6), std::max(10, r.height() - kTypesetCellPadY * 2));
            painter->drawText(num_rect, Qt::AlignRight | Qt::AlignTop, text);
        }
        else {
            QFont f = option.font;
            f.setPixelSize(12);
            painter->setFont(f);

            const QRect txt_rect = r.adjusted(kTypesetCellPadX, kTypesetCellPadY,
                                              -kTypesetCellPadX, -kTypesetCellPadY);
            if (text.trimmed().isEmpty()) {
                QColor ph = t.text_muted;
                ph.setAlpha(selected ? 185 : 130);
                painter->setPen(ph);
                painter->drawText(txt_rect, Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap, "Translate...");
            }
            else {
                painter->setPen(t.text_primary);
                painter->drawText(txt_rect, Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap, text);
            }
        }

        painter->restore();
    }

    QWidget* createEditor(QWidget* parent, const QStyleOptionViewItem&, const QModelIndex& index) const override {
        if (index.column() != 1) return nullptr;

        const StudioTheme& t = theme_manager::instance().current();
        auto* ed = new QPlainTextEdit(parent);
        ed->setFrameShape(QFrame::NoFrame);
        ed->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        ed->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        ed->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        ed->document()->setDocumentMargin(2);
        ed->setStyleSheet(QString(
            "QPlainTextEdit { background: %1; color: %2; border: 1px solid %3; border-radius: 2px; padding: 2px 4px; font-size: 12px; }")
            .arg(t.bg_elevated.name(), t.text_primary.name(), t.accent_redraw.name()));

        const int row = index.row();
        const int bubble_id = index.data(Qt::UserRole).toInt();
        ed->setProperty("axis_bubble_id", bubble_id);
        ed->setProperty("axis_populating", true);

        QObject::connect(ed, &QPlainTextEdit::textChanged, ed, [this, ed, row, bubble_id]() {
            if (ed->property("axis_populating").toBool()) return;
            if (m_on_live_edit) m_on_live_edit(row, bubble_id, ed->toPlainText());
        });

        ed->installEventFilter(const_cast<TypesetScriptDelegate*>(this));
        return ed;
    }

    void setEditorData(QWidget* editor, const QModelIndex& index) const override {
        if (auto* ed = qobject_cast<QPlainTextEdit*>(editor)) {
            ed->setProperty("axis_populating", true);
            const QString val = index.data(Qt::EditRole).toString();
            if (ed->toPlainText() != val) {
                ed->setPlainText(val);
                QTextCursor c = ed->textCursor();
                c.movePosition(QTextCursor::End);
                ed->setTextCursor(c);
            }
            ed->setProperty("axis_populating", false);
        }
    }

    void setModelData(QWidget* editor, QAbstractItemModel* model, const QModelIndex& index) const override {
        if (auto* ed = qobject_cast<QPlainTextEdit*>(editor)) {
            model->setData(index, ed->toPlainText(), Qt::EditRole);
        }
    }

    void updateEditorGeometry(QWidget* editor, const QStyleOptionViewItem& option, const QModelIndex&) const override {
        editor->setGeometry(option.rect.adjusted(1, 1, -1, -1));
    }

protected:
    bool eventFilter(QObject* obj, QEvent* event) override {
        if (auto* ed = qobject_cast<QPlainTextEdit*>(obj)) {
            if (event->type() == QEvent::KeyPress) {
                auto* ke = static_cast<QKeyEvent*>(event);
                const int key = ke->key();
                const auto mods = ke->modifiers();
                if ((key == Qt::Key_Return || key == Qt::Key_Enter) && !(mods & Qt::ShiftModifier)) {
                    emit commitData(ed);
                    emit closeEditor(ed, QAbstractItemDelegate::EditNextItem);
                    return true;
                }
                if (key == Qt::Key_Tab) {
                    emit commitData(ed);
                    emit closeEditor(ed, QAbstractItemDelegate::EditNextItem);
                    return true;
                }
                if (key == Qt::Key_Backtab) {
                    emit commitData(ed);
                    emit closeEditor(ed, QAbstractItemDelegate::EditPreviousItem);
                    return true;
                }
                if (key == Qt::Key_Escape) {
                    emit closeEditor(ed, QAbstractItemDelegate::RevertModelCache);
                    return true;
                }
            }
        }
        return QStyledItemDelegate::eventFilter(obj, event);
    }

private:
    LiveEditFn m_on_live_edit;
};

} // namespace

typeset_panel::typeset_panel(scanlation_doc* doc, QWidget* parent)
    : QWidget(parent), m_doc(doc) {
    build_ui();

    if (m_doc) {
        connect(m_doc, &scanlation_doc::items_changed, this, [this]() {
            if (!m_editing_inline && !m_populating) rebuild_script_table();
            if (!m_populating) refresh_selected_layer();
        });
        connect(m_doc, &scanlation_doc::selection_changed, this, [this](int) {
            refresh_selected_layer();
            if (!m_advancing_cursor) sync_script_selection_from_doc();
        });
    }
    connect(&font_vault::instance(), &font_vault::vault_changed, this, [this]() {
        refresh_vault_button();
        rebuild_class_combo();
        refresh_selected_layer();
    });
    connect(&theme_manager::instance(), &theme_manager::theme_changed, this, [this]() {
        apply_theme();
        if (m_script_table) m_script_table->viewport()->update();
    });

    refresh_vault_button();
    rebuild_class_combo();
    apply_theme();
    rebuild_script_table();
    refresh_selected_layer();
}

void typeset_panel::build_ui() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // === 1. TOP TRANSLATED SCRIPT LIST (MIRRORS TRANSLATION TAB RIGHT COLUMN) ===
    auto* script_bar = new QWidget(this);
    script_bar->setObjectName("ScriptMetaBar");
    auto* sb = new QHBoxLayout(script_bar);
    sb->setContentsMargins(14, 7, 14, 7);
    sb->setSpacing(8);

    auto* sk = new QLabel("TRANSLATED SCRIPT", script_bar);
    sk->setObjectName("SectionKicker");
    m_script_count = new QLabel("0 lines", script_bar);
    m_script_count->setObjectName("MonoMuted");
    sb->addWidget(sk);
    sb->addStretch(1);
    sb->addWidget(m_script_count);
    root->addWidget(script_bar);

    m_script_stack = new QStackedWidget(this);
    m_script_stack->setFixedHeight(kTypesetScriptListHeight);

    auto* empty_page = new QWidget(m_script_stack);
    auto* el = new QVBoxLayout(empty_page);
    el->setContentsMargins(16, 20, 16, 20);
    m_empty_script_lbl = new QLabel(
        "No translated script lines on this page.\nTranslate lines or add a text box to begin.",
        empty_page);
    m_empty_script_lbl->setObjectName("EmptyHint");
    m_empty_script_lbl->setWordWrap(true);
    m_empty_script_lbl->setAlignment(Qt::AlignCenter);
    el->addWidget(m_empty_script_lbl);

    m_script_table = new QTableWidget(0, 2, m_script_stack);
    m_script_table->setObjectName("TypesetScriptTable");
    if (QStyle* fusion = QStyleFactory::create("Fusion")) {
        fusion->setParent(m_script_table);
        m_script_table->setStyle(fusion);
    }
    m_script_table->setHorizontalHeaderLabels({ "#", "Translation" });
    m_script_table->setFrameShape(QFrame::NoFrame);
    m_script_table->setShowGrid(false);
    m_script_table->setWordWrap(true);
    m_script_table->setTextElideMode(Qt::ElideNone);
    m_script_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_script_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_script_table->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_script_table->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_script_table->setMouseTracking(true);
    m_script_table->setEditTriggers(
        QAbstractItemView::DoubleClicked |
        QAbstractItemView::EditKeyPressed);

    m_script_table->verticalHeader()->setVisible(false);
    m_script_table->verticalHeader()->setDefaultSectionSize(kTypesetMinRowHeight);

    QHeaderView* hh = m_script_table->horizontalHeader();
    hh->setFixedHeight(24);
    hh->setHighlightSections(false);
    hh->setSectionsMovable(false);
    hh->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    hh->setSectionResizeMode(0, QHeaderView::Fixed);
    hh->setSectionResizeMode(1, QHeaderView::Stretch);
    m_script_table->setColumnWidth(0, kTypesetIndexColWidth);
    connect(hh, &QHeaderView::sectionResized, this, [this](int, int, int) {
        update_all_script_row_heights();
    });

    auto* delegate = new TypesetScriptDelegate(
        [this](int row, int bubble_id, const QString& text) { commit_script_edit_live(row, bubble_id, text); },
        m_script_table);
    m_script_table->setItemDelegate(delegate);

    connect(m_script_table, &QTableWidget::cellClicked, this, [this](int row, int) {
        if (m_rebuilding_script) return;
        m_script_cursor_row = row;
        QTableWidgetItem* idx_item = m_script_table->item(row, 0);
        if (!idx_item) return;
        const int bid = idx_item->data(Qt::UserRole).toInt();
        m_script_cursor_id = bid;
        if (m_doc && m_external_script_lines.isEmpty() && bid >= 0) {
            m_doc->select_item(bid, true);
        }
    });

    connect(m_script_table, &QTableWidget::currentCellChanged, this, [this](int cur_row, int, int prev_row, int) {
        if (m_rebuilding_script || m_advancing_cursor || cur_row < 0 || cur_row == prev_row) return;
        m_script_cursor_row = cur_row;
        if (QTableWidgetItem* idx_item = m_script_table->item(cur_row, 0)) {
            const int bid = idx_item->data(Qt::UserRole).toInt();
            m_script_cursor_id = bid;
            if (m_doc && m_external_script_lines.isEmpty() && bid >= 0) {
                m_doc->select_item(bid, true);
            }
        }
    });

    connect(m_script_table, &QTableWidget::itemChanged, this, [this](QTableWidgetItem* item) {
        if (m_rebuilding_script || m_editing_inline || !item || item->column() != 1) return;
        const int bid = item->data(Qt::UserRole).toInt();
        commit_script_edit_live(item->row(), bid, item->text());
        update_script_row_height(item->row());
    });

    auto* copy_sc = new QShortcut(QKeySequence::Copy, m_script_table, nullptr, nullptr, Qt::WidgetShortcut);
    connect(copy_sc, &QShortcut::activated, this, [this]() {
        const int row = m_script_table->currentRow();
        if (row >= 0) {
            if (QTableWidgetItem* tr = m_script_table->item(row, 1)) {
                QApplication::clipboard()->setText(tr->text());
            }
        }
    });

    m_script_stack->addWidget(empty_page);
    m_script_stack->addWidget(m_script_table);
    root->addWidget(m_script_stack);

    // === 2. PASTE TO NEXT MASK BUTTON DIRECTLY UNDERNEATH SCRIPT LIST ===
    auto* paste_bar = new QWidget(this);
    paste_bar->setObjectName("PasteActionBar");
    auto* pl = new QVBoxLayout(paste_bar);
    pl->setContentsMargins(14, 10, 14, 12);
    pl->setSpacing(0);

    m_btn_paste_next = new QPushButton("  Paste to Next Mask", paste_bar);
    m_btn_paste_next->setObjectName("PrimaryFlatBtn");
    m_btn_paste_next->setFixedHeight(34);
    m_btn_paste_next->setCursor(Qt::PointingHandCursor);
    m_btn_paste_next->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    m_btn_paste_next->setToolTip("Paste active script line onto the next mask in manga RTL reading order");
    connect(m_btn_paste_next, &QPushButton::clicked, this, &typeset_panel::trigger_paste_to_next_mask);
    pl->addWidget(m_btn_paste_next);
    root->addWidget(paste_bar);

    auto* top_div = new QFrame(this);
    top_div->setObjectName("SectionHairline");
    top_div->setFixedHeight(1);
    root->addWidget(top_div);

    // === 3. LOWER SCROLLABLE INSPECTOR (ZERO CLIPPING AT 720p & 900p) ===
    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    auto* body = new QWidget(scroll);
    auto* lay = new QVBoxLayout(body);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(0);

    auto make_divider = [&]() {
        auto* line = new QFrame(body);
        line->setObjectName("SectionHairline");
        line->setFixedHeight(1);
        return line;
    };

    // Compact Auto-Typeset | Font Vault row
    auto* act_sec = new QWidget(body);
    auto* ac = new QHBoxLayout(act_sec);
    ac->setContentsMargins(14, 12, 14, 12);
    ac->setSpacing(8);

    m_btn_auto_typeset = new QPushButton("  Auto-Typeset", act_sec);
    m_btn_auto_typeset->setObjectName("TactileBtn");
    m_btn_auto_typeset->setFixedHeight(30);
    m_btn_auto_typeset->setCursor(Qt::PointingHandCursor);
    m_btn_auto_typeset->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    connect(m_btn_auto_typeset, &QPushButton::clicked, this, &typeset_panel::auto_typeset_page_requested);

    m_btn_font_vault = new QPushButton("  Font Vault", act_sec);
    m_btn_font_vault->setObjectName("TactileBtn");
    m_btn_font_vault->setFixedHeight(30);
    m_btn_font_vault->setCursor(Qt::PointingHandCursor);
    m_btn_font_vault->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    connect(m_btn_font_vault, &QPushButton::clicked, this, &typeset_panel::open_font_vault_requested);

    ac->addWidget(m_btn_auto_typeset, 1);
    ac->addWidget(m_btn_font_vault, 1);
    lay->addWidget(act_sec);
    lay->addWidget(make_divider());

    // === STYLE & FONT ===
    m_style_section = new QWidget(body);
    auto* tc = new QVBoxLayout(m_style_section);
    tc->setContentsMargins(14, 12, 14, 14);
    tc->setSpacing(8);

    auto* thdr = new QHBoxLayout();
    auto* tk = new QLabel("STYLE", m_style_section);
    tk->setObjectName("SectionKicker");
    m_active_badge = new QLabel("No selection", m_style_section);
    m_active_badge->setObjectName("MonoMuted");
    thdr->addWidget(tk);
    thdr->addStretch(1);
    thdr->addWidget(m_active_badge);
    tc->addLayout(thdr);

    // Style Preset: Normal | Narrator
    auto* style_row = new QHBoxLayout();
    style_row->setSpacing(8);
    auto* sl = new QLabel("Style", m_style_section);
    sl->setObjectName("RowLabel");
    sl->setFixedWidth(54);

    auto* style_track = new QFrame(m_style_section);
    style_track->setObjectName("SegmentedTrack");
    auto* st_lay = new QHBoxLayout(style_track);
    st_lay->setContentsMargins(3, 3, 3, 3);
    st_lay->setSpacing(2);

    m_style_group = new QButtonGroup(this);
    m_style_group->setExclusive(true);

    m_btn_normal = new QPushButton("Normal", style_track);
    m_btn_normal->setObjectName("SegmentedPillBtn");
    m_btn_normal->setCheckable(true);
    m_btn_normal->setChecked(true);
    m_btn_normal->setFixedHeight(24);
    m_btn_normal->setCursor(Qt::PointingHandCursor);
    m_btn_normal->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    m_style_group->addButton(m_btn_normal, 0);

    m_btn_narrator = new QPushButton("Narrator", style_track);
    m_btn_narrator->setObjectName("SegmentedPillBtn");
    m_btn_narrator->setCheckable(true);
    m_btn_narrator->setFixedHeight(24);
    m_btn_narrator->setCursor(Qt::PointingHandCursor);
    m_btn_narrator->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    m_style_group->addButton(m_btn_narrator, 1);

    st_lay->addWidget(m_btn_normal, 1);
    st_lay->addWidget(m_btn_narrator, 1);

    connect(m_style_group, &QButtonGroup::idClicked, this, [this](int id) {
        if (m_populating) return;
        apply_style_preset(id == 1);
    });

    style_row->addWidget(sl);
    style_row->addWidget(style_track, 1);
    tc->addLayout(style_row);

    // Bubble Class selector (uses classes & fonts configured in Font Vault)
    auto* class_row = new QHBoxLayout();
    class_row->setSpacing(8);
    auto* cl = new QLabel("Class", m_style_section);
    cl->setObjectName("RowLabel");
    cl->setFixedWidth(54);

    m_class_combo = new QComboBox(m_style_section);
    m_class_combo->setIconSize(QSize(10, 10));
    m_class_combo->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    connect(m_class_combo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (m_populating || idx < 0) return;
        const QString class_id = m_class_combo->itemData(idx, Qt::UserRole).toString();
        if (!class_id.isEmpty()) apply_class_selection(class_id);
    });

    class_row->addWidget(cl);
    class_row->addWidget(m_class_combo, 1);
    tc->addLayout(class_row);

    lay->addWidget(m_style_section);
    lay->addWidget(make_divider());

    // === LAYER EFFECTS ===
    m_fx_section = new QWidget(body);
    auto* fx = new QVBoxLayout(m_fx_section);
    fx->setContentsMargins(14, 12, 14, 16);
    fx->setSpacing(10);

    auto* k3 = new QLabel("LAYER EFFECTS", m_fx_section);
    k3->setObjectName("SectionKicker");
    fx->addWidget(k3);

    // 1. Text Fill (Solid | Gradient) + Primary Swatch
    auto* fill_row = new QHBoxLayout();
    fill_row->setSpacing(8);
    auto* fill_lbl = new QLabel("Fill", m_fx_section);
    fill_lbl->setObjectName("RowLabel");
    fill_lbl->setFixedWidth(54);

    auto* fill_track = new QFrame(m_fx_section);
    fill_track->setObjectName("SegmentedTrack");
    auto* ft_lay = new QHBoxLayout(fill_track);
    ft_lay->setContentsMargins(3, 3, 3, 3);
    ft_lay->setSpacing(2);

    m_fill_mode_group = new QButtonGroup(this);
    m_fill_mode_group->setExclusive(true);

    m_btn_fill_solid = new QPushButton("Solid", fill_track);
    m_btn_fill_solid->setObjectName("SegmentedPillBtn");
    m_btn_fill_solid->setCheckable(true);
    m_btn_fill_solid->setChecked(true);
    m_btn_fill_solid->setFixedHeight(24);
    m_btn_fill_solid->setCursor(Qt::PointingHandCursor);
    m_btn_fill_solid->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    m_fill_mode_group->addButton(m_btn_fill_solid, 0);

    m_btn_fill_gradient = new QPushButton("Gradient", fill_track);
    m_btn_fill_gradient->setObjectName("SegmentedPillBtn");
    m_btn_fill_gradient->setCheckable(true);
    m_btn_fill_gradient->setFixedHeight(24);
    m_btn_fill_gradient->setCursor(Qt::PointingHandCursor);
    m_btn_fill_gradient->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    m_fill_mode_group->addButton(m_btn_fill_gradient, 1);

    ft_lay->addWidget(m_btn_fill_solid, 1);
    ft_lay->addWidget(m_btn_fill_gradient, 1);

    m_swatch_text = new QPushButton(m_fx_section);
    m_swatch_text->setFixedSize(28, 24);
    m_swatch_text->setCursor(Qt::PointingHandCursor);
    connect(m_swatch_text, &QPushButton::clicked, this, [this]() {
        const QColor c = QColorDialog::getColor(m_col_text, window(), "Text Fill Color");
        if (c.isValid()) {
            m_col_text = c;
            style_swatch(m_swatch_text, c);
            push_editor_to_doc();
        }
    });

    connect(m_fill_mode_group, &QButtonGroup::idClicked, this, [this](int) {
        update_fx_subcontrols();
        if (!m_populating) push_editor_to_doc();
    });

    fill_row->addWidget(fill_lbl);
    fill_row->addWidget(fill_track, 1);
    fill_row->addWidget(m_swatch_text);
    fx->addLayout(fill_row);

    // Gradient End Color + Angle sub-box (shown only when Gradient active)
    m_grad_box = new QFrame(m_fx_section);
    m_grad_box->setObjectName("FxSubBox");
    auto* gb = new QHBoxLayout(m_grad_box);
    gb->setContentsMargins(10, 7, 10, 7);
    gb->setSpacing(8);

    auto* end_lbl = new QLabel("End", m_grad_box);
    end_lbl->setObjectName("FxSubLabel");

    m_swatch_grad = new QPushButton(m_grad_box);
    m_swatch_grad->setFixedSize(28, 22);
    m_swatch_grad->setCursor(Qt::PointingHandCursor);
    connect(m_swatch_grad, &QPushButton::clicked, this, [this]() {
        const QColor c = QColorDialog::getColor(m_col_grad, window(), "Gradient End Color");
        if (c.isValid()) {
            m_col_grad = c;
            style_swatch(m_swatch_grad, c);
            push_editor_to_doc();
        }
    });

    auto* ang_lbl = new QLabel("Angle", m_grad_box);
    ang_lbl->setObjectName("FxSubLabel");

    m_spin_grad_angle = new QSpinBox(m_grad_box);
    m_spin_grad_angle->setRange(0, 360);
    m_spin_grad_angle->setWrapping(true);
    m_spin_grad_angle->setSuffix("°");
    m_spin_grad_angle->setFixedWidth(74);
    connect(m_spin_grad_angle, qOverload<int>(&QSpinBox::valueChanged), this, [this](int) {
        if (!m_populating) push_editor_to_doc();
    });

    gb->addWidget(end_lbl);
    gb->addWidget(m_swatch_grad);
    gb->addStretch(1);
    gb->addWidget(ang_lbl);
    gb->addWidget(m_spin_grad_angle);
    m_grad_box->hide();
    fx->addWidget(m_grad_box);

    // 2. Stroke: Toggle + Size (0-24 px) + Color Swatch
    auto* stroke_row = new QHBoxLayout();
    stroke_row->setSpacing(8);

    m_tog_stroke = new toggle_switch(false, m_fx_section);
    auto* stroke_lbl = new QLabel("Stroke", m_fx_section);
    stroke_lbl->setObjectName("RowLabel");

    m_spin_stroke = new QSpinBox(m_fx_section);
    m_spin_stroke->setRange(0, 24);
    m_spin_stroke->setSuffix(" px");
    m_spin_stroke->setFixedWidth(74);

    m_swatch_stroke = new QPushButton(m_fx_section);
    m_swatch_stroke->setFixedSize(28, 24);
    m_swatch_stroke->setCursor(Qt::PointingHandCursor);

    connect(m_tog_stroke, &toggle_switch::toggled, this, [this](bool) {
        update_fx_subcontrols();
        if (!m_populating) push_editor_to_doc();
    });
    connect(m_spin_stroke, qOverload<int>(&QSpinBox::valueChanged), this, [this](int) {
        if (!m_populating) push_editor_to_doc();
    });
    connect(m_swatch_stroke, &QPushButton::clicked, this, [this]() {
        const QColor c = QColorDialog::getColor(m_col_stroke, window(), "Stroke Color");
        if (c.isValid()) {
            m_col_stroke = c;
            style_swatch(m_swatch_stroke, c);
            push_editor_to_doc();
        }
    });

    stroke_row->addWidget(m_tog_stroke);
    stroke_row->addWidget(stroke_lbl);
    stroke_row->addStretch(1);
    stroke_row->addWidget(m_spin_stroke);
    stroke_row->addWidget(m_swatch_stroke);
    fx->addLayout(stroke_row);

    // 3. Outer Glow: Toggle + Size (0-32 px) + Color Swatch
    auto* glow_row = new QHBoxLayout();
    glow_row->setSpacing(8);

    m_tog_glow = new toggle_switch(false, m_fx_section);
    auto* glow_lbl = new QLabel("Outer Glow", m_fx_section);
    glow_lbl->setObjectName("RowLabel");

    m_spin_glow = new QSpinBox(m_fx_section);
    m_spin_glow->setRange(0, 32);
    m_spin_glow->setSuffix(" px");
    m_spin_glow->setFixedWidth(74);

    m_swatch_glow = new QPushButton(m_fx_section);
    m_swatch_glow->setFixedSize(28, 24);
    m_swatch_glow->setCursor(Qt::PointingHandCursor);

    connect(m_tog_glow, &toggle_switch::toggled, this, [this](bool) {
        update_fx_subcontrols();
        if (!m_populating) push_editor_to_doc();
    });
    connect(m_spin_glow, qOverload<int>(&QSpinBox::valueChanged), this, [this](int) {
        if (!m_populating) push_editor_to_doc();
    });
    connect(m_swatch_glow, &QPushButton::clicked, this, [this]() {
        const QColor c = QColorDialog::getColor(m_col_glow, window(), "Outer Glow Color");
        if (c.isValid()) {
            m_col_glow = c;
            style_swatch(m_swatch_glow, c);
            push_editor_to_doc();
        }
    });

    glow_row->addWidget(m_tog_glow);
    glow_row->addWidget(glow_lbl);
    glow_row->addStretch(1);
    glow_row->addWidget(m_spin_glow);
    glow_row->addWidget(m_swatch_glow);
    fx->addLayout(glow_row);

    // 4. Drop Shadow: Toggle + Color Swatch + 2x2 numeric grid
    auto* sh_row = new QHBoxLayout();
    sh_row->setSpacing(8);

    m_tog_shadow = new toggle_switch(false, m_fx_section);
    auto* sh_lbl = new QLabel("Drop Shadow", m_fx_section);
    sh_lbl->setObjectName("RowLabel");

    m_swatch_shadow = new QPushButton(m_fx_section);
    m_swatch_shadow->setFixedSize(28, 24);
    m_swatch_shadow->setCursor(Qt::PointingHandCursor);

    connect(m_tog_shadow, &toggle_switch::toggled, this, [this](bool) {
        update_fx_subcontrols();
        if (!m_populating) push_editor_to_doc();
    });
    connect(m_swatch_shadow, &QPushButton::clicked, this, [this]() {
        const QColor c = QColorDialog::getColor(m_col_shadow, window(), "Drop Shadow Color");
        if (c.isValid()) {
            m_col_shadow = c;
            style_swatch(m_swatch_shadow, c);
            push_editor_to_doc();
        }
    });

    sh_row->addWidget(m_tog_shadow);
    sh_row->addWidget(sh_lbl);
    sh_row->addStretch(1);
    sh_row->addWidget(m_swatch_shadow);
    fx->addLayout(sh_row);

    m_shadow_box = new QFrame(m_fx_section);
    m_shadow_box->setObjectName("FxSubBox");
    auto* sg = new QGridLayout(m_shadow_box);
    sg->setContentsMargins(10, 8, 10, 8);
    sg->setHorizontalSpacing(10);
    sg->setVerticalSpacing(6);

    auto make_num_cell = [&](int r, int c, const QString& label, int min_v, int max_v,
                             const QString& suffix, bool wrap, QSpinBox*& out_spin) {
        auto* cell = new QHBoxLayout();
        cell->setContentsMargins(0, 0, 0, 0);
        cell->setSpacing(6);
        auto* l = new QLabel(label, m_shadow_box);
        l->setObjectName("FxSubLabel");
        out_spin = new QSpinBox(m_shadow_box);
        out_spin->setRange(min_v, max_v);
        out_spin->setSuffix(suffix);
        out_spin->setWrapping(wrap);
        out_spin->setFixedWidth(72);
        connect(out_spin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int) {
            if (!m_populating) push_editor_to_doc();
        });
        cell->addWidget(l, 1);
        cell->addWidget(out_spin);
        sg->addLayout(cell, r, c);
    };

    make_num_cell(0, 0, "Opacity",  0, 100, "%",   false, m_spin_shadow_opacity);
    make_num_cell(0, 1, "Distance", 0, 40,  " px", false, m_spin_shadow_distance);
    make_num_cell(1, 0, "Angle",    0, 360, "°",   true,  m_spin_shadow_angle);
    make_num_cell(1, 1, "Blur",     0, 32,  " px", false, m_spin_shadow_blur);

    m_shadow_box->hide();
    fx->addWidget(m_shadow_box);

    lay->addWidget(m_fx_section);
    lay->addStretch(1);

    scroll->setWidget(body);
    root->addWidget(scroll, 1);
}

void typeset_panel::refresh_vault_button() {
    const FontLanguageProfile* active = font_vault::instance().active_language();
    m_btn_font_vault->setText("  Font Vault");
    if (active) {
        m_btn_font_vault->setToolTip(QString("Open Font Vault (%1)").arg(active->name));
    }
    else {
        m_btn_font_vault->setToolTip("Open Font Vault");
    }
}

void typeset_panel::rebuild_class_combo() {
    if (!m_class_combo) return;
    const QSignalBlocker blk(m_class_combo);
    const QString prev_id = m_class_combo->currentData(Qt::UserRole).toString().isEmpty()
        ? m_active_class_id
        : m_class_combo->currentData(Qt::UserRole).toString();

    m_class_combo->clear();
    const QVector<BubbleStyleClass>& classes = font_vault::instance().classes();
    int restore_idx = 0;

    for (int i = 0; i < classes.size(); ++i) {
        const BubbleStyleClass& cls = classes[i];
        QPixmap dot(10, 10);
        dot.fill(Qt::transparent);
        {
            QPainter p(&dot);
            p.setRenderHint(QPainter::Antialiasing, true);
            p.setPen(Qt::NoPen);
            p.setBrush(cls.badge_color);
            p.drawEllipse(1, 1, 8, 8);
        }
        m_class_combo->addItem(QIcon(dot), cls.name, cls.id);
        const QString font_hint = cls.fonts.isEmpty() ? QString("Default font") : cls.fonts.first();
        m_class_combo->setItemData(i, QString("%1 — Font: %2").arg(cls.name, font_hint), Qt::ToolTipRole);
        if (cls.id == prev_id) restore_idx = i;
    }

    if (m_class_combo->count() > 0) {
        m_class_combo->setCurrentIndex(restore_idx);
        m_active_class_id = m_class_combo->itemData(restore_idx, Qt::UserRole).toString();
        m_class_combo->setToolTip(m_class_combo->itemData(restore_idx, Qt::ToolTipRole).toString());
    }
}

void typeset_panel::apply_class_selection(const QString& class_id) {
    m_active_class_id = class_id;
    const int idx = m_class_combo ? m_class_combo->findData(class_id, Qt::UserRole) : -1;
    if (idx >= 0) {
        m_class_combo->setToolTip(m_class_combo->itemData(idx, Qt::ToolTipRole).toString());
    }

    const BubbleStyleClass* cls = font_vault::instance().find(class_id);
    const bool is_narr = (class_id == "narration" || class_id == "monologue"
                          || (cls && cls->default_shape == TextShapeMode::Rectangle));
    m_narrator_preset = is_narr;

    m_populating = true;
    m_btn_normal->setChecked(!is_narr);
    m_btn_narrator->setChecked(is_narr);

    if (m_doc) {
        if (const BubbleItem* cur = m_doc->find(m_doc->selected_id())) {
            if (cur->region_class != RegionClass::Watermark) {
                BubbleItem upd = *cur;
                upd.bubble_type_id = class_id;
                if (cls) {
                    upd.style.font_family = cls->fonts.isEmpty()
                        ? font_vault::instance().primary_font_for(class_id)
                        : cls->fonts.first();
                    upd.style.uppercase = cls->uppercase;
                    upd.style.bold = cls->bold;
                    upd.style.italic = cls->italic;
                    upd.style.shape_mode = cls->default_shape;
                }
                else {
                    upd.style.font_family = font_vault::instance().primary_font_for(class_id);
                }
                m_doc->update_item(upd);
            }
        }
    }
    m_populating = false;
}

void typeset_panel::set_external_script_lines(const QStringList& lines) {
    if (m_editing_inline) return;
    if (m_external_script_lines == lines) return;
    m_external_script_lines = lines;
    rebuild_script_table();
}

void typeset_panel::clear() {
    m_external_script_lines.clear();
    m_script_cursor_id = -1;
    m_script_cursor_row = 0;
    m_script_row_for_id.clear();
    rebuild_script_table();
    refresh_selected_layer();
}

void typeset_panel::rebuild_script_table() {
    if (m_editing_inline || !m_script_table) return;

    const QVector<BubbleItem> items = m_doc ? m_doc->items() : QVector<BubbleItem>();
    QVector<const BubbleItem*> script_items;
    script_items.reserve(items.size());
    for (const BubbleItem& b : items) {
        if (b.region_class != RegionClass::Watermark) {
            script_items.push_back(&b);
        }
    }

    const bool use_external = !m_external_script_lines.isEmpty();
    const int n = use_external
        ? static_cast<int>(m_external_script_lines.size())
        : static_cast<int>(script_items.size());
    m_script_count->setText(QString("%1 line%2").arg(n).arg(n == 1 ? "" : "s"));

    if (n == 0) {
        m_rebuilding_script = true;
        m_script_table->setRowCount(0);
        m_script_row_for_id.clear();
        m_script_cursor_id = -1;
        m_script_cursor_row = 0;
        m_rebuilding_script = false;
        m_script_stack->setCurrentIndex(0);
        return;
    }

    m_script_stack->setCurrentIndex(1);

    m_rebuilding_script = true;
    const QSignalBlocker blk(m_script_table);
    m_script_table->setUpdatesEnabled(false);

    m_script_table->setRowCount(n);
    m_script_row_for_id.clear();
    m_script_row_for_id.reserve(n);

    for (int r = 0; r < n; ++r) {
        const BubbleItem* b = (r < script_items.size()) ? script_items[r] : nullptr;
        const int bid = b ? b->id : -1;
        if (bid >= 0) m_script_row_for_id.insert(bid, r);

        const int display_num = use_external ? (r + 1) : (b ? b->order_index : (r + 1));
        const QString display_tr = use_external ? m_external_script_lines[r] : (b ? b->translated_text : QString());

        // Col 0: #1, #2, #3...
        auto* c0 = m_script_table->item(r, 0);
        if (!c0) {
            c0 = new QTableWidgetItem();
            c0->setFlags(Qt::ItemIsSelectable | Qt::ItemIsEnabled);
            m_script_table->setItem(r, 0, c0);
        }
        c0->setText(QString("#%1").arg(display_num));
        c0->setData(Qt::UserRole, bid);

        // Col 1: Translation (directly editable & clickable)
        auto* c1 = m_script_table->item(r, 1);
        if (!c1) {
            c1 = new QTableWidgetItem();
            c1->setFlags(Qt::ItemIsSelectable | Qt::ItemIsEnabled | Qt::ItemIsEditable);
            m_script_table->setItem(r, 1, c1);
        }
        c1->setText(display_tr);
        c1->setData(Qt::UserRole, bid);

        update_script_row_height(r);
    }

    m_script_table->setUpdatesEnabled(true);
    m_rebuilding_script = false;

    if (use_external) {
        m_script_cursor_row = std::clamp(m_script_cursor_row, 0, n - 1);
        const QSignalBlocker blk2(m_script_table);
        m_script_table->selectRow(m_script_cursor_row);
        if (QTableWidgetItem* anchor = m_script_table->item(m_script_cursor_row, 0)) {
            m_script_cursor_id = anchor->data(Qt::UserRole).toInt();
        }
    }
    else if (m_script_cursor_id >= 0 && m_script_row_for_id.contains(m_script_cursor_id)) {
        const int row = m_script_row_for_id.value(m_script_cursor_id);
        m_script_cursor_row = row;
        const QSignalBlocker blk2(m_script_table);
        m_script_table->selectRow(row);
    }
    else {
        sync_script_selection_from_doc();
    }
}

void typeset_panel::sync_script_selection_from_doc() {
    if (!m_doc || !m_script_table || m_rebuilding_script) return;
    // When displaying the continuous chapter clipboard script, keep the user's
    // script paste cursor independent from per-page canvas bubble selection.
    if (!m_external_script_lines.isEmpty()) return;

    const int sel_id = m_doc->selected_id();
    const auto it = m_script_row_for_id.constFind(sel_id);

    const QSignalBlocker blk(m_script_table);
    if (it == m_script_row_for_id.constEnd()) {
        if (m_script_table->rowCount() > 0 && !m_script_row_for_id.contains(m_script_cursor_id)) {
            m_script_table->selectRow(0);
            m_script_cursor_row = 0;
            if (QTableWidgetItem* first = m_script_table->item(0, 0)) {
                m_script_cursor_id = first->data(Qt::UserRole).toInt();
            }
        }
        return;
    }

    const int row = it.value();
    m_script_cursor_id = sel_id;
    m_script_cursor_row = row;
    if (m_script_table->currentRow() != row) {
        m_script_table->selectRow(row);
        if (QTableWidgetItem* anchor = m_script_table->item(row, 0)) {
            m_script_table->scrollToItem(anchor, QAbstractItemView::EnsureVisible);
        }
    }
    m_script_table->viewport()->update();
}

void typeset_panel::advance_script_cursor(int from_bubble_id, int skip_bubble_id) {
    if (!m_script_table || m_script_table->rowCount() <= 0) return;

    const int rows = m_script_table->rowCount();
    if (!m_external_script_lines.isEmpty()) {
        const int base_row = (m_script_cursor_row >= 0 && m_script_cursor_row < rows)
            ? m_script_cursor_row
            : std::max(0, m_script_table->currentRow());
        int next_row = std::min(rows - 1, base_row + 1);
        // If next_row is a blank separator line, skip forward to the next non-empty line if one exists
        if (next_row < rows && m_external_script_lines.value(next_row).trimmed().isEmpty()) {
            for (int r = next_row + 1; r < rows; ++r) {
                if (!m_external_script_lines.value(r).trimmed().isEmpty()) {
                    next_row = r;
                    break;
                }
            }
        }
        m_advancing_cursor = true;
        {
            const QSignalBlocker blk(m_script_table);
            m_script_cursor_row = next_row;
            m_script_table->selectRow(next_row);
            if (QTableWidgetItem* anchor = m_script_table->item(next_row, 0)) {
                m_script_cursor_id = anchor->data(Qt::UserRole).toInt();
                m_script_table->scrollToItem(anchor, QAbstractItemView::EnsureVisible);
            }
        }
        m_script_table->viewport()->update();
        m_advancing_cursor = false;
        return;
    }

    int start_row = m_script_table->currentRow();
    if (from_bubble_id >= 0) {
        const auto it = m_script_row_for_id.constFind(from_bubble_id);
        if (it != m_script_row_for_id.constEnd()) {
            start_row = it.value();
        }
    }

    int next_row = -1;
    for (int r = std::max(0, start_row + 1); r < rows; ++r) {
        QTableWidgetItem* idx_item = m_script_table->item(r, 0);
        if (!idx_item) continue;
        const int bid = idx_item->data(Qt::UserRole).toInt();
        if (bid == skip_bubble_id) continue;
        next_row = r;
        break;
    }

    if (next_row < 0) {
        for (int r = rows - 1; r >= 0; --r) {
            QTableWidgetItem* idx_item = m_script_table->item(r, 0);
            if (idx_item && idx_item->data(Qt::UserRole).toInt() != skip_bubble_id) {
                next_row = r;
                break;
            }
        }
    }
    if (next_row < 0) return;

    m_advancing_cursor = true;
    {
        const QSignalBlocker blk(m_script_table);
        m_script_cursor_row = next_row;
        m_script_table->selectRow(next_row);
        if (QTableWidgetItem* anchor = m_script_table->item(next_row, 0)) {
            m_script_cursor_id = anchor->data(Qt::UserRole).toInt();
            m_script_table->scrollToItem(anchor, QAbstractItemView::EnsureVisible);
        }
    }
    m_script_table->viewport()->update();
    m_advancing_cursor = false;
}

void typeset_panel::commit_script_edit_live(int row, int bubble_id, const QString& text) {
    struct InlineGuard {
        bool& flag;
        explicit InlineGuard(bool& f) : flag(f) { flag = true; }
        ~InlineGuard() { flag = false; }
    } guard(m_editing_inline);

    if (!m_external_script_lines.isEmpty() && row >= 0 && row < m_external_script_lines.size()) {
        if (m_external_script_lines[row] != text) {
            m_external_script_lines[row] = text;
        }
    }

    if (m_doc && bubble_id >= 0) {
        if (const BubbleItem* cur = m_doc->find(bubble_id)) {
            if (cur->translated_text != text) {
                BubbleItem upd = *cur;
                upd.translated_text = text;
                m_doc->update_item(upd);
            }
        }
    }

    if (row >= 0 && row < m_script_table->rowCount()) {
        update_script_row_height(row, &text);
    }

    // Keep m_editing_inline == true while emitting script_line_edited so synchronous
    // translate_panel -> m_doc updates NEVER trigger a re-entrant rebuild_script_table()!
    if (row >= 0) {
        emit script_line_edited(row, text);
    }
}

void typeset_panel::update_script_row_height(int row, const QString* override_text) {
    if (!m_script_table || row < 0 || row >= m_script_table->rowCount()) return;

    QFont f = m_script_table->font();
    f.setPixelSize(12);
    const QFontMetrics fm(f);

    const int avail_w = std::max(120, m_script_table->viewport()->width() - kTypesetIndexColWidth);
    const int col1_w = std::max(100, m_script_table->columnWidth(1) > 20 ? m_script_table->columnWidth(1) : avail_w);

    const QString tr_txt = override_text
        ? *override_text
        : (m_script_table->item(row, 1) ? m_script_table->item(row, 1)->text() : QString());

    const int content_h = tr_txt.trimmed().isEmpty()
        ? fm.height()
        : fm.boundingRect(QRect(0, 0, std::max(40, col1_w - kTypesetCellPadX * 2), 10000),
                          Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap, tr_txt).height();

    const int target_h = std::max(kTypesetMinRowHeight, content_h + kTypesetCellPadY * 2 + 2);
    if (m_script_table->rowHeight(row) != target_h) {
        m_script_table->setRowHeight(row, target_h);
    }
}

void typeset_panel::update_all_script_row_heights() {
    if (!m_script_table) return;
    const int rows = m_script_table->rowCount();
    for (int r = 0; r < rows; ++r) {
        update_script_row_height(r);
    }
}

void typeset_panel::trigger_paste_to_next_mask() {
    if (!m_script_table || m_script_table->rowCount() == 0) {
        emit paste_to_next_mask_requested(QString(), -1);
        return;
    }

    int row = -1;
    if (!m_external_script_lines.isEmpty()) {
        row = (m_script_cursor_row >= 0 && m_script_cursor_row < m_script_table->rowCount())
            ? m_script_cursor_row
            : m_script_table->currentRow();
    }
    else if (m_script_cursor_id >= 0) {
        const auto it = m_script_row_for_id.constFind(m_script_cursor_id);
        if (it != m_script_row_for_id.constEnd()) row = it.value();
    }
    if (row < 0) row = m_script_table->currentRow();
    if (row < 0 || row >= m_script_table->rowCount()) row = 0;

    m_script_cursor_row = row;

    int bid = -1;
    if (QTableWidgetItem* idx_item = m_script_table->item(row, 0)) {
        bid = idx_item->data(Qt::UserRole).toInt();
    }
    QString text;
    if (QTableWidgetItem* tr_item = m_script_table->item(row, 1)) {
        text = tr_item->text().trimmed();
    }
    if (text.isEmpty() && m_doc && bid >= 0) {
        if (const BubbleItem* b = m_doc->find(bid)) {
            text = b->display_text().trimmed();
        }
    }

    emit paste_to_next_mask_requested(text, bid);
}

void typeset_panel::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    if (m_script_table && m_script_table->viewport()->width() != m_last_table_width) {
        m_last_table_width = m_script_table->viewport()->width();
        update_all_script_row_heights();
    }
}

void typeset_panel::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    if (m_script_table) {
        m_last_table_width = m_script_table->viewport()->width();
        update_all_script_row_heights();
    }
}

void typeset_panel::style_swatch(QPushButton* btn, const QColor& col) {
    const StudioTheme& t = theme_manager::instance().current();
    const QColor muted(
        (col.red() + t.bg_base.red() * 2) / 3,
        (col.green() + t.bg_base.green() * 2) / 3,
        (col.blue() + t.bg_base.blue() * 2) / 3);
    btn->setToolTip(col.name().toUpper());
    btn->setStyleSheet(QString(
        "QPushButton { background: %1; border: 1px solid %2; border-radius: 5px; }"
        "QPushButton:hover { border-color: %3; }"
        "QPushButton:disabled { background: %4; border-color: %5; }")
        .arg(col.name(), t.border_strong.name(), t.accent_redraw.name(),
             muted.name(), t.border.name()));
}

void typeset_panel::update_fx_subcontrols() {
    const bool grad_on   = m_btn_fill_gradient->isChecked();
    const bool stroke_on = m_tog_stroke->is_checked();
    const bool glow_on   = m_tog_glow->is_checked();
    const bool shadow_on = m_tog_shadow->is_checked();

    m_grad_box->setVisible(grad_on);
    m_spin_stroke->setEnabled(stroke_on);
    m_swatch_stroke->setEnabled(stroke_on);
    m_spin_glow->setEnabled(glow_on);
    m_swatch_glow->setEnabled(glow_on);
    m_swatch_shadow->setEnabled(shadow_on);
    m_shadow_box->setVisible(shadow_on);
}

void typeset_panel::apply_style_preset(bool narrator) {
    m_narrator_preset = narrator;
    const QString target_id = narrator ? QString("narration") : QString("speech");
    m_active_class_id = target_id;

    m_populating = true;
    if (m_class_combo) {
        const int idx = m_class_combo->findData(target_id, Qt::UserRole);
        if (idx >= 0) {
            const QSignalBlocker blk(m_class_combo);
            m_class_combo->setCurrentIndex(idx);
            m_class_combo->setToolTip(m_class_combo->itemData(idx, Qt::ToolTipRole).toString());
        }
    }

    if (m_doc) {
        if (const BubbleItem* cur = m_doc->find(m_doc->selected_id())) {
            if (cur->region_class != RegionClass::Watermark) {
                BubbleItem upd = *cur;
                upd.bubble_type_id = target_id;
                upd.style.shape_mode = narrator ? TextShapeMode::Rectangle : TextShapeMode::Diamond;

                if (const BubbleStyleClass* cls = font_vault::instance().find(target_id)) {
                    if (!cls->fonts.isEmpty()) upd.style.font_family = cls->fonts.first();
                    upd.style.uppercase = cls->uppercase;
                    upd.style.bold = cls->bold;
                    upd.style.italic = cls->italic;
                }
                m_doc->update_item(upd);
            }
        }
    }
    m_populating = false;
}

void typeset_panel::refresh_selected_layer() {
    const BubbleItem* b = m_doc ? m_doc->find(m_doc->selected_id()) : nullptr;
    const bool editable = (b != nullptr && b->region_class != RegionClass::Watermark);
    m_fx_section->setEnabled(editable);

    if (!editable) {
        m_active_badge->setText("No selection");
        return;
    }

    m_populating = true;
    m_active_badge->setText(QString("#%1").arg(b->order_index));

    const bool is_narrator = (b->bubble_type_id == "narration"
                              || b->bubble_type_id == "monologue"
                              || b->style.shape_mode == TextShapeMode::Rectangle);
    m_narrator_preset = is_narrator;
    m_btn_normal->setChecked(!is_narrator);
    m_btn_narrator->setChecked(is_narrator);

    if (m_class_combo) {
        const QSignalBlocker blk(m_class_combo);
        int idx = m_class_combo->findData(b->bubble_type_id, Qt::UserRole);
        if (idx < 0 && m_class_combo->count() > 0) idx = 0;
        if (idx >= 0) {
            m_class_combo->setCurrentIndex(idx);
            m_active_class_id = m_class_combo->itemData(idx, Qt::UserRole).toString();
            m_class_combo->setToolTip(m_class_combo->itemData(idx, Qt::ToolTipRole).toString());
        }
    }

    // Text Fill
    m_btn_fill_solid->setChecked(!b->style.gradient_enabled);
    m_btn_fill_gradient->setChecked(b->style.gradient_enabled);
    m_col_text = b->style.text_color;
    style_swatch(m_swatch_text, m_col_text);
    m_col_grad = b->style.gradient_color;
    style_swatch(m_swatch_grad, m_col_grad);
    m_spin_grad_angle->setValue(b->style.gradient_angle);

    // Stroke
    m_tog_stroke->set_checked(b->style.stroke_enabled, false);
    m_col_stroke = b->style.stroke_color;
    style_swatch(m_swatch_stroke, m_col_stroke);
    m_spin_stroke->setValue(b->style.stroke_width);

    // Outer Glow
    m_tog_glow->set_checked(b->style.glow_enabled, false);
    m_col_glow = b->style.glow_color;
    style_swatch(m_swatch_glow, m_col_glow);
    m_spin_glow->setValue(b->style.glow_size);

    // Drop Shadow
    m_tog_shadow->set_checked(b->style.shadow_enabled, false);
    m_col_shadow = b->style.shadow_color;
    style_swatch(m_swatch_shadow, m_col_shadow);
    m_spin_shadow_opacity->setValue(b->style.shadow_opacity);
    m_spin_shadow_distance->setValue(b->style.shadow_distance);
    m_spin_shadow_angle->setValue(b->style.shadow_angle);
    m_spin_shadow_blur->setValue(b->style.shadow_blur);

    update_fx_subcontrols();
    m_populating = false;
}

void typeset_panel::push_editor_to_doc() {
    if (m_populating || !m_doc) return;
    const BubbleItem* cur = m_doc->find(m_doc->selected_id());
    if (!cur || cur->region_class == RegionClass::Watermark) return;

    BubbleItem upd = *cur;
    upd.style.text_color = m_col_text;
    upd.style.gradient_enabled = m_btn_fill_gradient->isChecked();
    upd.style.gradient_color = m_col_grad;
    upd.style.gradient_angle = m_spin_grad_angle->value();

    upd.style.stroke_enabled = m_tog_stroke->is_checked();
    upd.style.stroke_color = m_col_stroke;
    upd.style.stroke_width = m_spin_stroke->value();

    upd.style.glow_enabled = m_tog_glow->is_checked();
    upd.style.glow_color = m_col_glow;
    upd.style.glow_size = m_spin_glow->value();

    upd.style.shadow_enabled = m_tog_shadow->is_checked();
    upd.style.shadow_color = m_col_shadow;
    upd.style.shadow_opacity = m_spin_shadow_opacity->value();
    upd.style.shadow_distance = m_spin_shadow_distance->value();
    upd.style.shadow_angle = m_spin_shadow_angle->value();
    upd.style.shadow_blur = m_spin_shadow_blur->value();

    m_populating = true;
    m_doc->update_item(upd);
    m_populating = false;
}

void typeset_panel::apply_theme() {
    const StudioTheme& t = theme_manager::instance().current();
    QColor pill_bg = t.accent_redraw;
    pill_bg.setAlpha(t.is_light ? 28 : 40);
    const QColor pill_fg = t.is_light ? t.accent_redraw : t.text_primary;
    const QColor primary_bottom = t.accent_redraw_alt.darker(118);

    setStyleSheet(QString(
        "QWidget#ScriptMetaBar { background: %2; border-bottom: 1px solid %1; }"
        "QWidget#PasteActionBar { background: %17; border-top: 1px solid %1; }"
        "QFrame#SectionHairline { background: %1; border: none; }"
        "QFrame#FxSubBox { background: %2; border: 1px solid %1; border-radius: 6px; }"
        "QLabel#SectionKicker { color: %3; font-size: 10px; font-weight: 700; letter-spacing: 1.0px; background: transparent; }"
        "QLabel#RowLabel { color: %4; font-size: 11px; font-weight: 600; background: transparent; }"
        "QLabel#FxSubLabel { color: %3; font-size: 11px; font-weight: 500; background: transparent; }"
        "QLabel#MonoMuted { color: %3; font-family: 'Cascadia Mono', Consolas, monospace; font-size: 10px; font-weight: 600; background: transparent; }"
        "QLabel#EmptyHint { color: %3; font-size: 11px; background: transparent; }"
        "QPushButton#PrimaryFlatBtn { background: %5; color: %6; border: 1px solid %7; border-bottom: 2px solid %8; border-radius: 6px; font-size: 12px; font-weight: 600; padding: 0 12px; }"
        "QPushButton#PrimaryFlatBtn:hover { background: %9; }"
        "QPushButton#PrimaryFlatBtn:pressed { background: %7; border-bottom: 1px solid %7; padding-top: 1px; }"
        "QPushButton#TactileBtn { background: %10; color: %11; border: 1px solid %1; border-bottom: 2px solid %12; border-radius: 6px; font-size: 11px; font-weight: 600; padding: 0 8px; }"
        "QPushButton#TactileBtn:hover { background: %13; border-color: %12; }"
        "QPushButton#TactileBtn:pressed { background: %14; border-bottom: 1px solid %1; padding-top: 1px; }"
        "QFrame#SegmentedTrack { background: %2; border: 1px solid %1; border-radius: 7px; }"
        "QPushButton#SegmentedPillBtn { background: transparent; color: %4; border: 1px solid transparent; border-radius: 5px; font-size: 11px; font-weight: 600; padding: 0 6px; }"
        "QPushButton#SegmentedPillBtn:hover { color: %11; background: %13; }"
        "QPushButton#SegmentedPillBtn:checked { background: %15; color: %16; border: 1px solid %5; }"
        "QTableWidget#TypesetScriptTable { background: %17; border: none; outline: none; }"
        "QTableWidget#TypesetScriptTable::item { background: transparent; border: none; padding: 0px; }"
        "QTableWidget#TypesetScriptTable::item:selected { background: transparent; border: none; }"
        "QTableWidget#TypesetScriptTable QHeaderView::section { background: %2; color: %3; border: none; border-bottom: 1px solid %1; border-right: 1px solid %1; padding: 0 7px; font-size: 10px; font-weight: 700; letter-spacing: 0.5px; }"
        "QTableWidget#TypesetScriptTable QHeaderView::section:last { border-right: none; }"
        "QTableWidget#TypesetScriptTable QTableCornerButton::section { background: %2; border: none; }")
        .arg(t.border.name(),                     // %1
             t.bg_surface.name(),                 // %2
             t.text_muted.name(),                 // %3
             t.text_secondary.name(),             // %4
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
             pill_bg.name(QColor::HexArgb),       // %15
             pill_fg.name(),                      // %16
             t.bg_base.name()));                  // %17

    m_btn_paste_next->setIcon(ui_icons::icon("scan-box", t.text_on_accent, 14));
    m_btn_paste_next->setIconSize(QSize(14, 14));
    m_btn_auto_typeset->setIcon(ui_icons::icon("type", t.text_secondary, 13));
    m_btn_auto_typeset->setIconSize(QSize(13, 13));
    m_btn_font_vault->setIcon(ui_icons::icon("notebook", t.text_secondary, 13));
    m_btn_font_vault->setIconSize(QSize(13, 13));

    m_tog_stroke->set_accent(t.accent_redraw);
    m_tog_glow->set_accent(t.accent_redraw);
    m_tog_shadow->set_accent(t.accent_redraw);

    style_swatch(m_swatch_text, m_col_text);
    style_swatch(m_swatch_grad, m_col_grad);
    style_swatch(m_swatch_stroke, m_col_stroke);
    style_swatch(m_swatch_glow, m_col_glow);
    style_swatch(m_swatch_shadow, m_col_shadow);
}
