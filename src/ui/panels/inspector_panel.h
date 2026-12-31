#ifndef UI_PANELS_INSPECTOR_PANEL_H
#define UI_PANELS_INSPECTOR_PANEL_H

#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QStackedWidget>
#include <QWidget>

#include "redraw_panel.h"
#include "translate_panel.h"
#include "typeset_panel.h"
#include "src/ui/theme/theme_manager.h"

class inspector_panel : public QWidget {
    Q_OBJECT

public:
    explicit inspector_panel(scanlation_doc* doc, QWidget* parent = nullptr);

    void set_phase(StudioPhase phase);
    void set_engine_status(const QString& text, bool busy, bool connected = false);
    void set_progress(int pct);
    void reload_settings();
    bool is_busy() const { return m_busy; }

    translate_panel* translate() const { return m_translate; }
    redraw_panel* redraw() const { return m_redraw; }
    typeset_panel* typeset() const { return m_typeset; }

signals:
    void scanlate_chapter_requested();
    void clear_all_requested();
    void free_vram_requested();
    void stop_requested();

private:
    void build_ui(scanlation_doc* doc);
    void apply_theme();

    QStackedWidget* m_stack = nullptr;
    translate_panel* m_translate = nullptr;
    redraw_panel* m_redraw = nullptr;
    typeset_panel* m_typeset = nullptr;

    QProgressBar* m_progress = nullptr;
    QWidget* m_footer_bar = nullptr;
    QLabel* m_status_dot = nullptr;
    QLabel* m_status_lbl = nullptr;
    QPushButton* m_btn_clear_all = nullptr;
    QPushButton* m_btn_free_vram = nullptr;
    QPushButton* m_btn_stop = nullptr;

    bool m_connected = false;
    bool m_busy = false;
};

#endif // UI_PANELS_INSPECTOR_PANEL_H
