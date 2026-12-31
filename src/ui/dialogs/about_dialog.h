#ifndef UI_DIALOGS_ABOUT_DIALOG_H
#define UI_DIALOGS_ABOUT_DIALOG_H

#include <QDialog>
#include <QElapsedTimer>

class QFrame;
class QPushButton;
class QVariantAnimation;

class about_dialog : public QDialog {
    Q_OBJECT

public:
    explicit about_dialog(QWidget* parent = nullptr);
    void open_atelier_for_preview() { set_atelier_open(true, false); }

private:
    void handle_logo_click();
    void set_atelier_open(bool open, bool animate = true);
    void apply_theme();

    QWidget* m_logo_trigger = nullptr;
    QFrame* m_atelier_panel = nullptr;
    QWidget* m_atelier_canvas = nullptr;
    QPushButton* m_gpen_btn = nullptr;
    QPushButton* m_tone_btn = nullptr;
    QVariantAnimation* m_height_anim = nullptr;

    QElapsedTimer m_logo_click_timer;
    int m_logo_click_count = 0;
    bool m_atelier_open = false;
};

#endif // UI_DIALOGS_ABOUT_DIALOG_H
