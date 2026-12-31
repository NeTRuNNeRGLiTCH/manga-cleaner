#ifndef UI_CANVAS_WELCOME_3D_WIDGET_H
#define UI_CANVAS_WELCOME_3D_WIDGET_H

#include <QColor>
#include <QElapsedTimer>
#include <QImage>
#include <QMatrix4x4>
#include <QOpenGLBuffer>
#include <QOpenGLFunctions_3_3_Core>
#include <QOpenGLShaderProgram>
#include <QOpenGLVertexArrayObject>
#include <QOpenGLWidget>
#include <QPointF>
#include <QTimer>
#include <QVector2D>
#include <QVector3D>
#include <QVector4D>
#include <array>
#include <memory>

#include "welcome_3d_props.h"

class welcome_3d_widget : public QOpenGLWidget, protected QOpenGLFunctions_3_3_Core {
    Q_OBJECT

public:
    explicit welcome_3d_widget(QWidget* parent = nullptr);
    ~welcome_3d_widget() override;

    void set_active(bool active);
    void set_drag_hover(bool hovering);
    bool is_gl_ready() const { return m_gl_ready; }
    QImage capture_frame();

    // Deterministic showcase preview helper for automated --ui-snapshot visual audits
    // (0 = Idle + Pod + Floating Katana, 1 = Grabbed Overhead Push, 2 = Sprint,
    //  3 = Katana Slash, 4 = Seated Meadow Rest + Pod Hologram,
    //  5 = Grab Perfect Evade + Optical Flash + YoRHa Ghosts + Alert Pod 042)
    void set_preview_showcase_state(int mode);

signals:
    void gl_failed();

protected:
    void initializeGL() override;
    void resizeGL(int w, int h) override;
    void paintGL() override;

    void mousePressEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    static constexpr int kBoneCount = 20;
    static constexpr int kMaxRings = 4;
    static constexpr int kMaxDashGhosts = 6;
    static constexpr float kCharScale = 0.34f; // Miniature desktop-companion scale (~125-140px tall)

    enum class CharState {
        Grounded,
        Grabbed,
        Airborne,
        Landing,
        Evade,
        Attack
    };

    enum class IdleQuirk {
        None,
        PodGlance,
        HairBrush,
        SwordFlourish
    };

    struct Pose {
        std::array<QVector3D, kBoneCount> rot{};
        float pelvis_y = 0.0f;
    };

    struct DustRing {
        QVector2D pos = QVector2D(0.0f, 0.0f);
        float age = 1.0f;
        float intensity = 0.0f;
    };

    struct DashGhostRing {
        QVector3D pos{ 0.0f, 0.0f, 0.0f };
        QVector3D right{ 1.0f, 0.0f, 0.0f };
        QVector3D up{ 0.0f, 1.0f, 0.0f };
        float age = 1.0f;
        float max_age = 0.42f;
        float base_radius = 0.22f;
    };

    static QString resolve_3d_asset_dir();
    static float ground_height(float x, float z, float t);
    static QMatrix4x4 make_bone_local(const QVector3D& pivot, const QVector3D& euler_rad,
                                      const QVector3D& offset = QVector3D(0.0f, 0.0f, 0.0f));

    void cleanup_gl();
    bool build_shaders();
    bool load_character_mesh(const QString& asset_dir);
    bool build_ground_mesh();
    bool build_grass_mesh();
    GLuint load_texture_2d(const QString& filepath, bool clamp_edge = false, bool mipmaps = true);
    void sync_theme_colors();

    void tick();
    void update_physics(float dt);
    void update_pod_and_sword(float dt);
    void update_pose(float dt);
    void update_skeleton_matrices();
    void update_camera_matrices();

    QMatrix4x4 build_character_model_matrix() const;
    QMatrix4x4 compute_katana_world_matrix(const QMatrix4x4& char_model, bool in_hand) const;
    QMatrix4x4 compute_pod_world_matrix() const;

    float next_rand();
    void request_sword_in_hand(bool in_hand, float hold_seconds = 2.6f);
    void start_evade(const QVector2D& evade_dir);
    void start_grab_perfect_evade(const QVector3D& click_world);
    void start_meadow_evade_dash(const QVector3D& target_world);
    void start_attack_combo(const QVector3D& target_world, int max_hits = 3);
    void wake_from_rest(bool emit_swirl);
    void trigger_pod_click_reaction();
    void spawn_ring(float x, float z, float intensity);
    void spawn_dash_ghost(const QVector3D& world_pos, const QVector2D& travel_dir);
    void trigger_heavy_impact(float impact_speed, float fall_height);
    float frustum_half_width_at_z(float z) const;

    bool screen_ray(const QPointF& pos, QVector3D& out_orig, QVector3D& out_dir) const;
    bool raycast_ground(const QPointF& pos, QVector3D& out_pt) const;
    bool hit_test_character(const QPointF& pos) const;
    bool hit_test_pod(const QPointF& pos) const;
    bool ray_to_grab_point(const QPointF& pos, QVector3D& out_pt) const;

    // OpenGL resources
    bool m_gl_funcs_ok = false;
    bool m_gl_ready = false;
    bool m_active = true;
    bool m_drag_hover = false;
    bool m_showcase_frozen = false;

    std::unique_ptr<QOpenGLShaderProgram> m_char_prog;
    std::unique_ptr<QOpenGLShaderProgram> m_ground_prog;
    std::unique_ptr<QOpenGLShaderProgram> m_grass_prog;
    welcome_3d_props m_props;

    QOpenGLVertexArrayObject m_char_vao;
    QOpenGLBuffer m_char_vbo{ QOpenGLBuffer::VertexBuffer };
    QOpenGLBuffer m_char_ebo{ QOpenGLBuffer::IndexBuffer };
    GLsizei m_char_index_count = 0;

    QOpenGLVertexArrayObject m_ground_vao;
    QOpenGLBuffer m_ground_vbo{ QOpenGLBuffer::VertexBuffer };
    QOpenGLBuffer m_ground_ebo{ QOpenGLBuffer::IndexBuffer };
    GLsizei m_ground_index_count = 0;

    QOpenGLVertexArrayObject m_grass_vao;
    QOpenGLBuffer m_grass_vbo{ QOpenGLBuffer::VertexBuffer };
    GLsizei m_grass_vertex_count = 0;

    GLuint m_tex_albedo = 0;
    GLuint m_tex_normal = 0;
    GLuint m_tex_orm = 0;
    GLuint m_tex_ground = 0;
    GLuint m_tex_grass_atlas = 0;

    // Cached theme colors
    QColor m_bg_color;
    QColor m_accent_color;
    bool m_is_light_theme = false;

    // Camera matrices + impact shake/punch
    QVector3D m_cam_eye{ 0.0f, 2.25f, 5.85f };
    QVector3D m_cam_target{ 0.0f, 0.20f, -0.45f };
    QMatrix4x4 m_view;
    QMatrix4x4 m_proj;
    QMatrix4x4 m_view_proj;
    float m_cam_shake_amp = 0.0f;
    float m_cam_shake_phase = 0.0f;
    float m_cam_jolt_y = 0.0f;
    float m_hitstop_timer = 0.0f;

    // Simulation clock & deterministic-quality PRNG
    QTimer* m_frame_timer = nullptr;
    QElapsedTimer m_elapsed;
    float m_time = 0.0f;
    uint32_t m_rng = 0x2B042E7Du;

    // Character physics & locomotion state
    CharState m_state = CharState::Grounded;
    QVector3D m_pos{ 0.0f, 0.0f, 0.25f };
    QVector3D m_vel{ 0.0f, 0.0f, 0.0f };
    float m_yaw = 0.14f;
    float m_prev_yaw = 0.14f;
    float m_yaw_vel = 0.0f;
    float m_body_pitch = 0.0f;
    float m_body_roll = 0.0f;
    float m_body_pitch_vel = 0.0f;
    float m_body_roll_vel = 0.0f;
    float m_stride_phase = 0.0f;
    float m_step_dust_accum = 0.0f;
    float m_squash = 1.0f;
    float m_peak_air_y = 0.0f;

    // Aerial escape flip state
    bool m_air_flip_active = false;
    float m_air_flip_angle = 0.0f;
    float m_air_flip_speed = 0.0f;

    // Secondary dynamic skirt spring physics
    float m_skirt_pitch = 0.0f;
    float m_skirt_pitch_vel = 0.0f;
    float m_skirt_roll = 0.0f;
    float m_skirt_roll_vel = 0.0f;
    float m_skirt_yaw = 0.0f;
    float m_skirt_yaw_vel = 0.0f;

    // Idle personality quirks & tiered rest progression (Phase A vigilant -> Phase B meadow meditation)
    IdleQuirk m_idle_quirk = IdleQuirk::None;
    float m_idle_still_time = 0.0f;
    float m_idle_vigilant_t = 0.0f;   // 0..1 smooth Phase A progression (~3.5s idle)
    float m_rest_meditate_t = 0.0f;   // 0..1 smooth Phase B one-knee meadow kneel (~9s idle)
    bool  m_rest_sword_planted = false;
    bool  m_rest_sword_target = false;
    float m_rest_sword_swap_t = 0.0f;
    float m_quirk_timer = 0.0f;
    float m_quirk_duration = 0.0f;
    float m_quirk_cooldown = 3.5f;
    int m_next_quirk_idx = 0;

    // Grab, overhead prying struggle & break-free escape state
    bool m_cursor_in_widget = false;
    bool m_hovering_char = false;
    bool m_hovering_pod = false;
    float m_hover_glow = 0.0f;
    float m_drag_hover_mix = 0.0f;
    QPointF m_cursor_widget_pos{ -1000.0, -1000.0 };
    QPointF m_last_cursor_widget_pos{ -1000.0, -1000.0 };
    float m_cursor_still_time = 0.0f;
    QVector3D m_cursor_ground_pos{ 0.0f, 0.0f, 0.25f };
    QVector3D m_prev_cursor_ground_pos{ 0.0f, 0.0f, 0.25f };
    QVector2D m_cursor_ground_vel{ 0.0f, 0.0f };
    bool m_has_ground_target = false;
    float m_grab_plane_z = 0.25f;
    QVector3D m_grab_offset{ 0.0f, 0.0f, 0.0f };
    QVector3D m_throw_vel{ 0.0f, 0.0f, 0.0f };
    float m_grab_time = 0.0f;
    float m_grab_break_limit = 2.65f;
    float m_grab_cooldown = 0.0f;
    float m_struggle_level = 0.0f;
    QVector3D m_struggle_offset{ 0.0f, 0.0f, 0.0f };

    // Aggro / irritation, Perfect Evade & 3-Hit Virtuous Contract Katana Combat
    float m_aggro = 0.0f;
    float m_tease_accum = 0.0f;
    float m_evade_timer = 0.0f;
    float m_evade_duration = 0.30f;
    float m_evade_cooldown = 0.0f;
    float m_evade_target_yaw = 0.14f;
    QVector2D m_evade_dir{ 1.0f, 0.0f };
    bool m_evade_chain_counter = false;
    bool m_dash_flourish_mode = false;
    float m_dash_crouch_timer = 0.0f;
    float m_dash_crouch_duration = 0.095f;
    float m_dash_launch_speed = 4.8f;
    float m_dash_ghost_accum = 0.0f;
    float m_dash_arrival_flourish_timer = 0.0f;
    float m_dash_arrival_flourish_dur = 0.64f;
    bool  m_dash_sheath_requested = false;
    QVector3D m_dash_target{ 0.0f, 0.0f, 0.25f };

    // Signature NieR:Automata Grab Perfect Evade + anti-frustration pity window
    bool      m_evade_grab_pity = false;         // Never evade twice in a row
    float     m_guaranteed_grab_window = 0.0f;   // ~3.2s chase window after a grab-evade
    bool      m_grab_evade_mode = false;         // Active athletic side-vault / backstep dodge
    float     m_grab_evade_side = 1.0f;          // +1 right vault, -1 left vault
    float     m_grab_evade_elapsed = 0.0f;
    bool      m_grab_evade_skid_spawned = false;
    QVector3D m_grab_evade_origin{ 0.0f, 0.0f, 0.25f };
    QVector3D m_grab_evade_target{ 0.0f, 0.0f, 0.25f };
    float     m_grab_evade_poise_timer = 0.0f;
    float     m_grab_evade_poise_dur = 0.56f;
    float     m_perfect_evade_flash_timer = 0.0f;
    float     m_perfect_evade_flash_dur = 0.30f;
    QVector3D m_perfect_evade_flash_pos{ 0.0f, 0.34f, 0.25f };
    float     m_pod_evade_reticle_timer = 0.0f;
    float     m_pod_evade_reticle_dur = 1.05f;
    QVector3D m_pod_evade_reticle_pos{ 0.0f, 0.22f, 0.25f };

    int m_combo_step = 0;
    int m_combo_max_hits = 3;
    float m_attack_timer = 0.0f;
    float m_attack_duration = 0.42f;
    float m_attack_cooldown = 0.0f;
    bool m_attack_hit_sparked = false;
    float m_attack_spin_yaw = 0.0f;
    QVector3D m_attack_target{ 0.0f, 0.0f, 0.25f };

    // Virtuous Contract holo-swap state
    bool m_sword_in_hand = false;
    bool m_sword_target_hand = false;
    float m_sword_swap_t = 0.0f;      // 0 = idle, 0..1 = active YoRHa dissolve/materialize
    float m_sword_glow = 0.0f;
    float m_sword_hold_timer = 0.0f;

    // Companion Drone Pod 042 state
    QVector3D m_pod_pos{ -0.34f, 0.65f, 0.02f };
    QVector3D m_pod_vel{ 0.0f, 0.0f, 0.0f };
    float m_pod_yaw = 0.14f;
    float m_pod_pitch = 0.0f;
    float m_pod_alert = 0.0f;
    float m_pod_scan_intensity = 0.0f;
    float m_pod_bolt_cooldown = 0.0f;
    float m_pod_spin_timer = 0.0f;
    float m_pod_spin_duration = 0.72f;
    float m_pod_reticle_timer = 0.0f;
    float m_pod_reticle_duration = 1.15f;
    float m_look_at_pod_timer = 0.0f;
    float m_look_at_pod_duration = 1.50f;
    float m_pod_holo_mote_accum = 0.0f;
    QVector3D m_pod_scan_target{ 0.0f, 0.0f, 0.25f };

    // Landing recovery & grass shockwave state
    float m_landing_timer = 0.0f;
    float m_landing_duration = 0.55f;
    float m_landing_strength = 0.6f;
    QVector2D m_shock_pos{ 0.0f, 0.0f };
    float m_shock_age = 1.0f;
    float m_shock_strength = 0.0f;

    // Smoothly blended 20-bone skeleton pose & GPU Dual-Quaternion skinning arrays
    Pose m_cur_pose;
    std::array<QMatrix4x4, kBoneCount> m_bone_matrices;
    std::array<QVector4D, kBoneCount>  m_bone_dq_real;
    std::array<QVector4D, kBoneCount>  m_bone_dq_dual;

    // Ground impact / footstep dust rings & YoRHa Evade Dash motion afterimage rings
    std::array<DustRing, kMaxRings> m_rings;
    int m_next_ring = 0;
    std::array<DashGhostRing, kMaxDashGhosts> m_dash_ghosts;
    int m_next_dash_ghost = 0;
};

#endif // UI_CANVAS_WELCOME_3D_WIDGET_H
