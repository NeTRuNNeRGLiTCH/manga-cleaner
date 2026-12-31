#include "toggle_switch.h"
#include "src/ui/theme/theme_manager.h"
#include <QEasingCurve>
#include <QMouseEvent>
#include <QPainter>

toggle_switch::toggle_switch(bool checked, QWidget* parent)
    : QWidget(parent), m_checked(checked), m_knob_pos(checked ? 1.0 : 0.0) {
    setFixedSize(38, 22);
    setCursor(Qt::PointingHandCursor);

    m_anim = new QVariantAnimation(this);
    m_anim->setDuration(150);
    m_anim->setEasingCurve(QEasingCurve::OutCubic);
    connect(m_anim, &QVariantAnimation::valueChanged, this, [this](const QVariant& v) {
        m_knob_pos = v.toReal();
        update();
    });
    connect(&theme_manager::instance(), &theme_manager::theme_changed, this, [this]() { update(); });
}

void toggle_switch::set_checked(bool checked, bool animate) {
    if (m_checked == checked && (!animate || m_anim->state() != QAbstractAnimation::Running)) {
        m_knob_pos = checked ? 1.0 : 0.0;
        update();
        return;
    }
    m_checked = checked;
    if (animate) {
        m_anim->stop();
        m_anim->setStartValue(m_knob_pos);
        m_anim->setEndValue(m_checked ? 1.0 : 0.0);
        m_anim->start();
    }
    else {
        m_anim->stop();
        m_knob_pos = m_checked ? 1.0 : 0.0;
        update();
    }
}

void toggle_switch::set_accent(const QColor& accent) {
    m_accent = accent;
    update();
}

void toggle_switch::mouseReleaseEvent(QMouseEvent* event) {
    if (isEnabled() && event->button() == Qt::LeftButton && rect().contains(event->pos())) {
        set_checked(!m_checked, true);
        emit toggled(m_checked);
    }
}

void toggle_switch::enterEvent(QEnterEvent*) { m_hovered = true; update(); }
void toggle_switch::leaveEvent(QEvent*) { m_hovered = false; update(); }

void toggle_switch::paintEvent(QPaintEvent*) {
    const StudioTheme& t = theme_manager::instance().current();
    const QColor accent = m_accent.isValid() ? m_accent : t.accent_redraw;

    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    const QRectF track(1.0, 1.0, width() - 2.0, height() - 2.0);
    const qreal r = track.height() * 0.5;

    QColor off_bg = t.bg_elevated;
    QColor on_bg = accent;
    if (!isEnabled()) {
        off_bg.setAlpha(110);
        on_bg = t.border_strong;
    }

    auto lerp_color = [](const QColor& a, const QColor& b, qreal k) {
        return QColor(
            static_cast<int>(a.red() + (b.red() - a.red()) * k),
            static_cast<int>(a.green() + (b.green() - a.green()) * k),
            static_cast<int>(a.blue() + (b.blue() - a.blue()) * k),
            static_cast<int>(a.alpha() + (b.alpha() - a.alpha()) * k));
    };

    const QColor fill = lerp_color(off_bg, on_bg, m_knob_pos);
    p.setBrush(fill);
    p.setPen(QPen(m_checked ? fill : (m_hovered ? t.border_strong : t.border), 1.0));
    p.drawRoundedRect(track, r, r);

    const qreal pad = 3.0;
    const qreal d = track.height() - pad * 2.0;
    const qreal x = track.left() + pad + (track.width() - d - pad * 2.0) * m_knob_pos;
    const QRectF knob(x, track.top() + pad, d, d);

    p.setPen(Qt::NoPen);
    p.setBrush(isEnabled() ? QColor("#FFFFFF") : t.text_muted);
    p.drawEllipse(knob);
}
