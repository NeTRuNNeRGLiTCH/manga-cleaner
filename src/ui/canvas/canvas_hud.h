#ifndef UI_CANVAS_HUD_H
#define UI_CANVAS_HUD_H

#include <QLabel>
#include <QPushButton>
#include <QWidget>

// Floating bottom Canvas HUD capsule:
//   [ Filmstrip ] [ < 1/6 > ]  |  [ Fit ] [ - 100% + ]  |  [ Mask ] [ Boxes ] [ Text ] [ Wipe ]
class canvas_hud : public QWidget {
    Q_OBJECT

public:
    explicit canvas_hud(QWidget* parent = nullptr);

    void set_page_info(int current_one_based, int total, const QSize& image_size);
    void set_zoom_percent(int pct);
    void set_layer_states(bool show_mask, bool show_boxes, bool show_text, bool wipe_active);
    void set_filmstrip_open(bool open);

signals:
    void prev_page_requested();
    void next_page_requested();
    void filmstrip_toggled(bool open);
    void fit_requested();
    void zoom_in_requested();
    void zoom_out_requested();
    void mask_visibility_toggled(bool visible);
    void boxes_visibility_toggled(bool visible);
    void text_visibility_toggled(bool visible);
    void wipe_curtain_toggled(bool active);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    void build_ui();
    void apply_theme();
    QPushButton* make_icon_btn(const QString& tip, bool checkable = false);
    QPushButton* make_chip_btn(const QString& text, const QString& tip, bool checked = true);

    QPushButton* m_btn_film = nullptr;
    QPushButton* m_btn_prev = nullptr;
    QLabel* m_lbl_page = nullptr;
    QPushButton* m_btn_next = nullptr;
    QLabel* m_lbl_dims = nullptr;

    QPushButton* m_btn_fit = nullptr;
    QPushButton* m_btn_zoom_out = nullptr;
    QLabel* m_lbl_zoom = nullptr;
    QPushButton* m_btn_zoom_in = nullptr;

    QPushButton* m_chip_mask = nullptr;
    QPushButton* m_chip_boxes = nullptr;
    QPushButton* m_chip_text = nullptr;
    QPushButton* m_chip_wipe = nullptr;
};

#endif // UI_CANVAS_HUD_H
