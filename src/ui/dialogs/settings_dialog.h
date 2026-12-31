#ifndef UI_DIALOGS_SETTINGS_DIALOG_H
#define UI_DIALOGS_SETTINGS_DIALOG_H

#include <QButtonGroup>
#include <QColor>
#include <QComboBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QHash>
#include <QLabel>
#include <QLineEdit>
#include <QPair>
#include <QPainterPath>
#include <QPointF>
#include <QPolygonF>
#include <QPushButton>
#include <QRectF>
#include <QScrollArea>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTimer>
#include <QVariantAnimation>
#include <QVector>

#include "src/ui/widgets/toggle_switch.h"

class QPainter;
class QVBoxLayout;
class ai_backend;

// Interactive shortcut keycap button with click-to-capture support
class ShortcutCaptureButton : public QPushButton {
    Q_OBJECT

public:
    explicit ShortcutCaptureButton(const QString& action_id, const QString& initial_seq, QWidget* parent = nullptr);

    QString action_id() const { return m_action_id; }
    QString sequence() const { return m_sequence; }
    void set_sequence(const QString& seq);
    void cancel_capture();

signals:
    void sequence_captured(const QString& action_id, const QString& new_sequence);

protected:
    bool event(QEvent* e) override;
    void keyPressEvent(QKeyEvent* e) override;
    void focusOutEvent(QFocusEvent* e) override;

private:
    void begin_capture();
    void update_visual_state();

    QString m_action_id;
    QString m_sequence;
    bool m_capturing = false;
};

// Smooth 2-segment sliding-pill switcher for seasonal mini-games
class MiniGameSwitcher : public QWidget {
    Q_OBJECT

public:
    explicit MiniGameSwitcher(QWidget* parent = nullptr);

    int current_index() const { return m_index; }
    void set_index(int index, bool animate = true);

signals:
    void index_changed(int index);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    QRectF segment_rect(int idx) const;
    int segment_at(const QPoint& pos) const;

    int m_index = 0;
    int m_hover = -1;
    qreal m_pill_pos = 0.0;
    QVariantAnimation* m_anim = nullptr;
};

// Interactive snowfall, snowball rolling, and snowman stacking mini-game
class SnowfallGameWidget : public QWidget {
    Q_OBJECT

public:
    explicit SnowfallGameWidget(QWidget* parent = nullptr);

    void trigger_gust();
    void reset_scene();

protected:
    void paintEvent(QPaintEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    struct Flake {
        qreal x = 0.0;
        qreal y = 0.0;
        qreal vx = 0.0;
        qreal vy = 0.0;
        qreal radius = 2.0;
        qreal phase = 0.0;
        qreal sway = 0.5;
        qreal spin = 0.0;
        qreal spin_speed = 0.0;
        int layer = 1; // 0 = far, 1 = mid, 2 = near
    };

    struct Snowball {
        int id = 0;
        qreal x = 0.0;
        qreal y = 0.0;
        qreal vx = 0.0;
        qreal vy = 0.0;
        qreal radius = 12.0;
        qreal roll_angle = 0.0;
        int parent_id = -1;
        qreal stack_offset_x = 0.0;
        qreal wobble_phase = 0.0;
        qreal wobble_amp = 0.0;
        bool grounded = false;
        bool collapsing = false;
        qreal collapse_timer = 0.0;
        qreal scarf_phase = 0.0;
    };

    struct SnowParticle {
        qreal x = 0.0;
        qreal y = 0.0;
        qreal vx = 0.0;
        qreal vy = 0.0;
        qreal radius = 2.0;
        qreal life = 1.0;
        qreal max_life = 1.0;
        bool adds_to_floor = true;
    };

    struct PoofRing {
        qreal x = 0.0;
        qreal y = 0.0;
        qreal radius = 6.0;
        qreal max_radius = 28.0;
        qreal life = 1.0;
    };

    void seed_scene();
    Flake make_flake(bool random_y) const;
    void step();

    qreal floor_snow_height_at(qreal x) const;
    qreal floor_surface_y(qreal x) const;
    void add_floor_snow(qreal x, qreal amount, qreal spread_px);
    qreal scoop_floor_snow(qreal x, qreal amount, qreal spread_px);

    int find_ball_index(int id) const;
    int child_of(int parent_id) const;
    int stack_root_of(int ball_id) const;
    QVector<int> stack_chain_from_root(int root_id) const;
    void detach_above(int ball_id);
    void check_stack_stability(int root_id);
    void collapse_stack(int root_id);
    void crumble_ball(const Snowball& b);
    void spawn_snow_burst(qreal x, qreal y, int count, qreal speed, qreal min_r, qreal max_r, bool adds_to_floor);
    int count_snowmen() const;
    void update_hover_cursor(const QPointF& pos);

    void draw_snowball(QPainter& p, const Snowball& b, bool is_held) const;
    void draw_snowman_details(QPainter& p, const QVector<int>& chain) const;

    static constexpr int kFloorBins = 80;
    static constexpr qreal kMinBallRadius = 5.0;
    static constexpr qreal kScoopRadius = 10.0;
    static constexpr qreal kMaxBallRadius = 34.0;

    QVector<Flake> m_flakes;
    QVector<qreal> m_floor_snow;
    QVector<Snowball> m_balls;
    QVector<SnowParticle> m_particles;
    QVector<PoofRing> m_poofs;

    int m_next_ball_id = 1;
    int m_held_id = -1;
    QPointF m_cursor;
    QPointF m_grab_offset;
    QPointF m_held_vel;
    bool m_cursor_in = false;
    qreal m_shed_accum = 0.0;
    qreal m_roll_spray_accum = 0.0;
    qreal m_gust_force = 0.0;
    qreal m_time = 0.0;
    qreal m_scene_w = 640.0;
    QTimer m_timer;
};

// Atmospheric Ramadan fragile fallen-lanterns mini-game
class RamadanGameWidget : public QWidget {
    Q_OBJECT

public:
    explicit RamadanGameWidget(QWidget* parent = nullptr);

    void reset_game();

protected:
    void paintEvent(QPaintEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    struct Star {
        qreal nx = 0.0; // normalized 0..1
        qreal ny = 0.0; // normalized 0..0.65
        qreal size = 1.2;
        qreal phase = 0.0;
        bool sparkle = false;
    };

    enum class LanternState {
        Falling,
        Held,
        Placed
    };

    struct Lantern {
        int id = 0;
        LanternState state = LanternState::Falling;
        qreal x = 0.0;
        qreal y = 0.0;
        qreal base_x = 0.0;
        qreal vx = 0.0;
        qreal vy = 0.5;
        qreal sway_phase = 0.0;
        qreal sway_amp = 6.0;
        qreal tilt = 0.0;
        qreal flame = 1.0;        // 0.0..1.0
        qreal flicker_phase = 0.0;
        qreal smoke_accum = 0.0;
        bool extinguished = false;
        int hue_variant = 0;      // 0 = warm amber, 1 = soft gold, 2 = rose brass
    };

    struct ShatterPiece {
        qreal x = 0.0;
        qreal y = 0.0;
        qreal vx = 0.0;
        qreal vy = 0.0;
        qreal rot = 0.0;
        qreal vrot = 0.0;
        qreal size = 3.0;
        qreal life = 1.0;
        QColor color;
        int kind = 0; // 0 = glass shard, 1 = brass bit, 2 = spark
    };

    struct SmokeWisp {
        qreal x = 0.0;
        qreal y = 0.0;
        qreal vx = 0.0;
        qreal vy = 0.0;
        qreal radius = 2.5;
        qreal life = 1.0;
    };

    struct GlowRing {
        qreal x = 0.0;
        qreal y = 0.0;
        qreal radius = 5.0;
        qreal max_radius = 28.0;
        qreal life = 1.0;
        QColor color;
    };

    struct FloatNote {
        qreal x = 0.0;
        qreal y = 0.0;
        qreal life = 1.0;
        QString text;
        QColor color;
    };

    struct EllipsePrim {
        QPointF center;
        qreal rx = 10.0;
        qreal ry = 10.0;
    };

    struct TriPrim {
        QPointF a;
        QPointF b;
        QPointF c;
    };

    struct MosqueGeometry {
        qreal w = 0.0;
        qreal h = 0.0;
        qreal ground_y = 234.0;
        qreal cx = 320.0;
        qreal scale = 1.0;
        QVector<QRectF> rects;
        QVector<EllipsePrim> ellipses;
        QVector<TriPrim> tris;
        QPainterPath silhouette;
    };

    void seed_scene();
    void rebuild_mosque(qreal w, qreal h);
    bool collides_with_mosque(qreal x, qreal y, qreal hit_r) const;
    Lantern make_falling_lantern(bool stagger_y, qreal forced_x = -1.0) const;
    int find_lantern_index(int id) const;
    void shatter_lantern(int id, const QString& note_text = QString());
    void spawn_smoke(qreal x, qreal y, int count, qreal spread_vx = 0.5);
    int count_lit_placed() const;
    int count_falling() const;
    void update_hover_cursor(const QPointF& pos);
    void draw_lantern(QPainter& p, const Lantern& l) const;
    void step();

    static constexpr qreal kLanternHalfH = 11.5;
    static constexpr qreal kLanternHitR = 8.5;

    QVector<Star> m_stars;
    QVector<Lantern> m_lanterns;
    QVector<ShatterPiece> m_shatter;
    QVector<SmokeWisp> m_smoke;
    QVector<GlowRing> m_rings;
    QVector<FloatNote> m_notes;
    MosqueGeometry m_mosque;

    int m_next_lantern_id = 1;
    int m_held_id = -1;
    QPointF m_cursor_pos;
    QPointF m_grab_offset;
    qreal m_smooth_speed = 0.0;
    qreal m_smooth_vy = 0.0;
    qreal m_spawn_cooldown = 0.0;
    qreal m_skyline_glow = 0.42;
    qreal m_time = 0.0;
    qreal m_scene_w = 640.0;
    int m_broken = 0;
    QTimer m_timer;
};

class settings_dialog : public QDialog {
    Q_OBJECT

public:
    explicit settings_dialog(QWidget* parent = nullptr, ai_backend* backend = nullptr, int initial_tab = 0);

    void unlock_advanced_and_show();
    void select_mini_game(int index);

signals:
    void settings_applied();
    void shortcuts_changed();
    void download_models_requested(int pack_id, const QString& sm_folder, const QString& arch_label, const QString& models_dir);

private:
    void build_ui(int initial_tab);
    void apply_theme();
    void reload_all_controls();
    void refresh_model_status(bool run_scan);
    void update_intel_visibility();
    void update_sfx_visibility();
    void update_export_visibility();
    void reveal_advanced_tab(bool animate);

    QWidget* create_appearance_page();
    QWidget* create_models_page();
    QWidget* create_redraw_page();
    QWidget* create_translation_page();
    QWidget* create_export_page();
    QWidget* create_shortcuts_games_page();
    QWidget* create_advanced_page();

    QWidget* make_scroll_wrap(QWidget* inner);
    QWidget* make_toggle_row(const QString& title, const QString& desc, bool init, toggle_switch*& out_tog, QWidget* parent);

    ai_backend* m_backend = nullptr;
    QButtonGroup* m_nav_group = nullptr;
    QVector<QPushButton*> m_nav_btns;
    QStackedWidget* m_stack = nullptr;

    // Secret 3-click version reveal
    QPushButton* m_btn_version = nullptr;
    QWidget* m_adv_slot = nullptr;
    QPushButton* m_btn_advanced = nullptr;
    int m_version_clicks = 0;
    bool m_advanced_unlocked = false;

    // 1. Appearance controls
    QVector<QPair<QString, QPushButton*>> m_theme_cards;
    toggle_switch* m_tog_screentone = nullptr;

    // 2. Models controls
    QLabel* m_lbl_active_runtime = nullptr;
    QComboBox* m_combo_vendor = nullptr;
    QWidget* m_intel_device_row = nullptr;
    QComboBox* m_combo_intel_device = nullptr;
    QComboBox* m_combo_model_pack = nullptr;
    QLabel* m_lbl_models_summary = nullptr;
    QPushButton* m_btn_download_models = nullptr;
    QVBoxLayout* m_models_list_layout = nullptr;

    // 3. Redraw controls
    toggle_switch* m_tog_include_sfx = nullptr;
    QWidget* m_sfx_mode_row = nullptr;
    QComboBox* m_combo_sfx_mode = nullptr;
    int m_last_active_sfx_mode = 2;
    toggle_switch* m_tog_watermarks = nullptr;

    // 4. Translation controls
    QComboBox* m_combo_trans_provider = nullptr;

    // 5. Export controls
    QComboBox* m_combo_export_fmt = nullptr;
    QWidget* m_quality_row = nullptr;
    QSlider* m_slider_quality = nullptr;
    QLabel* m_lbl_quality = nullptr;
    QWidget* m_psd_text_row = nullptr;
    toggle_switch* m_tog_psd_text = nullptr;
    toggle_switch* m_tog_zip = nullptr;

    // 6. Shortcuts & Games controls
    QScrollArea* m_shortcuts_page_scroll = nullptr;
    QWidget* m_game_card = nullptr;
    QHash<QString, ShortcutCaptureButton*> m_shortcut_btns;
    MiniGameSwitcher* m_game_switcher = nullptr;
    QStackedWidget* m_game_stack = nullptr;
    SnowfallGameWidget* m_snowfall = nullptr;
    RamadanGameWidget* m_ramadan = nullptr;
    QPushButton* m_btn_gust = nullptr;

    // 7. Advanced Options controls
    QSpinBox* m_spin_steps = nullptr;
    QSpinBox* m_spin_seed = nullptr;
    QDoubleSpinBox* m_spin_var_solid = nullptr;
    QDoubleSpinBox* m_spin_var_heavy = nullptr;
    QSpinBox* m_spin_dilation = nullptr;
    toggle_switch* m_tog_cpu_solid = nullptr;
    toggle_switch* m_tog_jit_cache = nullptr;
    toggle_switch* m_tog_fp16 = nullptr;
};

#endif // UI_DIALOGS_SETTINGS_DIALOG_H
