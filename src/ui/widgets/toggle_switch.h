#ifndef UI_WIDGETS_TOGGLE_SWITCH_H
#define UI_WIDGETS_TOGGLE_SWITCH_H

#include <QColor>
#include <QVariantAnimation>
#include <QWidget>

class toggle_switch : public QWidget {
    Q_OBJECT

public:
    explicit toggle_switch(bool checked = false, QWidget* parent = nullptr);

    bool is_checked() const { return m_checked; }
    void set_checked(bool checked, bool animate = false);
    void set_accent(const QColor& accent);

signals:
    void toggled(bool checked);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void enterEvent(QEnterEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    bool m_checked = false;
    bool m_hovered = false;
    qreal m_knob_pos = 0.0;
    QColor m_accent;
    QVariantAnimation* m_anim = nullptr;
};

#endif // UI_WIDGETS_TOGGLE_SWITCH_H
