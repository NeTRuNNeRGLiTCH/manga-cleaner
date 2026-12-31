#ifndef UI_CANVAS_STUDIO_CANVAS_H
#define UI_CANVAS_STUDIO_CANVAS_H

#include <QColor>
#include <QImage>
#include <QPixmap>
#include <QPointF>
#include <QPushButton>
#include <QRectF>
#include <QTimer>
#include <QVariantAnimation>
#include <QVector>
#include <QWidget>
#include <opencv2/opencv.hpp>

#include "canvas_hud.h"
#include "floating_tool_rail.h"
#include "src/ui/models/scanlation_doc.h"
#include "src/ui/theme/theme_manager.h"
#include "src/ui/widgets/minimap_rail.h"

class QGraphicsOpacityEffect;
class QLabel;
class session_data;
class history_stack;
class welcome_3d_widget;

class studio_canvas : public QWidget {
    Q_OBJECT

public:
    explicit studio_canvas(QWidget* parent = nullptr);

    void set_core(session_data* session, history_stack* history, scanlation_doc* doc);
    void set_phase(StudioPhase phase);
    void set_screentone_grid(bool enabled);

    floating_tool_rail* tool_rail() const { return m_tool_rail; }
    canvas_hud* hud() const { return m_hud; }
    welcome_3d_widget* welcome_stage() const { return m_welcome_3d; }

    void on_page_loaded(int current_one_based, int total_pages);
    void clear_page();

    // Camera controls
    void zoom_in();
    void zoom_out();
    void zoom_fit();
    void focus_on_rect(const QRectF& img_rect, bool animate = true);

    // Layer visibility & wipe curtain
    void set_show_mask(bool v);
    void set_show_boxes(bool v);
    void set_show_text(bool v);
    void set_wipe_curtain(bool active);
    bool wipe_curtain_active() const { return m_wipe_active; }

    // Subtle ink celebration ring
    void trigger_ink_burst();

    // Spacebar temporary hand pan & HUD visibility
    void set_temp_hand(bool active);
    void set_hud_visible(bool visible);
    void set_filmstrip_pinned(bool pinned);
    void set_bars_force_visible(bool force);

signals:
    void open_files_requested();
    void open_folder_requested();
    void files_dropped(const QStringList& paths);
    void eyedropper_picked(const QColor& color);
    void bubble_deleted(int id);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragLeaveEvent(QDragLeaveEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    void build_welcome_buttons();
    void setup_bar_reveal();
    void apply_welcome_theme();
    void rebuild_grid_tile();
    void layout_overlays();
    void apply_bar_reveal();
    void set_left_revealed(bool reveal, bool animate);
    void set_bottom_revealed(bool reveal, bool animate);
    void update_bar_hover_state(const QPointF& canvas_pos);
    bool is_widget_busy(const QWidget* w) const;

    void sync_welcome_visibility();
    void sync_minimap();
    void update_hud_zoom();

    QPointF screen_to_image(const QPointF& pt) const;
    QPointF image_to_screen(const QPointF& pt) const;
    QRectF image_to_screen(const QRectF& r) const;

    int hit_test_bubble(const QPointF& img_pt, bool& out_resize_handle) const;
    void apply_mask_brush_segment(const QPointF& a, const QPointF& b, bool erase);
    void apply_color_brush_segment(const QPointF& a, const QPointF& b, bool restore_orig);
    void apply_paint_rect(const QRectF& img_rect);
    void apply_paint_lasso(const QVector<QPointF>& pts_img);
    void apply_paint_wand(const QPointF& img_pt);

    session_data* m_session = nullptr;
    history_stack* m_history = nullptr;
    scanlation_doc* m_doc = nullptr;

    StudioPhase m_phase = StudioPhase::Redraw;
    StudioTool m_tool = StudioTool::Brush;
    ToolActionMode m_action_mode = ToolActionMode::Mask;
    bool m_temp_hand = false;
    bool m_screentone_grid = true;
    bool m_drag_hover = false;

    // Cached tiled screentone / dot backdrop
    QPixmap m_grid_tile;

    // Camera transform: screen = m_pan + img * m_zoom
    double m_zoom = 1.0;
    QPointF m_pan = QPointF(0, 0);
    QVariantAnimation* m_pan_anim = nullptr;
    QPointF m_pan_anim_start;
    QPointF m_pan_anim_end;

    // Layer toggles & Before/After Wipe
    bool m_show_mask = true;
    bool m_show_boxes = true;
    bool m_show_text = true;
    bool m_wipe_active = false;
    double m_wipe_ratio = 0.5;
    bool m_dragging_wipe = false;

    // Interactive state
    bool m_panning = false;
    QPointF m_last_mouse;
    bool m_resizing_brush = false;
    QPointF m_brush_resize_origin;
    int m_brush_resize_start_size = 28;
    QPointF m_cursor_pos = QPointF(-1000, -1000);

    // Mask / Color stroke session
    bool m_drawing = false;
    cv::Mat m_stroke_before_mask;
    cv::Mat m_live_mask;
    cv::Mat m_stroke_before_img;
    cv::Mat m_live_paint_mask;
    QImage m_live_color_qimg;
    cv::Rect m_color_dirty_roi;
    QPointF m_rect_start_img;
    QPointF m_rect_cur_img;
    QVector<QPointF> m_lasso_pts_img;

    // Bubble move / resize / create
    int m_drag_bubble_id = -1;
    bool m_drag_bubble_resize = false;
    QRectF m_drag_bubble_orig_rect;
    QPointF m_drag_bubble_start_img;
    bool m_creating_box = false;

    // Child floating overlays & 3D welcome stage
    welcome_3d_widget* m_welcome_3d = nullptr;
    QLabel* m_welcome_caption = nullptr;
    bool m_welcome_gl_failed = false;
    floating_tool_rail* m_tool_rail = nullptr;
    canvas_hud* m_hud = nullptr;
    minimap_rail* m_minimap = nullptr;
    QPushButton* m_btn_import_folder = nullptr;
    QPushButton* m_btn_import_image = nullptr;
    bool m_hud_visible = true;

    // Auto-hide / hover-reveal state for left rail & bottom HUD
    QVariantAnimation* m_left_anim = nullptr;
    QVariantAnimation* m_bottom_anim = nullptr;
    QGraphicsOpacityEffect* m_left_opacity = nullptr;
    QGraphicsOpacityEffect* m_bottom_opacity = nullptr;
    QTimer* m_left_hide_timer = nullptr;
    QTimer* m_bottom_hide_timer = nullptr;
    qreal m_left_reveal = 0.0;
    qreal m_bottom_reveal = 0.0;
    bool m_left_target = false;
    bool m_bottom_target = false;
    bool m_filmstrip_pinned = false;
    bool m_bars_force_visible = false;

    // Brief ink celebration burst timer (stopped unless bursting)
    QTimer* m_anim_timer = nullptr;
    qreal m_burst_alpha = 0.0;
    QImage m_cached_original;
};

#endif // UI_CANVAS_STUDIO_CANVAS_H
