#include "inspector_panel.h"
#include "src/ui/theme/icons.h"

#include <QHBoxLayout>
#include <QVBoxLayout>
#include <algorithm>

inspector_panel::inspector_panel(scanlation_doc* doc, QWidget* parent) : QWidget(parent) {
    setAttribute(Qt::WA_StyledBackground, true);
    setFixedWidth(356);
    build_ui(doc);
    connect(&theme_manager::instance(), &theme_manager::theme_changed, this, [this]() { apply_theme(); });
    apply_theme();
}

void inspector_panel::build_ui(scanlation_doc* doc) {
    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(0);

    // === 3-PHASE STACKED INSPECTOR ===
    m_stack = new QStackedWidget(this);
    m_translate = new translate_panel(doc, m_stack);
    m_redraw    = new redraw_panel(doc, m_stack);
    m_typeset   = new typeset_panel(doc, m_stack);

    m_stack->addWidget(m_translate);
    m_stack->addWidget(m_redraw);
    m_stack->addWidget(m_typeset);
    m_stack->setCurrentIndex(static_cast<int>(StudioPhase::Redraw));
    lay->addWidget(m_stack, 1);

    // === THIN 3px PROGRESS BAR (VISIBLE ONLY WHILE BUSY) ===
    m_progress = new QProgressBar(this);
    m_progress->setObjectName("InspectorProgress");
    m_progress->setRange(0, 100);
    m_progress->setValue(0);
    m_progress->setFixedHeight(3);
    m_progress->setTextVisible(false);
    m_progress->hide();
    lay->addWidget(m_progress);

    // === QUIET 32px FOOTER STATUS STRIP ===
    m_footer_bar = new QWidget(this);
    m_footer_bar->setObjectName("InspectorFooter");
    m_footer_bar->setFixedHeight(32);

    auto* fl = new QHBoxLayout(m_footer_bar);
    fl->setContentsMargins(14, 0, 12, 0);
    fl->setSpacing(7);

    m_status_dot = new QLabel(m_footer_bar);
    m_status_dot->setFixedSize(6, 6);
    fl->addWidget(m_status_dot, 0, Qt::AlignVCenter);

    m_status_lbl = new QLabel("Ready", m_footer_bar);
    m_status_lbl->setObjectName("FooterStatusLbl");
    m_status_lbl->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    fl->addWidget(m_status_lbl, 1);

    m_btn_clear_all = new QPushButton("Clear All", m_footer_bar);
    m_btn_clear_all->setObjectName("FooterQuietBtn");
    m_btn_clear_all->setFixedHeight(22);
    m_btn_clear_all->setCursor(Qt::PointingHandCursor);
    m_btn_clear_all->setToolTip("Clear all loaded pages, OCR/translations, RAM caches, and VRAM");
    connect(m_btn_clear_all, &QPushButton::clicked, this, &inspector_panel::clear_all_requested);
    fl->addWidget(m_btn_clear_all, 0, Qt::AlignVCenter);

    m_btn_free_vram = new QPushButton("Free VRAM", m_footer_bar);
    m_btn_free_vram->setObjectName("FooterQuietBtn");
    m_btn_free_vram->setFixedHeight(22);
    m_btn_free_vram->setCursor(Qt::PointingHandCursor);
    m_btn_free_vram->setToolTip("Release cached GPU memory");
    connect(m_btn_free_vram, &QPushButton::clicked, this, &inspector_panel::free_vram_requested);
    fl->addWidget(m_btn_free_vram, 0, Qt::AlignVCenter);

    m_btn_stop = new QPushButton(" Stop", m_footer_bar);
    m_btn_stop->setObjectName("FooterStopBtn");
    m_btn_stop->setFixedHeight(22);
    m_btn_stop->setCursor(Qt::PointingHandCursor);
    m_btn_stop->setToolTip("Cancel active task");
    m_btn_stop->hide();
    connect(m_btn_stop, &QPushButton::clicked, this, &inspector_panel::stop_requested);
    fl->addWidget(m_btn_stop, 0, Qt::AlignVCenter);

    lay->addWidget(m_footer_bar);
}

void inspector_panel::set_phase(StudioPhase phase) {
    m_stack->setCurrentIndex(static_cast<int>(phase));
}

void inspector_panel::set_engine_status(const QString& text, bool busy, bool connected) {
    m_busy = busy;
    m_connected = connected;

    QString display = text.trimmed();
    if (!busy && (display.isEmpty()
                  || display.contains("TensorRT", Qt::CaseInsensitive)
                  || display.contains("Awaiting Models", Qt::CaseInsensitive))) {
        display = connected ? "Ready" : "Standby";
    }

    m_status_lbl->setText(display);
    m_status_lbl->setToolTip(display);
    m_progress->setVisible(busy);
    if (!busy) m_progress->setValue(0);
    m_btn_stop->setVisible(busy);
    if (m_btn_clear_all) m_btn_clear_all->setVisible(!busy);
    m_btn_free_vram->setVisible(!busy);
    apply_theme();
}

void inspector_panel::set_progress(int pct) {
    m_progress->setValue(std::clamp(pct, 0, 100));
}

void inspector_panel::reload_settings() {
    m_translate->reload_settings();
    m_redraw->reload_settings();
}

void inspector_panel::apply_theme() {
    const StudioTheme& t = theme_manager::instance().current();
    QColor stop_bg = t.accent_danger;
    stop_bg.setAlpha(t.is_light ? 24 : 36);

    setStyleSheet(QString(
        "inspector_panel { background-color: %1; border-left: 1px solid %2; }"
        "QWidget#InspectorFooter { background-color: %1; border-top: 1px solid %2; }"
        "QLabel#FooterStatusLbl { color: %3; font-size: 11px; font-weight: 500; background: transparent; }"
        "QPushButton#FooterQuietBtn { background: transparent; color: %4; border: 1px solid transparent; border-radius: 4px; padding: 0 7px; font-size: 10px; font-weight: 600; }"
        "QPushButton#FooterQuietBtn:hover { background: %5; color: %6; border-color: %2; }"
        "QPushButton#FooterQuietBtn:pressed { background: %7; }"
        "QPushButton#FooterStopBtn { background: %8; color: %9; border: 1px solid %9; border-radius: 4px; padding: 0 7px; font-size: 10px; font-weight: 600; }"
        "QPushButton#FooterStopBtn:hover { background: %9; color: #FFFFFF; }"
        "QProgressBar#InspectorProgress { background: %10; border: none; border-radius: 0px; }"
        "QProgressBar#InspectorProgress::chunk { background: %11; border-radius: 0px; }")
        .arg(t.bg_base.name(),
             t.border.name(),
             m_busy ? t.text_primary.name() : t.text_muted.name(),
             t.text_muted.name(),
             t.bg_elevated.name(),
             t.text_primary.name(),
             t.bg_pressed.name(),
             stop_bg.name(QColor::HexArgb),
             t.accent_danger.name(),
             t.bg_surface.name(),
             t.accent_redraw.name()));

    const QColor dot_col = m_busy
        ? t.accent_redraw
        : (m_connected ? t.accent_export : t.text_muted);
    m_status_dot->setStyleSheet(QString("background: %1; border-radius: 3px;").arg(dot_col.name()));
    m_btn_stop->setIcon(ui_icons::icon("square", t.accent_danger, 8));
    m_btn_stop->setIconSize(QSize(8, 8));
}
