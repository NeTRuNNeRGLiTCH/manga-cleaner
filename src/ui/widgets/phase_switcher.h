#ifndef UI_WIDGETS_PHASE_SWITCHER_H
#define UI_WIDGETS_PHASE_SWITCHER_H

#include <QVariantAnimation>
#include <QWidget>
#include "src/ui/theme/theme_manager.h"

// Animated sliding-pill 3-phase studio navigator:
//   [ 1 Translate ]  [ 2 Redraw ]  [ 3 Typeset ]
class phase_switcher : public QWidget {
    Q_OBJECT

public:
    explicit phase_switcher(QWidget* parent = nullptr);

    StudioPhase current_phase() const { return m_phase; }
    void set_phase(StudioPhase phase, bool animate = true);

signals:
    void phase_changed(StudioPhase phase);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    int segment_at(const QPoint& pos) const;
    QRectF segment_rect(int idx) const;

    StudioPhase m_phase = StudioPhase::Redraw;
    int m_hover_index = -1;
    qreal m_pill_pos = 1.0; // animated 0.0 -> 2.0
    QVariantAnimation* m_anim = nullptr;
};

#endif // UI_WIDGETS_PHASE_SWITCHER_H
