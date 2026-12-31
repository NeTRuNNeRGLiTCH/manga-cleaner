#ifndef UI_CANVAS_FLOATING_TOOL_RAIL_H
#define UI_CANVAS_FLOATING_TOOL_RAIL_H

#include <QButtonGroup>
#include <QColor>
#include <QLabel>
#include <QPushButton>
#include <QSlider>
#include <QVector>
#include <QWidget>

#include "src/ui/theme/theme_manager.h"

enum class StudioTool {
    Select  = 0, // Select/move/resize regions & text layers
    Hand    = 1, // Pan canvas
    Brush   = 2, // Freehand brush (uses active ToolActionMode: Mask / Erase / Paint)
    Eraser  = 3, // Compatibility alias -> routes to ToolActionMode::Erase + Brush
    Rect    = 4, // Rectangular marquee (uses active ToolActionMode)
    Lasso   = 5, // Freehand lasso (uses active ToolActionMode)
    Wand    = 6, // Magic wand flood select (uses active ToolActionMode)
    Color   = 7, // Compatibility alias -> routes to ToolActionMode::Paint + Brush
    Pipette = 8, // Color picker / Eyedropper
    AddBox  = 9  // Draw a new bubble / text region box
};

enum class ToolActionMode {
    Mask  = 0, // Add to cleaning mask
    Erase = 1, // Erase from cleaning mask
    Paint = 2  // Fill / paint onto image with selected draw color
};

// Sleek floating glassmorphic vertical 3-group tool capsule docked on the left
// edge of the canvas:
//   Group 1 (Shape/Selection): Select, Pan, Brush, Rectangle, Lasso, Magic Wand
//   Group 2 (Action Mode):     Mask, Erase, Paint (orthogonal to Group 1!)
//   Group 3 (Misc):            New Text Box, Eyedropper, Color Swatch, Wand/Brush Slider
class floating_tool_rail : public QWidget {
    Q_OBJECT

public:
    explicit floating_tool_rail(QWidget* parent = nullptr);

    StudioTool current_tool() const { return m_tool; }
    ToolActionMode action_mode() const { return m_action_mode; }
    int brush_size() const { return m_brush_size; }
    int wand_tolerance() const { return m_wand_tolerance; }
    QColor draw_color() const { return m_draw_color; }

    void set_phase(StudioPhase phase);
    void set_tool(StudioTool tool, bool emit_signal = true);
    void set_action_mode(ToolActionMode mode, bool emit_signal = true);
    void set_brush_size(int size);
    void set_wand_tolerance(int tol);
    void adjust_brush_size(int delta);
    void set_draw_color(const QColor& c);

signals:
    void tool_changed(StudioTool tool);
    void action_mode_changed(ToolActionMode mode);
    void brush_size_changed(int size);
    void wand_tolerance_changed(int tol);
    void draw_color_changed(const QColor& color);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    void build_ui();
    void apply_theme();
    void update_context_controls();
    QPushButton* add_shape_btn(StudioTool tool, const QString& icon_name, const QString& tip);
    QPushButton* add_action_btn(ToolActionMode mode, const QString& icon_name, const QString& tip);

    StudioPhase m_phase = StudioPhase::Redraw;
    StudioTool m_tool = StudioTool::Brush;
    ToolActionMode m_action_mode = ToolActionMode::Mask;
    int m_brush_size = 28;
    int m_wand_tolerance = 32;
    QColor m_draw_color = QColor("#FFFFFF");

    QButtonGroup* m_shape_group = nullptr;
    QButtonGroup* m_action_group = nullptr;

    struct ShapeBtnEntry {
        StudioTool tool;
        QString icon;
        QPushButton* btn;
    };
    struct ActionBtnEntry {
        ToolActionMode mode;
        QString icon;
        QPushButton* btn;
    };
    QVector<ShapeBtnEntry> m_shape_buttons;
    QVector<ActionBtnEntry> m_action_buttons;

    QSlider* m_size_slider = nullptr;
    QLabel* m_size_val = nullptr;
    QPushButton* m_color_swatch = nullptr;
};

#endif // UI_CANVAS_FLOATING_TOOL_RAIL_H
