#include "canvas_hud.h"
#include "src/ui/theme/icons.h"
#include "src/ui/theme/theme_manager.h"

#include <QFrame>
#include <QHBoxLayout>
#include <QPainter>
#include <QPixmap>

namespace {

// Crisp 2x DPR Lucide-weight vector minus/plus icon matching ui_icons (24x24 viewBox, 1.8 stroke).
QIcon make_zoom_glyph_icon(bool is_plus, const QColor& color, int logical_px = 15) {
    constexpr qreal kDpr = 2.0;
    const int px = static_cast<int>(logical_px * kDpr);
    QPixmap pm(px, px);
    pm.setDevicePixelRatio(kDpr);
    pm.fill(Qt::transparent);

    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    const qreal scale = static_cast<qreal>(logical_px) / 24.0;
    p.scale(scale, scale);
    p.setPen(QPen(color, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.drawLine(QPointF(5.5, 12.0), QPointF(18.5, 12.0));
    if (is_plus) {
        p.drawLine(QPointF(12.0, 5.5), QPointF(12.0, 18.5));
    }
    p.end();
    return QIcon(pm);
}

} // namespace

canvas_hud::canvas_hud(QWidget* parent) : QWidget(parent) {
    setAttribute(Qt::WA_TranslucentBackground, true);
    setFixedHeight(40);
    build_ui();
    connect(&theme_manager::instance(), &theme_manager::theme_changed, this, [this]() {
        apply_theme();
        update();
    });
    apply_theme();
}

void canvas_hud::build_ui() {
    auto* lay = new QHBoxLayout(this);
    lay->setContentsMargins(10, 4, 10, 4);
    lay->setSpacing(4);

    auto add_sep = [&]() {
        auto* s = new QFrame(this);
        s->setObjectName("HudSep");
        s->setFixedSize(1, 18);
        lay->addWidget(s);
    };

    // Page navigation
    m_btn_film = make_icon_btn("Toggle Page Filmstrip (G)", true);
    connect(m_btn_film, &QPushButton::toggled, this, &canvas_hud::filmstrip_toggled);
    lay->addWidget(m_btn_film);

    m_btn_prev = make_icon_btn("Previous Page (PageUp)");
    connect(m_btn_prev, &QPushButton::clicked, this, &canvas_hud::prev_page_requested);
    lay->addWidget(m_btn_prev);

    m_lbl_page = new QLabel("0 / 0", this);
    m_lbl_page->setAlignment(Qt::AlignCenter);
    m_lbl_page->setMinimumWidth(44);
    lay->addWidget(m_lbl_page);

    m_btn_next = make_icon_btn("Next Page (PageDown)");
    connect(m_btn_next, &QPushButton::clicked, this, &canvas_hud::next_page_requested);
    lay->addWidget(m_btn_next);

    m_lbl_dims = new QLabel("", this);
    m_lbl_dims->setVisible(false);
    lay->addWidget(m_lbl_dims);

    add_sep();

    // Viewport Fit & Zoom
    m_btn_fit = make_icon_btn("Fit View (Ctrl+0)");
    connect(m_btn_fit, &QPushButton::clicked, this, &canvas_hud::fit_requested);
    lay->addWidget(m_btn_fit);

    m_btn_zoom_out = make_icon_btn("Zoom Out");
    connect(m_btn_zoom_out, &QPushButton::clicked, this, &canvas_hud::zoom_out_requested);
    lay->addWidget(m_btn_zoom_out);

    m_lbl_zoom = new QLabel("100%", this);
    m_lbl_zoom->setAlignment(Qt::AlignCenter);
    m_lbl_zoom->setFixedWidth(42);
    lay->addWidget(m_lbl_zoom);

    m_btn_zoom_in = make_icon_btn("Zoom In");
    connect(m_btn_zoom_in, &QPushButton::clicked, this, &canvas_hud::zoom_in_requested);
    lay->addWidget(m_btn_zoom_in);

    add_sep();

    // Layer visibility pills & Before / After split view
    m_chip_mask = make_chip_btn("Mask", "Toggle Mask Overlay", true);
    m_chip_boxes = make_chip_btn("Boxes", "Toggle Region Boxes", true);
    m_chip_text = make_chip_btn("Text", "Toggle Text Layer", true);
    m_chip_wipe = make_chip_btn("Wipe", "Before / After Split View", false);

    connect(m_chip_mask, &QPushButton::toggled, this, &canvas_hud::mask_visibility_toggled);
    connect(m_chip_boxes, &QPushButton::toggled, this, &canvas_hud::boxes_visibility_toggled);
    connect(m_chip_text, &QPushButton::toggled, this, &canvas_hud::text_visibility_toggled);
    connect(m_chip_wipe, &QPushButton::toggled, this, &canvas_hud::wipe_curtain_toggled);

    lay->addWidget(m_chip_mask);
    lay->addWidget(m_chip_boxes);
    lay->addWidget(m_chip_text);
    lay->addWidget(m_chip_wipe);

    adjustSize();
}

QPushButton* canvas_hud::make_icon_btn(const QString& tip, bool checkable) {
    auto* b = new QPushButton(this);
    b->setCheckable(checkable);
    b->setFixedSize(28, 28);
    b->setCursor(Qt::PointingHandCursor);
    b->setToolTip(tip);
    b->setIconSize(QSize(15, 15));
    return b;
}

QPushButton* canvas_hud::make_chip_btn(const QString& text, const QString& tip, bool checked) {
    auto* b = new QPushButton(text, this);
    b->setCheckable(true);
    b->setChecked(checked);
    b->setFixedHeight(26);
    b->setCursor(Qt::PointingHandCursor);
    b->setToolTip(tip);
    return b;
}

void canvas_hud::apply_theme() {
    const StudioTheme& t = theme_manager::instance().current();
    const QColor acc = t.accent_redraw;

    QColor acc_bg = acc;
    acc_bg.setAlpha(t.is_light ? 26 : 36);
    QColor acc_border = acc;
    acc_border.setAlpha(t.is_light ? 130 : 148);
    const QColor active_fg = t.is_light ? acc : t.text_primary;

    const QString icon_qss = QString(
        "QPushButton { background: transparent; border: 1px solid transparent; border-radius: 7px; }"
        "QPushButton:hover { background: %1; }"
        "QPushButton:checked { background: %2; border-color: %3; }")
        .arg(t.bg_hover.name(), acc_bg.name(QColor::HexArgb), acc_border.name(QColor::HexArgb));

    for (QPushButton* b : { m_btn_film, m_btn_prev, m_btn_next, m_btn_fit, m_btn_zoom_out, m_btn_zoom_in }) {
        b->setStyleSheet(icon_qss);
    }

    m_btn_film->setIcon(ui_icons::stateful_icon("film", t.text_secondary, active_fg, 15));
    m_btn_prev->setIcon(ui_icons::icon("chevron-left", t.text_secondary, 15));
    m_btn_next->setIcon(ui_icons::icon("chevron-right", t.text_secondary, 15));
    m_btn_fit->setIcon(ui_icons::icon("fit-page", t.text_secondary, 15));
    m_btn_zoom_out->setIcon(make_zoom_glyph_icon(false, t.text_secondary, 15));
    m_btn_zoom_in->setIcon(make_zoom_glyph_icon(true, t.text_secondary, 15));

    const QString chip_qss = QString(
        "QPushButton { background: transparent; color: %1; border: 1px solid transparent; "
        "  border-radius: 6px; padding: 0 9px; font-size: 11px; font-weight: 600; }"
        "QPushButton:hover { background: %2; color: %3; }"
        "QPushButton:checked { background: %4; color: %5; border-color: %6; }")
        .arg(t.text_muted.name(),
             t.bg_hover.name(),
             t.text_primary.name(),
             acc_bg.name(QColor::HexArgb),
             active_fg.name(),
             acc_border.name(QColor::HexArgb));

    for (QPushButton* b : { m_chip_mask, m_chip_boxes, m_chip_text, m_chip_wipe }) {
        b->setStyleSheet(chip_qss);
    }
    m_chip_wipe->setIcon(ui_icons::stateful_icon("split-view", t.text_muted, active_fg, 13));
    m_chip_wipe->setIconSize(QSize(13, 13));

    const QString mono = QString(
        "color: %1; font-family: 'Cascadia Mono', Consolas, monospace; font-size: 11px; font-weight: 600; background: transparent;");
    m_lbl_page->setStyleSheet(mono.arg(t.text_primary.name()));
    m_lbl_zoom->setStyleSheet(mono.arg(t.text_primary.name()));
    m_lbl_dims->setStyleSheet(QString(
        "color: %1; font-family: 'Cascadia Mono', Consolas, monospace; font-size: 10px; background: transparent; padding-left: 4px;")
        .arg(t.text_muted.name()));

    for (QFrame* s : findChildren<QFrame*>("HudSep")) {
        s->setStyleSheet(QString("background: %1; margin: 0 4px;").arg(t.border.name()));
    }
}

void canvas_hud::set_page_info(int current_one_based, int total, const QSize& image_size) {
    Q_UNUSED(image_size);
    m_lbl_page->setText(QString("%1 / %2").arg(current_one_based).arg(total));
    m_lbl_dims->setVisible(false);
    adjustSize();
}

void canvas_hud::set_zoom_percent(int pct) {
    m_lbl_zoom->setText(QString("%1%").arg(pct));
}

void canvas_hud::set_layer_states(bool show_mask, bool show_boxes, bool show_text, bool wipe_active) {
    m_chip_mask->blockSignals(true);  m_chip_mask->setChecked(show_mask);   m_chip_mask->blockSignals(false);
    m_chip_boxes->blockSignals(true); m_chip_boxes->setChecked(show_boxes); m_chip_boxes->blockSignals(false);
    m_chip_text->blockSignals(true);  m_chip_text->setChecked(show_text);   m_chip_text->blockSignals(false);
    m_chip_wipe->blockSignals(true);  m_chip_wipe->setChecked(wipe_active); m_chip_wipe->blockSignals(false);
}

void canvas_hud::set_filmstrip_open(bool open) {
    m_btn_film->blockSignals(true);
    m_btn_film->setChecked(open);
    m_btn_film->blockSignals(false);
}

void canvas_hud::paintEvent(QPaintEvent*) {
    const StudioTheme& t = theme_manager::instance().current();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    // Subtle outer elevation outline for floating depth
    QColor outer_shadow(0, 0, 0, t.is_light ? 20 : 70);
    p.setPen(Qt::NoPen);
    p.setBrush(outer_shadow);
    p.drawRoundedRect(QRectF(0.0, 1.0, width(), height() - 1.0), 12.0, 12.0);

    // Flat calm elevated surface with crisp 1px border
    QColor bg = t.bg_elevated;
    bg.setAlpha(t.is_light ? 248 : 244);
    p.setBrush(bg);
    p.setPen(QPen(t.border_strong, 1.0));
    p.drawRoundedRect(QRectF(0.5, 0.5, width() - 1.0, height() - 2.0), 11.0, 11.0);
}
