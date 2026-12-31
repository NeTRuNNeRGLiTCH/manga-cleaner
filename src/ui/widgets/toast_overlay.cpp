#include "toast_overlay.h"
#include "src/ui/theme/theme_manager.h"
#include <QHBoxLayout>
#include <QPainter>

toast_overlay::toast_overlay(QWidget* parent) : QWidget(parent) {
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
    setAttribute(Qt::WA_NoSystemBackground, true);
    setAttribute(Qt::WA_TranslucentBackground, true);

    auto* lay = new QHBoxLayout(this);
    lay->setContentsMargins(18, 9, 16, 9);
    lay->setSpacing(8);

    m_label = new QLabel(this);
    m_label->setStyleSheet("background: transparent; border: none; font-size: 12px; font-weight: 500;");
    lay->addWidget(m_label);

    m_opacity = new QGraphicsOpacityEffect(this);
    m_opacity->setOpacity(0.0);
    setGraphicsEffect(m_opacity);

    m_fade = new QPropertyAnimation(m_opacity, "opacity", this);
    m_fade->setDuration(180);
    connect(m_fade, &QPropertyAnimation::finished, this, [this]() {
        if (m_opacity->opacity() <= 0.01) hide();
    });

    m_timer = new QTimer(this);
    m_timer->setSingleShot(true);
    connect(m_timer, &QTimer::timeout, this, [this]() {
        m_fade->stop();
        m_fade->setStartValue(m_opacity->opacity());
        m_fade->setEndValue(0.0);
        m_fade->start();
    });

    connect(&theme_manager::instance(), &theme_manager::theme_changed, this, [this](const StudioTheme& t) {
        m_label->setStyleSheet(QString("background: transparent; border: none; color: %1; font-size: 12px; font-weight: 600;")
            .arg(t.text_primary.name()));
        update();
    });

    hide();
}

void toast_overlay::show_toast(const QString& message, const QColor& accent, int duration_ms) {
    const StudioTheme& t = theme_manager::instance().current();
    m_accent = accent.isValid() ? accent : t.accent_redraw;
    m_label->setText(message);
    m_label->setStyleSheet(QString("background: transparent; border: none; color: %1; font-size: 12px; font-weight: 600;")
        .arg(t.text_primary.name()));
    adjustSize();
    reposition();
    raise();
    show();

    m_timer->stop();
    m_fade->stop();
    m_fade->setStartValue(m_opacity->opacity());
    m_fade->setEndValue(1.0);
    m_fade->start();
    m_timer->start(duration_ms);
}

void toast_overlay::reposition() {
    if (!parentWidget()) return;
    const int x = (parentWidget()->width() - width()) / 2;
    const int y = 16;
    move(x, y);
}

void toast_overlay::paintEvent(QPaintEvent*) {
    const StudioTheme& t = theme_manager::instance().current();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    QColor bg = t.bg_elevated;
    bg.setAlpha(242);
    const QRectF r(0.5, 0.5, width() - 1.0, height() - 1.0);
    p.setBrush(bg);
    p.setPen(QPen(t.border_strong, 1.0));
    p.drawRoundedRect(r, 10.0, 10.0);

    // Subtle glowing accent dot on the left
    p.setPen(Qt::NoPen);
    p.setBrush(m_accent.isValid() ? m_accent : t.accent_redraw);
    p.drawEllipse(QPointF(10.0, height() * 0.5), 3.2, 3.2);
}
