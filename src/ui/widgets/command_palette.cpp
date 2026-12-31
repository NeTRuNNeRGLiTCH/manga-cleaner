#include "command_palette.h"
#include "src/ui/theme/icons.h"
#include "src/ui/theme/theme_manager.h"

#include <QEvent>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QPainter>
#include <QStyledItemDelegate>
#include <QVBoxLayout>

namespace {

constexpr int kRoleCategory = Qt::UserRole + 1;
constexpr int kRoleShortcut = Qt::UserRole + 2;
constexpr int kRoleIconName = Qt::UserRole + 3;

class PaletteItemDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter* p, const QStyleOptionViewItem& opt, const QModelIndex& idx) const override {
        const StudioTheme& t = theme_manager::instance().current();
        const bool selected = (opt.state & QStyle::State_Selected);
        const bool hovered  = (opt.state & QStyle::State_MouseOver);

        p->save();
        p->setRenderHint(QPainter::Antialiasing, true);

        const QRectF r = QRectF(opt.rect).adjusted(2, 1, -2, -1);
        if (selected) {
            QColor bg = t.bg_hover;
            p->setBrush(bg);
            QColor border = t.accent_redraw; border.setAlpha(120);
            p->setPen(QPen(border, 1.0));
            p->drawRoundedRect(r, 7.0, 7.0);
        }
        else if (hovered) {
            p->setBrush(t.bg_elevated);
            p->setPen(Qt::NoPen);
            p->drawRoundedRect(r, 7.0, 7.0);
        }

        // Icon
        const QString icon_name = idx.data(kRoleIconName).toString();
        const QColor ic_col = selected ? t.accent_redraw : t.text_secondary;
        if (!icon_name.isEmpty()) {
            const QPixmap pm = ui_icons::pixmap(icon_name, ic_col, 15);
            p->drawPixmap(QPointF(r.left() + 10.0, r.center().y() - 7.5), pm);
        }

        // Right-aligned shortcut keycap + category pill
        qreal right_edge = r.right() - 10.0;
        const QString shortcut = idx.data(kRoleShortcut).toString();
        if (!shortcut.isEmpty()) {
            QFont kf("Cascadia Mono", 9);
            kf.setPixelSize(10);
            kf.setWeight(QFont::DemiBold);
            const QFontMetrics fm(kf);
            const int kw = fm.horizontalAdvance(shortcut) + 12;
            const QRectF kr(right_edge - kw, r.center().y() - 10.0, kw, 20.0);
            p->setBrush(selected ? t.bg_surface : t.bg_elevated);
            p->setPen(QPen(t.border_strong, 1.0));
            p->drawRoundedRect(kr, 5.0, 5.0);
            p->setFont(kf);
            p->setPen(selected ? t.text_primary : t.text_secondary);
            p->drawText(kr, Qt::AlignCenter, shortcut);
            right_edge = kr.left() - 8.0;
        }

        const QString cat = idx.data(kRoleCategory).toString();
        if (!cat.isEmpty()) {
            QFont cf = opt.font;
            cf.setPixelSize(10);
            cf.setWeight(QFont::Medium);
            const QFontMetrics fm(cf);
            const int cw = fm.horizontalAdvance(cat);
            const QRectF cr(right_edge - cw - 4.0, r.top(), cw + 4.0, r.height());
            p->setFont(cf);
            p->setPen(t.text_muted);
            p->drawText(cr, Qt::AlignVCenter | Qt::AlignRight, cat);
            right_edge = cr.left() - 10.0;
        }

        // Left-aligned command title
        QFont tf = opt.font;
        tf.setPixelSize(12);
        tf.setWeight(selected ? QFont::DemiBold : QFont::Normal);
        p->setFont(tf);
        p->setPen(selected ? t.text_primary : t.text_secondary);
        const QRectF tr(r.left() + 34.0, r.top(), std::max(40.0, right_edge - (r.left() + 34.0)), r.height());
        p->drawText(tr, Qt::AlignVCenter | Qt::AlignLeft,
                    QFontMetrics(tf).elidedText(idx.data(Qt::DisplayRole).toString(), Qt::ElideRight, static_cast<int>(tr.width())));

        p->restore();
    }

    QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const override {
        return QSize(0, 36);
    }
};

} // namespace

command_palette::command_palette(QWidget* parent) : QDialog(parent) {
    setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
    setAttribute(Qt::WA_TranslucentBackground, true);
    setModal(true);
    setFixedSize(580, 412);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(14, 14, 14, 14);
    root->setSpacing(10);

    auto* search_row = new QHBoxLayout();
    search_row->setSpacing(8);
    auto* ic = new QLabel(this);
    ic->setObjectName("PalSearchIcon");
    ic->setFixedSize(20, 20);
    search_row->addWidget(ic);

    m_search = new QLineEdit(this);
    m_search->setObjectName("PalSearchInput");
    m_search->setPlaceholderText("Search commands, themes, or bubbles...");
    m_search->setFixedHeight(36);
    m_search->installEventFilter(this);
    search_row->addWidget(m_search, 1);
    root->addLayout(search_row);

    m_list = new QListWidget(this);
    m_list->setObjectName("PalList");
    m_list->setFrameShape(QFrame::NoFrame);
    m_list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_list->setSpacing(1);
    m_list->setItemDelegate(new PaletteItemDelegate(m_list));
    root->addWidget(m_list, 1);

    auto* foot = new QLabel("↑↓ Navigate   ·   Enter Execute   ·   Esc Close", this);
    foot->setObjectName("PalFoot");
    foot->setAlignment(Qt::AlignCenter);
    root->addWidget(foot);

    connect(m_search, &QLineEdit::textChanged, this, &command_palette::rebuild_list);
    connect(m_list, &QListWidget::itemActivated, this, [this](QListWidgetItem*) { run_selected(); });
    connect(m_list, &QListWidget::itemClicked, this, [this](QListWidgetItem*) { run_selected(); });

    apply_theme();
}

void command_palette::set_commands(const QVector<PaletteCommand>& cmds) {
    m_commands = cmds;
}

void command_palette::open_palette() {
    apply_theme();
    m_search->clear();
    rebuild_list(QString());

    if (parentWidget()) {
        const QPoint center = parentWidget()->mapToGlobal(parentWidget()->rect().center());
        move(center.x() - width() / 2, center.y() - height() / 2 - 40);
    }
    show();
    m_search->setFocus();
}

void command_palette::rebuild_list(const QString& query) {
    m_list->clear();
    m_filtered_indices.clear();

    const QString q = query.trimmed().toLower();
    for (int i = 0; i < m_commands.size(); ++i) {
        const PaletteCommand& c = m_commands[i];
        const QString hay = (c.title + " " + c.category + " " + c.shortcut).toLower();
        if (!q.isEmpty() && !hay.contains(q)) continue;

        m_filtered_indices.push_back(i);
        auto* item = new QListWidgetItem(c.title, m_list);
        item->setData(kRoleCategory, c.category);
        item->setData(kRoleShortcut, c.shortcut);
        item->setData(kRoleIconName, c.icon_name);
        item->setSizeHint(QSize(0, 36));
    }

    if (m_list->count() > 0) m_list->setCurrentRow(0);
}

void command_palette::run_selected() {
    const int row = m_list->currentRow();
    if (row < 0 || row >= m_filtered_indices.size()) return;
    const auto fn = m_commands[m_filtered_indices[row]].action;
    accept();
    if (fn) fn();
}

bool command_palette::eventFilter(QObject* obj, QEvent* event) {
    if (obj == m_search && event->type() == QEvent::KeyPress) {
        auto* ke = static_cast<QKeyEvent*>(event);
        if (ke->key() == Qt::Key_Down) {
            if (m_list->count() > 0) m_list->setCurrentRow((m_list->currentRow() + 1) % m_list->count());
            return true;
        }
        if (ke->key() == Qt::Key_Up) {
            if (m_list->count() > 0) m_list->setCurrentRow((m_list->currentRow() - 1 + m_list->count()) % m_list->count());
            return true;
        }
        if (ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter) {
            run_selected();
            return true;
        }
        if (ke->key() == Qt::Key_Escape) {
            reject();
            return true;
        }
    }
    return QDialog::eventFilter(obj, event);
}

void command_palette::apply_theme() {
    const StudioTheme& t = theme_manager::instance().current();
    setStyleSheet(QString(
        "QLineEdit#PalSearchInput { background: %1; color: %2; border: 1px solid %3; border-radius: 9px; padding: 0 12px; font-size: 13px; }"
        "QLineEdit#PalSearchInput:focus { border-color: %4; }"
        "QListWidget#PalList { background: transparent; color: %2; outline: none; font-size: 12px; }"
        "QLabel#PalFoot { color: %5; font-family: 'Cascadia Mono', Consolas, monospace; font-size: 10px; background: transparent; }")
        .arg(t.bg_elevated.name(), t.text_primary.name(), t.border.name(),
             t.accent_redraw.name(), t.text_muted.name()));

    if (auto* ic = findChild<QLabel*>("PalSearchIcon")) {
        ic->setPixmap(ui_icons::pixmap("command", t.accent_redraw, 17));
    }
}

void command_palette::paintEvent(QPaintEvent*) {
    const StudioTheme& t = theme_manager::instance().current();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    QColor bg = t.bg_surface;
    bg.setAlpha(248);
    p.setBrush(bg);
    p.setPen(QPen(t.border_strong, 1.2));
    p.drawRoundedRect(QRectF(1.0, 1.0, width() - 2.0, height() - 2.0), 14.0, 14.0);
}
