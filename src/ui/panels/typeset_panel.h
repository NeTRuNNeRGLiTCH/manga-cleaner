#ifndef UI_PANELS_TYPESET_PANEL_H
#define UI_PANELS_TYPESET_PANEL_H

#include <QButtonGroup>
#include <QColor>
#include <QComboBox>
#include <QFrame>
#include <QHash>
#include <QLabel>
#include <QPushButton>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStringList>
#include <QTableWidget>
#include <QWidget>

#include "src/ui/models/scanlation_doc.h"
#include "src/ui/widgets/toggle_switch.h"

// Phase 3 Inspector: Typesetting & Layer Effects Studio
class typeset_panel : public QWidget {
    Q_OBJECT

public:
    explicit typeset_panel(scanlation_doc* doc, QWidget* parent = nullptr);

    bool is_narrator_style() const { return m_narrator_preset; }
    QString active_class_id() const { return m_active_class_id; }
    int active_script_line_number() const { return m_script_cursor_row >= 0 ? (m_script_cursor_row + 1) : 1; }
    void advance_script_cursor(int from_bubble_id = -1, int skip_bubble_id = -1);
    void set_external_script_lines(const QStringList& lines);
    QStringList external_script_lines() const { return m_external_script_lines; }
    void clear();

signals:
    void paste_to_next_mask_requested(const QString& text, int source_bubble_id);
    void script_line_edited(int line_index, const QString& new_text);
    void auto_typeset_page_requested();
    void typeset_chapter_requested();
    void open_font_vault_requested();

protected:
    void resizeEvent(QResizeEvent* event) override;
    void showEvent(QShowEvent* event) override;

private:
    void build_ui();
    void apply_theme();
    void refresh_vault_button();
    void rebuild_class_combo();
    void apply_class_selection(const QString& class_id);
    void rebuild_script_table();
    void sync_script_selection_from_doc();
    void commit_script_edit_live(int row, int bubble_id, const QString& text);
    void update_script_row_height(int row, const QString* override_text = nullptr);
    void update_all_script_row_heights();
    void trigger_paste_to_next_mask();
    void refresh_selected_layer();
    void apply_style_preset(bool narrator);
    void push_editor_to_doc();
    void update_fx_subcontrols();
    void style_swatch(QPushButton* btn, const QColor& col);

    scanlation_doc* m_doc = nullptr;
    bool m_populating = false;
    bool m_rebuilding_script = false;
    bool m_editing_inline = false;
    bool m_advancing_cursor = false;
    bool m_narrator_preset = false;
    QString m_active_class_id = "speech";
    int m_script_cursor_id = -1;
    int m_script_cursor_row = 0;
    int m_last_table_width = 0;
    QStringList m_external_script_lines;

    // Top Translated Script List + Paste to Next Mask CTA
    QLabel* m_script_count = nullptr;
    QStackedWidget* m_script_stack = nullptr;
    QLabel* m_empty_script_lbl = nullptr;
    QTableWidget* m_script_table = nullptr;
    QHash<int, int> m_script_row_for_id;
    QPushButton* m_btn_paste_next = nullptr;

    // Compact Action Row
    QPushButton* m_btn_auto_typeset = nullptr;
    QPushButton* m_btn_font_vault = nullptr;

    // Style & Class
    QWidget* m_style_section = nullptr;
    QLabel* m_active_badge = nullptr;
    QButtonGroup* m_style_group = nullptr;
    QPushButton* m_btn_normal = nullptr;
    QPushButton* m_btn_narrator = nullptr;
    QComboBox* m_class_combo = nullptr;

    // Layer Effects
    QWidget* m_fx_section = nullptr;

    // Text Fill (Solid | Gradient)
    QButtonGroup* m_fill_mode_group = nullptr;
    QPushButton* m_btn_fill_solid = nullptr;
    QPushButton* m_btn_fill_gradient = nullptr;
    QPushButton* m_swatch_text = nullptr;
    QColor m_col_text = QColor("#121216");
    QFrame* m_grad_box = nullptr;
    QPushButton* m_swatch_grad = nullptr;
    QColor m_col_grad = QColor("#4B83D4");
    QSpinBox* m_spin_grad_angle = nullptr;

    // Stroke
    toggle_switch* m_tog_stroke = nullptr;
    QPushButton* m_swatch_stroke = nullptr;
    QColor m_col_stroke = QColor("#FFFFFF");
    QSpinBox* m_spin_stroke = nullptr;

    // Outer Glow
    toggle_switch* m_tog_glow = nullptr;
    QPushButton* m_swatch_glow = nullptr;
    QColor m_col_glow = QColor("#FFFFFF");
    QSpinBox* m_spin_glow = nullptr;

    // Drop Shadow
    toggle_switch* m_tog_shadow = nullptr;
    QPushButton* m_swatch_shadow = nullptr;
    QColor m_col_shadow = QColor("#000000");
    QFrame* m_shadow_box = nullptr;
    QSpinBox* m_spin_shadow_opacity = nullptr;
    QSpinBox* m_spin_shadow_distance = nullptr;
    QSpinBox* m_spin_shadow_angle = nullptr;
    QSpinBox* m_spin_shadow_blur = nullptr;
};

#endif // UI_PANELS_TYPESET_PANEL_H
