#include "floating_tool_rail.h"
#include "src/ui/theme/icons.h"

#include <QColorDialog>
#include <QFrame>
#include <QPainter>
#include <QVBoxLayout>
#include <algorithm>

floating_tool_rail::floating_tool_rail(QWidget* parent) : QWidget(parent) {
    setAttribute(Qt::WA_TranslucentBackground, true);
    build_ui();
    connect(&theme_manager::instance(), &theme_manager::theme_changed, this, [this]() {
        apply_theme();
        update();
    });
    apply_theme();
}

void floating_tool_rail::build_ui() {
    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(6, 6, 6, 6);
    lay->setSpacing(2);

    m_shape_group = new QButtonGroup(this);
    m_shape_group->setExclusive(true);

    m_action_group = new QButtonGroup(this);
    m_action_group->setExclusive(true);

    auto make_sep = [this]() {
        auto* sep = new QFrame(this);
        sep->setObjectName("RailDivider");
        sep->setFixedHeight(1);
        return sep;
    };

    // === GROUP 1: Selection & Shape Tools ===
    lay->addWidget(add_shape_btn(
        StudioTool::Select, "mouse-pointer-2",
        QString("Select & Move (V) %1 Del to delete box").arg(QChar(0x00B7))));
    lay->addWidget(add_shape_btn(
        StudioTool::Hand, "hand",
        "Pan Canvas (H / Space)"));
    lay->addWidget(add_shape_btn(
        StudioTool::Brush, "brush",
        QString("Brush (B) %1 [ / ] or Alt+Right-Drag to resize").arg(QChar(0x00B7))));
    lay->addWidget(add_shape_btn(
        StudioTool::Rect, "marquee",
        "Rectangle (M)"));
    lay->addWidget(add_shape_btn(
        StudioTool::Lasso, "lasso-select",
        "Lasso (L)"));
    lay->addWidget(add_shape_btn(
        StudioTool::Wand, "wand-sparkles",
        "Magic Wand (W)"));

    lay->addSpacing(2);
    lay->addWidget(make_sep());
    lay->addSpacing(2);

    // === GROUP 2: Action Mode (Mask / Erase / Paint — orthogonal to Group 1) ===
    lay->addWidget(add_action_btn(
        ToolActionMode::Mask, "layers",
        "Mask Mode (A) — add to cleaning mask"));
    lay->addWidget(add_action_btn(
        ToolActionMode::Erase, "eraser",
        "Erase Mode (E) — erase from cleaning mask"));
    lay->addWidget(add_action_btn(
        ToolActionMode::Paint, "paint-roller",
        "Paint Mode (P) — fill with selected color"));

    lay->addSpacing(2);
    lay->addWidget(make_sep());
    lay->addSpacing(2);

    // === GROUP 3: Misc Tools (New Text Box, Eyedropper, Color Swatch, Wand/Brush Slider) ===
    lay->addWidget(add_shape_btn(
        StudioTool::AddBox, "scan-box",
        "New Text Box (N)"));
    lay->addWidget(add_shape_btn(
        StudioTool::Pipette, "pipette",
        "Color Picker / Eyedropper (I)"));

    lay->addSpacing(3);

    m_color_swatch = new QPushButton(this);
    m_color_swatch->setFixedSize(24, 24);
    m_color_swatch->setCursor(Qt::PointingHandCursor);
    m_color_swatch->setToolTip("Paint Color Swatch — click to pick color");
    connect(m_color_swatch, &QPushButton::clicked, this, [this]() {
        const QColor c = QColorDialog::getColor(m_draw_color, window(), "Paint Color");
        if (c.isValid()) {
            set_draw_color(c);
            emit draw_color_changed(c);
        }
    });
    lay->addWidget(m_color_swatch, 0, Qt::AlignHCenter);

    lay->addSpacing(3);

    m_size_val = new QLabel("28", this);
    m_size_val->setAlignment(Qt::AlignCenter);
    m_size_val->setFixedHeight(14);
    lay->addWidget(m_size_val);

    m_size_slider = new QSlider(Qt::Vertical, this);
    m_size_slider->setRange(2, 160);
    m_size_slider->setValue(m_brush_size);
    m_size_slider->setFixedSize(24, 54);
    m_size_slider->setCursor(Qt::PointingHandCursor);
    connect(m_size_slider, &QSlider::valueChanged, this, [this](int v) {
        if (m_tool == StudioTool::Wand) {
            m_wand_tolerance = std::clamp(v, 0, 120);
            m_size_val->setText(QString("W %1").arg(m_wand_tolerance));
            emit wand_tolerance_changed(m_wand_tolerance);
        }
        else {
            m_brush_size = std::clamp(v, 2, 160);
            m_size_val->setText(QString::number(m_brush_size));
            emit brush_size_changed(m_brush_size);
        }
    });
    lay->addWidget(m_size_slider, 0, Qt::AlignHCenter);

    connect(m_shape_group, &QButtonGroup::idClicked, this, [this](int id) {
        set_tool(static_cast<StudioTool>(id), true);
    });
    connect(m_action_group, &QButtonGroup::idClicked, this, [this](int id) {
        set_action_mode(static_cast<ToolActionMode>(id), true);
    });

    setFixedWidth(46);
    set_action_mode(ToolActionMode::Mask, false);
    set_tool(StudioTool::Brush, false);
    adjustSize();
}

QPushButton* floating_tool_rail::add_shape_btn(StudioTool tool, const QString& icon_name, const QString& tip) {
    auto* b = new QPushButton(this);
    b->setCheckable(true);
    b->setFixedSize(34, 30);
    b->setCursor(Qt::PointingHandCursor);
    b->setToolTip(tip);
    b->setIconSize(QSize(15, 15));
    m_shape_group->addButton(b, static_cast<int>(tool));
    m_shape_buttons.push_back({ tool, icon_name, b });
    return b;
}

QPushButton* floating_tool_rail::add_action_btn(ToolActionMode mode, const QString& icon_name, const QString& tip) {
    auto* b = new QPushButton(this);
    b->setCheckable(true);
    b->setFixedSize(34, 30);
    b->setCursor(Qt::PointingHandCursor);
    b->setToolTip(tip);
    b->setIconSize(QSize(15, 15));
    m_action_group->addButton(b, static_cast<int>(mode));
    m_action_buttons.push_back({ mode, icon_name, b });
    return b;
}

void floating_tool_rail::apply_theme() {
    const StudioTheme& t = theme_manager::instance().current();
    const QColor accent = t.accent_redraw;

    auto make_btn_qss = [&](const QColor& col) -> QString {
        QColor active_bg = col;
        active_bg.setAlpha(t.is_light ? 30 : 44);
        QColor active_border = col;
        active_border.setAlpha(t.is_light ? 145 : 165);
        return QString(
            "QPushButton { background: transparent; border: 1px solid transparent; border-radius: 7px; }"
            "QPushButton:hover { background: %1; }"
            "QPushButton:checked { background: %2; border-color: %3; }")
            .arg(t.bg_hover.name(), active_bg.name(QColor::HexArgb), active_border.name(QColor::HexArgb));
    };

    // Group 1 & Group 3 (Selection/Shape + Misc buttons)
    const QString shape_qss = make_btn_qss(accent);
    const QColor shape_active_icon = t.is_light ? accent : t.text_primary;
    for (const ShapeBtnEntry& e : m_shape_buttons) {
        e.btn->setStyleSheet(shape_qss);
        e.btn->setIcon(ui_icons::stateful_icon(e.icon, t.text_secondary, shape_active_icon, 15));
    }

    // Group 2 (Action Mode buttons with distinct semantic accents)
    for (const ActionBtnEntry& e : m_action_buttons) {
        QColor mode_col = t.accent_redraw;
        if (e.mode == ToolActionMode::Erase) mode_col = t.accent_danger;
        else if (e.mode == ToolActionMode::Paint) mode_col = t.accent_export;

        const QColor mode_active_icon = t.is_light ? mode_col : mode_col.lighter(128);
        e.btn->setStyleSheet(make_btn_qss(mode_col));
        e.btn->setIcon(ui_icons::stateful_icon(e.icon, t.text_secondary, mode_active_icon, 15));
    }

    for (QFrame* f : findChildren<QFrame*>("RailDivider")) {
        f->setStyleSheet(QString("background: %1; margin: 0px 5px;").arg(t.border.name()));
    }

    m_size_val->setStyleSheet(QString(
        "color: %1; font-family: 'Cascadia Mono', Consolas, monospace; font-size: 9px; font-weight: 600; background: transparent;")
        .arg(t.text_secondary.name()));

    QColor slider_accent = accent;
    if (m_action_mode == ToolActionMode::Erase) slider_accent = t.accent_danger;
    else if (m_action_mode == ToolActionMode::Paint) slider_accent = t.accent_export;

    m_size_slider->setStyleSheet(QString(
        "QSlider { background: transparent; }"
        "QSlider::groove:vertical { width: 3px; background: %1; border-radius: 1px; }"
        "QSlider::add-page:vertical { background: %2; border-radius: 1px; }"
        "QSlider::sub-page:vertical { background: %1; border-radius: 1px; }"
        "QSlider::handle:vertical { background: %3; border: 1.5px solid %2; width: 10px; height: 10px; margin: 0 -4px; border-radius: 5px; }"
        "QSlider::handle:vertical:hover { background: %2; }")
        .arg(t.border.name(), slider_accent.name(), t.text_primary.name()));

    m_color_swatch->setStyleSheet(QString(
        "QPushButton { background: %1; border: 2px solid %2; border-radius: 12px; }"
        "QPushButton:hover { border-color: %3; }")
        .arg(m_draw_color.name(), t.border_strong.name(), accent.name()));

    update();
}

void floating_tool_rail::set_phase(StudioPhase phase) {
    m_phase = phase;
    if (phase == StudioPhase::Translate || phase == StudioPhase::Typeset) {
        set_tool(StudioTool::Select, true);
    }
    else {
        set_tool(StudioTool::Brush, true);
    }
    apply_theme();
}

void floating_tool_rail::set_tool(StudioTool tool, bool emit_signal) {
    // Route legacy compatibility enum values cleanly to orthogonal Group 2 + Brush
    if (tool == StudioTool::Eraser) {
        set_action_mode(ToolActionMode::Erase, emit_signal);
        tool = StudioTool::Brush;
    }
    else if (tool == StudioTool::Color) {
        set_action_mode(ToolActionMode::Paint, emit_signal);
        tool = StudioTool::Brush;
    }

    m_tool = tool;
    if (QAbstractButton* b = m_shape_group->button(static_cast<int>(tool))) {
        b->setChecked(true);
    }
    update_context_controls();
    adjustSize();
    if (emit_signal) emit tool_changed(m_tool);
}

void floating_tool_rail::set_action_mode(ToolActionMode mode, bool emit_signal) {
    m_action_mode = mode;
    if (QAbstractButton* b = m_action_group->button(static_cast<int>(mode))) {
        b->setChecked(true);
    }
    apply_theme();
    if (emit_signal) emit action_mode_changed(m_action_mode);
}

void floating_tool_rail::set_brush_size(int size) {
    m_brush_size = std::clamp(size, 2, 160);
    if (m_tool != StudioTool::Wand && m_size_slider && m_size_val) {
        m_size_slider->blockSignals(true);
        m_size_slider->setValue(m_brush_size);
        m_size_slider->blockSignals(false);
        m_size_val->setText(QString::number(m_brush_size));
    }
}

void floating_tool_rail::set_wand_tolerance(int tol) {
    m_wand_tolerance = std::clamp(tol, 0, 120);
    if (m_tool == StudioTool::Wand && m_size_slider && m_size_val) {
        m_size_slider->blockSignals(true);
        m_size_slider->setValue(m_wand_tolerance);
        m_size_slider->blockSignals(false);
        m_size_val->setText(QString("W %1").arg(m_wand_tolerance));
    }
}

void floating_tool_rail::adjust_brush_size(int delta) {
    if (m_tool == StudioTool::Wand) {
        m_wand_tolerance = std::clamp(m_wand_tolerance + delta, 0, 120);
        m_size_slider->setValue(m_wand_tolerance);
    }
    else {
        set_brush_size(m_brush_size + delta);
        emit brush_size_changed(m_brush_size);
    }
}

void floating_tool_rail::set_draw_color(const QColor& c) {
    m_draw_color = c;
    apply_theme();
}

void floating_tool_rail::update_context_controls() {
    if (!m_size_slider || !m_size_val) return;
    m_size_slider->blockSignals(true);
    if (m_tool == StudioTool::Wand) {
        m_size_slider->setRange(0, 120);
        m_size_slider->setValue(m_wand_tolerance);
        m_size_slider->setToolTip("Magic Wand Tolerance (0–120)");
        m_size_val->setText(QString("W %1").arg(m_wand_tolerance));
        m_size_val->setToolTip("Magic Wand Tolerance (0–120)");
    }
    else {
        m_size_slider->setRange(2, 160);
        m_size_slider->setValue(m_brush_size);
        m_size_slider->setToolTip("Brush Size (2–160 px)");
        m_size_val->setText(QString::number(m_brush_size));
        m_size_val->setToolTip("Brush Size (2–160 px)");
    }
    m_size_slider->blockSignals(false);
}

void floating_tool_rail::paintEvent(QPaintEvent*) {
    const StudioTheme& t = theme_manager::instance().current();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    // Subtle lifted outer shadow ring
    QColor outer_shadow(0, 0, 0, t.is_light ? 20 : 72);
    p.setPen(Qt::NoPen);
    p.setBrush(outer_shadow);
    p.drawRoundedRect(QRectF(0.0, 1.0, width(), height() - 1.0), 13.0, 13.0);

    // Clean flat elevated capsule with crisp 1px border
    QColor bg = t.bg_elevated;
    bg.setAlpha(t.is_light ? 248 : 244);
    p.setBrush(bg);
    p.setPen(QPen(t.border_strong, 1.0));
    p.drawRoundedRect(QRectF(0.5, 0.5, width() - 1.0, height() - 2.0), 12.0, 12.0);
}
