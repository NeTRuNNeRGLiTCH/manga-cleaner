#ifndef UI_WIDGETS_MINIMAP_RAIL_H
#define UI_WIDGETS_MINIMAP_RAIL_H

#include <QImage>
#include <QRectF>
#include <QVector>
#include <QWidget>
#include "src/ui/models/scanlation_doc.h"

// Vertical overview navigator tailored for both 1800x1200 manga pages and
// ultra-tall 800x12000 webtoon strips. Renders a miniature page strip,
// color-coded RF-DETR bubble/SFX/watermark markers, and a draggable viewport frame.
class minimap_rail : public QWidget {
    Q_OBJECT

public:
    explicit minimap_rail(QWidget* parent = nullptr);

    void set_page_image(const QImage& page);
    void set_bubbles(const QVector<BubbleItem>& items, int selected_id);
    void set_viewport_normalized(const QRectF& norm_rect); // [0..1] in image space

signals:
    void jump_normalized(QPointF norm_center);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;

private:
    QRectF page_draw_rect() const;
    void emit_jump_at(const QPoint& pos);

    QImage m_thumb;
    QSize m_source_size;
    QVector<BubbleItem> m_bubbles;
    int m_selected_id = -1;
    QRectF m_viewport_norm = QRectF(0, 0, 1, 1);
    bool m_dragging = false;
};

#endif // UI_WIDGETS_MINIMAP_RAIL_H
