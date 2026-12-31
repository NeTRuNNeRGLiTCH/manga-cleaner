#ifndef UI_PANELS_REDRAW_PANEL_H
#define UI_PANELS_REDRAW_PANEL_H

#include <QLabel>
#include <QPushButton>
#include <QVariantAnimation>
#include <QWidget>

#include "src/ui/models/scanlation_doc.h"

class QGraphicsDropShadowEffect;

// Smooth animated sliding-pill segmented selector for Redraw Quality Mode:
//   [ Auto ]  [ Fast ]  [ Heavy ]
class QualityModeSwitcher : public QWidget {
    Q_OBJECT

public:
    explicit QualityModeSwitcher(QWidget* parent = nullptr);

    int current_mode() const { return m_mode; }
    void set_mode(int mode, bool animate = true);

signals:
    void mode_changed(int mode);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    int segment_at(const QPoint& pos) const;
    QRectF segment_rect(int idx) const;

    int m_mode = 0;
    int m_hover_index = -1;
    qreal m_pill_pos = 0.0;
    QVariantAnimation* m_anim = nullptr;
};

// Phase 2 Inspector: Clean & Redraw Studio
class redraw_panel : public QWidget {
    Q_OBJECT

public:
    explicit redraw_panel(scanlation_doc* doc, QWidget* parent = nullptr);

    void reload_settings();

signals:
    void detect_mask_requested();
    void auto_redraw_page_requested();
    void redraw_chapter_requested();
    void transparency_scan_requested();
    void clear_mask_requested();
    void inpaint_mode_changed(int mode);

private:
    void build_ui();
    void apply_theme();
    void update_mode_hint(int mode);

    scanlation_doc* m_doc = nullptr;

    QPushButton* m_btn_detect = nullptr;
    QPushButton* m_btn_clean_page = nullptr;
    QPushButton* m_btn_alpha_scan = nullptr;
    QPushButton* m_btn_clear_mask = nullptr;
    QPushButton* m_btn_clean_chapter = nullptr;
    QGraphicsDropShadowEffect* m_chapter_shadow = nullptr;

    QualityModeSwitcher* m_mode_switcher = nullptr;
    QLabel* m_mode_hint = nullptr;
};

#endif // UI_PANELS_REDRAW_PANEL_H
