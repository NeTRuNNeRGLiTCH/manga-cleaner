#ifndef UI_WIDGETS_TOAST_OVERLAY_H
#define UI_WIDGETS_TOAST_OVERLAY_H

#include <QColor>
#include <QGraphicsOpacityEffect>
#include <QLabel>
#include <QPropertyAnimation>
#include <QTimer>
#include <QWidget>

// Sleek floating studio toast notification anchored cleanly inside the parent.
class toast_overlay : public QWidget {
    Q_OBJECT

public:
    explicit toast_overlay(QWidget* parent = nullptr);

    void show_toast(const QString& message, const QColor& accent = QColor(), int duration_ms = 2600);
    void reposition();

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    QLabel* m_label = nullptr;
    QColor m_accent;
    QGraphicsOpacityEffect* m_opacity = nullptr;
    QPropertyAnimation* m_fade = nullptr;
    QTimer* m_timer = nullptr;
};

#endif // UI_WIDGETS_TOAST_OVERLAY_H
