#include "studio_canvas.h"
#include "welcome_3d_widget.h"
#include "src/core/image_ops/cv_painter.h"
#include "src/core/state/history_stack.h"
#include "src/core/state/session_data.h"
#include "src/ui/models/text_shaper.h"
#include "src/ui/theme/icons.h"

#include <QApplication>
#include <QCursor>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QEasingCurve>
#include <QEvent>
#include <QFileInfo>
#include <QFontMetrics>
#include <QGraphicsDropShadowEffect>
#include <QGraphicsOpacityEffect>
#include <QKeyEvent>
#include <QLabel>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPolygon>
#include <QResizeEvent>
#include <QUrl>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>

studio_canvas::studio_canvas(QWidget* parent) : QWidget(parent) {
    setAcceptDrops(true);
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setMinimumSize(420, 320);

    // Interactive OpenGL 3.3 Core 2B welcome stage (stopped & hidden when a page is loaded)
    m_welcome_3d = new welcome_3d_widget(this);
    connect(m_welcome_3d, &welcome_3d_widget::gl_failed, this, [this]() {
        m_welcome_gl_failed = true;
        if (m_welcome_3d) {
            m_welcome_3d->set_active(false);
            m_welcome_3d->hide();
        }
        update();
    });

    m_tool_rail = new floating_tool_rail(this);
    m_hud = new canvas_hud(this);
    m_minimap = new minimap_rail(this);

    m_tool_rail->installEventFilter(this);
    m_hud->installEventFilter(this);

    m_action_mode = m_tool_rail->action_mode();
    connect(m_tool_rail, &floating_tool_rail::tool_changed, this, [this](StudioTool t) {
        if (!m_drawing) {
            m_live_mask.release();
            m_live_color_qimg = QImage();
            m_color_dirty_roi = cv::Rect();
        }
        m_tool = t;
        setCursor((t == StudioTool::Hand) ? Qt::OpenHandCursor : Qt::CrossCursor);
        update();
    });
    connect(m_tool_rail, &floating_tool_rail::action_mode_changed, this, [this](ToolActionMode mode) {
        if (!m_drawing) {
            m_live_mask.release();
            m_live_paint_mask.release();
            m_live_color_qimg = QImage();
            m_color_dirty_roi = cv::Rect();
        }
        m_action_mode = mode;
        update();
    });
    connect(m_tool_rail, &floating_tool_rail::brush_size_changed, this, [this](int) { update(); });
    connect(m_tool_rail, &floating_tool_rail::draw_color_changed, this, [this](const QColor&) { update(); });

    connect(m_hud, &canvas_hud::fit_requested, this, &studio_canvas::zoom_fit);
    connect(m_hud, &canvas_hud::zoom_in_requested, this, &studio_canvas::zoom_in);
    connect(m_hud, &canvas_hud::zoom_out_requested, this, &studio_canvas::zoom_out);
    connect(m_hud, &canvas_hud::mask_visibility_toggled, this, &studio_canvas::set_show_mask);
    connect(m_hud, &canvas_hud::boxes_visibility_toggled, this, &studio_canvas::set_show_boxes);
    connect(m_hud, &canvas_hud::text_visibility_toggled, this, &studio_canvas::set_show_text);
    connect(m_hud, &canvas_hud::wipe_curtain_toggled, this, &studio_canvas::set_wipe_curtain);

    connect(m_minimap, &minimap_rail::jump_normalized, this, [this](QPointF norm) {
        if (!m_session || !m_session->has_active_image()) return;
        const cv::Size sz = m_session->get_image_size();
        const QPointF img_pt(norm.x() * sz.width, norm.y() * sz.height);
        m_pan = QPointF(width() * 0.5 - img_pt.x() * m_zoom,
                        height() * 0.5 - img_pt.y() * m_zoom);
        sync_minimap();
        update();
    });

    m_pan_anim = new QVariantAnimation(this);
    m_pan_anim->setDuration(260);
    m_pan_anim->setEasingCurve(QEasingCurve::OutCubic);
    connect(m_pan_anim, &QVariantAnimation::valueChanged, this, [this](const QVariant& v) {
        const qreal k = v.toReal();
        m_pan = m_pan_anim_start + (m_pan_anim_end - m_pan_anim_start) * k;
        sync_minimap();
        update();
    });

    build_welcome_buttons();
    setup_bar_reveal();

    // Brief ink celebration burst timer (stopped unless bursting)
    m_anim_timer = new QTimer(this);
    m_anim_timer->setInterval(16);
    connect(m_anim_timer, &QTimer::timeout, this, [this]() {
        if (m_burst_alpha > 0.0) {
            m_burst_alpha = std::max(0.0, m_burst_alpha - 0.025);
            if (m_burst_alpha <= 0.0) m_anim_timer->stop();
            update();
        }
        else {
            m_anim_timer->stop();
        }
    });

    connect(&theme_manager::instance(), &theme_manager::theme_changed, this, [this]() {
        rebuild_grid_tile();
        apply_welcome_theme();
        update();
    });

    m_tool_rail->hide();
    m_hud->hide();
    m_minimap->hide();
    rebuild_grid_tile();
    apply_welcome_theme();
    sync_welcome_visibility();
    layout_overlays();
}

void studio_canvas::build_welcome_buttons() {
    auto make_corner_btn = [this](const QString& label) -> QPushButton* {
        auto* btn = new QPushButton(label, this);
        btn->setObjectName("WelcomeCornerBtn");
        btn->setFixedHeight(36);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setIconSize(QSize(15, 15));

        auto* shadow = new QGraphicsDropShadowEffect(btn);
        shadow->setBlurRadius(16);
        shadow->setOffset(0, 3);
        shadow->setColor(QColor(0, 0, 0, 70));
        btn->setGraphicsEffect(shadow);
        return btn;
    };

    m_btn_import_folder = make_corner_btn("  Import Folder");
    connect(m_btn_import_folder, &QPushButton::clicked, this, &studio_canvas::open_folder_requested);

    m_btn_import_image = make_corner_btn("  Import Image");
    connect(m_btn_import_image, &QPushButton::clicked, this, &studio_canvas::open_files_requested);

    m_welcome_caption = new QLabel("Drop images or a folder anywhere  ·  Grab, toss, or right-click 2B", this);
    m_welcome_caption->setObjectName("WelcomeStageCaption");
    m_welcome_caption->setAlignment(Qt::AlignCenter);
    m_welcome_caption->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    m_welcome_caption->setAcceptDrops(false);
}

void studio_canvas::setup_bar_reveal() {
    m_left_opacity = new QGraphicsOpacityEffect(m_tool_rail);
    m_left_opacity->setOpacity(0.0);
    m_tool_rail->setGraphicsEffect(m_left_opacity);

    m_bottom_opacity = new QGraphicsOpacityEffect(m_hud);
    m_bottom_opacity->setOpacity(0.0);
    m_hud->setGraphicsEffect(m_bottom_opacity);

    m_left_anim = new QVariantAnimation(this);
    m_left_anim->setDuration(170);
    m_left_anim->setEasingCurve(QEasingCurve::OutCubic);
    connect(m_left_anim, &QVariantAnimation::valueChanged, this, [this](const QVariant& v) {
        const bool was_grip = (m_left_reveal < 0.05);
        m_left_reveal = v.toReal();
        apply_bar_reveal();
        if (was_grip != (m_left_reveal < 0.05)) {
            update(QRect(0, height() / 2 - 40, 20, 80));
        }
    });
    connect(m_left_anim, &QVariantAnimation::finished, this, [this]() {
        apply_bar_reveal();
        update(QRect(0, height() / 2 - 40, 20, 80));
    });

    m_bottom_anim = new QVariantAnimation(this);
    m_bottom_anim->setDuration(170);
    m_bottom_anim->setEasingCurve(QEasingCurve::OutCubic);
    connect(m_bottom_anim, &QVariantAnimation::valueChanged, this, [this](const QVariant& v) {
        const bool was_grip = (m_bottom_reveal < 0.05);
        m_bottom_reveal = v.toReal();
        apply_bar_reveal();
        if (was_grip != (m_bottom_reveal < 0.05)) {
            update(QRect(width() / 2 - 40, height() - 20, 80, 20));
        }
    });
    connect(m_bottom_anim, &QVariantAnimation::finished, this, [this]() {
        apply_bar_reveal();
        update(QRect(width() / 2 - 40, height() - 20, 80, 20));
    });

    m_left_hide_timer = new QTimer(this);
    m_left_hide_timer->setSingleShot(true);
    m_left_hide_timer->setInterval(220);
    connect(m_left_hide_timer, &QTimer::timeout, this, [this]() {
        if (!m_bars_force_visible && m_tool_rail && !m_tool_rail->underMouse() && !is_widget_busy(m_tool_rail)) {
            set_left_revealed(false, true);
        }
    });

    m_bottom_hide_timer = new QTimer(this);
    m_bottom_hide_timer->setSingleShot(true);
    m_bottom_hide_timer->setInterval(220);
    connect(m_bottom_hide_timer, &QTimer::timeout, this, [this]() {
        if (!m_bars_force_visible && !m_filmstrip_pinned && m_hud && !m_hud->underMouse() && !is_widget_busy(m_hud)) {
            set_bottom_revealed(false, true);
        }
    });
}

void studio_canvas::apply_welcome_theme() {
    const StudioTheme& t = theme_manager::instance().current();

    const QString btn_qss = QString(
        "QPushButton#WelcomeCornerBtn {"
        "  background: %1; color: %2; border: 1px solid %3; border-radius: 9px;"
        "  padding: 0 15px; font-size: 12px; font-weight: 600;"
        "}"
        "QPushButton#WelcomeCornerBtn:hover {"
        "  background: %4; border-color: %5;"
        "}"
        "QPushButton#WelcomeCornerBtn:pressed {"
        "  background: %6; border-color: %5;"
        "}")
        .arg(t.bg_elevated.name(),
             t.text_primary.name(),
             t.border_strong.name(),
             t.bg_hover.name(),
             t.accent_redraw.name(),
             t.bg_pressed.name());

    const QColor sh_col(0, 0, 0, t.is_light ? 30 : 88);

    if (m_btn_import_folder) {
        m_btn_import_folder->setStyleSheet(btn_qss);
        m_btn_import_folder->setIcon(ui_icons::icon("folder", t.text_primary, 15));
        m_btn_import_folder->adjustSize();
        if (auto* sh = qobject_cast<QGraphicsDropShadowEffect*>(m_btn_import_folder->graphicsEffect())) {
            sh->setColor(sh_col);
        }
    }
    if (m_btn_import_image) {
        m_btn_import_image->setStyleSheet(btn_qss);
        m_btn_import_image->setIcon(ui_icons::icon("images", t.text_primary, 15));
        m_btn_import_image->adjustSize();
        if (auto* sh = qobject_cast<QGraphicsDropShadowEffect*>(m_btn_import_image->graphicsEffect())) {
            sh->setColor(sh_col);
        }
    }
    if (m_welcome_caption) {
        const QString pill_bg = t.is_light
            ? "rgba(255, 255, 255, 212)"
            : "rgba(18, 20, 26, 196)";
        const QString pill_border = t.is_light
            ? "rgba(0, 0, 0, 28)"
            : "rgba(255, 255, 255, 26)";
        m_welcome_caption->setStyleSheet(QString(
            "QLabel#WelcomeStageCaption {"
            "  background: %1; color: %2; font-size: 12px;"
            "  font-weight: 500; letter-spacing: 0.3px;"
            "  border: 1px solid %3; border-radius: 13px;"
            "  padding: 4px 16px;"
            "}")
            .arg(pill_bg, t.text_secondary.name(), pill_border));
        m_welcome_caption->adjustSize();
    }
    layout_overlays();
}

void studio_canvas::sync_welcome_visibility() {
    const bool has_img = m_session && m_session->has_active_image();
    const bool show_welcome = !has_img;

    if (m_welcome_3d) {
        const bool show_gl = show_welcome && !m_welcome_gl_failed;
        m_welcome_3d->set_active(show_gl);
        m_welcome_3d->setVisible(show_gl);
    }
    if (m_btn_import_folder) m_btn_import_folder->setVisible(show_welcome);
    if (m_btn_import_image)  m_btn_import_image->setVisible(show_welcome);
    if (m_welcome_caption)   m_welcome_caption->setVisible(show_welcome);
}

void studio_canvas::rebuild_grid_tile() {
    const StudioTheme& t = theme_manager::instance().current();
    constexpr qreal kDpr = 2.0;
    const int step = m_screentone_grid ? 16 : 26;
    const int px = static_cast<int>(step * kDpr);

    QPixmap tile(px, px);
    tile.setDevicePixelRatio(kDpr);
    tile.fill(t.canvas_bg);

    QPainter tp(&tile);
    tp.setRenderHint(QPainter::Antialiasing, true);
    tp.setPen(Qt::NoPen);
    tp.setBrush(t.canvas_grid);
    if (m_screentone_grid) {
        // Fine staggered halftone screentone dot tile (16x16 logical)
        tp.drawEllipse(QPointF(4.0, 4.0), 1.1, 1.1);
        tp.drawEllipse(QPointF(12.0, 12.0), 1.1, 1.1);
    }
    else {
        tp.drawEllipse(QPointF(step * 0.5, step * 0.5), 1.0, 1.0);
    }
    tp.end();
    m_grid_tile = tile;
}

void studio_canvas::set_core(session_data* session, history_stack* history, scanlation_doc* doc) {
    m_session = session;
    m_history = history;
    m_doc = doc;

    if (m_doc) {
        connect(m_doc, &scanlation_doc::items_changed, this, [this]() {
            sync_minimap();
            update();
        });
        connect(m_doc, &scanlation_doc::selection_changed, this, [this](int) {
            sync_minimap();
            update();
        });
        connect(m_doc, &scanlation_doc::focus_item_requested, this, [this](int id) {
            if (!m_doc) return;
            if (const BubbleItem* b = m_doc->find(id)) {
                focus_on_rect(b->rect, true);
            }
        });
    }
}

void studio_canvas::set_phase(StudioPhase phase) {
    m_phase = phase;
    m_tool_rail->set_phase(phase);
    update();
}

void studio_canvas::set_screentone_grid(bool enabled) {
    if (m_screentone_grid == enabled && !m_grid_tile.isNull()) return;
    m_screentone_grid = enabled;
    rebuild_grid_tile();
    update();
}

void studio_canvas::on_page_loaded(int current_one_based, int total_pages) {
    m_drawing = false;
    m_live_mask.release();
    m_stroke_before_mask.release();
    m_stroke_before_img.release();
    m_live_paint_mask.release();
    m_live_color_qimg = QImage();
    m_color_dirty_roi = cv::Rect();

    const bool has_img = m_session && m_session->has_active_image();
    sync_welcome_visibility();
    m_minimap->setVisible(has_img && m_hud_visible);

    if (!has_img) {
        m_cached_original = QImage();
        m_tool_rail->hide();
        m_hud->hide();
        layout_overlays();
        update();
        return;
    }

    // Stop brief ink burst timer if idle
    if (m_anim_timer && m_burst_alpha <= 0.0) m_anim_timer->stop();

    // Cache original image for Before / After Split View
    const cv::Mat orig = m_session->get_original_image();
    if (!orig.empty()) {
        if (orig.channels() == 4) {
            m_cached_original = QImage(orig.data, orig.cols, orig.rows, static_cast<int>(orig.step), QImage::Format_RGBA8888).copy();
        }
        else {
            m_cached_original = QImage(orig.data, orig.cols, orig.rows, static_cast<int>(orig.step), QImage::Format_RGB888).copy();
        }
    }

    const cv::Size sz = m_session->get_image_size();
    m_hud->set_page_info(current_one_based, total_pages, QSize(sz.width, sz.height));
    m_minimap->set_page_image(m_session->get_display_image());

    // Set initial auto-hide bar reveal state
    m_left_anim->stop();
    m_bottom_anim->stop();
    m_left_hide_timer->stop();
    m_bottom_hide_timer->stop();
    m_left_target = m_bars_force_visible;
    m_bottom_target = m_bars_force_visible || m_filmstrip_pinned;
    m_left_reveal = m_left_target ? 1.0 : 0.0;
    m_bottom_reveal = m_bottom_target ? 1.0 : 0.0;

    zoom_fit();
    layout_overlays();
    sync_minimap();
    update();
}

void studio_canvas::clear_page() {
    m_drawing = false;
    m_live_mask.release();
    m_stroke_before_mask.release();
    m_stroke_before_img.release();
    m_live_paint_mask.release();
    m_live_color_qimg = QImage();
    m_color_dirty_roi = cv::Rect();
    m_cached_original = QImage();

    m_left_anim->stop();
    m_bottom_anim->stop();
    m_left_hide_timer->stop();
    m_bottom_hide_timer->stop();
    m_left_reveal = 0.0;
    m_bottom_reveal = 0.0;
    m_left_target = false;
    m_bottom_target = false;

    sync_welcome_visibility();
    m_tool_rail->hide();
    m_hud->hide();
    m_minimap->set_page_image(QImage());
    m_minimap->set_bubbles({}, -1);
    m_minimap->hide();

    layout_overlays();
    update();
}

void studio_canvas::set_hud_visible(bool visible) {
    m_hud_visible = visible;
    const bool has_img = m_session && m_session->has_active_image();
    m_minimap->setVisible(has_img && visible);
    if (!visible) {
        m_left_hide_timer->stop();
        m_bottom_hide_timer->stop();
        m_left_anim->stop();
        m_bottom_anim->stop();
    }
    layout_overlays();
    update();
}

void studio_canvas::set_filmstrip_pinned(bool pinned) {
    m_filmstrip_pinned = pinned;
    const bool has_img = m_session && m_session->has_active_image();
    if (!has_img || !m_hud_visible) return;

    if (m_filmstrip_pinned) {
        m_bottom_hide_timer->stop();
        set_bottom_revealed(true, true);
    }
    else if (!m_bars_force_visible) {
        update_bar_hover_state(QPointF(mapFromGlobal(QCursor::pos())));
    }
}

void studio_canvas::set_bars_force_visible(bool force) {
    m_bars_force_visible = force;
    m_left_hide_timer->stop();
    m_bottom_hide_timer->stop();
    m_left_anim->stop();
    m_bottom_anim->stop();

    if (force) {
        m_left_target = true;
        m_bottom_target = true;
        m_left_reveal = 1.0;
        m_bottom_reveal = 1.0;
    }
    else {
        m_left_target = false;
        m_bottom_target = m_filmstrip_pinned;
        m_left_reveal = 0.0;
        m_bottom_reveal = m_filmstrip_pinned ? 1.0 : 0.0;
    }
    layout_overlays();
    update();
}

void studio_canvas::set_temp_hand(bool active) {
    m_temp_hand = active;
    setCursor(active ? Qt::OpenHandCursor : ((m_tool == StudioTool::Hand) ? Qt::OpenHandCursor : Qt::CrossCursor));
}

void studio_canvas::zoom_fit() {
    if (!m_session || !m_session->has_active_image()) return;
    const cv::Size sz = m_session->get_image_size();
    if (sz.width <= 0 || sz.height <= 0) return;

    const double aspect = static_cast<double>(sz.height) / sz.width;
    if (aspect >= 2.2) {
        // Tall vertical strip: fit cleanly to a comfortable reading width starting at top
        const double avail_w = std::max(180.0, std::min(static_cast<double>(width()) - 140.0, 820.0));
        m_zoom = std::clamp(avail_w / sz.width, 0.15, 3.0);
        m_pan = QPointF((width() - sz.width * m_zoom) * 0.5, 24.0);
    }
    else {
        // Standard page: fit cleanly centered inside the viewport
        const double avail_w = std::max(120.0, width() - 96.0);
        const double avail_h = std::max(120.0, height() - 88.0);
        m_zoom = std::clamp(std::min(avail_w / sz.width, avail_h / sz.height), 0.08, 4.0);
        m_pan = QPointF((width() - sz.width * m_zoom) * 0.5,
                        (height() - sz.height * m_zoom) * 0.5);
    }
    update_hud_zoom();
    sync_minimap();
    update();
}

void studio_canvas::zoom_in() {
    if (!m_session || !m_session->has_active_image()) return;
    const QPointF center(width() * 0.5, height() * 0.5);
    const QPointF img_c = screen_to_image(center);
    m_zoom = std::clamp(m_zoom * 1.18, 0.08, 12.0);
    m_pan = center - img_c * m_zoom;
    update_hud_zoom();
    sync_minimap();
    update();
}

void studio_canvas::zoom_out() {
    if (!m_session || !m_session->has_active_image()) return;
    const QPointF center(width() * 0.5, height() * 0.5);
    const QPointF img_c = screen_to_image(center);
    m_zoom = std::clamp(m_zoom / 1.18, 0.08, 12.0);
    m_pan = center - img_c * m_zoom;
    update_hud_zoom();
    sync_minimap();
    update();
}

void studio_canvas::focus_on_rect(const QRectF& img_rect, bool animate) {
    if (!m_session || !m_session->has_active_image() || img_rect.isEmpty()) return;
    const QPointF target_pan(
        width() * 0.5 - img_rect.center().x() * m_zoom,
        height() * 0.48 - img_rect.center().y() * m_zoom);
    if (!animate) {
        m_pan = target_pan;
        sync_minimap();
        update();
        return;
    }
    m_pan_anim->stop();
    m_pan_anim_start = m_pan;
    m_pan_anim_end = target_pan;
    m_pan_anim->setStartValue(0.0);
    m_pan_anim->setEndValue(1.0);
    m_pan_anim->start();
}

void studio_canvas::set_show_mask(bool v) {
    m_show_mask = v;
    m_hud->set_layer_states(m_show_mask, m_show_boxes, m_show_text, m_wipe_active);
    update();
}

void studio_canvas::set_show_boxes(bool v) {
    m_show_boxes = v;
    m_hud->set_layer_states(m_show_mask, m_show_boxes, m_show_text, m_wipe_active);
    update();
}

void studio_canvas::set_show_text(bool v) {
    m_show_text = v;
    m_hud->set_layer_states(m_show_mask, m_show_boxes, m_show_text, m_wipe_active);
    update();
}

void studio_canvas::set_wipe_curtain(bool active) {
    m_wipe_active = active;
    m_hud->set_layer_states(m_show_mask, m_show_boxes, m_show_text, m_wipe_active);
    update();
}

void studio_canvas::trigger_ink_burst() {
    m_burst_alpha = 1.0;
    if (m_anim_timer && !m_anim_timer->isActive()) m_anim_timer->start();
    update();
}

void studio_canvas::update_hud_zoom() {
    m_hud->set_zoom_percent(static_cast<int>(std::round(m_zoom * 100.0)));
}

void studio_canvas::sync_minimap() {
    if (!m_session || !m_session->has_active_image()) return;
    const cv::Size sz = m_session->get_image_size();
    if (sz.width <= 0 || sz.height <= 0) return;

    const QPointF tl = screen_to_image(QPointF(0, 0));
    const QPointF br = screen_to_image(QPointF(width(), height()));
    const QRectF norm(
        tl.x() / sz.width,
        tl.y() / sz.height,
        (br.x() - tl.x()) / sz.width,
        (br.y() - tl.y()) / sz.height);
    m_minimap->set_viewport_normalized(norm);
    if (m_doc) m_minimap->set_bubbles(m_doc->items(), m_doc->selected_id());
}

bool studio_canvas::is_widget_busy(const QWidget* w) const {
    if (!w) return false;
    if (QWidget* grabber = QWidget::mouseGrabber()) {
        if (grabber == w || w->isAncestorOf(grabber)) return true;
    }
    if (QApplication::activeModalWidget() != nullptr) return true;
    return false;
}

void studio_canvas::set_left_revealed(bool reveal, bool animate) {
    m_left_target = reveal;
    const qreal target = reveal ? 1.0 : 0.0;
    if (!animate) {
        m_left_anim->stop();
        m_left_reveal = target;
        apply_bar_reveal();
        update(QRect(0, height() / 2 - 40, 20, 80));
        return;
    }
    if (std::abs(m_left_reveal - target) < 0.005) {
        m_left_reveal = target;
        apply_bar_reveal();
        return;
    }
    if (reveal && m_session && m_session->has_active_image() && m_hud_visible) {
        m_tool_rail->show();
        m_tool_rail->raise();
    }
    m_left_anim->stop();
    m_left_anim->setStartValue(m_left_reveal);
    m_left_anim->setEndValue(target);
    m_left_anim->start();
}

void studio_canvas::set_bottom_revealed(bool reveal, bool animate) {
    m_bottom_target = reveal;
    const qreal target = reveal ? 1.0 : 0.0;
    if (!animate) {
        m_bottom_anim->stop();
        m_bottom_reveal = target;
        apply_bar_reveal();
        update(QRect(width() / 2 - 40, height() - 20, 80, 20));
        return;
    }
    if (std::abs(m_bottom_reveal - target) < 0.005) {
        m_bottom_reveal = target;
        apply_bar_reveal();
        return;
    }
    if (reveal && m_session && m_session->has_active_image() && m_hud_visible) {
        m_hud->show();
        m_hud->raise();
    }
    m_bottom_anim->stop();
    m_bottom_anim->setStartValue(m_bottom_reveal);
    m_bottom_anim->setEndValue(target);
    m_bottom_anim->start();
}

void studio_canvas::update_bar_hover_state(const QPointF& canvas_pos) {
    const bool has_img = m_session && m_session->has_active_image();
    if (!has_img || !m_hud_visible) return;

    if (m_bars_force_visible) {
        m_left_hide_timer->stop();
        m_bottom_hide_timer->stop();
        set_left_revealed(true, false);
        set_bottom_revealed(true, false);
        return;
    }

    // Do not interrupt active brush strokes or canvas drags with pop-in bars
    const bool active_canvas_drag = m_drawing || m_panning || m_dragging_wipe
        || m_resizing_brush || m_drag_bubble_id >= 0 || m_creating_box;
    if (active_canvas_drag) return;

    const bool inside_canvas = rect().contains(canvas_pos.toPoint());

    // Left tool rail hover / hysteresis zone
    const bool left_busy = is_widget_busy(m_tool_rail);
    const bool left_hover = (m_tool_rail && m_tool_rail->underMouse()) || left_busy;
    const bool want_left = left_hover
        || (inside_canvas && (m_left_target ? (canvas_pos.x() <= 84.0) : (canvas_pos.x() <= 34.0)));
    if (want_left) {
        m_left_hide_timer->stop();
        if (!m_left_target || m_left_reveal < 0.99) set_left_revealed(true, true);
    }
    else if (m_left_target && !m_left_hide_timer->isActive()) {
        m_left_hide_timer->start();
    }

    // Bottom HUD hover / hysteresis zone
    const bool bottom_busy = is_widget_busy(m_hud);
    const bool bottom_hover = (m_hud && m_hud->underMouse()) || bottom_busy;
    const bool want_bottom = m_filmstrip_pinned || bottom_hover
        || (inside_canvas && (m_bottom_target ? (canvas_pos.y() >= height() - 84.0) : (canvas_pos.y() >= height() - 36.0)));
    if (want_bottom) {
        m_bottom_hide_timer->stop();
        if (!m_bottom_target || m_bottom_reveal < 0.99) set_bottom_revealed(true, true);
    }
    else if (m_bottom_target && !m_bottom_hide_timer->isActive()) {
        m_bottom_hide_timer->start();
    }
}

void studio_canvas::apply_bar_reveal() {
    const bool bars_enabled = m_session && m_session->has_active_image() && m_hud_visible;

    if (m_tool_rail) {
        m_tool_rail->adjustSize();
        const int rw = m_tool_rail->width();
        const int ry = std::max(14, (height() - m_tool_rail->height()) / 2 - 12);
        const int hidden_x = -rw - 10;
        const int shown_x = 14;
        const int rx = static_cast<int>(std::round(hidden_x + (shown_x - hidden_x) * m_left_reveal));
        m_tool_rail->move(rx, ry);
        if (m_left_opacity) m_left_opacity->setOpacity(m_left_reveal);
        m_tool_rail->setVisible(bars_enabled && m_left_reveal > 0.01);
    }

    if (m_hud) {
        m_hud->adjustSize();
        const int hw = m_hud->width();
        const int hh = m_hud->height();
        const int hx = (width() - hw) / 2;
        const int hidden_y = height() + 10;
        const int shown_y = height() - hh - 14;
        const int hy = static_cast<int>(std::round(hidden_y + (shown_y - hidden_y) * m_bottom_reveal));
        m_hud->move(hx, hy);
        if (m_bottom_opacity) m_bottom_opacity->setOpacity(m_bottom_reveal);
        m_hud->setVisible(bars_enabled && m_bottom_reveal > 0.01);
    }
}

void studio_canvas::layout_overlays() {
    if (m_welcome_3d) {
        m_welcome_3d->setGeometry(rect());
        m_welcome_3d->lower();
    }
    if (m_btn_import_folder) {
        m_btn_import_folder->adjustSize();
        m_btn_import_folder->move(20, 18);
        m_btn_import_folder->raise();
    }
    if (m_btn_import_image) {
        m_btn_import_image->adjustSize();
        m_btn_import_image->move(width() - m_btn_import_image->width() - 20, 18);
        m_btn_import_image->raise();
    }
    if (m_welcome_caption) {
        m_welcome_caption->adjustSize();
        const int cw = std::min(std::max(180, width() - 40), std::max(m_welcome_caption->width() + 8, 350));
        const int ch = std::max(26, m_welcome_caption->sizeHint().height());
        m_welcome_caption->setGeometry((width() - cw) / 2, height() - ch - 14, cw, ch);
        m_welcome_caption->raise();
    }

    apply_bar_reveal();

    if (m_minimap) {
        int mh = 112;
        if (m_session && m_session->has_active_image()) {
            const cv::Size sz = m_session->get_image_size();
            if (sz.width > 0 && sz.height > 0) {
                const double ar = static_cast<double>(sz.height) / sz.width;
                const int natural_h = static_cast<int>(std::round(42.0 * ar)) + 20;
                mh = std::clamp(natural_h, 88, std::clamp(height() - 120, 160, 410));
            }
        }
        m_minimap->setFixedHeight(mh);
        m_minimap->move(width() - m_minimap->width() - 14, (height() - mh) / 2 - 12);
    }
}

bool studio_canvas::eventFilter(QObject* watched, QEvent* event) {
    if (watched == m_tool_rail || watched == m_hud) {
        switch (event->type()) {
        case QEvent::Enter:
        case QEvent::HoverEnter:
        case QEvent::MouseMove:
            if (m_session && m_session->has_active_image() && m_hud_visible) {
                if (watched == m_tool_rail) {
                    m_left_hide_timer->stop();
                    if (!m_left_target || m_left_reveal < 0.99) set_left_revealed(true, true);
                }
                else if (watched == m_hud) {
                    m_bottom_hide_timer->stop();
                    if (!m_bottom_target || m_bottom_reveal < 0.99) set_bottom_revealed(true, true);
                }
            }
            break;
        case QEvent::Leave:
        case QEvent::HoverLeave:
            update_bar_hover_state(QPointF(mapFromGlobal(QCursor::pos())));
            break;
        case QEvent::Resize:
            apply_bar_reveal();
            break;
        default:
            break;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void studio_canvas::leaveEvent(QEvent* event) {
    QWidget::leaveEvent(event);
    m_cursor_pos = QPointF(-1000, -1000);
    if (m_session && m_session->has_active_image() && m_hud_visible && !m_bars_force_visible) {
        if (m_left_target && !m_tool_rail->underMouse() && !is_widget_busy(m_tool_rail)) {
            if (!m_left_hide_timer->isActive()) m_left_hide_timer->start();
        }
        if (m_bottom_target && !m_filmstrip_pinned && !m_hud->underMouse() && !is_widget_busy(m_hud)) {
            if (!m_bottom_hide_timer->isActive()) m_bottom_hide_timer->start();
        }
    }
    if (m_tool == StudioTool::Brush || m_tool == StudioTool::Eraser || m_tool == StudioTool::Color) {
        update();
    }
}

void studio_canvas::keyPressEvent(QKeyEvent* event) {
    if ((event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) && m_doc) {
        const int sel = m_doc->selected_id();
        if (sel >= 0) {
            if (const BubbleItem* b = m_doc->find(sel)) {
                if (!b->locked) {
                    m_drag_bubble_id = -1;
                    m_doc->remove_item(sel);
                    emit bubble_deleted(sel);
                    update();
                    event->accept();
                    return;
                }
            }
        }
    }
    QWidget::keyPressEvent(event);
}

void studio_canvas::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    layout_overlays();
    sync_minimap();
}

QPointF studio_canvas::screen_to_image(const QPointF& pt) const {
    return (pt - m_pan) / std::max(0.01, m_zoom);
}

QPointF studio_canvas::image_to_screen(const QPointF& pt) const {
    return m_pan + pt * m_zoom;
}

QRectF studio_canvas::image_to_screen(const QRectF& r) const {
    return QRectF(image_to_screen(r.topLeft()), r.size() * m_zoom);
}

int studio_canvas::hit_test_bubble(const QPointF& img_pt, bool& out_resize_handle) const {
    out_resize_handle = false;
    if (!m_doc) return -1;
    const auto items = m_doc->items();
    const double handle_r = 12.0 / std::max(0.1, m_zoom);

    for (int i = items.size() - 1; i >= 0; --i) {
        const BubbleItem& b = items[i];
        if (!b.visible) continue;
        const QRectF handle(b.rect.right() - handle_r, b.rect.bottom() - handle_r, handle_r * 2.0, handle_r * 2.0);
        if (handle.contains(img_pt)) {
            out_resize_handle = true;
            return b.id;
        }
        if (b.rect.contains(img_pt)) return b.id;
    }
    return -1;
}

void studio_canvas::wheelEvent(QWheelEvent* event) {
    if (!m_session || !m_session->has_active_image()) return;
    const double delta = event->angleDelta().y();
    if (event->modifiers() & Qt::ControlModifier) {
        const QPointF pos = event->position();
        const QPointF before = screen_to_image(pos);
        const double factor = (delta > 0) ? 1.14 : (1.0 / 1.14);
        m_zoom = std::clamp(m_zoom * factor, 0.08, 12.0);
        m_pan = pos - before * m_zoom;
        update_hud_zoom();
    }
    else {
        if (event->modifiers() & Qt::ShiftModifier) {
            m_pan.rx() += delta * 0.65;
        }
        else {
            m_pan.ry() += delta * 0.85;
        }
    }
    sync_minimap();
    update();
}

void studio_canvas::mousePressEvent(QMouseEvent* event) {
    if (!m_session || !m_session->has_active_image()) return;
    setFocus(Qt::MouseFocusReason);

    m_last_mouse = event->position();
    const QPointF img_pt = screen_to_image(m_last_mouse);

    // Alt + Right-Click drag: live brush diameter resize
    if (event->button() == Qt::RightButton && (event->modifiers() & Qt::AltModifier)) {
        m_resizing_brush = true;
        m_brush_resize_origin = m_last_mouse;
        m_brush_resize_start_size = m_tool_rail->brush_size();
        return;
    }

    // Middle mouse or Hand / Space pan
    if (event->button() == Qt::MiddleButton || m_temp_hand || m_tool == StudioTool::Hand) {
        m_panning = true;
        setCursor(Qt::ClosedHandCursor);
        return;
    }

    if (event->button() != Qt::LeftButton) return;

    // Before/After Wipe Curtain handle hit-test
    if (m_wipe_active) {
        const cv::Size sz = m_session->get_image_size();
        const QRectF page_scr = image_to_screen(QRectF(0, 0, sz.width, sz.height));
        const qreal wipe_x = page_scr.left() + page_scr.width() * m_wipe_ratio;
        if (std::abs(m_last_mouse.x() - wipe_x) < 16.0 && m_last_mouse.y() >= page_scr.top() && m_last_mouse.y() <= page_scr.bottom()) {
            m_dragging_wipe = true;
            setCursor(Qt::SplitHCursor);
            return;
        }
    }

    // Eyedropper
    if (m_tool == StudioTool::Pipette) {
        const cv::Mat img = m_session->get_current_image();
        const int px = static_cast<int>(img_pt.x());
        const int py = static_cast<int>(img_pt.y());
        if (px >= 0 && px < img.cols && py >= 0 && py < img.rows) {
            QColor picked;
            if (img.channels() == 4) {
                const cv::Vec4b v = img.at<cv::Vec4b>(py, px);
                picked = QColor(v[0], v[1], v[2]);
            }
            else {
                const cv::Vec3b v = img.at<cv::Vec3b>(py, px);
                picked = QColor(v[0], v[1], v[2]);
            }
            m_tool_rail->set_draw_color(picked);
            emit eyedropper_picked(picked);
        }
        return;
    }

    // Select / Move / Resize Regions & Text Layers
    if (m_tool == StudioTool::Select) {
        bool resize = false;
        const int hit = hit_test_bubble(img_pt, resize);
        if (m_doc) {
            m_doc->select_item(hit, false);
            if (hit >= 0) {
                if (const BubbleItem* b = m_doc->find(hit)) {
                    if (!b->locked) {
                        m_drag_bubble_id = hit;
                        m_drag_bubble_resize = resize;
                        m_drag_bubble_orig_rect = b->rect;
                        m_drag_bubble_start_img = img_pt;
                    }
                }
            }
        }
        update();
        return;
    }

    // Draw a new text region box
    if (m_tool == StudioTool::AddBox) {
        m_creating_box = true;
        m_rect_start_img = img_pt;
        m_rect_cur_img = img_pt;
        return;
    }

    // Magic Wand (Mask / Erase / Paint)
    if (m_tool == StudioTool::Wand) {
        if (m_action_mode == ToolActionMode::Paint) {
            apply_paint_wand(img_pt);
        }
        else {
            const bool erase = (m_action_mode == ToolActionMode::Erase);
            cv::Mat img = m_session->get_current_image();
            const int sx = static_cast<int>(img_pt.x());
            const int sy = static_cast<int>(img_pt.y());
            if (!img.empty() && sx >= 0 && sx < img.cols && sy >= 0 && sy < img.rows) {
                cv::Mat old_mask = m_session->get_current_mask();
                cv::Mat new_mask = old_mask.clone();
                cv::Mat rgb = img;
                if (img.channels() == 4) cv::cvtColor(img, rgb, cv::COLOR_RGBA2RGB);
                else if (img.channels() == 1) cv::cvtColor(img, rgb, cv::COLOR_GRAY2RGB);
                cv_painter::magic_wand(rgb, new_mask, QPoint(sx, sy),
                                       m_tool_rail->wand_tolerance(), erase);
                m_session->set_mask(new_mask);
                if (m_history) m_history->commit_mask_state(old_mask, new_mask);
            }
        }
        update();
        return;
    }

    // Brush / Rect / Lasso (orthogonal to ToolActionMode: Mask / Erase / Paint)
    m_drawing = true;
    m_rect_start_img = img_pt;
    m_rect_cur_img = img_pt;
    m_lasso_pts_img.clear();
    m_lasso_pts_img.push_back(img_pt);

    if (m_tool == StudioTool::Brush || m_tool == StudioTool::Eraser || m_tool == StudioTool::Color) {
        const bool is_paint = (m_tool == StudioTool::Color) || (m_action_mode == ToolActionMode::Paint);
        const bool is_erase = (m_tool == StudioTool::Eraser) || (m_action_mode == ToolActionMode::Erase);
        if (is_paint) {
            m_stroke_before_img = m_session->get_current_image();
            m_live_paint_mask = cv::Mat::zeros(m_stroke_before_img.size(), CV_8UC1);
            const QImage disp = m_session->get_display_image();
            m_live_color_qimg = disp.convertToFormat(
                m_stroke_before_img.channels() == 4 ? QImage::Format_RGBA8888 : QImage::Format_RGB32);
            m_color_dirty_roi = cv::Rect();
            apply_color_brush_segment(img_pt, img_pt, false);
        }
        else {
            m_stroke_before_mask = m_session->get_current_mask();
            m_live_mask = m_stroke_before_mask.clone();
            apply_mask_brush_segment(img_pt, img_pt, is_erase);
        }
    }
    update();
}

void studio_canvas::mouseMoveEvent(QMouseEvent* event) {
    m_cursor_pos = event->position();
    if (!m_session || !m_session->has_active_image()) return;

    update_bar_hover_state(m_cursor_pos);

    const QPointF cur = event->position();
    const QPointF img_pt = screen_to_image(cur);

    if (m_resizing_brush) {
        const int delta = static_cast<int>((cur.x() - m_brush_resize_origin.x()) * 0.4);
        m_tool_rail->set_brush_size(m_brush_resize_start_size + delta);
        update();
        return;
    }

    if (m_dragging_wipe) {
        const cv::Size sz = m_session->get_image_size();
        const QRectF page_scr = image_to_screen(QRectF(0, 0, sz.width, sz.height));
        m_wipe_ratio = std::clamp((cur.x() - page_scr.left()) / std::max(1.0, page_scr.width()), 0.02, 0.98);
        update();
        return;
    }

    if (m_panning) {
        m_pan += (cur - m_last_mouse);
        m_last_mouse = cur;
        sync_minimap();
        update();
        return;
    }

    if (m_drag_bubble_id >= 0 && m_doc) {
        if (const BubbleItem* b = m_doc->find(m_drag_bubble_id)) {
            BubbleItem updated = *b;
            const QPointF delta = img_pt - m_drag_bubble_start_img;
            if (m_drag_bubble_resize) {
                updated.rect = QRectF(
                    m_drag_bubble_orig_rect.topLeft(),
                    QSizeF(std::max(36.0, m_drag_bubble_orig_rect.width() + delta.x()),
                           std::max(28.0, m_drag_bubble_orig_rect.height() + delta.y())));
            }
            else {
                updated.rect = m_drag_bubble_orig_rect.translated(delta);
            }
            m_doc->update_item(updated);
            update();
        }
        return;
    }

    if (m_creating_box) {
        m_rect_cur_img = img_pt;
        update();
        return;
    }

    if (m_drawing) {
        const QPointF prev_img = screen_to_image(m_last_mouse);
        if (m_tool == StudioTool::Brush || m_tool == StudioTool::Eraser || m_tool == StudioTool::Color) {
            const bool is_paint = (m_tool == StudioTool::Color) || (m_action_mode == ToolActionMode::Paint);
            const bool is_erase = (m_tool == StudioTool::Eraser) || (m_action_mode == ToolActionMode::Erase);
            if (is_paint) {
                apply_color_brush_segment(prev_img, img_pt, false);
            }
            else {
                apply_mask_brush_segment(prev_img, img_pt, is_erase);
            }
        }
        else if (m_tool == StudioTool::Rect) {
            m_rect_cur_img = img_pt;
        }
        else if (m_tool == StudioTool::Lasso) {
            m_lasso_pts_img.push_back(img_pt);
        }
        m_last_mouse = cur;
        update();
        return;
    }

    m_last_mouse = cur;
    if (m_tool == StudioTool::Brush || m_tool == StudioTool::Eraser || m_tool == StudioTool::Color) {
        update();
    }
}

void studio_canvas::mouseReleaseEvent(QMouseEvent* event) {
    if (m_resizing_brush) {
        if (event->button() == Qt::RightButton) {
            m_resizing_brush = false;
            update_bar_hover_state(event->position());
            update();
        }
        return;
    }
    if (m_dragging_wipe) {
        m_dragging_wipe = false;
        setCursor(Qt::CrossCursor);
        update_bar_hover_state(event->position());
        return;
    }
    if (m_panning) {
        m_panning = false;
        setCursor((m_temp_hand || m_tool == StudioTool::Hand) ? Qt::OpenHandCursor : Qt::CrossCursor);
        update_bar_hover_state(event->position());
        return;
    }
    if (m_drag_bubble_id >= 0) {
        m_drag_bubble_id = -1;
        update_bar_hover_state(event->position());
        return;
    }
    if (m_creating_box) {
        m_creating_box = false;
        const QRectF r = QRectF(m_rect_start_img, m_rect_cur_img).normalized();
        if (r.width() >= 24.0 && r.height() >= 20.0 && m_doc) {
            BubbleItem item;
            item.rect = r;
            item.region_class = RegionClass::TextBubble;
            item.bubble_type_id = "speech";
            item.style = scanlation_doc::style_for_bubble_type("speech");
            item.translated_text = "New bubble text";
            m_doc->add_item(item);
            m_tool_rail->set_tool(StudioTool::Select, true);
        }
        update_bar_hover_state(event->position());
        update();
        return;
    }

    if (!m_drawing || !m_session || event->button() != Qt::LeftButton) return;
    m_drawing = false;

    const bool is_paint = (m_tool == StudioTool::Color) || (m_action_mode == ToolActionMode::Paint);
    const bool is_erase = (m_tool == StudioTool::Eraser) || (m_action_mode == ToolActionMode::Erase);

    if (m_tool == StudioTool::Brush || m_tool == StudioTool::Eraser || m_tool == StudioTool::Color) {
        if (is_paint && !m_live_color_qimg.isNull()) {
            if (!m_color_dirty_roi.empty() && !m_stroke_before_img.empty()) {
                const cv::Rect roi = m_color_dirty_roi
                    & cv::Rect(0, 0, m_stroke_before_img.cols, m_stroke_before_img.rows);
                if (roi.width > 0 && roi.height > 0) {
                    const bool has_alpha = (m_stroke_before_img.channels() == 4);
                    const QImage sub = m_live_color_qimg
                        .copy(roi.x, roi.y, roi.width, roi.height)
                        .convertToFormat(has_alpha ? QImage::Format_RGBA8888 : QImage::Format_RGB888);
                    cv::Mat after_patch(
                        sub.height(), sub.width(),
                        has_alpha ? CV_8UC4 : CV_8UC3,
                        const_cast<uchar*>(sub.constBits()),
                        static_cast<size_t>(sub.bytesPerLine()));
                    cv::Mat after_owned = after_patch.clone();
                    const cv::Mat paint_mask_roi = (!m_live_paint_mask.empty() && m_live_paint_mask.size() == m_stroke_before_img.size())
                        ? m_live_paint_mask(roi).clone()
                        : cv::Mat();
                    const cv::Mat cur_cm = m_session->get_cleaned_mask();
                    const cv::Mat before_cm_roi = (!cur_cm.empty() && cur_cm.size() == m_stroke_before_img.size())
                        ? cur_cm(roi).clone()
                        : cv::Mat::zeros(roi.size(), CV_8UC1);
                    m_session->apply_cleaned_patch(roi, after_owned, paint_mask_roi, false);
                    const cv::Mat updated_cm = m_session->get_cleaned_mask();
                    const cv::Mat after_cm_roi = (!updated_cm.empty() && updated_cm.size() == m_stroke_before_img.size())
                        ? updated_cm(roi).clone()
                        : before_cm_roi;
                    if (m_history) {
                        m_history->commit_image_patch(roi, m_stroke_before_img(roi), after_owned, before_cm_roi, after_cm_roi);
                    }
                }
            }
            m_live_color_qimg = QImage();
            m_stroke_before_img.release();
            m_live_paint_mask.release();
            m_color_dirty_roi = cv::Rect();
        }
        else {
            if (m_history && !m_stroke_before_mask.empty() && !m_live_mask.empty()) {
                m_history->commit_mask_state(m_stroke_before_mask, m_live_mask);
            }
            m_stroke_before_mask.release();
            m_live_mask.release();
        }
    }
    else if (m_tool == StudioTool::Rect) {
        const QRectF r = QRectF(m_rect_start_img, m_rect_cur_img).normalized();
        if (r.width() >= 2.0 && r.height() >= 2.0) {
            if (is_paint) {
                apply_paint_rect(r);
            }
            else {
                cv::Mat old_mask = m_session->get_current_mask();
                cv::Mat new_mask = old_mask.clone();
                cv_painter::draw_rect(new_mask,
                    QPoint(static_cast<int>(r.left()), static_cast<int>(r.top())),
                    QPoint(static_cast<int>(r.right()), static_cast<int>(r.bottom())), is_erase);
                m_session->set_mask(new_mask);
                if (m_history) m_history->commit_mask_state(old_mask, new_mask);
            }
        }
    }
    else if (m_tool == StudioTool::Lasso && m_lasso_pts_img.size() >= 3) {
        if (is_paint) {
            apply_paint_lasso(m_lasso_pts_img);
        }
        else {
            cv::Mat old_mask = m_session->get_current_mask();
            cv::Mat new_mask = old_mask.clone();
            QPolygon pts;
            pts.reserve(static_cast<int>(m_lasso_pts_img.size()));
            for (const QPointF& p : m_lasso_pts_img) pts.append(QPoint(static_cast<int>(p.x()), static_cast<int>(p.y())));
            cv_painter::draw_lasso(new_mask, pts, is_erase);
            m_session->set_mask(new_mask);
            if (m_history) m_history->commit_mask_state(old_mask, new_mask);
        }
    }
    m_lasso_pts_img.clear();
    update_bar_hover_state(event->position());
    update();
}

void studio_canvas::apply_mask_brush_segment(const QPointF& a, const QPointF& b, bool erase) {
    if (!m_session || m_live_mask.empty()) return;
    const int thickness = std::max(2, m_tool_rail->brush_size());
    const QPoint p1(static_cast<int>(std::round(a.x())), static_cast<int>(std::round(a.y())));
    const QPoint p2(static_cast<int>(std::round(b.x())), static_cast<int>(std::round(b.y())));

    cv_painter::draw_brush(m_live_mask, p1, p2, thickness, erase);

    const int pad = thickness / 2 + 4;
    const int x0 = std::min(p1.x(), p2.x()) - pad;
    const int y0 = std::min(p1.y(), p2.y()) - pad;
    const int x1 = std::max(p1.x(), p2.x()) + pad + 1;
    const int y1 = std::max(p1.y(), p2.y()) + pad + 1;
    const cv::Rect roi = cv::Rect(x0, y0, x1 - x0, y1 - y0)
        & cv::Rect(0, 0, m_live_mask.cols, m_live_mask.rows);
    if (roi.width > 0 && roi.height > 0) {
        m_session->set_mask_patch(roi, m_live_mask(roi));
    }
}

void studio_canvas::apply_color_brush_segment(const QPointF& a, const QPointF& b, bool restore_orig) {
    Q_UNUSED(restore_orig);
    if (m_live_color_qimg.isNull()) return;
    const int thickness = std::max(2, m_tool_rail->brush_size());
    const QColor c = m_tool_rail->draw_color();

    QPainter painter(&m_live_color_qimg);
    painter.setRenderHint(QPainter::Antialiasing, true);
    if ((b - a).manhattanLength() < 0.25) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(c);
        painter.drawEllipse(a, thickness * 0.5, thickness * 0.5);
    }
    else {
        painter.setPen(QPen(c, thickness, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.drawLine(a, b);
    }
    painter.end();

    const int pad = thickness / 2 + 4;
    if (!m_live_paint_mask.empty()) {
        const QPoint p1(static_cast<int>(std::round(a.x())), static_cast<int>(std::round(a.y())));
        const QPoint p2(static_cast<int>(std::round(b.x())), static_cast<int>(std::round(b.y())));
        cv_painter::draw_brush(m_live_paint_mask, p1, p2, thickness, false);
    }
    const int x0 = static_cast<int>(std::floor(std::min(a.x(), b.x()))) - pad;
    const int y0 = static_cast<int>(std::floor(std::min(a.y(), b.y()))) - pad;
    const int x1 = static_cast<int>(std::ceil(std::max(a.x(), b.x()))) + pad + 1;
    const int y1 = static_cast<int>(std::ceil(std::max(a.y(), b.y()))) + pad + 1;
    const cv::Rect seg = cv::Rect(x0, y0, x1 - x0, y1 - y0)
        & cv::Rect(0, 0, m_live_color_qimg.width(), m_live_color_qimg.height());
    if (seg.width > 0 && seg.height > 0) {
        m_color_dirty_roi = m_color_dirty_roi.empty() ? seg : (m_color_dirty_roi | seg);
    }
}

void studio_canvas::apply_paint_rect(const QRectF& img_rect) {
    if (!m_session || !m_session->has_active_image()) return;
    cv::Mat img = m_session->get_current_image();
    if (img.empty()) return;

    const int x0 = std::clamp(static_cast<int>(std::floor(img_rect.left())), 0, img.cols);
    const int y0 = std::clamp(static_cast<int>(std::floor(img_rect.top())), 0, img.rows);
    const int x1 = std::clamp(static_cast<int>(std::ceil(img_rect.right())), 0, img.cols);
    const int y1 = std::clamp(static_cast<int>(std::ceil(img_rect.bottom())), 0, img.rows);
    const cv::Rect roi(x0, y0, x1 - x0, y1 - y0);
    if (roi.width <= 0 || roi.height <= 0) return;

    const QColor c = m_tool_rail->draw_color();
    const cv::Scalar fill = (img.channels() == 4)
        ? cv::Scalar(c.red(), c.green(), c.blue(), 255)
        : cv::Scalar(c.red(), c.green(), c.blue());

    cv::Mat before_patch = img(roi).clone();
    cv::Mat after_patch = before_patch.clone();
    after_patch.setTo(fill);

    const cv::Mat exact_mask(roi.size(), CV_8UC1, cv::Scalar(255));
    const cv::Mat cur_cm = m_session->get_cleaned_mask();
    const cv::Mat before_cm = (!cur_cm.empty() && cur_cm.size() == img.size())
        ? cur_cm(roi).clone()
        : cv::Mat::zeros(roi.size(), CV_8UC1);
    m_session->apply_cleaned_patch(roi, after_patch, exact_mask, false);
    const cv::Mat upd_cm = m_session->get_cleaned_mask();
    const cv::Mat after_cm = (!upd_cm.empty() && upd_cm.size() == img.size()) ? upd_cm(roi).clone() : exact_mask;
    if (m_history) m_history->commit_image_patch(roi, before_patch, after_patch, before_cm, after_cm);
}

void studio_canvas::apply_paint_lasso(const QVector<QPointF>& pts_img) {
    if (!m_session || !m_session->has_active_image() || pts_img.size() < 3) return;
    cv::Mat img = m_session->get_current_image();
    if (img.empty()) return;

    double min_x = pts_img.first().x(), max_x = min_x;
    double min_y = pts_img.first().y(), max_y = min_y;
    for (const QPointF& pt : pts_img) {
        min_x = std::min(min_x, pt.x());
        max_x = std::max(max_x, pt.x());
        min_y = std::min(min_y, pt.y());
        max_y = std::max(max_y, pt.y());
    }

    const int x0 = std::clamp(static_cast<int>(std::floor(min_x)) - 1, 0, img.cols);
    const int y0 = std::clamp(static_cast<int>(std::floor(min_y)) - 1, 0, img.rows);
    const int x1 = std::clamp(static_cast<int>(std::ceil(max_x)) + 2, 0, img.cols);
    const int y1 = std::clamp(static_cast<int>(std::ceil(max_y)) + 2, 0, img.rows);
    const cv::Rect roi(x0, y0, x1 - x0, y1 - y0);
    if (roi.width <= 0 || roi.height <= 0) return;

    std::vector<cv::Point> local_pts;
    local_pts.reserve(static_cast<size_t>(pts_img.size()));
    for (const QPointF& pt : pts_img) {
        local_pts.emplace_back(
            static_cast<int>(std::round(pt.x())) - roi.x,
            static_cast<int>(std::round(pt.y())) - roi.y);
    }

    const QColor c = m_tool_rail->draw_color();
    const cv::Scalar fill = (img.channels() == 4)
        ? cv::Scalar(c.red(), c.green(), c.blue(), 255)
        : cv::Scalar(c.red(), c.green(), c.blue());

    cv::Mat before_patch = img(roi).clone();
    cv::Mat after_patch = before_patch.clone();
    std::vector<std::vector<cv::Point>> contours = { std::move(local_pts) };
    cv::fillPoly(after_patch, contours, fill, cv::LINE_AA);

    cv::Mat exact_mask = cv::Mat::zeros(roi.size(), CV_8UC1);
    cv::fillPoly(exact_mask, contours, cv::Scalar(255), cv::LINE_8);
    const cv::Mat cur_cm = m_session->get_cleaned_mask();
    const cv::Mat before_cm = (!cur_cm.empty() && cur_cm.size() == img.size())
        ? cur_cm(roi).clone()
        : cv::Mat::zeros(roi.size(), CV_8UC1);
    m_session->apply_cleaned_patch(roi, after_patch, exact_mask, false);
    const cv::Mat upd_cm = m_session->get_cleaned_mask();
    const cv::Mat after_cm = (!upd_cm.empty() && upd_cm.size() == img.size()) ? upd_cm(roi).clone() : exact_mask;
    if (m_history) m_history->commit_image_patch(roi, before_patch, after_patch, before_cm, after_cm);
}

void studio_canvas::apply_paint_wand(const QPointF& img_pt) {
    if (!m_session || !m_session->has_active_image()) return;
    cv::Mat img = m_session->get_current_image();
    if (img.empty()) return;

    const int sx = static_cast<int>(img_pt.x());
    const int sy = static_cast<int>(img_pt.y());
    if (sx < 0 || sx >= img.cols || sy < 0 || sy >= img.rows) return;

    cv::Mat rgb;
    if (img.channels() == 4) cv::cvtColor(img, rgb, cv::COLOR_RGBA2RGB);
    else if (img.channels() == 1) cv::cvtColor(img, rgb, cv::COLOR_GRAY2RGB);
    else rgb = img;

    const int tol = m_tool_rail->wand_tolerance();
    cv::Mat flood_mask = cv::Mat::zeros(rgb.rows + 2, rgb.cols + 2, CV_8UC1);
    cv::Rect filled_rect;
    const cv::Scalar diff(tol, tol, tol);
    cv::floodFill(
        rgb, flood_mask, cv::Point(sx, sy), cv::Scalar(255, 255, 255),
        &filled_rect, diff, diff,
        4 | (255 << 8) | cv::FLOODFILL_FIXED_RANGE | cv::FLOODFILL_MASK_ONLY);

    const cv::Rect roi = filled_rect & cv::Rect(0, 0, img.cols, img.rows);
    if (roi.width <= 0 || roi.height <= 0) return;

    const cv::Mat exact_mask = flood_mask(cv::Rect(roi.x + 1, roi.y + 1, roi.width, roi.height));
    const QColor c = m_tool_rail->draw_color();
    const cv::Scalar fill = (img.channels() == 4)
        ? cv::Scalar(c.red(), c.green(), c.blue(), 255)
        : cv::Scalar(c.red(), c.green(), c.blue());

    cv::Mat before_patch = img(roi).clone();
    cv::Mat after_patch = before_patch.clone();
    after_patch.setTo(fill, exact_mask);

    const cv::Mat cur_cm = m_session->get_cleaned_mask();
    const cv::Mat before_cm = (!cur_cm.empty() && cur_cm.size() == img.size())
        ? cur_cm(roi).clone()
        : cv::Mat::zeros(roi.size(), CV_8UC1);
    m_session->apply_cleaned_patch(roi, after_patch, exact_mask, false);
    const cv::Mat upd_cm = m_session->get_cleaned_mask();
    const cv::Mat after_cm = (!upd_cm.empty() && upd_cm.size() == img.size()) ? upd_cm(roi).clone() : exact_mask;
    if (m_history) m_history->commit_image_patch(roi, before_patch, after_patch, before_cm, after_cm);
}

void studio_canvas::dragEnterEvent(QDragEnterEvent* event) {
    if (event->mimeData()->hasUrls()) {
        m_drag_hover = true;
        if (m_welcome_3d) m_welcome_3d->set_drag_hover(true);
        event->acceptProposedAction();
        update();
    }
}

void studio_canvas::dragLeaveEvent(QDragLeaveEvent*) {
    m_drag_hover = false;
    if (m_welcome_3d) m_welcome_3d->set_drag_hover(false);
    update();
}

void studio_canvas::dropEvent(QDropEvent* event) {
    m_drag_hover = false;
    if (m_welcome_3d) m_welcome_3d->set_drag_hover(false);
    QStringList paths;
    for (const QUrl& u : event->mimeData()->urls()) {
        const QString p = u.toLocalFile();
        if (!p.isEmpty()) paths << p;
    }
    if (!paths.isEmpty()) emit files_dropped(paths);
    update();
}

void studio_canvas::paintEvent(QPaintEvent*) {
    const StudioTheme& t = theme_manager::instance().current();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);

    // 1. Cached tiled screentone dot backdrop in ONE fillRect call
    if (m_grid_tile.isNull()) rebuild_grid_tile();
    p.fillRect(rect(), QBrush(m_grid_tile));

    const bool has_img = m_session && m_session->has_active_image();

    // 2. Empty state: 3D OpenGL welcome stage handles normal rendering; clean 2D fallback if GL unavailable
    if (!has_img) {
        if (!m_welcome_3d || !m_welcome_3d->isVisible()) {
            QFont tf = font();
            tf.setPixelSize(16);
            tf.setWeight(QFont::DemiBold);
            tf.setLetterSpacing(QFont::AbsoluteSpacing, 5.5);
            p.setFont(tf);
            p.setPen(t.text_primary);
            p.drawText(QRectF(0.0, height() * 0.46, width(), 28.0), Qt::AlignCenter, "AXIS STUDIO");
        }
    }
    else {
        // 3. Active page with viewport-clipped blitting (zero lag on ultra-tall strips)
        const QImage display_img = !m_live_color_qimg.isNull()
            ? m_live_color_qimg
            : m_session->get_display_image();

        if (!display_img.isNull()) {
            const int img_w = display_img.width();
            const int img_h = display_img.height();
            const QRectF page_scr = image_to_screen(QRectF(0, 0, img_w, img_h));

            // Viewport-clipped source rectangle (expanded by 2px and clamped to image bounds)
            const QRectF raw_vis(screen_to_image(QPointF(0.0, 0.0)),
                                 screen_to_image(QPointF(width(), height())));
            const double vx0 = std::clamp(std::floor(raw_vis.left())   - 2.0, 0.0, static_cast<double>(img_w));
            const double vy0 = std::clamp(std::floor(raw_vis.top())    - 2.0, 0.0, static_cast<double>(img_h));
            const double vx1 = std::clamp(std::ceil(raw_vis.right())   + 2.0, 0.0, static_cast<double>(img_w));
            const double vy1 = std::clamp(std::ceil(raw_vis.bottom())  + 2.0, 0.0, static_cast<double>(img_h));
            const QRectF vis_img(vx0, vy0, std::max(0.0, vx1 - vx0), std::max(0.0, vy1 - vy0));
            const QRectF vis_scr = image_to_screen(vis_img);

            // Soft elevation shadow clipped near viewport so tall strips stay fast
            const QRectF shadow_base = page_scr.intersected(QRectF(rect()).adjusted(-32.0, -32.0, 32.0, 32.0));
            if (!shadow_base.isEmpty()) {
                p.setPen(Qt::NoPen);
                for (int i = 4; i >= 1; --i) {
                    QColor sh(0, 0, 0, t.is_light ? (8 * i) : (22 * i));
                    p.setBrush(sh);
                    p.drawRoundedRect(shadow_base.adjusted(-i * 3, -i * 2 + 4, i * 3, i * 4 + 4), 4, 4);
                }
            }

            if (!vis_img.isEmpty()) {
                p.drawImage(vis_scr, display_img, vis_img);

                // Mask overlay (viewport-clipped)
                if (m_show_mask) {
                    const QImage mask_img = m_session->get_display_mask();
                    if (!mask_img.isNull()) {
                        if (mask_img.size() == display_img.size()) {
                            p.drawImage(vis_scr, mask_img, vis_img);
                        }
                        else {
                            p.drawImage(page_scr, mask_img);
                        }
                    }
                }
            }

            // Live Typeset Text Layer (viewport-culled per bubble)
            if (m_show_text && m_doc && !vis_img.isEmpty()) {
                const QRectF cull_rect = vis_img.adjusted(-240.0, -240.0, 240.0, 240.0);
                p.save();
                p.translate(m_pan);
                p.scale(m_zoom, m_zoom);
                for (const BubbleItem& b : m_doc->items()) {
                    if (b.rect.intersects(cull_rect)) {
                        text_shaper::paint_item(p, b);
                    }
                }
                p.restore();
            }

            // Interactive Before/After Split View (viewport-clipped original on left)
            if (m_wipe_active && !m_cached_original.isNull() && !vis_img.isEmpty()) {
                const qreal split_x = page_scr.left() + page_scr.width() * m_wipe_ratio;
                p.save();
                p.setClipRect(QRectF(page_scr.left(), page_scr.top(), split_x - page_scr.left(), page_scr.height()));
                if (m_cached_original.size() == display_img.size()) {
                    p.drawImage(vis_scr, m_cached_original, vis_img);
                }
                else {
                    p.drawImage(page_scr, m_cached_original);
                }
                p.restore();

                const qreal line_top = std::max(0.0, page_scr.top());
                const qreal line_bot = std::min(static_cast<qreal>(height()), page_scr.bottom());
                p.setPen(QPen(t.accent_redraw, 1.8));
                p.drawLine(QPointF(split_x, line_top), QPointF(split_x, line_bot));

                const qreal hy = std::clamp(height() * 0.5, page_scr.top() + 36.0, page_scr.bottom() - 36.0);
                p.setBrush(t.bg_elevated);
                p.setPen(QPen(t.accent_redraw, 1.4));
                p.drawEllipse(QPointF(split_x, hy), 13.0, 13.0);
                p.drawPixmap(QPointF(split_x - 7, hy - 7), ui_icons::pixmap("split-view", t.accent_redraw, 14));

                const qreal tag_y = std::clamp(page_scr.top() + 10.0, 14.0, std::max(14.0, page_scr.bottom() - 30.0));
                auto draw_tag = [&](const QString& txt, qreal x, bool left_align) {
                    QFont f = font();
                    f.setPixelSize(10);
                    f.setWeight(QFont::Bold);
                    p.setFont(f);
                    const int tw = QFontMetrics(f).horizontalAdvance(txt) + 14;
                    const QRectF tag(left_align ? x : (x - tw), tag_y, tw, 20);
                    QColor bg = t.bg_base;
                    bg.setAlpha(218);
                    p.setBrush(bg);
                    p.setPen(QPen(t.border_strong, 1.0));
                    p.drawRoundedRect(tag, 5, 5);
                    p.setPen(t.text_primary);
                    p.drawText(tag, Qt::AlignCenter, txt);
                };
                if (split_x - page_scr.left() > 64) draw_tag("ORIGINAL", split_x - 10, false);
                if (page_scr.right() - split_x > 64) draw_tag("CLEANED", split_x + 10, true);
            }

            // Numbered Region Overlays (viewport-culled)
            if (m_show_boxes && m_doc && !vis_img.isEmpty()) {
                const QRectF cull_rect = vis_img.adjusted(-120.0, -120.0, 120.0, 120.0);
                const int sel = m_doc->selected_id();
                for (const BubbleItem& b : m_doc->items()) {
                    if (!b.visible || !b.rect.intersects(cull_rect)) continue;
                    const QRectF sr = image_to_screen(b.rect);
                    const bool is_sel = (b.id == sel);

                    QColor col = t.accent_redraw;
                    if (b.region_class == RegionClass::SFX) col = t.accent_sfx;
                    else if (b.region_class == RegionClass::Watermark) col = t.accent_watermark;

                    QColor fill = col;
                    fill.setAlpha(is_sel ? 28 : 11);
                    p.setBrush(fill);
                    p.setPen(QPen(col, is_sel ? 1.8 : 1.1, is_sel ? Qt::SolidLine : Qt::DashLine));
                    p.drawRoundedRect(sr, 5.0, 5.0);

                    const QString badge = QString("#%1").arg(b.order_index);
                    QFont bf = font();
                    bf.setPixelSize(10);
                    bf.setWeight(QFont::Bold);
                    p.setFont(bf);
                    const int bw = std::max(22, QFontMetrics(bf).horizontalAdvance(badge) + 10);
                    const QRectF badge_r(sr.left(), sr.top() - 20, bw, 18);
                    p.setPen(Qt::NoPen);
                    p.setBrush(col);
                    p.drawRoundedRect(badge_r, 5.0, 5.0);
                    p.setPen(t.text_on_accent);
                    p.drawText(badge_r, Qt::AlignCenter, badge);

                    if (is_sel && !b.locked) {
                        p.setBrush(t.bg_elevated);
                        p.setPen(QPen(col, 1.8));
                        p.drawRoundedRect(QRectF(sr.right() - 5, sr.bottom() - 5, 10, 10), 2.5, 2.5);
                    }
                }
            }

            // Active marquee / lasso / add-box rubberband
            const QColor mode_col = (m_action_mode == ToolActionMode::Erase) ? t.accent_danger
                                  : (m_action_mode == ToolActionMode::Paint) ? t.accent_export
                                  : t.accent_redraw;
            if (m_creating_box || (m_drawing && m_tool == StudioTool::Rect)) {
                const QRectF sr = image_to_screen(QRectF(m_rect_start_img, m_rect_cur_img).normalized());
                const QColor col = m_creating_box ? t.accent_redraw : mode_col;
                QColor fill = col;
                fill.setAlpha(32);
                p.setBrush(fill);
                p.setPen(QPen(col, 1.5, Qt::DashLine));
                p.drawRect(sr);
            }
            else if (m_drawing && m_tool == StudioTool::Lasso && m_lasso_pts_img.size() >= 2) {
                QPainterPath lp;
                lp.moveTo(image_to_screen(m_lasso_pts_img.first()));
                for (int i = 1; i < m_lasso_pts_img.size(); ++i) lp.lineTo(image_to_screen(m_lasso_pts_img[i]));
                p.setBrush(Qt::NoBrush);
                p.setPen(QPen(mode_col, 1.5, Qt::DashLine));
                p.drawPath(lp);
            }

            // Live circular brush cursor preview (mode-aware ring cue: Mask / Erase / Paint color)
            if ((m_tool == StudioTool::Brush || m_tool == StudioTool::Eraser || m_tool == StudioTool::Color)
                && !m_panning && !m_temp_hand && rect().contains(m_cursor_pos.toPoint())) {
                const qreal rad = std::max(2.0, m_tool_rail->brush_size() * m_zoom * 0.5);
                const bool is_paint = (m_tool == StudioTool::Color) || (m_action_mode == ToolActionMode::Paint);
                const bool is_erase = (m_tool == StudioTool::Eraser) || (m_action_mode == ToolActionMode::Erase);
                p.setBrush(Qt::NoBrush);
                if (is_paint) {
                    const QColor paint_c = m_tool_rail->draw_color();
                    const QColor halo = (paint_c.lightness() < 90) ? QColor(255, 255, 255, 195) : QColor(0, 0, 0, 180);
                    p.setPen(QPen(halo, 2.8));
                    p.drawEllipse(m_cursor_pos, rad, rad);
                    p.setPen(QPen(paint_c, 1.6));
                    p.drawEllipse(m_cursor_pos, rad, rad);
                }
                else if (is_erase) {
                    p.setPen(QPen(QColor(0, 0, 0, 165), 2.4));
                    p.drawEllipse(m_cursor_pos, rad, rad);
                    p.setPen(QPen(t.accent_danger, 1.5, Qt::DashLine));
                    p.drawEllipse(m_cursor_pos, rad, rad);
                }
                else {
                    p.setPen(QPen(QColor(0, 0, 0, 165), 2.4));
                    p.drawEllipse(m_cursor_pos, rad, rad);
                    p.setPen(QPen(t.accent_redraw, 1.5));
                    p.drawEllipse(m_cursor_pos, rad, rad);
                }
            }
        }

        // Whisper-subtle edge grip hints when floating bars are auto-hidden
        if (m_hud_visible) {
            QColor grip = t.border_strong;
            grip.setAlpha(140); // 55% alpha
            p.setPen(Qt::NoPen);
            p.setBrush(grip);
            if (m_left_reveal < 0.05) {
                p.drawRoundedRect(QRectF(4.0, (height() - 36.0) * 0.5, 3.0, 36.0), 1.5, 1.5);
            }
            if (m_bottom_reveal < 0.05) {
                p.drawRoundedRect(QRectF((width() - 42.0) * 0.5, height() - 7.0, 42.0, 3.0), 1.5, 1.5);
            }
        }
    }

    // 4. Drag-and-drop highlight ring
    if (m_drag_hover) {
        QColor overlay = t.accent_redraw;
        overlay.setAlpha(24);
        p.fillRect(rect(), overlay);
        p.setPen(QPen(t.accent_redraw, 2.0, Qt::DashLine));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(rect().adjusted(10, 10, -10, -10), 14, 14);
    }

    // 5. Subtle ink celebration ring
    if (m_burst_alpha > 0.01) {
        const QPointF c(width() * 0.5, height() * 0.5);
        const qreal r = (1.0 - m_burst_alpha) * 420.0 + 40.0;
        QColor glow = t.accent_redraw;
        glow.setAlpha(static_cast<int>(m_burst_alpha * 165));
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(glow, 2.0));
        p.drawEllipse(c, r, r);
    }
}
