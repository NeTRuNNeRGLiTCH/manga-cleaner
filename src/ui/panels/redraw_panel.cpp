#include "redraw_panel.h"
#include "src/core/pipeline/ai_types.h"
#include "src/storage/config_mgr.h"
#include "src/ui/theme/icons.h"
#include "src/ui/theme/theme_manager.h"

#include <QEasingCurve>
#include <QFrame>
#include <QGraphicsDropShadowEffect>
#include <QHBoxLayout>
#include <QMouseEvent>
#include <QPainter>
#include <QScrollArea>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace {

inline QColor blend_color(const QColor& a, const QColor& b, qreal t) {
    const qreal k = std::clamp(t, 0.0, 1.0);
    return QColor(
        static_cast<int>(std::round(a.red()   + (b.red()   - a.red())   * k)),
        static_cast<int>(std::round(a.green() + (b.green() - a.green()) * k)),
        static_cast<int>(std::round(a.blue()  + (b.blue()  - a.blue())  * k)));
}

} // namespace

// === QUALITY MODE ANIMATED SLIDING-PILL SWITCHER ===

QualityModeSwitcher::QualityModeSwitcher(QWidget* parent) : QWidget(parent) {
    setFixedHeight(32);
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    setMouseTracking(true);
    setCursor(Qt::PointingHandCursor);

    m_anim = new QVariantAnimation(this);
    m_anim->setDuration(210);
    m_anim->setEasingCurve(QEasingCurve::OutCubic);
    connect(m_anim, &QVariantAnimation::valueChanged, this, [this](const QVariant& v) {
        m_pill_pos = v.toReal();
        update();
    });
    connect(&theme_manager::instance(), &theme_manager::theme_changed, this, [this]() { update(); });
}

void QualityModeSwitcher::set_mode(int mode, bool animate) {
    const int clamped = std::clamp(mode, 0, 2);
    if (m_mode == clamped && (!animate || m_anim->state() != QAbstractAnimation::Running)) {
        m_pill_pos = static_cast<qreal>(clamped);
        update();
        return;
    }
    m_mode = clamped;
    const qreal target = static_cast<qreal>(clamped);
    if (animate) {
        m_anim->stop();
        m_anim->setStartValue(m_pill_pos);
        m_anim->setEndValue(target);
        m_anim->start();
    }
    else {
        m_anim->stop();
        m_pill_pos = target;
        update();
    }
}

QRectF QualityModeSwitcher::segment_rect(int idx) const {
    const qreal pad = 3.0;
    const qreal w = std::max<qreal>(1.0, (width() - pad * 2.0) / 3.0);
    return QRectF(pad + idx * w, pad, w, std::max<qreal>(1.0, height() - pad * 2.0));
}

int QualityModeSwitcher::segment_at(const QPoint& pos) const {
    for (int i = 0; i < 3; ++i) {
        if (segment_rect(i).contains(pos)) return i;
    }
    return -1;
}

void QualityModeSwitcher::mousePressEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton) return;
    const int idx = segment_at(event->pos());
    if (idx >= 0 && idx != m_mode) {
        set_mode(idx, true);
        emit mode_changed(idx);
    }
}

void QualityModeSwitcher::mouseMoveEvent(QMouseEvent* event) {
    const int idx = segment_at(event->pos());
    if (idx != m_hover_index) {
        m_hover_index = idx;
        update();
    }
}

void QualityModeSwitcher::leaveEvent(QEvent*) {
    if (m_hover_index != -1) {
        m_hover_index = -1;
        update();
    }
}

void QualityModeSwitcher::paintEvent(QPaintEvent*) {
    const StudioTheme& t = theme_manager::instance().current();

    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);

    // Outer recessed track
    const QRectF outer(0.5, 0.5, width() - 1.0, height() - 1.0);
    p.setBrush(t.bg_surface);
    p.setPen(QPen(t.border, 1.0));
    p.drawRoundedRect(outer, 7.0, 7.0);

    // Subtle hover highlight on inactive segment
    if (m_hover_index >= 0 && m_hover_index != m_mode) {
        p.setPen(Qt::NoPen);
        p.setBrush(t.bg_hover);
        p.drawRoundedRect(segment_rect(m_hover_index), 5.0, 5.0);
    }

    // Smoothly gliding highlighted blue pill
    const qreal pad = 3.0;
    const qreal seg_w = std::max<qreal>(1.0, (width() - pad * 2.0) / 3.0);
    const qreal clamped_pos = std::clamp(m_pill_pos, 0.0, 2.0);
    const QRectF pill(pad + clamped_pos * seg_w, pad, seg_w, std::max<qreal>(1.0, height() - pad * 2.0));

    p.setBrush(t.accent_redraw);
    p.setPen(QPen(t.accent_redraw_alt, 1.0));
    p.drawRoundedRect(pill.adjusted(0.5, 0.5, -0.5, -0.5), 5.0, 5.0);

    static constexpr const char* kLabels[3] = { "Auto", "Fast", "Heavy" };
    QFont f = font();
    f.setPixelSize(11);

    for (int i = 0; i < 3; ++i) {
        const qreal proximity = std::clamp(1.0 - std::abs(clamped_pos - static_cast<qreal>(i)), 0.0, 1.0);
        const QColor base_fg = (i == m_hover_index) ? t.text_primary : t.text_secondary;
        const QColor fg = blend_color(base_fg, t.text_on_accent, proximity);
        f.setWeight(proximity > 0.5 ? QFont::DemiBold : QFont::Medium);
        p.setFont(f);
        p.setPen(fg);
        p.drawText(segment_rect(i), Qt::AlignCenter, kLabels[i]);
    }
}

// === REDRAW PANEL ===

redraw_panel::redraw_panel(scanlation_doc* doc, QWidget* parent)
    : QWidget(parent), m_doc(doc) {
    build_ui();
    connect(&theme_manager::instance(), &theme_manager::theme_changed, this, [this]() { apply_theme(); });
    apply_theme();
}

void redraw_panel::build_ui() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    auto* body = new QWidget(scroll);
    auto* lay = new QVBoxLayout(body);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(0);

    const AppSettings s = config_mgr::instance().get_settings();

    auto make_divider = [&]() {
        auto* line = new QFrame(body);
        line->setObjectName("SectionHairline");
        line->setFixedHeight(1);
        return line;
    };

    // === SECTION 1: ACTIONS ===
    auto* act_sec = new QWidget(body);
    auto* ac = new QVBoxLayout(act_sec);
    ac->setContentsMargins(14, 14, 14, 16);
    ac->setSpacing(8);

    auto* k1 = new QLabel("ACTIONS", act_sec);
    k1->setObjectName("SectionKicker");
    ac->addWidget(k1);

    // Matching full-width primary buttons with distinct studio colors
    m_btn_detect = new QPushButton("  Detect Masks", act_sec);
    m_btn_detect->setObjectName("PrimaryDetectBtn");
    m_btn_detect->setFixedHeight(36);
    m_btn_detect->setCursor(Qt::PointingHandCursor);
    m_btn_detect->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    connect(m_btn_detect, &QPushButton::clicked, this, &redraw_panel::detect_mask_requested);
    ac->addWidget(m_btn_detect);

    m_btn_clean_page = new QPushButton("  Clean Page", act_sec);
    m_btn_clean_page->setObjectName("PrimaryCleanPageBtn");
    m_btn_clean_page->setFixedHeight(36);
    m_btn_clean_page->setCursor(Qt::PointingHandCursor);
    m_btn_clean_page->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    connect(m_btn_clean_page, &QPushButton::clicked, this, &redraw_panel::auto_redraw_page_requested);
    ac->addWidget(m_btn_clean_page);

    auto* util_row = new QHBoxLayout();
    util_row->setSpacing(8);

    m_btn_alpha_scan = new QPushButton("  Alpha Scan", act_sec);
    m_btn_alpha_scan->setObjectName("TactileBtn");
    m_btn_alpha_scan->setFixedHeight(30);
    m_btn_alpha_scan->setCursor(Qt::PointingHandCursor);
    m_btn_alpha_scan->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    m_btn_alpha_scan->setToolTip("Mask fully transparent pixels on the active page");
    connect(m_btn_alpha_scan, &QPushButton::clicked, this, &redraw_panel::transparency_scan_requested);

    m_btn_clear_mask = new QPushButton("  Clear Mask", act_sec);
    m_btn_clear_mask->setObjectName("TactileBtn");
    m_btn_clear_mask->setFixedHeight(30);
    m_btn_clear_mask->setCursor(Qt::PointingHandCursor);
    m_btn_clear_mask->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    m_btn_clear_mask->setToolTip("Clear the active selection mask");
    connect(m_btn_clear_mask, &QPushButton::clicked, this, &redraw_panel::clear_mask_requested);

    util_row->addWidget(m_btn_alpha_scan, 1);
    util_row->addWidget(m_btn_clear_mask, 1);
    ac->addLayout(util_row);

    lay->addWidget(act_sec);
    lay->addWidget(make_divider());

    // === SECTION 2: QUALITY MODE ===
    auto* mode_sec = new QWidget(body);
    auto* mc = new QVBoxLayout(mode_sec);
    mc->setContentsMargins(14, 14, 14, 16);
    mc->setSpacing(8);

    auto* k2 = new QLabel("QUALITY MODE", mode_sec);
    k2->setObjectName("SectionKicker");
    mc->addWidget(k2);

    m_mode_switcher = new QualityModeSwitcher(mode_sec);
    mc->addWidget(m_mode_switcher);

    m_mode_hint = new QLabel(mode_sec);
    m_mode_hint->setObjectName("SectionHint");
    m_mode_hint->setWordWrap(true);
    mc->addWidget(m_mode_hint);

    const int cur_mode = std::clamp(s.inpaint_engine, 0, 2);
    m_mode_switcher->set_mode(cur_mode, false);
    update_mode_hint(cur_mode);

    connect(m_mode_switcher, &QualityModeSwitcher::mode_changed, this, [this](int id) {
        update_mode_hint(id);
        AppSettings st = config_mgr::instance().get_settings();
        st.inpaint_engine = id;
        config_mgr::instance().update_settings(st);
        emit inpaint_mode_changed(id);
    });

    lay->addWidget(mode_sec);

    // Anchor prominent floating Clean Chapter CTA cleanly at the bottom
    lay->addStretch(1);

    auto* cta_sec = new QWidget(body);
    auto* cc = new QVBoxLayout(cta_sec);
    cc->setContentsMargins(16, 12, 16, 16);
    cc->setSpacing(0);

    m_btn_clean_chapter = new QPushButton("  Clean Chapter", cta_sec);
    m_btn_clean_chapter->setObjectName("FloatingChapterBtn");
    m_btn_clean_chapter->setFixedHeight(44);
    m_btn_clean_chapter->setCursor(Qt::PointingHandCursor);
    m_btn_clean_chapter->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    m_btn_clean_chapter->setToolTip("Clean all pages in the active chapter");
    connect(m_btn_clean_chapter, &QPushButton::clicked, this, &redraw_panel::redraw_chapter_requested);

    m_chapter_shadow = new QGraphicsDropShadowEffect(m_btn_clean_chapter);
    m_chapter_shadow->setBlurRadius(18);
    m_chapter_shadow->setOffset(0, 5);
    m_btn_clean_chapter->setGraphicsEffect(m_chapter_shadow);

    cc->addWidget(m_btn_clean_chapter);
    lay->addWidget(cta_sec);

    scroll->setWidget(body);
    root->addWidget(scroll);
}

void redraw_panel::update_mode_hint(int mode) {
    if (mode == static_cast<int>(InpaintEngine::Fast)) {
        m_mode_hint->setText("Fast single-pass cleaning for flat bubbles and light textures.");
    }
    else if (mode == static_cast<int>(InpaintEngine::Heavy)) {
        m_mode_hint->setText("Heavy reconstruction for detailed artwork and screentones.");
    }
    else {
        m_mode_hint->setText("Auto selects the optimal cleaner per region.");
    }
}

void redraw_panel::reload_settings() {
    const AppSettings s = config_mgr::instance().get_settings();
    const int cur_mode = std::clamp(s.inpaint_engine, 0, 2);
    if (m_mode_switcher) {
        m_mode_switcher->set_mode(cur_mode, false);
    }
    update_mode_hint(cur_mode);
}

void redraw_panel::apply_theme() {
    const StudioTheme& t = theme_manager::instance().current();

    // Detect Masks: calm studio blue
    const QColor detect_bg     = t.accent_redraw;
    const QColor detect_border = t.accent_redraw_alt;
    const QColor detect_bottom = t.accent_redraw_alt.darker(118);
    const QColor detect_hover  = t.accent_redraw.lighter(108);

    // Clean Page: distinct complementary studio teal/emerald
    const QColor clean_bg      = t.accent_export;
    const QColor clean_border  = t.accent_export.darker(115);
    const QColor clean_bottom  = t.accent_export.darker(132);
    const QColor clean_hover   = t.accent_export.lighter(108);

    // Clean Chapter: vibrant elevated studio indigo/cerulean-violet (solid flat, no gradient)
    const QColor chap_bg       = t.is_light ? QColor("#3B5BDB") : QColor("#5865F2");
    const QColor chap_hover    = t.is_light ? QColor("#4767E6") : QColor("#6774F6");
    const QColor chap_border   = t.is_light ? QColor("#2F4BC2") : QColor("#4752D6");
    const QColor chap_bottom   = t.is_light ? QColor("#233BA0") : QColor("#3841B6");

    setStyleSheet(QString(
        "QFrame#SectionHairline { background: %1; border: none; }"
        "QLabel#SectionKicker { color: %2; font-size: 10px; font-weight: 700; letter-spacing: 1.0px; background: transparent; }"
        "QLabel#SectionHint { color: %2; font-size: 11px; background: transparent; }"
        "QPushButton#PrimaryDetectBtn { background: %3; color: %4; border: 1px solid %5; border-bottom: 2px solid %6; border-radius: 6px; font-size: 12px; font-weight: 600; padding: 0 12px; }"
        "QPushButton#PrimaryDetectBtn:hover { background: %7; }"
        "QPushButton#PrimaryDetectBtn:pressed { background: %5; border-bottom: 1px solid %5; padding-top: 1px; }"
        "QPushButton#PrimaryCleanPageBtn { background: %8; color: %4; border: 1px solid %9; border-bottom: 2px solid %10; border-radius: 6px; font-size: 12px; font-weight: 600; padding: 0 12px; }"
        "QPushButton#PrimaryCleanPageBtn:hover { background: %11; }"
        "QPushButton#PrimaryCleanPageBtn:pressed { background: %9; border-bottom: 1px solid %9; padding-top: 1px; }"
        "QPushButton#TactileBtn { background: %12; color: %13; border: 1px solid %1; border-bottom: 2px solid %14; border-radius: 6px; font-size: 11px; font-weight: 600; padding: 0 8px; }"
        "QPushButton#TactileBtn:hover { background: %15; border-color: %14; }"
        "QPushButton#TactileBtn:pressed { background: %16; border-bottom: 1px solid %1; padding-top: 1px; }"
        "QPushButton#FloatingChapterBtn { background: %17; color: #FFFFFF; border: 1px solid %18; border-bottom: 3px solid %19; border-radius: 9px; font-size: 13px; font-weight: 700; letter-spacing: 0.3px; padding: 0 14px; }"
        "QPushButton#FloatingChapterBtn:hover { background: %20; }"
        "QPushButton#FloatingChapterBtn:pressed { background: %18; border-bottom: 1px solid %18; padding-top: 2px; }")
        .arg(t.border.name(),        // %1
             t.text_muted.name(),    // %2
             detect_bg.name(),       // %3
             t.text_on_accent.name(),// %4
             detect_border.name(),   // %5
             detect_bottom.name(),   // %6
             detect_hover.name(),    // %7
             clean_bg.name(),        // %8
             clean_border.name(),    // %9
             clean_bottom.name(),    // %10
             clean_hover.name(),     // %11
             t.bg_elevated.name(),   // %12
             t.text_primary.name(),  // %13
             t.border_strong.name(), // %14
             t.bg_hover.name(),      // %15
             t.bg_pressed.name(),    // %16
             chap_bg.name(),         // %17
             chap_border.name(),     // %18
             chap_bottom.name(),     // %19
             chap_hover.name()));    // %20

    if (m_chapter_shadow) {
        m_chapter_shadow->setBlurRadius(t.is_light ? 16 : 20);
        m_chapter_shadow->setOffset(0, t.is_light ? 4 : 5);
        m_chapter_shadow->setColor(t.is_light ? QColor(42, 62, 175, 80) : QColor(14, 18, 56, 155));
    }

    m_btn_detect->setIcon(ui_icons::icon("scan-box", t.text_on_accent, 14));
    m_btn_detect->setIconSize(QSize(14, 14));
    m_btn_clean_page->setIcon(ui_icons::icon("paint-roller", t.text_on_accent, 14));
    m_btn_clean_page->setIconSize(QSize(14, 14));
    m_btn_alpha_scan->setIcon(ui_icons::icon("images", t.text_secondary, 13));
    m_btn_alpha_scan->setIconSize(QSize(13, 13));
    m_btn_clear_mask->setIcon(ui_icons::icon("trash", t.text_secondary, 13));
    m_btn_clear_mask->setIconSize(QSize(13, 13));
    m_btn_clean_chapter->setIcon(ui_icons::icon("layers", QColor("#FFFFFF"), 15));
    m_btn_clean_chapter->setIconSize(QSize(15, 15));

    if (m_mode_switcher) m_mode_switcher->update();
}
