#ifndef UI_PANELS_TOP_COMMAND_BAR_H
#define UI_PANELS_TOP_COMMAND_BAR_H

#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QVector>
#include <QWidget>

#include "src/ui/theme/theme_manager.h"
#include "src/ui/widgets/phase_switcher.h"

class top_command_bar : public QWidget {
    Q_OBJECT

public:
    explicit top_command_bar(QWidget* parent = nullptr);

    phase_switcher* switcher() const { return m_switcher; }
    void set_phase(StudioPhase phase, bool animate = true);
    void update_telemetry(double ram_gb, double vram_gb, bool gpu_active);

signals:
    void phase_changed(StudioPhase phase);
    void open_files_requested();
    void open_folder_requested();
    void add_files_requested();
    void save_current_requested();
    void export_requested();
    void clear_cache_requested();
    void exit_requested();

    void undo_mask_requested();
    void redo_mask_requested();
    void undo_image_requested();
    void redo_image_requested();
    void delete_mask_requested();
    void scan_transparency_requested();

    void zoom_in_requested();
    void zoom_out_requested();
    void fit_requested();
    void toggle_zen_requested();
    void toggle_filmstrip_requested();

    void theme_cycle_requested();
    void command_palette_requested();
    void font_vault_requested();
    void settings_requested();
    void about_requested();

private:
    void build_ui();
    void apply_theme();
    QPushButton* make_menu_btn(const QString& title, QMenu* menu);
    QPushButton* make_icon_btn(const QString& tip);

    QLabel* m_logo_lbl = nullptr;
    QLabel* m_brand_lbl = nullptr;
    QVector<QPushButton*> m_menu_btns;

    phase_switcher* m_switcher = nullptr;

    QWidget* m_telemetry_pill = nullptr;
    QLabel* m_gpu_dot = nullptr;
    QLabel* m_telemetry_lbl = nullptr;

    QPushButton* m_btn_theme = nullptr;
    QPushButton* m_btn_cmd = nullptr;
    QPushButton* m_btn_settings = nullptr;
    QPushButton* m_btn_export = nullptr;

    double m_ram_gb = 0.0;
    double m_vram_gb = 0.0;
    bool m_gpu_active = true;
};

#endif // UI_PANELS_TOP_COMMAND_BAR_H
