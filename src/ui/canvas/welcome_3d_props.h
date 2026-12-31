#ifndef UI_CANVAS_WELCOME_3D_PROPS_H
#define UI_CANVAS_WELCOME_3D_PROPS_H

#include <QMatrix4x4>
#include <QOpenGLBuffer>
#include <QOpenGLFunctions_3_3_Core>
#include <QOpenGLShaderProgram>
#include <QOpenGLVertexArrayObject>
#include <QString>
#include <QVector3D>
#include <QVector4D>
#include <array>
#include <cstdint>
#include <memory>
#include <vector>

class welcome_3d_props {
public:
    struct SceneParams {
        QMatrix4x4 view;
        QMatrix4x4 proj;
        QMatrix4x4 view_proj;
        QVector3D  cam_pos{ 0.0f, 2.25f, 5.85f };
        QVector3D  bg_color{ 0.10f, 0.11f, 0.12f };
        QVector3D  accent_color{ 0.85f, 0.78f, 0.58f };
        float      is_light = 0.0f;
        float      time = 0.0f;
    };

    enum class ParticleType : int {
        Petal      = 0, // Drifting white Lunar Tear petals / dandelion fluff
        SlashSpark = 1, // Velocity-stretched golden-white slash sparks & Pod bolts
        YorhaShard = 2, // Translucent pale-gold/white geometric YoRHa shards
        DustPuff   = 3  // Soft warm sage-grey landing dust puffs
    };

    // Exact local-space anchor points for real Virtuous Contract (character-space units)
    // Grip origin is (0, 0, 0); blade extends along +Y and curves gently toward -Z (cutting edge +Z).
    static constexpr QVector3D katana_grip_local()        { return QVector3D(0.0000f,  0.0000f,  0.0000f); }
    static constexpr QVector3D katana_tsuba_local()       { return QVector3D(0.0000f,  0.1460f,  0.0000f); }
    static constexpr QVector3D katana_blade_base_local()  { return QVector3D(0.0000f,  0.1732f,  0.0034f); }
    static constexpr QVector3D katana_blade_tip_local()   { return QVector3D(0.0000f,  1.3661f, -0.1154f); }
    static constexpr QVector3D katana_pommel_local()      { return QVector3D(0.0000f, -0.3056f,  0.0000f); }

    // Exact local-space anchor points for Pod 042 (world-space units, +Z forward)
    static constexpr QVector3D pod_optic_local()          { return QVector3D( 0.000f,  0.022f,  0.078f); }
    static constexpr QVector3D pod_muzzle_local()         { return QVector3D( 0.000f, -0.044f,  0.076f); }
    static constexpr QVector3D pod_thruster_left_local()  { return QVector3D(-0.036f, -0.118f, -0.018f); }
    static constexpr QVector3D pod_thruster_right_local() { return QVector3D( 0.036f, -0.118f, -0.018f); }

    welcome_3d_props();
    ~welcome_3d_props();

    welcome_3d_props(const welcome_3d_props&) = delete;
    welcome_3d_props& operator=(const welcome_3d_props&) = delete;

    bool init(QOpenGLFunctions_3_3_Core* gl, const QString& asset_dir = QString());
    void cleanup();
    bool is_ready() const { return m_ready; }

    // (A) Virtuous Contract Katana
    // holo_dissolve: 0 = solid, 0..1 = YoRHa golden-white holographic materialization/dissolve
    // glow_boost:    0..1 = luminous edge/Fresnel surge on slashes or weapon summon
    void draw_katana(const SceneParams& scene,
                     const QMatrix4x4& model,
                     float holo_dissolve = 0.0f,
                     float glow_boost = 0.0f);

    // (B) Companion Drone Pod 042 & Scanning Beam
    // If scan_active is true, draws the translucent scanning beam from Pod's optic to scan_target.
    // Callers wanting strict opaque-then-transparent sorting can pass scan_active = false here
    // and call draw_pod_beam() during the transparent pass.
    void draw_pod(const SceneParams& scene,
                  const QMatrix4x4& model,
                  float time,
                  float alert_level = 0.0f,
                  const QVector3D& scan_target = QVector3D(0.0f, 0.0f, 0.0f),
                  bool scan_active = false);

    void draw_pod_beam(const SceneParams& scene,
                       const QVector3D& origin,
                       const QVector3D& target,
                       float intensity,
                       float alert_level = 0.0f);

    // Subtle pale-gold YoRHa holographic scanner / tactical reticle ring (additive/premultiplied)
    void draw_pod_holo_ring(const SceneParams& scene,
                            const QVector3D& center,
                            const QVector3D& axis_u,
                            const QVector3D& axis_v,
                            float radius,
                            float intensity,
                            float alert_level = 0.0f);

    // Translucent silver-white motion afterimage ghost ring for YoRHa Evade Dash
    void draw_evade_ghost_ring(const SceneParams& scene,
                               const QVector3D& center,
                               const QVector3D& axis_u,
                               const QVector3D& axis_v,
                               float radius,
                               float intensity);

    // Signature NieR:Automata Perfect Evade silver-white optical flash burst (camera-facing)
    void draw_perfect_evade_flash(const SceneParams& scene,
                                  const QVector3D& center,
                                  float radius,
                                  float intensity);

    // (C) Dynamic Glowing Katana Slash Ribbon Trail (Catmull-Rom subdivided ring buffer)
    void push_slash_sample(const QVector3D& base_world,
                           const QVector3D& tip_world,
                           float intensity = 1.0f,
                           float max_age = 0.26f);
    void update_slash_trail(float dt);
    void clear_slash_trail();
    void draw_slash_trail(const SceneParams& scene);

    // (D) Atmospheric & Combat Particle System (220 batched procedural billboard quads, 1 draw call)
    void tick_particles(float dt,
                        float time,
                        const QVector3D& wind_dir = QVector3D(0.55f, 0.04f, -0.22f),
                        const QVector3D& gather_pos = QVector3D(0.0f, 0.0f, 0.0f),
                        float gather_strength = 0.0f);

    void emit_burst(const QVector3D& pos,
                    const QVector3D& dir,
                    ParticleType type,
                    int count,
                    float speed = 1.6f,
                    float size = 0.06f,
                    float life = 0.55f);

    void emit_slash_sparks(const QVector3D& pos, const QVector3D& dir, int count = 14);
    void emit_yorha_shards(const QVector3D& pos, float radius = 0.22f, int count = 18);
    void emit_meditation_motes(const QVector3D& center, float radius = 0.22f, int count = 3);
    void emit_wake_petals(const QVector3D& pos, int count = 8);
    void emit_dust_puffs(const QVector3D& pos, float strength = 0.7f, int count = 12);
    void emit_pod_bolt(const QVector3D& start, const QVector3D& target);

    void draw_particles(const SceneParams& scene);

    // Diagnostic mesh triangle counts
    int katana_triangle_count() const { return static_cast<int>(m_katana_index_count / 3); }
    int pod_triangle_count() const    { return static_cast<int>(m_pod_index_count / 3); }

private:
    static constexpr int kMaxSlashSamples    = 48;
    static constexpr int kSlashSubdiv        = 4;
    static constexpr int kMaxSlashVerts      = kMaxSlashSamples * kSlashSubdiv * 6;
    static constexpr int kAmbientPetalCount  = 70;
    static constexpr int kMaxParticles       = 220;
    static constexpr int kMaxParticleVerts   = kMaxParticles * 6;
    static constexpr int kMaxBeamVerts       = 48;

    struct SlashSample {
        QVector3D base;
        QVector3D tip;
        float     age = 0.0f;
        float     max_age = 0.26f;
        float     intensity = 1.0f;
        bool      break_before = false;
    };

    struct SlashVert {
        float pos[3];
        float uv[2];       // x = trail age frac [0=leading edge..1=tail], y = blade [0=base..1=tip]
        float intensity;
    };

    struct BeamVert {
        float pos[3];
        float uv[2];       // beam: u=[0..1], v=[-1..1]; flare/reticle: [-1..1]^2
        float mode;        // 0 = beam body, 1 = muzzle glow, 2 = target scan reticle
    };

    struct Particle {
        QVector3D pos{ 0.0f, 0.0f, 0.0f };
        QVector3D vel{ 0.0f, 0.0f, 0.0f };
        QVector4D color{ 1.0f, 1.0f, 1.0f, 1.0f };
        float     age = 0.0f;
        float     life = 1.0f;
        float     size = 0.05f;
        float     end_size = 0.05f;
        float     rotation = 0.0f;
        float     rot_speed = 0.0f;
        float     gravity = 0.0f;
        float     drag = 0.0f;
        float     seed = 0.0f;
        float     glow = 0.0f;
        float     stretch = 1.0f;
        int       type = 0;
        bool      active = false;
        bool      ambient = false;
        bool      vel_aligned = false;
        bool      impact_on_end = false;
    };

    struct ParticleVert {
        float pos[3];
        float uv[2];
        float col[4];
        float meta[4];     // x = type, y = lifeFrac, z = seed, w = glowWeight
    };

    bool build_shaders();
    bool load_real_katana_mesh(const QString& asset_dir);
    bool load_real_pod_mesh(const QString& asset_dir);
    GLuint load_prop_texture(const QString& filepath);
    bool build_katana_mesh();
    bool build_pod_mesh();
    bool build_dynamic_buffers();

    void init_ambient_petals();
    void respawn_ambient_petal(Particle& p, bool random_x_phase);
    Particle* alloc_combat_particle();
    float next_rand();
    void restore_gl_state() const;

    QOpenGLFunctions_3_3_Core* m_gl = nullptr;
    bool m_ready = false;
    uint32_t m_rng = 0x9E3779B9u;

    // Shaders
    std::unique_ptr<QOpenGLShaderProgram> m_pbr_prog;
    std::unique_ptr<QOpenGLShaderProgram> m_tex_pbr_prog;
    std::unique_ptr<QOpenGLShaderProgram> m_beam_prog;
    std::unique_ptr<QOpenGLShaderProgram> m_slash_prog;
    std::unique_ptr<QOpenGLShaderProgram> m_particle_prog;

    // (A) Virtuous Contract mesh (real AXP1 + lossless PBR atlas, with procedural fallback)
    QOpenGLVertexArrayObject m_katana_vao;
    QOpenGLBuffer m_katana_vbo{ QOpenGLBuffer::VertexBuffer };
    QOpenGLBuffer m_katana_ebo{ QOpenGLBuffer::IndexBuffer };
    GLsizei m_katana_index_count = 0;
    bool    m_katana_is_textured = false;
    GLuint  m_vc_albedo_tex = 0;
    GLuint  m_vc_normal_tex = 0;
    GLuint  m_vc_orm_tex = 0;

    // (B) Pod 042 static mesh (real Blender AXP1 + Cycles PBR atlas, with procedural fallback) + dynamic beam buffer
    QOpenGLVertexArrayObject m_pod_vao;
    QOpenGLBuffer m_pod_vbo{ QOpenGLBuffer::VertexBuffer };
    QOpenGLBuffer m_pod_ebo{ QOpenGLBuffer::IndexBuffer };
    GLsizei m_pod_index_count = 0;
    bool    m_pod_is_textured = false;
    GLuint  m_pod_albedo_tex = 0;
    GLuint  m_pod_normal_tex = 0;
    GLuint  m_pod_orm_tex = 0;

    QOpenGLVertexArrayObject m_beam_vao;
    QOpenGLBuffer m_beam_vbo{ QOpenGLBuffer::VertexBuffer };

    // (C) Slash ribbon ring buffer + dynamic VBO
    std::vector<SlashSample> m_slash_samples;
    std::vector<SlashVert>   m_slash_vert_scratch;
    QOpenGLVertexArrayObject m_slash_vao;
    QOpenGLBuffer m_slash_vbo{ QOpenGLBuffer::VertexBuffer };

    // (D) Particle pool + dynamic VBO
    std::array<Particle, kMaxParticles> m_particles{};
    int m_next_combat_slot = kAmbientPetalCount;
    std::vector<int> m_sort_order;
    std::vector<ParticleVert> m_particle_vert_scratch;
    QOpenGLVertexArrayObject m_particle_vao;
    QOpenGLBuffer m_particle_vbo{ QOpenGLBuffer::VertexBuffer };
};

#endif // UI_CANVAS_WELCOME_3D_PROPS_H
