#include "minimap_rail.h"
#include "src/ui/theme/theme_manager.h"
#include <QMouseEvent>
#include <QPainter>
#include <algorithm>

minimap_rail::minimap_rail(QWidget* parent) : QWidget(parent) {
    setFixedWidth(58);
    setCursor(Qt::PointingHandCursor);
    setAttribute(Qt::WA_TranslucentBackground, true);
    connect(&theme_manager::instance(), &theme_manager::theme_changed, this, [this]() { update(); });
}

void minimap_rail::set_page_image(const QImage& page) {
    m_source_size = page.size();
    if (page.isNull()) {
        m_thumb = QImage();
    }
    else {
        m_thumb = page.scaled(92, 640, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    update();
}

void minimap_rail::set_bubbles(const QVector<BubbleItem>& items, int selected_id) {
    m_bubbles = items;
    m_selected_id = selected_id;
    update();
}

void minimap_rail::set_viewport_normalized(const QRectF& norm_rect) {
    m_viewport_norm = norm_rect;
    update();
}

QRectF minimap_rail::page_draw_rect() const {
    const QRectF avail = rect().adjusted(8, 10, -8, -10);
    if (m_source_size.isEmpty() || avail.width() <= 4 || avail.height() <= 4) return avail;

    const qreal img_ar = static_cast<qreal>(m_source_size.width()) / m_source_size.height();
    const qreal box_ar = avail.width() / avail.height();

    qreal w = avail.width();
    qreal h = avail.height();
    if (img_ar > box_ar) {
        h = w / img_ar;
    }
    else {
        w = h * img_ar;
    }
    return QRectF(avail.center().x() - w * 0.5, avail.center().y() - h * 0.5, w, h);
}

void minimap_rail::emit_jump_at(const QPoint& pos) {
    const QRectF r = page_draw_rect();
    if (r.width() <= 1 || r.height() <= 1) return;
    const qreal nx = std::clamp((pos.x() - r.left()) / r.width(), 0.0, 1.0);
    const qreal ny = std::clamp((pos.y() - r.top()) / r.height(), 0.0, 1.0);
    emit jump_normalized(QPointF(nx, ny));
}

void minimap_rail::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) {
        m_dragging = true;
        emit_jump_at(event->pos());
    }
}

void minimap_rail::mouseMoveEvent(QMouseEvent* event) {
    if (m_dragging) emit_jump_at(event->pos());
}

void minimap_rail::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) m_dragging = false;
}

void minimap_rail::paintEvent(QPaintEvent*) {
    if (m_thumb.isNull()) return;
    const StudioTheme& t = theme_manager::instance().current();

    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    // Glass capsule backdrop
    QColor bg = t.bg_surface;
    bg.setAlpha(218);
    p.setBrush(bg);
    p.setPen(QPen(t.border, 1.0));
    p.drawRoundedRect(QRectF(0.5, 0.5, width() - 1.0, height() - 1.0), 12.0, 12.0);

    const QRectF pr = page_draw_rect();
    p.drawImage(pr, m_thumb);

    // Bubble / SFX / Watermark markers
    if (!m_source_size.isEmpty()) {
        for (const BubbleItem& b : m_bubbles) {
            const qreal rx = pr.left() + (b.rect.left() / m_source_size.width()) * pr.width();
            const qreal ry = pr.top() + (b.rect.top() / m_source_size.height()) * pr.height();
            const qreal rw = std::max(3.0, (b.rect.width() / m_source_size.width()) * pr.width());
            const qreal rh = std::max(3.0, (b.rect.height() / m_source_size.height()) * pr.height());

            QColor col = t.accent_translate;
            if (b.region_class == RegionClass::SFX) col = t.accent_sfx;
            else if (b.region_class == RegionClass::Watermark) col = t.accent_watermark;
            else if (b.id == m_selected_id) col = t.accent_typeset;

            col.setAlpha(b.id == m_selected_id ? 210 : 140);
            p.setPen(Qt::NoPen);
            p.setBrush(col);
            p.drawRoundedRect(QRectF(rx, ry, rw, rh), 1.5, 1.5);
        }
    }

    // Active viewport indicator rectangle
    const qreal vx = pr.left() + std::clamp(m_viewport_norm.left(), 0.0, 1.0) * pr.width();
    const qreal vy = pr.top() + std::clamp(m_viewport_norm.top(), 0.0, 1.0) * pr.height();
    const qreal vr = pr.left() + std::clamp(m_viewport_norm.right(), 0.0, 1.0) * pr.width();
    const qreal vb = pr.top() + std::clamp(m_viewport_norm.bottom(), 0.0, 1.0) * pr.height();
    const QRectF vp(vx, vy, std::max(6.0, vr - vx), std::max(10.0, vb - vy));

    QColor vp_fill = t.accent_redraw;
    vp_fill.setAlpha(40);
    p.setBrush(vp_fill);
    p.setPen(QPen(t.accent_redraw, 1.4));
    p.drawRoundedRect(vp, 3.0, 3.0);
}
