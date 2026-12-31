#include "phase_switcher.h"
#include "src/ui/theme/icons.h"
#include <QEasingCurve>
#include <QMouseEvent>
#include <QPainter>
#include <algorithm>

phase_switcher::phase_switcher(QWidget* parent) : QWidget(parent) {
    setFixedSize(324, 32);
    setMouseTracking(true);
    setCursor(Qt::PointingHandCursor);

    m_anim = new QVariantAnimation(this);
    m_anim->setDuration(200);
    m_anim->setEasingCurve(QEasingCurve::OutCubic);
    connect(m_anim, &QVariantAnimation::valueChanged, this, [this](const QVariant& v) {
        m_pill_pos = v.toReal();
        update();
    });
    connect(&theme_manager::instance(), &theme_manager::theme_changed, this, [this]() { update(); });
}

void phase_switcher::set_phase(StudioPhase phase, bool animate) {
    if (m_phase == phase && (!animate || m_anim->state() != QAbstractAnimation::Running)) {
        m_pill_pos = static_cast<qreal>(phase);
        update();
        return;
    }
    m_phase = phase;
    const qreal target = static_cast<qreal>(phase);
    if (animate) {
        m_anim->stop();
        m_anim->setStartValue(m_pill_pos);
        m_anim->setEndValue(target);
        m_anim->start();
    }
    else {
        m_anim->stop();
        m_pill_pos = target;
        update();
    }
}

QRectF phase_switcher::segment_rect(int idx) const {
    const qreal pad = 3.0;
    const qreal w = (width() - pad * 2.0) / 3.0;
    return QRectF(pad + idx * w, pad, w, height() - pad * 2.0);
}

int phase_switcher::segment_at(const QPoint& pos) const {
    for (int i = 0; i < 3; ++i) {
        if (segment_rect(i).contains(pos)) return i;
    }
    return -1;
}

void phase_switcher::mousePressEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton) return;
    const int idx = segment_at(event->pos());
    if (idx >= 0) {
        const StudioPhase next = static_cast<StudioPhase>(idx);
        if (next != m_phase) {
            set_phase(next, true);
            emit phase_changed(next);
        }
    }
}

void phase_switcher::mouseMoveEvent(QMouseEvent* event) {
    const int idx = segment_at(event->pos());
    if (idx != m_hover_index) {
        m_hover_index = idx;
        update();
    }
}

void phase_switcher::leaveEvent(QEvent*) {
    m_hover_index = -1;
    update();
}

void phase_switcher::paintEvent(QPaintEvent*) {
    const StudioTheme& t = theme_manager::instance().current();

    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);

    // Outer recessed track
    const QRectF outer(0.5, 0.5, width() - 1.0, height() - 1.0);
    p.setBrush(t.bg_surface);
    p.setPen(QPen(t.border, 1.0));
    p.drawRoundedRect(outer, 8.0, 8.0);

    // Hover highlight on inactive segment
    if (m_hover_index >= 0 && m_hover_index != static_cast<int>(m_phase)) {
        p.setPen(Qt::NoPen);
        p.setBrush(t.bg_hover);
        p.drawRoundedRect(segment_rect(m_hover_index), 6.0, 6.0);
    }

    // Calm neutral sliding capsule with subtle accent hairline border
    const qreal pad = 3.0;
    const qreal seg_w = (width() - pad * 2.0) / 3.0;
    const qreal clamped_pos = std::clamp(m_pill_pos, 0.0, 2.0);
    const QRectF pill(pad + clamped_pos * seg_w, pad, seg_w, height() - pad * 2.0);

    QColor tint = t.accent_redraw;
    tint.setAlpha(t.is_light ? 20 : 26);
    QColor hairline = t.accent_redraw;
    hairline.setAlpha(t.is_light ? 140 : 125);

    p.setBrush(t.bg_elevated);
    p.setPen(Qt::NoPen);
    p.drawRoundedRect(pill, 6.0, 6.0);

    p.setBrush(tint);
    p.setPen(QPen(hairline, 1.0));
    p.drawRoundedRect(pill.adjusted(0.5, 0.5, -0.5, -0.5), 6.0, 6.0);

    struct PhaseDesc { const char* label; const char* icon; };
    const PhaseDesc items[3] = {
        { "Translate", "translate" },
        { "Redraw",    "paint-roller" },
        { "Typeset",   "type" }
    };

    QFont f = font();
    f.setPixelSize(12);
    for (int i = 0; i < 3; ++i) {
        const bool active = (i == static_cast<int>(m_phase));
        const QColor ic_fg = active ? t.accent_redraw : (i == m_hover_index ? t.text_primary : t.text_secondary);
        const QColor tx_fg = active ? t.text_primary : (i == m_hover_index ? t.text_primary : t.text_secondary);
        f.setWeight(active ? QFont::DemiBold : QFont::Medium);
        p.setFont(f);

        const QRectF r = segment_rect(i);
        const QPixmap ic = ui_icons::pixmap(items[i].icon, ic_fg, 14);
        const QFontMetrics fm(f);
        const int text_w = fm.horizontalAdvance(items[i].label);
        const int total_w = 14 + 6 + text_w;
        const qreal start_x = r.center().x() - total_w * 0.5;

        p.drawPixmap(QPointF(start_x, r.center().y() - 7.0), ic);
        p.setPen(tx_fg);
        p.drawText(QRectF(start_x + 20.0, r.top(), text_w + 4.0, r.height()),
                   Qt::AlignVCenter | Qt::AlignLeft, items[i].label);
    }
}
