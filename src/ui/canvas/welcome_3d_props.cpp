#include "welcome_3d_props.h"

#include <QDir>
#include <QFile>
#include <QImage>
#include <QOpenGLContext>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 2.0f * kPi;

float clamp01(float x) {
    return std::clamp(x, 0.0f, 1.0f);
}

float lerpf(float a, float b, float t) {
    return a + (b - a) * t;
}

QVector3D catmull_rom(const QVector3D& p0, const QVector3D& p1,
                      const QVector3D& p2, const QVector3D& p3, float t) {
    const float t2 = t * t;
    const float t3 = t2 * t;
    return 0.5f * ((2.0f * p1)
        + (-p0 + p2) * t
        + (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * t2
        + (-p0 + 3.0f * p1 - 3.0f * p2 + p3) * t3);
}

struct PropVertex {
    float pos[3];
    float nrm[3];
    float col[3];      // sRGB base albedo
    float mat[4];      // x = metallic, y = roughness, z = ao, w = partId
    float emissive[3]; // linear emissive boost
};

#pragma pack(push, 1)
struct Axp1Header {
    char     magic[4];
    uint32_t vert_count;
    uint32_t index_count;
    uint32_t flags;
};

struct Axp1Vertex {
    float pos[3];
    float nrm[3];
    float tan[4];
    float uv[2];
};
#pragma pack(pop)

static_assert(sizeof(Axp1Header) == 16, "AXP1 header must be 16 bytes");
static_assert(sizeof(Axp1Vertex) == 48, "AXP1 vertex must be 48 bytes");

struct MaterialDef {
    QVector3D color;
    float     metallic;
    float     roughness;
    float     ao;
    float     part_id;
    QVector3D emissive;
};

struct MeshBuilder {
    std::vector<PropVertex> verts;
    std::vector<uint32_t>   indices;

    uint32_t push_vert(const QVector3D& p, const QVector3D& n, const MaterialDef& m) {
        QVector3D nn = n;
        if (nn.lengthSquared() > 1e-8f) nn.normalize();
        else nn = QVector3D(0.0f, 1.0f, 0.0f);

        PropVertex v{};
        v.pos[0] = p.x(); v.pos[1] = p.y(); v.pos[2] = p.z();
        v.nrm[0] = nn.x(); v.nrm[1] = nn.y(); v.nrm[2] = nn.z();
        v.col[0] = m.color.x(); v.col[1] = m.color.y(); v.col[2] = m.color.z();
        v.mat[0] = m.metallic; v.mat[1] = m.roughness; v.mat[2] = m.ao; v.mat[3] = m.part_id;
        v.emissive[0] = m.emissive.x(); v.emissive[1] = m.emissive.y(); v.emissive[2] = m.emissive.z();

        const uint32_t idx = static_cast<uint32_t>(verts.size());
        verts.push_back(v);
        return idx;
    }

    void add_tri_outward(const QVector3D& a, const QVector3D& b, const QVector3D& c,
                         const QVector3D& expected_nrm, const MaterialDef& m) {
        QVector3D fn = QVector3D::crossProduct(b - a, c - a);
        const bool flip = QVector3D::dotProduct(fn, expected_nrm) < 0.0f;
        if (flip) fn = -fn;
        const QVector3D n = (fn.lengthSquared() > 1e-10f) ? fn.normalized() : expected_nrm.normalized();
        const uint32_t ia = push_vert(a, n, m);
        const uint32_t ib = push_vert(flip ? c : b, n, m);
        const uint32_t ic = push_vert(flip ? b : c, n, m);
        indices.push_back(ia);
        indices.push_back(ib);
        indices.push_back(ic);
    }

    void add_quad_outward(const QVector3D& a, const QVector3D& b,
                          const QVector3D& c, const QVector3D& d,
                          const QVector3D& expected_nrm, const MaterialDef& m) {
        QVector3D fn = QVector3D::crossProduct(b - a, c - a);
        if (fn.lengthSquared() < 1e-10f) fn = QVector3D::crossProduct(c - a, d - a);
        const bool flip = QVector3D::dotProduct(fn, expected_nrm) < 0.0f;
        if (flip) fn = -fn;
        const QVector3D n = (fn.lengthSquared() > 1e-10f) ? fn.normalized() : expected_nrm.normalized();

        const uint32_t i0 = push_vert(a, n, m);
        const uint32_t i1 = push_vert(flip ? d : b, n, m);
        const uint32_t i2 = push_vert(c, n, m);
        const uint32_t i3 = push_vert(flip ? b : d, n, m);
        indices.push_back(i0); indices.push_back(i1); indices.push_back(i2);
        indices.push_back(i0); indices.push_back(i2); indices.push_back(i3);
    }

    void add_quad_smooth(const QVector3D& a, const QVector3D& na,
                         const QVector3D& b, const QVector3D& nb,
                         const QVector3D& c, const QVector3D& nc,
                         const QVector3D& d, const QVector3D& nd,
                         const MaterialDef& m) {
        const QVector3D avg_n = na + nb + nc + nd;
        const QVector3D fn = QVector3D::crossProduct(b - a, c - a);
        const bool flip = QVector3D::dotProduct(fn, avg_n) < 0.0f;

        const uint32_t i0 = push_vert(a, na, m);
        const uint32_t i1 = push_vert(flip ? d : b, flip ? nd : nb, m);
        const uint32_t i2 = push_vert(c, nc, m);
        const uint32_t i3 = push_vert(flip ? b : d, flip ? nb : nd, m);
        indices.push_back(i0); indices.push_back(i1); indices.push_back(i2);
        indices.push_back(i0); indices.push_back(i2); indices.push_back(i3);
    }

    // Crisp 12-edge + 8-corner chamfered box (44 triangles, exact outward normals)
    void add_beveled_box(const QVector3D& center, const QVector3D& half_sz, float bevel,
                         const MaterialDef& m, const QMatrix4x4* xform = nullptr) {
        const float min_h = (std::min)(half_sz.x(), (std::min)(half_sz.y(), half_sz.z()));
        const float b = std::clamp(bevel, 0.0f, min_h * 0.44f);
        const float hx = half_sz.x(), hy = half_sz.y(), hz = half_sz.z();
        const float ix = hx - b,      iy = hy - b,      iz = hz - b;

        auto xpt = [&](const QVector3D& p) -> QVector3D {
            const QVector3D lp = p + center;
            return xform ? xform->map(lp) : lp;
        };
        auto xnrm = [&](const QVector3D& n) -> QVector3D {
            return xform ? xform->mapVector(n).normalized() : n.normalized();
        };

        auto vX = [&](float sx, float sy, float sz) { return xpt(QVector3D(sx * hx, sy * iy, sz * iz)); };
        auto vY = [&](float sx, float sy, float sz) { return xpt(QVector3D(sx * ix, sy * hy, sz * iz)); };
        auto vZ = [&](float sx, float sy, float sz) { return xpt(QVector3D(sx * ix, sy * iy, sz * hz)); };

        // 6 main faces
        for (float s : { -1.0f, 1.0f }) {
            add_quad_outward(vX(s, -1, -1), vX(s,  1, -1), vX(s,  1,  1), vX(s, -1,  1), xnrm(QVector3D(s, 0, 0)), m);
            add_quad_outward(vY(-1, s, -1), vY( 1, s, -1), vY( 1, s,  1), vY(-1, s,  1), xnrm(QVector3D(0, s, 0)), m);
            add_quad_outward(vZ(-1, -1, s), vZ( 1, -1, s), vZ( 1,  1, s), vZ(-1,  1, s), xnrm(QVector3D(0, 0, s)), m);
        }

        if (b <= 1e-5f) return;

        // 12 edge chamfers
        for (float s1 : { -1.0f, 1.0f }) {
            for (float s2 : { -1.0f, 1.0f }) {
                add_quad_outward(vX(s1, s2, -1), vX(s1, s2,  1), vY(s1, s2,  1), vY(s1, s2, -1),
                                 xnrm(QVector3D(s1, s2, 0.0f)), m);
                add_quad_outward(vX(s1, -1, s2), vX(s1,  1, s2), vZ(s1,  1, s2), vZ(s1, -1, s2),
                                 xnrm(QVector3D(s1, 0.0f, s2)), m);
                add_quad_outward(vY(-1, s1, s2), vY( 1, s1, s2), vZ( 1, s1, s2), vZ(-1, s1, s2),
                                 xnrm(QVector3D(0.0f, s1, s2)), m);
            }
        }

        // 8 corner bevel triangles
        for (float sx : { -1.0f, 1.0f }) {
            for (float sy : { -1.0f, 1.0f }) {
                for (float sz : { -1.0f, 1.0f }) {
                    add_tri_outward(vX(sx, sy, sz), vY(sx, sy, sz), vZ(sx, sy, sz),
                                    xnrm(QVector3D(sx, sy, sz)), m);
                }
            }
        }
    }

    // Simple un-beveled box (12 triangles) for compact mechanical struts & slats
    void add_box(const QVector3D& center, const QVector3D& half_sz,
                 const MaterialDef& m, const QMatrix4x4* xform = nullptr) {
        add_beveled_box(center, half_sz, 0.0f, m, xform);
    }

    // Tapered cylinder / frustum along arbitrary axis p0 -> p1
    void add_cylinder(const QVector3D& p0, const QVector3D& p1,
                      float r0, float r1, int segs,
                      bool cap0, bool cap1, bool smooth_sides,
                      const MaterialDef& m,
                      float scale_x = 1.0f, float scale_z = 1.0f) {
        const QVector3D axis = p1 - p0;
        const float len = axis.length();
        if (len < 1e-6f || segs < 3) return;
        const QVector3D dir = axis / len;
        const QVector3D ref = (std::abs(dir.y()) < 0.92f) ? QVector3D(0.0f, 1.0f, 0.0f)
                                                          : QVector3D(1.0f, 0.0f, 0.0f);
        const QVector3D u = QVector3D::crossProduct(ref, dir).normalized();
        const QVector3D v = QVector3D::crossProduct(dir, u).normalized();

        const float dr = r0 - r1;
        for (int i = 0; i < segs; ++i) {
            const float a0 = kTwoPi * static_cast<float>(i) / static_cast<float>(segs);
            const float a1 = kTwoPi * static_cast<float>(i + 1) / static_cast<float>(segs);
            const QVector3D rad0 = u * (std::cos(a0) * scale_x) + v * (std::sin(a0) * scale_z);
            const QVector3D rad1 = u * (std::cos(a1) * scale_x) + v * (std::sin(a1) * scale_z);

            const QVector3D b0 = p0 + rad0 * r0;
            const QVector3D b1 = p0 + rad1 * r0;
            const QVector3D t1 = p1 + rad1 * r1;
            const QVector3D t0 = p1 + rad0 * r1;

            const QVector3D n0 = (u * (std::cos(a0) / (std::max)(0.1f, scale_x))
                                + v * (std::sin(a0) / (std::max)(0.1f, scale_z))
                                + dir * (dr / len)).normalized();
            const QVector3D n1 = (u * (std::cos(a1) / (std::max)(0.1f, scale_x))
                                + v * (std::sin(a1) / (std::max)(0.1f, scale_z))
                                + dir * (dr / len)).normalized();

            if (smooth_sides) {
                add_quad_smooth(b0, n0, b1, n1, t1, n1, t0, n0, m);
            }
            else {
                add_quad_outward(b0, b1, t1, t0, (n0 + n1).normalized(), m);
            }

            if (cap0 && r0 > 1e-5f) {
                add_tri_outward(p0, b1, b0, -dir, m);
            }
            if (cap1 && r1 > 1e-5f) {
                add_tri_outward(p1, t0, t1, dir, m);
            }
        }
    }
};

// ============================================================================
// GLSL 3.30 Core Shaders — Textured AXP1 Hero Props (Virtuous Contract & Pod 042)
// Tangent-space NormalGL + Baked Cycles AO + Calibrated PBR ORM
// + YoRHa Holographic Dissolve (uPropMode == 0) & Live Pod 042 Optics/Arms (uPropMode == 1)
// ============================================================================
constexpr const char* kTexPbrVertSrc = R"(#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNrm;
layout(location = 2) in vec4 aTan;
layout(location = 3) in vec2 aUv;

uniform mat4  uModel;
uniform mat3  uNormalMat;
uniform mat4  uViewProj;
uniform float uTime;
uniform int   uPropMode;   // 0 = Virtuous Contract, 1 = Pod 042
uniform float uAlertLevel;

out vec3  vWorldPos;
out vec3  vWorldNrm;
out vec3  vWorldTan;
out float vTanW;
out vec2  vUv;
out vec3  vLocalPos;

void main() {
    vec3 localPos = aPos;

    // Subtle mechanical pendulum sway & combat brace on Pod 042 articulated manipulator arms
    // (geometrically isolated strictly below shoulder socket y = -0.088 and clear of rear thruster bells)
    if (uPropMode == 1 && aPos.y < -0.088 && (aPos.y < -0.126 || (abs(aPos.x) > 0.044 && aPos.z > -0.008))) {
        float armDrop = clamp((-aPos.y - 0.088) / 0.140, 0.0, 1.0);
        float side = (aPos.x >= 0.0) ? 1.0 : -1.0;
        float freq = 2.2 + 2.8 * uAlertLevel;
        localPos.z += sin(uTime * freq + side * 0.85) * (0.007 + 0.008 * uAlertLevel) * armDrop;
        localPos.x += side * (0.014 * uAlertLevel) * armDrop;
    }

    vec4 wp = uModel * vec4(localPos, 1.0);
    vWorldPos = wp.xyz;
    vec3 wn = uNormalMat * aNrm;
    vec3 wt = mat3(uModel) * aTan.xyz;
    vWorldNrm = (dot(wn, wn) > 1e-8) ? normalize(wn) : vec3(0.0, 1.0, 0.0);
    vWorldTan = (dot(wt, wt) > 1e-8) ? normalize(wt) : vec3(1.0, 0.0, 0.0);
    vTanW     = (aTan.w < 0.0) ? -1.0 : 1.0;
    vUv       = aUv;
    vLocalPos = aPos;
    gl_Position = uViewProj * wp;
}
)";

constexpr const char* kTexPbrFragSrc = R"(#version 330 core
in vec3  vWorldPos;
in vec3  vWorldNrm;
in vec3  vWorldTan;
in float vTanW;
in vec2  vUv;
in vec3  vLocalPos;

uniform sampler2D uAlbedoTex;
uniform sampler2D uNormalTex;
uniform sampler2D uOrmTex;

uniform vec3  uCamPos;
uniform vec3  uBgColor;
uniform vec3  uAccentColor;
uniform float uIsLight;
uniform float uTime;
uniform int   uPropMode;      // 0 = Virtuous Contract, 1 = Pod 042
uniform float uHoloDissolve;
uniform float uGlowBoost;
uniform float uAlertLevel;

out vec4 FragColor;

const float PI = 3.14159265359;

vec3 srgbToLinear(vec3 c) {
    return pow(max(c, vec3(0.0001)), vec3(2.2));
}

vec3 linearToSrgb(vec3 c) {
    return pow(max(c, vec3(0.00001)), vec3(1.0 / 2.2));
}

vec3 acesToneMap(vec3 x) {
    const float a = 2.51;
    const float b = 0.03;
    const float c = 2.43;
    const float d = 0.59;
    const float e = 0.14;
    return clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0);
}

float hash31(vec3 p) {
    p = fract(p * 0.1031);
    p += dot(p, p.yzx + 33.33);
    return fract((p.x + p.y) * p.z);
}

float distributionGGX(float NdotH, float rough) {
    float a = rough * rough;
    float a2 = a * a;
    float denom = NdotH * NdotH * (a2 - 1.0) + 1.0;
    return a2 / max(PI * denom * denom, 0.0001);
}

float geometrySchlickGGX(float NdotV, float rough) {
    float r = rough + 1.0;
    float k = (r * r) / 8.0;
    return NdotV / max(NdotV * (1.0 - k) + k, 0.0001);
}

vec3 evalLight(vec3 N, vec3 V, vec3 L, vec3 radiance,
               vec3 albedo, float rough, float metal, vec3 F0) {
    vec3 H = normalize(V + L);
    float NdotL = max(dot(N, L), 0.0);
    if (NdotL <= 0.0001) return vec3(0.0);
    float NdotV = max(dot(N, V), 0.001);
    float NdotH = max(dot(N, H), 0.0);
    float HdotV = max(dot(H, V), 0.0);

    float D = distributionGGX(NdotH, rough);
    float G = geometrySchlickGGX(NdotV, rough) * geometrySchlickGGX(NdotL, rough);
    float om = clamp(1.0 - HdotV, 0.0, 1.0);
    float om2 = om * om;
    vec3 F = F0 + (1.0 - F0) * (om2 * om2 * om);

    vec3 spec = (D * G * F) / max(4.0 * NdotV * NdotL, 0.001);
    vec3 kD = (vec3(1.0) - F) * (1.0 - metal);
    return (kD * albedo / PI + spec) * radiance * NdotL;
}

void main() {
    float holoGlow = 0.0;
    if (uPropMode == 0 && uHoloDissolve > 0.001) {
        float yNorm = clamp((vLocalPos.y + 0.35) / 1.75, 0.0, 1.0);
        vec3 cell = floor(vLocalPos * vec3(24.0, 18.0, 24.0));
        float jitter = (hash31(cell) - 0.5) * 0.22;
        float sweep = 1.0 - yNorm + jitter;
        float thresh = uHoloDissolve * 1.18 - 0.08;
        if (sweep < thresh) discard;
        float edgeDist = sweep - thresh;
        holoGlow = exp(-edgeDist * edgeDist * 130.0) * 2.4;
        float scan = 0.5 + 0.5 * sin(vLocalPos.y * 55.0 - uTime * 18.0);
        holoGlow += (0.28 + 0.32 * scan) * uHoloDissolve;
    }

    vec3 albedo    = srgbToLinear(texture(uAlbedoTex, vUv).rgb);
    vec4 ormTex    = texture(uOrmTex, vUv);
    float ao        = mix(0.55, 1.0, ormTex.r);
    float roughness = clamp(ormTex.g, 0.12, 0.95);
    float metallic  = clamp(ormTex.b, 0.0, 1.0);
    float partMask  = ormTex.a;

    vec3 geomN = normalize(vWorldNrm);
    if (!gl_FrontFacing) geomN = -geomN;
    vec3 orthoT = vWorldTan - geomN * dot(geomN, vWorldTan);
    vec3 N = geomN;
    if (dot(orthoT, orthoT) > 1e-8) {
        vec3 T = normalize(orthoT);
        vec3 B = cross(geomN, T) * vTanW;
        vec3 mapN = texture(uNormalTex, vUv).xyz * 2.0 - 1.0;
        mapN.xy *= 0.90;
        N = normalize(mat3(T, B, geomN) * normalize(mapN));
    }

    vec3 V = normalize(uCamPos - vWorldPos);
    float NdotV = max(dot(N, V), 0.001);
    vec3 F0 = mix(vec3(0.04), albedo, metallic);

    vec3 L_key  = normalize(vec3( 0.48, 0.80,  0.56));
    vec3 L_fill = normalize(vec3(-0.76, 0.36,  0.48));
    vec3 L_rim  = normalize(vec3(-0.32, 0.58, -0.78));

    vec3 keyCol  = mix(vec3(1.03, 1.01, 0.97), vec3(1.05, 1.03, 0.99), uIsLight) * 2.95;
    vec3 fillCol = mix(vec3(0.78, 0.84, 0.90), vec3(0.84, 0.88, 0.92), uIsLight) * 1.35;
    vec3 rimCol  = mix(vec3(0.88, 0.91, 0.95), vec3(0.92, 0.94, 0.96), uIsLight) * mix(1.95, 0.95, uIsLight);

    vec3 Lo = vec3(0.0);
    Lo += evalLight(N, V, L_key,  keyCol,  albedo, roughness, metallic, F0);
    Lo += evalLight(N, V, L_fill, fillCol, albedo, roughness, metallic, F0);
    Lo += evalLight(N, V, L_rim,  rimCol,  albedo, roughness, metallic, F0);

    // Procedural overcast sky-meadow reflection IBL so polished steel, gold trim & gunmetal gleam!
    vec3 R = reflect(-V, N);
    float skyBand = smoothstep(-0.18, 0.58, R.y);
    float horizonGlint = exp(-pow(R.y * 3.6 - 0.35, 2.0));
    vec3 envGround = mix(vec3(0.11, 0.13, 0.10), vec3(0.26, 0.29, 0.22), uIsLight);
    vec3 envSky    = mix(vec3(0.46, 0.49, 0.54), vec3(0.76, 0.78, 0.80), uIsLight);
    vec3 envCol    = mix(envGround, envSky, skyBand) + vec3(0.55, 0.56, 0.52) * horizonGlint * (1.0 - roughness);

    float omV = clamp(1.0 - NdotV, 0.0, 1.0);
    float omV2 = omV * omV;
    vec3 F_env = F0 + (max(vec3(1.0 - roughness), F0) - F0) * (omV2 * omV2 * omV);
    vec3 specIbl = envCol * F_env * mix(0.28, 1.25, metallic) * (1.0 - roughness * 0.58) * ao;

    float hemi = N.y * 0.5 + 0.5;
    vec3 diffAmb = mix(envGround, envSky * 0.72, hemi) * albedo * (1.0 - metallic) * ao * 0.98;
    vec3 rimGlow = vec3(0.82, 0.86, 0.90) * pow(omV, 3.2) * mix(0.28, 0.09, uIsLight);

    vec3 emissive = vec3(0.0);
    if (uPropMode == 0) {
        // Virtuous Contract: luminous YoRHa blade sheen & holographic swap energy
        float bladeZone = smoothstep(0.16, 0.24, vLocalPos.y);
        vec3 holoCol = vec3(1.18, 1.04, 0.74) * holoGlow;
        vec3 boostCol = mix(vec3(0.95, 0.97, 1.02), vec3(1.12, 0.98, 0.68), 0.38)
                      * uGlowBoost * (0.20 * bladeZone + 0.85 * pow(omV, 2.2));
        emissive = holoCol + boostCol;
    }
    else if (uPropMode == 1) {
        // Pod 042 live emissive channels encoded in ORM alpha:
        // 0.25 = primary optic eye, 0.50 = hover thruster cores, 0.75 = antenna LED tips & sub-sensor
        if (partMask > 0.15 && partMask < 0.38) {
            float rEye = length(vLocalPos.xy - vec2(0.0, 0.022)) / 0.022;
            float pupil = exp(-rEye * rEye * 3.6);
            float apertureRing = exp(-pow((rEye - 0.64) * 8.5, 2.0));
            float pulse = 0.88 + 0.12 * sin(uTime * mix(3.2, 11.5, uAlertLevel));
            vec3 calmEye  = vec3(1.85, 1.48, 0.82);
            vec3 alertEye = vec3(2.85, 0.42, 0.16);
            vec3 eyeCol = mix(calmEye, alertEye, clamp(uAlertLevel, 0.0, 1.0));
            emissive = eyeCol * (0.45 + 0.95 * pupil + 0.55 * apertureRing) * pulse;
        }
        else if (partMask >= 0.38 && partMask < 0.62) {
            float flicker = 0.86 + 0.14 * sin(uTime * 19.0 + vLocalPos.x * 40.0);
            vec3 thrustCol = mix(vec3(0.68, 1.22, 1.55), vec3(1.15, 1.45, 1.85), uAlertLevel);
            emissive = thrustCol * flicker * (0.95 + 0.55 * uAlertLevel);
        }
        else if (partMask >= 0.62 && partMask < 0.88) {
            float blink = smoothstep(0.35, 0.95, 0.5 + 0.5 * sin(uTime * mix(2.4, 8.5, uAlertLevel)));
            vec3 ledCol = mix(vec3(1.15, 0.95, 0.52), vec3(1.95, 0.35, 0.18), uAlertLevel);
            emissive = ledCol * (0.24 + 0.68 * blink);
        }
    }

    vec3 color = diffAmb + specIbl + Lo + rimGlow + emissive;
    color = linearToSrgb(acesToneMap(color));

    // Gentle distant horizon fog matching the NieR meadow backdrop
    float distCam = length(uCamPos - vWorldPos);
    float fog = smoothstep(10.5, 24.0, distCam) * 0.68;
    color = mix(color, uBgColor, fog);

    FragColor = vec4(color, 1.0);
}
)";

// ============================================================================
// GLSL 3.30 Core Shaders — Shared PBR + Emissive + YoRHa Holo Shader
// Matches welcome_3d_widget's NieR daylight (L_key/L_fill/L_rim) & ACES curve!
// ============================================================================
constexpr const char* kPbrVertSrc = R"(#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNrm;
layout(location = 2) in vec3 aCol;
layout(location = 3) in vec4 aMat;      // x=metallic, y=roughness, z=ao, w=partId
layout(location = 4) in vec3 aEmissive;

uniform mat4  uModel;
uniform mat3  uNormalMat;
uniform mat4  uViewProj;
uniform float uTime;
uniform int   uPropMode;   // 0 = Virtuous Contract, 1 = Pod 042
uniform float uAlertLevel;

out vec3  vWorldPos;
out vec3  vWorldNrm;
out vec3  vLocalPos;
out vec3  vAlbedoSrgb;
out vec3  vMatParams;      // x=metallic, y=roughness, z=ao
out float vPartId;
out vec3  vEmissive;

void main() {
    vec3 localPos = aPos;

    // Gentle fluid silk tassel sway on Virtuous Contract (partId == 2)
    if (uPropMode == 0 && aMat.w > 1.5 && aMat.w < 2.5) {
        float drop = clamp((-aPos.y - 0.24) / 0.22, 0.0, 1.0);
        float sway = drop * drop;
        localPos.x += sin(uTime * 3.1 + aPos.y * 8.5) * 0.024 * sway;
        localPos.z += (cos(uTime * 2.3 + aPos.y * 6.5) * 0.018 - 0.016) * sway;
    }

    // Subtle mechanical pendulum sway & combat brace on Pod 042 hanging arms (partId == 3)
    if (uPropMode == 1 && aMat.w > 2.5 && aMat.w < 3.5) {
        float armDrop = clamp((-aPos.y - 0.075) / 0.145, 0.0, 1.0);
        float side = (aPos.x >= 0.0) ? 1.0 : -1.0;
        float freq = 2.2 + 2.8 * uAlertLevel;
        localPos.z += sin(uTime * freq + side * 0.85) * (0.007 + 0.008 * uAlertLevel) * armDrop;
        localPos.x += side * (0.014 * uAlertLevel) * armDrop;
    }

    vec4 wp = uModel * vec4(localPos, 1.0);
    vWorldPos = wp.xyz;

    vec3 wn = uNormalMat * aNrm;
    vWorldNrm = (dot(wn, wn) > 1e-8) ? normalize(wn) : vec3(0.0, 1.0, 0.0);

    vLocalPos   = aPos;
    vAlbedoSrgb = aCol;
    vMatParams  = aMat.xyz;
    vPartId     = aMat.w;
    vEmissive   = aEmissive;

    gl_Position = uViewProj * wp;
}
)";

constexpr const char* kPbrFragSrc = R"(#version 330 core
in vec3  vWorldPos;
in vec3  vWorldNrm;
in vec3  vLocalPos;
in vec3  vAlbedoSrgb;
in vec3  vMatParams;
in float vPartId;
in vec3  vEmissive;

uniform vec3  uCamPos;
uniform vec3  uBgColor;
uniform vec3  uAccentColor;
uniform float uIsLight;
uniform float uTime;
uniform int   uPropMode;      // 0 = Virtuous Contract, 1 = Pod 042
uniform float uHoloDissolve;  // 0..1 YoRHa holographic dissolve
uniform float uGlowBoost;     // 0..1 blade edge / summon glow surge
uniform float uAlertLevel;    // 0..1 Pod 042 alert shift (amber -> crimson)

out vec4 FragColor;

const float PI = 3.14159265359;

vec3 srgbToLinear(vec3 c) {
    return pow(max(c, vec3(0.0001)), vec3(2.2));
}

vec3 linearToSrgb(vec3 c) {
    return pow(max(c, vec3(0.00001)), vec3(1.0 / 2.2));
}

vec3 acesToneMap(vec3 x) {
    const float a = 2.51;
    const float b = 0.03;
    const float c = 2.43;
    const float d = 0.59;
    const float e = 0.14;
    return clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0);
}

float distributionGGX(float NdotH, float rough) {
    float a = rough * rough;
    float a2 = a * a;
    float denom = NdotH * NdotH * (a2 - 1.0) + 1.0;
    return a2 / max(PI * denom * denom, 0.0001);
}

float geometrySchlickGGX(float NdotV, float rough) {
    float r = rough + 1.0;
    float k = (r * r) / 8.0;
    return NdotV / max(NdotV * (1.0 - k) + k, 0.0001);
}

vec3 evalLight(vec3 N, vec3 V, vec3 L, vec3 radiance,
               vec3 albedo, float rough, float metal, vec3 F0) {
    vec3 H = normalize(V + L);
    float NdotL = max(dot(N, L), 0.0);
    if (NdotL <= 0.0001) return vec3(0.0);
    float NdotV = max(dot(N, V), 0.001);
    float NdotH = max(dot(N, H), 0.0);
    float HdotV = max(dot(H, V), 0.0);

    float D = distributionGGX(NdotH, rough);
    float G = geometrySchlickGGX(NdotV, rough) * geometrySchlickGGX(NdotL, rough);
    float oneMinusHV = clamp(1.0 - HdotV, 0.0, 1.0);
    float fPow = oneMinusHV * oneMinusHV;
    fPow = fPow * fPow * oneMinusHV;
    vec3  F = F0 + (1.0 - F0) * fPow;

    vec3 spec = (D * G * F) / max(4.0 * NdotV * NdotL, 0.001);
    vec3 kD = (vec3(1.0) - F) * (1.0 - metal);
    return (kD * albedo / PI + spec) * radiance * NdotL;
}

float hash31(vec3 p) {
    p = fract(p * 0.1031);
    p += dot(p, p.yzx + 33.33);
    return fract((p.x + p.y) * p.z);
}

void main() {
    // YoRHa golden-white geometric holographic dissolve for Virtuous Contract teleport/swap
    vec3 holoEdgeGlow = vec3(0.0);
    if (uHoloDissolve > 0.002) {
        vec3 cell = floor(vLocalPos * 26.0 + vec3(0.0, uTime * 2.2, 0.0));
        float cellRand = hash31(cell);
        float sweep = clamp((vLocalPos.y + 0.45) / 1.85, 0.0, 1.0);
        float field = mix(sweep, cellRand, 0.34);
        float thresh = uHoloDissolve * 1.16 - 0.08;
        if (field < thresh) {
            discard;
        }
        float edgeBand = 1.0 - smoothstep(0.0, 0.14, field - thresh);
        float scanline = 0.5 + 0.5 * sin(vLocalPos.y * 120.0 - uTime * 22.0);
        vec3 yorhaGold = vec3(1.85, 1.58, 1.02);
        vec3 yorhaWhite = vec3(1.65, 1.70, 1.78);
        holoEdgeGlow = mix(yorhaGold, yorhaWhite, scanline * 0.45) * (edgeBand * 2.1 + uHoloDissolve * 0.38 * scanline);
    }

    vec3 albedo = srgbToLinear(vAlbedoSrgb);
    float metallic  = clamp(vMatParams.x, 0.0, 1.0);
    float roughness = clamp(vMatParams.y, 0.10, 0.95);
    float ao        = clamp(vMatParams.z, 0.35, 1.0);

    vec3 N = normalize(vWorldNrm);
    if (!gl_FrontFacing) N = -N;
    vec3 V = normalize(uCamPos - vWorldPos);
    float NdotV = max(dot(N, V), 0.001);

    vec3 F0 = mix(vec3(0.04), albedo, metallic);

    // Exact NieR overcast daylight + crisp silver rim light matching 2B
    vec3 L_key  = normalize(vec3( 0.48, 0.80,  0.56));
    vec3 L_fill = normalize(vec3(-0.76, 0.36,  0.48));
    vec3 L_rim  = normalize(vec3(-0.32, 0.58, -0.78));

    vec3 keyCol  = mix(vec3(1.02, 1.01, 0.97), vec3(1.05, 1.03, 0.99), uIsLight) * 2.85;
    vec3 fillCol = mix(vec3(0.78, 0.84, 0.90), vec3(0.84, 0.88, 0.92), uIsLight) * 1.25;
    vec3 rimCol  = mix(vec3(0.86, 0.90, 0.94), vec3(0.92, 0.94, 0.96), uIsLight) * mix(1.90, 0.90, uIsLight);

    vec3 Lo = vec3(0.0);
    Lo += evalLight(N, V, L_key,  keyCol,  albedo, roughness, metallic, F0);
    Lo += evalLight(N, V, L_fill, fillCol, albedo, roughness, metallic, F0);
    Lo += evalLight(N, V, L_rim,  rimCol,  albedo, roughness, metallic, F0);

    // Hemisphere diffuse ambient + procedural overcast sky-meadow metallic IBL reflection
    float hemi = N.y * 0.5 + 0.5;
    vec3 skyAmb    = mix(vec3(0.36, 0.38, 0.41), vec3(0.62, 0.64, 0.66), uIsLight);
    vec3 meadowAmb = mix(vec3(0.13, 0.15, 0.12), vec3(0.28, 0.31, 0.24), uIsLight);
    vec3 diffAmb   = mix(meadowAmb, skyAmb, hemi) * albedo * (1.0 - metallic * 0.85) * ao * 1.05;

    vec3 R = reflect(-V, N);
    float reflHemi = smoothstep(-0.35, 0.65, R.y);
    float horizonBand = exp(-pow(R.y * 3.8, 2.0));
    vec3 envCol = mix(meadowAmb * 1.35, skyAmb * 1.95, reflHemi)
                + vec3(0.88, 0.90, 0.93) * horizonBand * mix(0.65, 0.95, uIsLight);
    float oneMinusNV = clamp(1.0 - NdotV, 0.0, 1.0);
    float fresnel = pow(oneMinusNV, 3.6);
    vec3 specF = F0 + (max(vec3(1.0 - roughness), F0) - F0) * fresnel;
    vec3 specIbl = envCol * specF * (1.0 - roughness * 0.62) * ao * mix(0.85, 1.15, metallic);

    // Subtle silhouette rim light matching 2B
    vec3 rimGlow = vec3(0.82, 0.86, 0.90) * pow(oneMinusNV, 3.2) * mix(0.30, 0.10, uIsLight);

    // Dynamic emissive channels per prop part
    vec3 emissive = vEmissive;

    if (uPropMode == 0) {
        // Virtuous Contract: razor-edge & summon Fresnel shimmer
        float isBladeEdge = (vPartId > 0.5 && vPartId < 1.5) ? 1.0 : 0.0;
        vec3 swordGlowCol = mix(vec3(1.05, 0.96, 0.72), vec3(1.15, 1.22, 1.30), 0.40);
        emissive += swordGlowCol * uGlowBoost * (isBladeEdge * 0.85 + pow(oneMinusNV, 2.2) * 0.95);
    }
    else if (uPropMode == 1) {
        // Pod 042 optic eye lens (partId == 1): warm amber-ivory -> tactical crimson-orange
        if (vPartId > 0.5 && vPartId < 1.5) {
            float rEye = length(vLocalPos.xy - vec2(0.0, 0.022)) / 0.024;
            float pupil = exp(-rEye * rEye * 3.8);
            float apertureRing = exp(-pow((rEye - 0.62) * 8.5, 2.0));
            float pulse = 0.88 + 0.12 * sin(uTime * mix(3.2, 11.5, uAlertLevel));
            vec3 calmEye  = vec3(1.85, 1.48, 0.82);
            vec3 alertEye = vec3(2.85, 0.42, 0.16);
            vec3 eyeCol = mix(calmEye, alertEye, clamp(uAlertLevel, 0.0, 1.0));
            emissive = eyeCol * (0.45 + 0.95 * pupil + 0.55 * apertureRing) * pulse;
        }
        // Pod 042 bottom hover thruster vents (partId == 2)
        else if (vPartId > 1.5 && vPartId < 2.5) {
            float flicker = 0.86 + 0.14 * sin(uTime * 19.0 + vLocalPos.x * 40.0);
            vec3 thrustCol = mix(vec3(0.68, 1.22, 1.55), vec3(1.15, 1.45, 1.85), uAlertLevel);
            emissive = thrustCol * flicker * (0.95 + 0.55 * uAlertLevel);
        }
        // Pod 042 antenna telemetry tips (partId == 4)
        else if (vPartId > 3.5) {
            float blink = smoothstep(0.35, 0.95, 0.5 + 0.5 * sin(uTime * mix(2.4, 8.5, uAlertLevel)));
            vec3 ledCol = mix(vec3(1.15, 0.95, 0.52), vec3(1.95, 0.35, 0.18), uAlertLevel);
            emissive = ledCol * (0.20 + 0.65 * blink);
        }
    }

    vec3 color = diffAmb + specIbl + Lo + rimGlow + emissive + holoEdgeGlow;
    color = linearToSrgb(acesToneMap(color));

    // Gentle distant horizon fog consistent with welcome_3d_widget
    float distCam = length(uCamPos - vWorldPos);
    float fog = smoothstep(9.0, 22.5, distCam);
    color = mix(color, uBgColor, fog);

    FragColor = vec4(color, 1.0);
}
)";

// ============================================================================
// GLSL 3.30 Core Shaders — Pod 042 Scanning Beam / Laser Pulse & Target Reticle
// Premultiplied alpha (GL_ONE, GL_ONE_MINUS_SRC_ALPHA) for dark & light themes
// ============================================================================
constexpr const char* kBeamVertSrc = R"(#version 330 core
layout(location = 0) in vec3  aPos;
layout(location = 1) in vec2  aUv;
layout(location = 2) in float aMode;

uniform mat4 uViewProj;

out vec2  vUv;
out float vMode;

void main() {
    vUv   = aUv;
    vMode = aMode;
    gl_Position = uViewProj * vec4(aPos, 1.0);
}
)";

constexpr const char* kBeamFragSrc = R"(#version 330 core
in vec2  vUv;
in float vMode;

uniform float uTime;
uniform float uIntensity;
uniform float uAlertLevel;
uniform float uIsLight;

out vec4 FragColor;

void main() {
    float intensity = clamp(uIntensity, 0.0, 1.5);
    if (intensity <= 0.001) discard;

    vec3 calmCore  = mix(vec3(1.00, 0.96, 0.84), vec3(0.95, 0.78, 0.42), uIsLight);
    vec3 calmHalo  = mix(vec3(0.76, 0.88, 0.98), vec3(0.74, 0.64, 0.40), uIsLight);
    vec3 alertCore = vec3(1.00, 0.78, 0.48);
    vec3 alertHalo = vec3(1.00, 0.30, 0.16);

    vec3 coreCol = mix(calmCore, alertCore, uAlertLevel);
    vec3 haloCol = mix(calmHalo, alertHalo, uAlertLevel);

    vec3 rgb = vec3(0.0);
    float alpha = 0.0;

    if (vMode < 0.5) {
        // Scanning beam ribbon: vUv.x in [0..1] along beam, vUv.y in [-1..1] across width
        float u = vUv.x;
        float r = abs(vUv.y);
        float core = exp(-r * r * 38.0);
        float halo = exp(-r * r * 5.2);
        float endFade = smoothstep(0.0, 0.06, u) * smoothstep(1.0, 0.92, u);
        float scanWave = 0.72 + 0.28 * sin(u * 34.0 - uTime * 22.0);
        float finePulse = 0.85 + 0.15 * sin(u * 85.0 - uTime * 38.0);

        float shape = (core * 1.15 + halo * 0.42 * scanWave) * endFade * finePulse * intensity;
        rgb = mix(haloCol, coreCol, clamp(core * 1.25, 0.0, 1.0)) * shape;
        alpha = clamp(shape * mix(0.28, 0.68, uIsLight), 0.0, 0.88);
    }
    else if (vMode < 1.5) {
        // Soft muzzle flare at Pod 042 optic
        float r = length(vUv);
        if (r > 1.0) discard;
        float glow = exp(-r * r * 6.5) * (1.0 - r);
        float star = exp(-abs(vUv.x) * 14.0) * exp(-abs(vUv.y) * 3.5)
                   + exp(-abs(vUv.y) * 14.0) * exp(-abs(vUv.x) * 3.5);
        float shape = (glow * 0.90 + star * 0.38) * intensity;
        rgb = mix(haloCol, coreCol, 0.72) * shape;
        alpha = clamp(shape * mix(0.22, 0.58, uIsLight), 0.0, 0.85);
    }
    else if (vMode < 2.5) {
        // Rotating segmented YoRHa scanning reticle at target point
        float r = length(vUv);
        if (r > 1.0) discard;
        float ang = atan(vUv.y, vUv.x) + uTime * 2.4;
        float seg = smoothstep(-0.15, 0.25, cos(ang * 4.0));
        float outerRing = exp(-pow((r - 0.74) * 14.0, 2.0)) * (0.35 + 0.65 * seg);
        float innerRing = exp(-pow((r - 0.36) * 18.0, 2.0)) * 0.65;
        float centerDot = exp(-r * r * 42.0);
        float shape = (outerRing + innerRing + centerDot) * intensity;
        rgb = mix(haloCol, coreCol, clamp(centerDot + outerRing * 0.5, 0.0, 1.0)) * shape;
        alpha = clamp(shape * mix(0.32, 0.72, uIsLight), 0.0, 0.90);
    }
    else if (vMode < 3.5) {
        // Mode 3: Tasteful pale-gold YoRHa holographic scanner / telemetry ring (Pod 042 rest & click)
        float r = length(vUv);
        if (r > 1.0) discard;
        float ang = atan(vUv.y, vUv.x);
        float outerSeg = smoothstep(-0.22, 0.18, cos(ang * 3.0 - uTime * 1.15));
        float tickWave = smoothstep(0.68, 0.96, cos(ang * 24.0 + uTime * 0.45));
        float dOuter   = (r - 0.84) * 24.0;
        float dMid     = (r - 0.66) * 32.0;
        float dInner   = (r - 0.44) * 28.0;
        float dSweep   = (r - 0.72) * 5.0;
        float outerArc = exp(-(dOuter * dOuter)) * (0.32 + 0.68 * outerSeg);
        float midRing  = exp(-(dMid   * dMid))   * (0.48 + 0.42 * tickWave);
        float innerArc = exp(-(dInner * dInner)) * smoothstep(-0.15, 0.25, sin(ang * 2.0 + uTime * 1.65)) * 0.58;
        float sArc     = max(0.0, 0.5 + 0.5 * cos(ang - uTime * 1.8));
        float sArc2    = sArc * sArc;
        float sweep    = exp(-(dSweep * dSweep)) * (sArc2 * sArc2 * sArc2) * 0.42;
        float softFill = smoothstep(0.86, 0.38, r) * smoothstep(0.28, 0.62, r) * 0.09;

        vec3 goldCore = mix(vec3(1.00, 0.93, 0.74), vec3(0.86, 0.68, 0.34), uIsLight);
        vec3 goldHalo = mix(vec3(0.92, 0.80, 0.52), vec3(0.76, 0.58, 0.28), uIsLight);
        vec3 tintCore = mix(goldCore, alertCore, uAlertLevel * 0.7);
        vec3 tintHalo = mix(goldHalo, alertHalo, uAlertLevel * 0.7);

        float lines = outerArc + midRing + innerArc;
        float shape = (lines * 0.92 + sweep + softFill) * intensity;
        rgb = mix(tintHalo, tintCore, clamp(lines * 0.85, 0.0, 1.0)) * shape;
        alpha = clamp(shape * mix(0.26, 0.74, uIsLight), 0.0, 0.88);
    }
    else if (vMode < 4.5) {
        // Mode 4: Sleek translucent silver-white YoRHa Evade Dash motion afterimage ghost ring
        float r = length(vUv);
        if (r > 1.0) discard;
        float ang = atan(vUv.y, vUv.x);
        float dRim     = (r - 0.80) * 16.0;
        float dFine    = (r - 0.64) * 28.0;
        float rim      = exp(-(dRim  * dRim));
        float fineRim  = exp(-(dFine * dFine)) * 0.45;
        float shimmer  = 0.80 + 0.20 * cos(ang * 4.0 + uTime * 8.0);
        float veil     = smoothstep(0.84, 0.40, r) * smoothstep(0.18, 0.58, r) * 0.14;
        float shape    = (rim * shimmer + fineRim + veil) * intensity;
        vec3 silverCol = mix(vec3(0.94, 0.97, 1.00), vec3(0.46, 0.50, 0.58), uIsLight);
        vec3 pearlEdge = mix(vec3(1.00, 0.98, 0.92), vec3(0.68, 0.60, 0.44), uIsLight);
        rgb = mix(silverCol, pearlEdge, clamp(rim * 0.65, 0.0, 1.0)) * shape;
        alpha = clamp(shape * mix(0.24, 0.68, uIsLight), 0.0, 0.84);
    }
    else {
        // Mode 5: Unmistakable NieR:Automata Perfect Evade silver-white optical flash burst!
        float r = length(vUv);
        if (r > 1.0) discard;
        float coreStar = exp(-r * r * 22.0) * 1.45;
        float streakH  = exp(-abs(vUv.y) * 20.0) * exp(-abs(vUv.x) * 2.2) * 1.15;
        float streakV  = exp(-abs(vUv.x) * 22.0) * exp(-abs(vUv.y) * 3.0) * 0.72;
        vec2 diag = vec2(vUv.x + vUv.y, vUv.x - vUv.y) * 0.70710678;
        float crossD   = (exp(-abs(diag.x) * 24.0) * exp(-abs(diag.y) * 4.2)
                        + exp(-abs(diag.y) * 24.0) * exp(-abs(diag.x) * 4.2)) * 0.45;
        float dShock   = (r - 0.72) * 18.0;
        float dInner   = (r - 0.42) * 22.0;
        float shockRim = exp(-(dShock * dShock)) * 0.95 + exp(-(dInner * dInner)) * 0.48;
        float halo     = exp(-r * r * 4.2) * (1.0 - r) * 0.55;

        float shape = (coreStar + streakH + streakV + crossD + shockRim + halo) * intensity;
        vec3 flashCore = mix(vec3(1.00, 1.00, 1.00), vec3(0.98, 0.95, 0.86), uIsLight);
        vec3 flashEdge = mix(vec3(0.86, 0.93, 1.00), vec3(0.50, 0.54, 0.64), uIsLight);
        vec3 goldSpark = mix(vec3(1.00, 0.92, 0.70), vec3(0.76, 0.62, 0.34), uIsLight);
        vec3 tint = mix(flashEdge, goldSpark, clamp(shockRim * 0.45, 0.0, 0.45));
        rgb = mix(tint, flashCore, clamp(coreStar + streakH * 0.55, 0.0, 1.0)) * shape;
        alpha = clamp(shape * mix(0.28, 0.78, uIsLight), 0.0, 0.92);
    }

    if (alpha < 0.002 && max(rgb.r, max(rgb.g, rgb.b)) < 0.002) discard;
    FragColor = vec4(rgb, alpha);
}
)";

// ============================================================================
// GLSL 3.30 Core Shaders — Dynamic Glowing NieR: Automata Katana Slash Ribbon
// Premultiplied alpha (GL_ONE, GL_ONE_MINUS_SRC_ALPHA)
// ============================================================================
constexpr const char* kSlashVertSrc = R"(#version 330 core
layout(location = 0) in vec3  aPos;
layout(location = 1) in vec2  aUv;        // x = trail [0=leading..1=tail], y = blade [0=base..1=tip]
layout(location = 2) in float aIntensity;

uniform mat4 uViewProj;

out vec2  vUv;
out float vIntensity;

void main() {
    vUv        = aUv;
    vIntensity = aIntensity;
    gl_Position = uViewProj * vec4(aPos, 1.0);
}
)";

constexpr const char* kSlashFragSrc = R"(#version 330 core
in vec2  vUv;
in float vIntensity;

uniform float uTime;
uniform float uIsLight;

out vec4 FragColor;

void main() {
    float inten = clamp(vIntensity, 0.0, 1.5);
    if (inten <= 0.002) discard;

    float u = clamp(vUv.x, 0.0, 1.0); // 0 = newest leading edge, 1 = fading tail
    float v = clamp(vUv.y, 0.0, 1.0); // 0 = hilt base, 1 = blade tip

    // Crescent taper: narrow elegantly toward the tail end so it reads like a razor scythe arc
    float innerStart = mix(0.10, 0.68, pow(u, 1.25));
    float bladeMask = smoothstep(innerStart, min(0.95, innerStart + 0.34), v)
                    * smoothstep(1.0, 0.91, v);

    // Silky luminous tail dissipation with soft sweeping NieR crescent sheen
    float tailFade = pow(1.0 - u, 1.55);
    float streak   = 0.90 + 0.10 * sin(v * 14.0 - u * 8.0 + uTime * 7.0);
    float fineEdge = 0.94 + 0.06 * cos(v * 24.0 + u * 10.0);

    // White-hot leading blade edge + bright outer crescent edge
    float leadHot  = exp(-u * 13.5) * smoothstep(0.12, 0.55, v) * smoothstep(1.0, 0.90, v);
    float outerRim = pow(smoothstep(0.45, 0.94, v), 1.9) * smoothstep(1.0, 0.91, v) * pow(1.0 - u, 1.15);

    // Unmistakable NieR: Automata Virtuous Contract palette:
    // pure white-ivory core + pale champagne-gold / subtle silver-cyan rim
    vec3 coreWhite   = vec3(1.00, 0.99, 0.96);
    vec3 silverBody  = mix(vec3(0.84, 0.88, 0.94), vec3(0.68, 0.64, 0.56), uIsLight);
    vec3 goldAccent  = mix(vec3(1.00, 0.90, 0.64), vec3(0.90, 0.72, 0.34), uIsLight);
    vec3 cyanGlint   = mix(vec3(0.82, 0.94, 1.00), vec3(0.78, 0.84, 0.88), uIsLight);
    vec3 edgeCol     = mix(goldAccent, cyanGlint, 0.28 * (1.0 - uIsLight));

    float bodyW = bladeMask * tailFade * streak * fineEdge;
    vec3 col = silverBody * (bodyW * 0.72)
             + edgeCol    * (outerRim * 0.95)
             + coreWhite  * (leadHot * 1.35 + outerRim * bodyW * 0.45);
    col *= inten;

    // Premultiplied alpha: luminous additive glow on dark theme, crisp gold-ivory contrast on light theme
    float coverage = clamp((bodyW * 0.68 + outerRim * 0.58 + leadHot * 0.85) * inten, 0.0, 1.0);
    float alpha = coverage * mix(0.36, 0.78, uIsLight);

    if (alpha < 0.002 && max(col.r, max(col.g, col.b)) < 0.002) discard;
    FragColor = vec4(col, alpha);
}
)";

// ============================================================================
// GLSL 3.30 Core Shaders — 220 Batched Procedural Billboard Particles
// 4 crisp shapes: 0=Lunar Tear Petal/Fluff, 1=Slash Spark/Bolt, 2=YoRHa Shard, 3=Dust Puff
// Premultiplied alpha (GL_ONE, GL_ONE_MINUS_SRC_ALPHA)
// ============================================================================
constexpr const char* kParticleVertSrc = R"(#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec2 aUv;
layout(location = 2) in vec4 aCol;
layout(location = 3) in vec4 aMeta; // x=type, y=lifeFrac, z=seed, w=glowWeight

uniform mat4 uViewProj;

out vec2 vUv;
out vec4 vCol;
out vec4 vMeta;

void main() {
    vUv   = aUv;
    vCol  = aCol;
    vMeta = aMeta;
    gl_Position = uViewProj * vec4(aPos, 1.0);
}
)";

constexpr const char* kParticleFragSrc = R"(#version 330 core
in vec2 vUv;
in vec4 vCol;
in vec4 vMeta;

uniform float uTime;
uniform float uIsLight;

out vec4 FragColor;

void main() {
    float pType    = vMeta.x;
    float lifeFrac = vMeta.y;
    float seed     = vMeta.z;
    float glowW    = vMeta.w;

    vec2 p = vUv; // [-1, 1]^2
    float shape = 0.0;
    vec3 tint = vCol.rgb;
    float alphaMul = 1.0;

    if (pType < 0.5) {
        // Type 0: Drifting White Lunar Tear Petals & Dandelion Fluff
        if (seed < 0.74) {
            // Delicate curved Lunar Tear petal silhouette
            vec2 q = p;
            q.x += 0.14 * (q.y * q.y - 0.35);
            // Taper sharply at base (y = -1) and gracefully at tip (y = +1)
            float widthEnv = mix(0.24, 0.56, smoothstep(-0.95, 0.15, q.y))
                           * smoothstep(1.0, 0.18, q.y);
            float dx = abs(q.x) / max(widthEnv, 0.04);
            float dy = abs(q.y);
            float d  = sqrt(dx * dx + dy * dy);
            shape = smoothstep(1.0, 0.58, d);
            // Subtle central luminous vein + pale Lunar Tear ice-blue rim
            float vein = exp(-abs(q.x) * 16.0) * smoothstep(0.9, 0.0, abs(q.y));
            vec3 rimCol = mix(vec3(0.80, 0.90, 1.00), vec3(0.88, 0.88, 0.84), uIsLight);
            tint = mix(tint, rimCol, smoothstep(0.45, 0.95, d) * 0.45) + vec3(0.14) * vein;
            alphaMul = mix(0.78, 0.90, uIsLight);
        }
        else {
            // Soft wispy dandelion fluff seed (or warm twilight firefly mote during meditation!)
            float r = length(p);
            float ang = atan(p.y, p.x);
            float rays = 0.55 + 0.45 * pow(0.5 + 0.5 * cos(ang * 7.0 + seed * 12.56), 2.0);
            float core = exp(-r * r * mix(14.0, 18.0, glowW));
            float halo = smoothstep(1.0, 0.15, r) * mix(rays * 0.65, 0.75, glowW);
            shape = clamp(core + halo, 0.0, 1.0);
            alphaMul = mix(0.60, 0.82, uIsLight);
        }
    }
    else if (pType < 1.5) {
        // Type 1: Combat Slash Sparks & Pod Energy Bolts (velocity-stretched streak)
        float rx = abs(p.x);
        float ry = abs(p.y);
        // Tapered diamond-needle profile
        float core = exp(-rx * rx * 28.0) * exp(-ry * ry * 2.8);
        float needle = smoothstep(1.0, 0.0, rx * 2.8 + ry * 0.95);
        float aura = exp(-(rx * rx * 5.5 + ry * ry * 1.4)) * 0.45;
        shape = clamp(core * 1.25 + needle * 0.55 + aura, 0.0, 1.35);
        vec3 hotCore = vec3(1.00, 0.98, 0.90);
        tint = mix(tint, hotCore, clamp(core * 1.1, 0.0, 1.0));
        alphaMul = mix(0.24, 0.72, uIsLight);
    }
    else if (pType < 2.5) {
        // Type 2: YoRHa Evade / Sword-Swap Holographic Squares & Shards
        float pulse = 0.84 + 0.16 * sin(uTime * 22.0 + seed * 19.0);
        if (seed < 0.58) {
            // Crisp geometric YoRHa square/diamond wireframe + translucent core
            float d = max(abs(p.x), abs(p.y));
            float outer = smoothstep(0.92, 0.80, d);
            float border = outer * smoothstep(0.52, 0.68, d);
            float inner = smoothstep(0.64, 0.48, d) * 0.34;
            float scan = 0.80 + 0.20 * sin(p.y * 18.0 + uTime * 16.0);
            shape = (border * 1.15 + inner) * pulse * scan;
            tint = mix(tint, vec3(1.0, 0.98, 0.92), border * 0.65);
        }
        else {
            // Sharp crystalline diamond shard
            float d = abs(p.x) * 1.45 + abs(p.y) * 0.92;
            float fill = smoothstep(0.95, 0.58, d);
            float edge = smoothstep(0.95, 0.72, d) * smoothstep(0.45, 0.74, d);
            shape = (fill * 0.52 + edge * 0.95) * pulse;
            tint = mix(tint, vec3(1.0, 0.99, 0.95), edge * 0.70);
        }
        alphaMul = mix(0.32, 0.78, uIsLight);
    }
    else {
        // Type 3: Soft Landing Dust Puffs (organic multi-lobe volumetric cloud)
        float r = length(p);
        float ang = atan(p.y, p.x);
        float lobe = 0.84
                   + 0.10 * sin(ang * 3.0 + seed * 6.28318)
                   + 0.06 * cos(ang * 5.0 - seed * 11.4 + lifeFrac * 2.0);
        float nr = r / max(lobe, 0.35);
        float puff = smoothstep(1.0, 0.12, nr);
        shape = puff * puff * (0.72 + 0.28 * smoothstep(0.85, 0.0, nr));
        // Subtle sunlit top-edge lift on dust cloud
        tint *= (0.90 + 0.14 * clamp(p.y * 0.5 + 0.5, 0.0, 1.0));
        alphaMul = 0.92;
    }

    float a = clamp(shape * vCol.a, 0.0, 1.0);
    if (a < 0.002) discard;

    // Premultiplied alpha output: glowW shifts smoothly between alpha-blend and emissive-additive
    float outAlpha = clamp(a * alphaMul * (1.0 - glowW * mix(0.68, 0.18, uIsLight)), 0.0, 1.0);
    vec3 outRgb = tint * (a * (1.0 + glowW * mix(0.85, 0.22, uIsLight)));

    FragColor = vec4(outRgb, outAlpha);
}
)";

} // namespace

// ============================================================================
// Lifecycle
// ============================================================================

welcome_3d_props::welcome_3d_props() {
    m_slash_samples.reserve(kMaxSlashSamples);
    m_slash_vert_scratch.reserve(kMaxSlashVerts);
    m_sort_order.reserve(kMaxParticles);
    m_particle_vert_scratch.reserve(kMaxParticleVerts);
    init_ambient_petals();
}

welcome_3d_props::~welcome_3d_props() {
    if (m_ready && QOpenGLContext::currentContext() != nullptr) {
        cleanup();
    }
}

bool welcome_3d_props::init(QOpenGLFunctions_3_3_Core* gl, const QString& asset_dir) {
    cleanup();
    if (!gl) return false;
    m_gl = gl;

    if (!build_shaders()) {
        cleanup();
        return false;
    }

    // Prefer the real hand-modeled Virtuous Contract (AXP1 + lossless PBR atlas); fallback to procedural
    const bool loaded_real_vc = !asset_dir.isEmpty() && load_real_katana_mesh(asset_dir);
    if (!loaded_real_vc && !build_katana_mesh()) {
        cleanup();
        return false;
    }

    // Prefer the real Blender-crafted Pod 042 (AXP1 + Cycles PBR atlas); fallback to procedural
    const bool loaded_real_pod = !asset_dir.isEmpty() && load_real_pod_mesh(asset_dir);
    if (!loaded_real_pod && !build_pod_mesh()) {
        cleanup();
        return false;
    }

    if (!build_dynamic_buffers()) {
        cleanup();
        return false;
    }

    m_ready = true;
    return true;
}

void welcome_3d_props::cleanup() {
    if (m_gl) {
        auto del_tex = [this](GLuint& tex) {
            if (tex) { m_gl->glDeleteTextures(1, &tex); tex = 0; }
        };
        del_tex(m_vc_albedo_tex);
        del_tex(m_vc_normal_tex);
        del_tex(m_vc_orm_tex);
        del_tex(m_pod_albedo_tex);
        del_tex(m_pod_normal_tex);
        del_tex(m_pod_orm_tex);
    }
    m_katana_is_textured = false;
    m_pod_is_textured = false;

    if (m_katana_vao.isCreated()) m_katana_vao.destroy();
    if (m_katana_vbo.isCreated()) m_katana_vbo.destroy();
    if (m_katana_ebo.isCreated()) m_katana_ebo.destroy();
    m_katana_index_count = 0;

    if (m_pod_vao.isCreated()) m_pod_vao.destroy();
    if (m_pod_vbo.isCreated()) m_pod_vbo.destroy();
    if (m_pod_ebo.isCreated()) m_pod_ebo.destroy();
    m_pod_index_count = 0;

    if (m_beam_vao.isCreated()) m_beam_vao.destroy();
    if (m_beam_vbo.isCreated()) m_beam_vbo.destroy();

    if (m_slash_vao.isCreated()) m_slash_vao.destroy();
    if (m_slash_vbo.isCreated()) m_slash_vbo.destroy();

    if (m_particle_vao.isCreated()) m_particle_vao.destroy();
    if (m_particle_vbo.isCreated()) m_particle_vbo.destroy();

    m_pbr_prog.reset();
    m_tex_pbr_prog.reset();
    m_beam_prog.reset();
    m_slash_prog.reset();
    m_particle_prog.reset();

    m_gl = nullptr;
    m_ready = false;
}

bool welcome_3d_props::build_shaders() {
    auto compile = [](std::unique_ptr<QOpenGLShaderProgram>& prog,
                      const char* vs, const char* fs) -> bool {
        prog = std::make_unique<QOpenGLShaderProgram>();
        if (!prog->addShaderFromSourceCode(QOpenGLShader::Vertex, vs)) return false;
        if (!prog->addShaderFromSourceCode(QOpenGLShader::Fragment, fs)) return false;
        return prog->link();
    };

    if (!compile(m_pbr_prog,      kPbrVertSrc,      kPbrFragSrc))      return false;
    if (!compile(m_tex_pbr_prog,  kTexPbrVertSrc,   kTexPbrFragSrc))   return false;
    if (!compile(m_beam_prog,     kBeamVertSrc,     kBeamFragSrc))     return false;
    if (!compile(m_slash_prog,    kSlashVertSrc,    kSlashFragSrc))    return false;
    if (!compile(m_particle_prog, kParticleVertSrc, kParticleFragSrc)) return false;
    return true;
}

GLuint welcome_3d_props::load_prop_texture(const QString& filepath) {
    if (!m_gl) return 0;
    QImage img(filepath);
    if (img.isNull()) return 0;
    const QImage rgba = img.convertToFormat(QImage::Format_RGBA8888);

    GLuint tex = 0;
    m_gl->glGenTextures(1, &tex);
    m_gl->glBindTexture(GL_TEXTURE_2D, tex);
    m_gl->glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    m_gl->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, rgba.width(), rgba.height(), 0,
                       GL_RGBA, GL_UNSIGNED_BYTE, rgba.constBits());
    m_gl->glGenerateMipmap(GL_TEXTURE_2D);
    m_gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    m_gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    m_gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    m_gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    m_gl->glBindTexture(GL_TEXTURE_2D, 0);
    return tex;
}

bool welcome_3d_props::load_real_katana_mesh(const QString& asset_dir) {
    const QDir dir(asset_dir);
    QFile file(dir.filePath("virtuous_contract.axprop"));
    if (!file.open(QIODevice::ReadOnly)) return false;
    const QByteArray raw = file.readAll();
    if (raw.size() < static_cast<qsizetype>(sizeof(Axp1Header))) return false;

    Axp1Header hdr{};
    std::memcpy(&hdr, raw.constData(), sizeof(Axp1Header));
    if (std::memcmp(hdr.magic, "AXP1", 4) != 0 || hdr.vert_count == 0 || hdr.index_count == 0) {
        return false;
    }

    const size_t vert_bytes = static_cast<size_t>(hdr.vert_count) * sizeof(Axp1Vertex);
    const size_t idx_bytes  = static_cast<size_t>(hdr.index_count) * sizeof(uint32_t);
    if (static_cast<size_t>(raw.size()) < sizeof(Axp1Header) + vert_bytes + idx_bytes) {
        return false;
    }

    const GLuint t_alb = load_prop_texture(dir.filePath("vc_albedo.png"));
    const GLuint t_nrm = load_prop_texture(dir.filePath("vc_normal.png"));
    const GLuint t_orm = load_prop_texture(dir.filePath("vc_orm.png"));
    if (!t_alb || !t_nrm || !t_orm) {
        if (t_alb) m_gl->glDeleteTextures(1, &t_alb);
        if (t_nrm) m_gl->glDeleteTextures(1, &t_nrm);
        if (t_orm) m_gl->glDeleteTextures(1, &t_orm);
        return false;
    }

    const char* verts_ptr = raw.constData() + sizeof(Axp1Header);
    const char* idx_ptr   = verts_ptr + vert_bytes;

    if (!m_katana_vao.create()) {
        m_gl->glDeleteTextures(1, &t_alb);
        m_gl->glDeleteTextures(1, &t_nrm);
        m_gl->glDeleteTextures(1, &t_orm);
        return false;
    }
    m_katana_vao.bind();

    if (!m_katana_vbo.create() || !m_katana_ebo.create()) {
        m_katana_vao.release();
        m_gl->glDeleteTextures(1, &t_alb);
        m_gl->glDeleteTextures(1, &t_nrm);
        m_gl->glDeleteTextures(1, &t_orm);
        return false;
    }

    m_katana_vbo.bind();
    m_katana_vbo.setUsagePattern(QOpenGLBuffer::StaticDraw);
    m_katana_vbo.allocate(verts_ptr, static_cast<int>(vert_bytes));

    m_katana_ebo.bind();
    m_katana_ebo.setUsagePattern(QOpenGLBuffer::StaticDraw);
    m_katana_ebo.allocate(idx_ptr, static_cast<int>(idx_bytes));

    m_gl->glEnableVertexAttribArray(0);
    m_gl->glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Axp1Vertex),
                                reinterpret_cast<const void*>(offsetof(Axp1Vertex, pos)));
    m_gl->glEnableVertexAttribArray(1);
    m_gl->glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(Axp1Vertex),
                                reinterpret_cast<const void*>(offsetof(Axp1Vertex, nrm)));
    m_gl->glEnableVertexAttribArray(2);
    m_gl->glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, sizeof(Axp1Vertex),
                                reinterpret_cast<const void*>(offsetof(Axp1Vertex, tan)));
    m_gl->glEnableVertexAttribArray(3);
    m_gl->glVertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, sizeof(Axp1Vertex),
                                reinterpret_cast<const void*>(offsetof(Axp1Vertex, uv)));

    m_katana_vao.release();
    m_katana_vbo.release();
    m_katana_ebo.release();

    m_vc_albedo_tex = t_alb;
    m_vc_normal_tex = t_nrm;
    m_vc_orm_tex    = t_orm;
    m_katana_index_count = static_cast<GLsizei>(hdr.index_count);
    m_katana_is_textured = true;
    return true;
}

bool welcome_3d_props::load_real_pod_mesh(const QString& asset_dir) {
    const QDir dir(asset_dir);
    QFile file(dir.filePath("pod_042.axprop"));
    if (!file.open(QIODevice::ReadOnly)) return false;
    const QByteArray raw = file.readAll();
    if (raw.size() < static_cast<qsizetype>(sizeof(Axp1Header))) return false;

    Axp1Header hdr{};
    std::memcpy(&hdr, raw.constData(), sizeof(Axp1Header));
    if (std::memcmp(hdr.magic, "AXP1", 4) != 0 || hdr.vert_count == 0 || hdr.index_count == 0) {
        return false;
    }

    const size_t vert_bytes = static_cast<size_t>(hdr.vert_count) * sizeof(Axp1Vertex);
    const size_t idx_bytes  = static_cast<size_t>(hdr.index_count) * sizeof(uint32_t);
    if (static_cast<size_t>(raw.size()) < sizeof(Axp1Header) + vert_bytes + idx_bytes) {
        return false;
    }

    const GLuint t_alb = load_prop_texture(dir.filePath("pod_albedo.png"));
    const GLuint t_nrm = load_prop_texture(dir.filePath("pod_normal.png"));
    const GLuint t_orm = load_prop_texture(dir.filePath("pod_orm.png"));
    if (!t_alb || !t_nrm || !t_orm) {
        if (t_alb) m_gl->glDeleteTextures(1, &t_alb);
        if (t_nrm) m_gl->glDeleteTextures(1, &t_nrm);
        if (t_orm) m_gl->glDeleteTextures(1, &t_orm);
        return false;
    }

    const char* verts_ptr = raw.constData() + sizeof(Axp1Header);
    const char* idx_ptr   = verts_ptr + vert_bytes;

    if (!m_pod_vao.create()) {
        m_gl->glDeleteTextures(1, &t_alb);
        m_gl->glDeleteTextures(1, &t_nrm);
        m_gl->glDeleteTextures(1, &t_orm);
        return false;
    }
    m_pod_vao.bind();

    if (!m_pod_vbo.create() || !m_pod_ebo.create()) {
        m_pod_vao.release();
        m_gl->glDeleteTextures(1, &t_alb);
        m_gl->glDeleteTextures(1, &t_nrm);
        m_gl->glDeleteTextures(1, &t_orm);
        return false;
    }

    m_pod_vbo.bind();
    m_pod_vbo.setUsagePattern(QOpenGLBuffer::StaticDraw);
    m_pod_vbo.allocate(verts_ptr, static_cast<int>(vert_bytes));

    m_pod_ebo.bind();
    m_pod_ebo.setUsagePattern(QOpenGLBuffer::StaticDraw);
    m_pod_ebo.allocate(idx_ptr, static_cast<int>(idx_bytes));

    m_gl->glEnableVertexAttribArray(0);
    m_gl->glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Axp1Vertex),
                                reinterpret_cast<const void*>(offsetof(Axp1Vertex, pos)));
    m_gl->glEnableVertexAttribArray(1);
    m_gl->glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(Axp1Vertex),
                                reinterpret_cast<const void*>(offsetof(Axp1Vertex, nrm)));
    m_gl->glEnableVertexAttribArray(2);
    m_gl->glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, sizeof(Axp1Vertex),
                                reinterpret_cast<const void*>(offsetof(Axp1Vertex, tan)));
    m_gl->glEnableVertexAttribArray(3);
    m_gl->glVertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, sizeof(Axp1Vertex),
                                reinterpret_cast<const void*>(offsetof(Axp1Vertex, uv)));

    m_pod_vao.release();
    m_pod_vbo.release();
    m_pod_ebo.release();

    m_pod_albedo_tex = t_alb;
    m_pod_normal_tex = t_nrm;
    m_pod_orm_tex    = t_orm;
    m_pod_index_count = static_cast<GLsizei>(hdr.index_count);
    m_pod_is_textured = true;
    return true;
}

// ============================================================================
// (A) Virtuous Contract Katana Procedural Solid Mesh (~760 triangles)
// Local space: grip origin (0,0,0), handle y=[-0.24..+0.08], tsuba y≈+0.084,
// habaki y=[0.098..0.142], curved blade y=[0.140..1.380] curving toward -Z
// with cutting edge facing +Z, flowing white-gold silk tassel below y=-0.24.
// ============================================================================
bool welcome_3d_props::build_katana_mesh() {
    MeshBuilder mb;

    // Authentic Virtuous Contract material palette
    const MaterialDef matBladeEdge   { QVector3D(0.95f, 0.96f, 0.98f), 0.92f, 0.13f, 1.00f, 1.0f, QVector3D(0.0f, 0.0f, 0.0f) };
    const MaterialDef matBladeBody   { QVector3D(0.89f, 0.90f, 0.93f), 0.84f, 0.21f, 0.98f, 0.0f, QVector3D(0.0f, 0.0f, 0.0f) };
    const MaterialDef matBladeGold   { QVector3D(0.87f, 0.76f, 0.48f), 0.92f, 0.24f, 0.95f, 0.0f, QVector3D(0.0f, 0.0f, 0.0f) };
    const MaterialDef matAntiqueGold { QVector3D(0.84f, 0.71f, 0.40f), 0.94f, 0.22f, 0.94f, 0.0f, QVector3D(0.0f, 0.0f, 0.0f) };
    const MaterialDef matDarkBronze  { QVector3D(0.24f, 0.21f, 0.16f), 0.75f, 0.40f, 0.80f, 0.0f, QVector3D(0.0f, 0.0f, 0.0f) };
    const MaterialDef matBrassHabaki { QVector3D(0.86f, 0.74f, 0.44f), 0.92f, 0.25f, 0.96f, 0.0f, QVector3D(0.0f, 0.0f, 0.0f) };
    const MaterialDef matGripBlack   { QVector3D(0.07f, 0.075f, 0.085f), 0.06f, 0.68f, 0.90f, 0.0f, QVector3D(0.0f, 0.0f, 0.0f) };
    const MaterialDef matGripWhite   { QVector3D(0.91f, 0.92f, 0.94f), 0.08f, 0.48f, 0.96f, 0.0f, QVector3D(0.0f, 0.0f, 0.0f) };
    const MaterialDef matSilkWhite   { QVector3D(0.95f, 0.95f, 0.94f), 0.05f, 0.46f, 0.98f, 2.0f, QVector3D(0.0f, 0.0f, 0.0f) };
    const MaterialDef matSilkGold    { QVector3D(0.87f, 0.74f, 0.42f), 0.88f, 0.28f, 0.96f, 2.0f, QVector3D(0.0f, 0.0f, 0.0f) };

    // 1. Curved Katana Blade (shinogi-zukuri 6-point cross-section, y = 0.138 .. 1.380)
    constexpr int kBladeSegs = 18;
    constexpr float kBladeY0 = 0.138f;
    constexpr float kBladeY1 = 1.380f;
    constexpr float kSori    = 0.085f; // graceful curve toward -Z so +Z cutting edge is convex

    struct BladeStation {
        QVector3D ha;        // +Z razor cutting edge
        QVector3D shinogi_l; // +X ridge
        QVector3D shinogi_r; // -X ridge
        QVector3D mune_l;    // +X dorsal corner
        QVector3D mune_r;    // -X dorsal corner
        QVector3D mune_peak; // -Z spine peak
    };

    std::array<BladeStation, kBladeSegs + 1> stations{};
    for (int i = 0; i <= kBladeSegs; ++i) {
        const float u = static_cast<float>(i) / static_cast<float>(kBladeSegs);
        const float y = lerpf(kBladeY0, kBladeY1, u);
        const float zc = -kSori * u * u;

        // Width tapers smoothly along blade body, then sweeps into classic kissaki point above u = 0.85
        float half_w = lerpf(0.025f, 0.017f, u);
        float half_t = lerpf(0.0072f, 0.0038f, u);
        if (u > 0.84f) {
            const float kt = (u - 0.84f) / 0.16f;
            const float kcurve = std::sqrt((std::max)(0.0f, 1.0f - kt * kt));
            half_w *= lerpf(1.0f, 0.04f, 1.0f - kcurve);
            half_t *= lerpf(1.0f, 0.08f, kt);
        }

        // Edge (ha) on +Z; spine (mune) on -Z
        BladeStation& s = stations[i];
        s.ha        = QVector3D( 0.0f,          y, zc + half_w);
        s.shinogi_l = QVector3D( half_t,        y, zc - half_w * 0.24f);
        s.shinogi_r = QVector3D(-half_t,        y, zc - half_w * 0.24f);
        s.mune_l    = QVector3D( half_t * 0.62f, y, zc - half_w * 0.82f);
        s.mune_r    = QVector3D(-half_t * 0.62f, y, zc - half_w * 0.82f);
        s.mune_peak = QVector3D( 0.0f,          y, zc - half_w * 0.96f);
    }

    for (int i = 0; i < kBladeSegs; ++i) {
        const BladeStation& a = stations[i];
        const BladeStation& b = stations[i + 1];

        // Razor lower bevel facets (ha <-> shinogi) — high-polish mirror white steel
        mb.add_quad_outward(a.ha, b.ha, b.shinogi_l, a.shinogi_l, QVector3D( 1.0f, 0.0f,  0.35f), matBladeEdge);
        mb.add_quad_outward(a.ha, a.shinogi_r, b.shinogi_r, b.ha, QVector3D(-1.0f, 0.0f,  0.35f), matBladeEdge);

        // Upper shinogi-ji facets (shinogi <-> mune corner) — satin ivory steel
        mb.add_quad_outward(a.shinogi_l, b.shinogi_l, b.mune_l, a.mune_l, QVector3D( 1.0f, 0.0f, -0.25f), matBladeBody);
        mb.add_quad_outward(a.shinogi_r, a.mune_r, b.mune_r, b.shinogi_r, QVector3D(-1.0f, 0.0f, -0.25f), matBladeBody);

        // Dorsal spine bevel (mune corner <-> mune peak) — subtle Virtuous Contract champagne-gold ridge inlay
        mb.add_quad_outward(a.mune_l, b.mune_l, b.mune_peak, a.mune_peak, QVector3D( 0.45f, 0.0f, -1.0f), matBladeGold);
        mb.add_quad_outward(a.mune_r, a.mune_peak, b.mune_peak, b.mune_r, QVector3D(-0.45f, 0.0f, -1.0f), matBladeGold);
    }

    // Razor kissaki point cap
    const BladeStation& tip = stations[kBladeSegs];
    const QVector3D apex = katana_blade_tip_local() + QVector3D(0.0f, 0.012f, -0.002f);
    mb.add_tri_outward(tip.ha,        apex, tip.shinogi_l, QVector3D( 1.0f, 0.2f,  0.3f), matBladeEdge);
    mb.add_tri_outward(tip.shinogi_l, apex, tip.mune_l,    QVector3D( 1.0f, 0.2f, -0.2f), matBladeBody);
    mb.add_tri_outward(tip.mune_l,    apex, tip.mune_peak, QVector3D( 0.4f, 0.2f, -1.0f), matBladeGold);
    mb.add_tri_outward(tip.mune_peak, apex, tip.mune_r,    QVector3D(-0.4f, 0.2f, -1.0f), matBladeGold);
    mb.add_tri_outward(tip.mune_r,    apex, tip.shinogi_r, QVector3D(-1.0f, 0.2f, -0.2f), matBladeBody);
    mb.add_tri_outward(tip.shinogi_r, apex, tip.ha,        QVector3D(-1.0f, 0.2f,  0.3f), matBladeEdge);

    // 2. Brass/Gold Habaki Collar (y = 0.096 .. 0.144)
    mb.add_cylinder(QVector3D(0.0f, 0.096f, 0.0f), QVector3D(0.0f, 0.144f, 0.0f),
                    0.016f, 0.013f, 10, true, true, false, matBrassHabaki, 0.78f, 1.85f);

    // 3. Ornate Sculpted Gold Tsuba Handguard (y = 0.072 .. 0.096)
    // Openwork elongated elliptical YoRHa gothic rim + central seppa + 4 decorative struts
    constexpr int kTsubaSegs = 16;
    constexpr float kTsubaY0 = 0.074f;
    constexpr float kTsubaY1 = 0.094f;
    constexpr float kRxOut = 0.044f, kRzOut = 0.068f;
    constexpr float kRxIn  = 0.031f, kRzIn  = 0.049f;

    for (int i = 0; i < kTsubaSegs; ++i) {
        const float a0 = kTwoPi * static_cast<float>(i) / static_cast<float>(kTsubaSegs);
        const float a1 = kTwoPi * static_cast<float>(i + 1) / static_cast<float>(kTsubaSegs);
        const float c0 = std::cos(a0), s0 = std::sin(a0);
        const float c1 = std::cos(a1), s1 = std::sin(a1);

        // Subtle gothic cusp flare along +/-Z blade plane
        const float f0 = 1.0f + 0.10f * std::pow(std::abs(s0), 3.0f);
        const float f1 = 1.0f + 0.10f * std::pow(std::abs(s1), 3.0f);

        const QVector3D ob0(c0 * kRxOut * f0, kTsubaY0, s0 * kRzOut * f0);
        const QVector3D ob1(c1 * kRxOut * f1, kTsubaY0, s1 * kRzOut * f1);
        const QVector3D ot0(c0 * kRxOut * f0, kTsubaY1, s0 * kRzOut * f0);
        const QVector3D ot1(c1 * kRxOut * f1, kTsubaY1, s1 * kRzOut * f1);

        const QVector3D ib0(c0 * kRxIn, kTsubaY0 + 0.002f, s0 * kRzIn);
        const QVector3D ib1(c1 * kRxIn, kTsubaY0 + 0.002f, s1 * kRzIn);
        const QVector3D it0(c0 * kRxIn, kTsubaY1 - 0.002f, s0 * kRzIn);
        const QVector3D it1(c1 * kRxIn, kTsubaY1 - 0.002f, s1 * kRzIn);

        const QVector3D outN((c0 + c1) * 0.5f, 0.0f, (s0 + s1) * 0.5f);
        mb.add_quad_outward(ob0, ob1, ot1, ot0,  outN, matAntiqueGold);
        mb.add_quad_outward(ib0, it0, it1, ib1, -outN, matDarkBronze);
        mb.add_quad_outward(ot0, ot1, it1, it0, QVector3D(0.0f,  1.0f, 0.0f), matAntiqueGold);
        mb.add_quad_outward(ob0, ib0, ib1, ob1, QVector3D(0.0f, -1.0f, 0.0f), matAntiqueGold);
    }

    // Central seppa washer collar + 4 openwork gothic struts
    mb.add_cylinder(QVector3D(0.0f, 0.070f, 0.0f), QVector3D(0.0f, 0.098f, 0.0f),
                    0.019f, 0.019f, 10, true, true, false, matAntiqueGold, 0.85f, 1.55f);

    mb.add_box(QVector3D(0.0f, 0.084f,  0.038f), QVector3D(0.0055f, 0.0065f, 0.019f), matAntiqueGold);
    mb.add_box(QVector3D(0.0f, 0.084f, -0.038f), QVector3D(0.0055f, 0.0065f, 0.019f), matAntiqueGold);
    mb.add_box(QVector3D( 0.024f, 0.084f, 0.0f), QVector3D(0.013f,  0.0065f, 0.006f), matAntiqueGold);
    mb.add_box(QVector3D(-0.024f, 0.084f, 0.0f), QVector3D(0.013f,  0.0065f, 0.006f), matAntiqueGold);

    // 4. Tsuka Handle with Alternating Black & White Diamond Tsuka-Maki Wrap (y = -0.220 .. +0.056)
    // Gold Fuchi collar beneath tsuba
    mb.add_cylinder(QVector3D(0.0f, 0.054f, 0.0f), QVector3D(0.0f, 0.072f, 0.0f),
                    0.0175f, 0.0185f, 10, true, true, true, matAntiqueGold, 0.86f, 1.38f);

    // 9 tactile braided grip segments alternating obsidian black & pearl white diamond bands
    constexpr int kGripBands = 9;
    constexpr float kGripY0 = -0.218f;
    constexpr float kGripY1 =  0.054f;
    for (int i = 0; i < kGripBands; ++i) {
        const float t0 = static_cast<float>(i) / static_cast<float>(kGripBands);
        const float t1 = static_cast<float>(i + 1) / static_cast<float>(kGripBands);
        const float y0 = lerpf(kGripY0, kGripY1, t0);
        const float y1 = lerpf(kGripY0, kGripY1, t1);
        const bool is_white_cord = (i % 2 == 1);
        const float r_lo = is_white_cord ? 0.0176f : 0.0160f;
        const float r_hi = is_white_cord ? 0.0176f : 0.0164f;
        mb.add_cylinder(QVector3D(0.0f, y0, 0.0f), QVector3D(0.0f, y1, 0.0f),
                        r_lo, r_hi, 8, false, false, false,
                        is_white_cord ? matGripWhite : matGripBlack, 0.84f, 1.36f);
    }

    // Subtle gold menuki side medallions on the grip flanks
    mb.add_box(QVector3D( 0.0155f, -0.02f, 0.0f), QVector3D(0.003f, 0.022f, 0.008f), matAntiqueGold);
    mb.add_box(QVector3D(-0.0155f, -0.10f, 0.0f), QVector3D(0.003f, 0.022f, 0.008f), matAntiqueGold);

    // Ornate Gold Kashira Pommel Cap (y = -0.244 .. -0.218) + small hanging eyelet
    mb.add_cylinder(QVector3D(0.0f, -0.242f, 0.0f), QVector3D(0.0f, -0.218f, 0.0f),
                    0.0155f, 0.0178f, 10, true, true, true, matAntiqueGold, 0.86f, 1.36f);
    mb.add_box(QVector3D(0.0f, -0.248f, 0.0f), QVector3D(0.005f, 0.007f, 0.009f), matAntiqueGold);

    // 5. Iconic White-Gold Silk Tassel Hanging Off Pommel (partId == 2 for smooth shader sway)
    // Gold knot bead at top of tassel
    mb.add_cylinder(QVector3D(0.0f, -0.272f, 0.0f), QVector3D(0.0f, -0.250f, 0.0f),
                    0.0115f, 0.0085f, 8, true, true, true, matSilkGold, 1.0f, 1.0f);

    // Multi-tier sculpted flowing white silk tassel skirt (y = -0.272 .. -0.448)
    const float ty[4] = { -0.272f, -0.320f, -0.388f, -0.448f };
    const float tr[4] = {  0.010f,  0.019f,  0.023f,  0.008f };
    for (int i = 0; i < 3; ++i) {
        mb.add_cylinder(QVector3D(0.0f, ty[i + 1], 0.0f), QVector3D(0.0f, ty[i], 0.0f),
                        tr[i + 1], tr[i], 7, (i == 2), false, true, matSilkWhite, 0.92f, 1.10f);
    }

    // Twin sleek fluttering white silk accent tails tipped with champagne-gold
    mb.add_cylinder(QVector3D(-0.010f, -0.462f,  0.006f), QVector3D(-0.005f, -0.272f,  0.002f),
                    0.0032f, 0.0055f, 5, true, false, true, matSilkWhite);
    mb.add_cylinder(QVector3D( 0.010f, -0.435f, -0.006f), QVector3D( 0.005f, -0.272f, -0.002f),
                    0.0032f, 0.0055f, 5, true, false, true, matSilkGold);

    // Upload static mesh to GPU
    if (!m_katana_vao.create()) return false;
    m_katana_vao.bind();

    if (!m_katana_vbo.create()) return false;
    m_katana_vbo.bind();
    m_katana_vbo.setUsagePattern(QOpenGLBuffer::StaticDraw);
    m_katana_vbo.allocate(mb.verts.data(), static_cast<int>(mb.verts.size() * sizeof(PropVertex)));

    if (!m_katana_ebo.create()) return false;
    m_katana_ebo.bind();
    m_katana_ebo.setUsagePattern(QOpenGLBuffer::StaticDraw);
    m_katana_ebo.allocate(mb.indices.data(), static_cast<int>(mb.indices.size() * sizeof(uint32_t)));

    m_gl->glEnableVertexAttribArray(0);
    m_gl->glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(PropVertex),
                                reinterpret_cast<const void*>(offsetof(PropVertex, pos)));
    m_gl->glEnableVertexAttribArray(1);
    m_gl->glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(PropVertex),
                                reinterpret_cast<const void*>(offsetof(PropVertex, nrm)));
    m_gl->glEnableVertexAttribArray(2);
    m_gl->glVertexAttribPointer(2, 3, GL_FLOAT, GL_FALSE, sizeof(PropVertex),
                                reinterpret_cast<const void*>(offsetof(PropVertex, col)));
    m_gl->glEnableVertexAttribArray(3);
    m_gl->glVertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, sizeof(PropVertex),
                                reinterpret_cast<const void*>(offsetof(PropVertex, mat)));
    m_gl->glEnableVertexAttribArray(4);
    m_gl->glVertexAttribPointer(4, 3, GL_FLOAT, GL_FALSE, sizeof(PropVertex),
                                reinterpret_cast<const void*>(offsetof(PropVertex, emissive)));

    m_katana_vao.release();
    m_katana_vbo.release();
    m_katana_ebo.release();

    m_katana_index_count = static_cast<GLsizei>(mb.indices.size());
    return m_katana_index_count > 0;
}

// ============================================================================
// (B) Companion Drone Pod 042 Procedural Solid Mesh (~680 triangles)
// World-space units: ~0.16 W x 0.20 H x 0.14 D chassis, +Z front optic visor
// ============================================================================
bool welcome_3d_props::build_pod_mesh() {
    MeshBuilder mb;

    const MaterialDef matIvoryChassis { QVector3D(0.83f, 0.81f, 0.76f), 0.12f, 0.56f, 0.98f, 0.0f, QVector3D(0.0f, 0.0f, 0.0f) };
    const MaterialDef matIvoryTrim    { QVector3D(0.75f, 0.73f, 0.68f), 0.16f, 0.52f, 0.92f, 0.0f, QVector3D(0.0f, 0.0f, 0.0f) };
    const MaterialDef matCharcoal     { QVector3D(0.20f, 0.21f, 0.23f), 0.58f, 0.40f, 0.90f, 0.0f, QVector3D(0.0f, 0.0f, 0.0f) };
    const MaterialDef matDarkVisor    { QVector3D(0.07f, 0.075f, 0.085f), 0.35f, 0.28f, 0.85f, 0.0f, QVector3D(0.0f, 0.0f, 0.0f) };
    const MaterialDef matGunmetal     { QVector3D(0.24f, 0.25f, 0.28f), 0.78f, 0.28f, 0.92f, 0.0f, QVector3D(0.0f, 0.0f, 0.0f) };
    const MaterialDef matStencilGold  { QVector3D(0.78f, 0.69f, 0.46f), 0.45f, 0.45f, 0.96f, 0.0f, QVector3D(0.0f, 0.0f, 0.0f) };
    const MaterialDef matOpticEye     { QVector3D(0.95f, 0.85f, 0.65f), 0.10f, 0.15f, 1.00f, 1.0f, QVector3D(1.50f, 1.20f, 0.75f) };
    const MaterialDef matSubLed       { QVector3D(0.90f, 0.78f, 0.52f), 0.10f, 0.20f, 1.00f, 4.0f, QVector3D(0.70f, 0.55f, 0.30f) };
    const MaterialDef matThrusterGlow { QVector3D(0.70f, 0.92f, 1.00f), 0.10f, 0.20f, 1.00f, 2.0f, QVector3D(0.75f, 1.30f, 1.65f) };
    const MaterialDef matArmMetal     { QVector3D(0.21f, 0.22f, 0.24f), 0.66f, 0.36f, 0.90f, 3.0f, QVector3D(0.0f, 0.0f, 0.0f) };
    const MaterialDef matArmSleeve    { QVector3D(0.79f, 0.77f, 0.72f), 0.18f, 0.52f, 0.94f, 3.0f, QVector3D(0.0f, 0.0f, 0.0f) };

    // 1. Main Beveled Rectangular Warm-Ivory Chassis (0.16 x 0.20 x 0.14)
    mb.add_beveled_box(QVector3D(0.0f, 0.000f, 0.000f), QVector3D(0.078f, 0.098f, 0.068f), 0.014f, matIvoryChassis);

    // Upper tactical cowl brow overhanging front visor slightly
    mb.add_beveled_box(QVector3D(0.0f, 0.092f, 0.010f), QVector3D(0.072f, 0.016f, 0.068f), 0.006f, matIvoryTrim);
    // YoRHa charcoal forehead accent bar
    mb.add_box(QVector3D(0.0f, 0.078f, 0.072f), QVector3D(0.056f, 0.006f, 0.006f), matCharcoal);

    // Lower chin weapon-port housing
    mb.add_box(QVector3D(0.0f, -0.068f, 0.022f), QVector3D(0.054f, 0.028f, 0.052f), matIvoryTrim);
    // Small recessed muzzle barrel on lower front
    mb.add_cylinder(QVector3D(0.0f, -0.046f, 0.064f), QVector3D(0.0f, -0.046f, 0.078f),
                    0.011f, 0.009f, 8, false, true, true, matGunmetal);

    // Rear dorsal battery pack & dark cooling louvers (-Z)
    mb.add_box(QVector3D(0.0f, 0.012f, -0.072f), QVector3D(0.056f, 0.066f, 0.018f), matCharcoal);
    for (int i = 0; i < 3; ++i) {
        const float ly = 0.042f - static_cast<float>(i) * 0.026f;
        mb.add_box(QVector3D(0.0f, ly, -0.091f), QVector3D(0.042f, 0.005f, 0.004f), matGunmetal);
    }

    // 2. Charcoal Mechanical Side Armor Plates, Hinge Hubs & Stencil Trim (+/-X)
    for (float side : { -1.0f, 1.0f }) {
        mb.add_beveled_box(QVector3D(side * 0.082f, 0.004f, -0.004f),
                           QVector3D(0.010f, 0.068f, 0.052f), 0.004f, matCharcoal);
        // Circular weapon-flap pivot boss
        mb.add_cylinder(QVector3D(side * 0.088f, 0.014f, 0.004f),
                        QVector3D(side * 0.098f, 0.014f, 0.004f),
                        0.024f, 0.020f, 10, false, true, true, matGunmetal);
        // Minimalist YoRHa sand-gold stencil marking bar on side armor
        mb.add_box(QVector3D(side * 0.093f, -0.036f, 0.014f),
                   QVector3D(0.002f, 0.006f, 0.022f), matStencilGold);
    }

    // 3. Recessed Dark Optic Visor & Glowing Circular Eye Lens (+Z)
    mb.add_box(QVector3D(0.0f, 0.020f, 0.064f), QVector3D(0.058f, 0.044f, 0.010f), matDarkVisor);

    // Metallic camera aperture barrel
    mb.add_cylinder(QVector3D(0.0f, 0.022f, 0.068f), QVector3D(0.0f, 0.022f, 0.079f),
                    0.029f, 0.025f, 12, false, true, true, matGunmetal);
    // Glowing circular optic eye lens (partId == 1 -> dynamic amber/crimson shader glow!)
    mb.add_cylinder(QVector3D(0.0f, 0.022f, 0.075f), QVector3D(0.0f, 0.022f, 0.081f),
                    0.021f, 0.017f, 12, false, true, true, matOpticEye);
    // Secondary tactical micro-sensor dot beside primary eye
    mb.add_cylinder(QVector3D(0.038f, 0.042f, 0.072f), QVector3D(0.038f, 0.042f, 0.077f),
                    0.006f, 0.005f, 6, false, true, true, matSubLed);

    // 4. Dual Twin Angled Top Sensor Antennae ("Ears", y = +0.10 .. +0.175)
    for (float side : { -1.0f, 1.0f }) {
        QMatrix4x4 antXf;
        antXf.translate(side * 0.056f, 0.100f, -0.014f);
        antXf.rotate(-14.0f, 1.0f, 0.0f, 0.0f);         // rake gently backward
        antXf.rotate(-side * 12.0f, 0.0f, 0.0f, 1.0f);  // flare subtly outward

        // Mechanical dark collar mount
        mb.add_box(QVector3D(0.0f, 0.008f, 0.0f), QVector3D(0.009f, 0.010f, 0.013f), matCharcoal, &antXf);
        // Sleek tapered ivory sensor fin blade
        mb.add_box(QVector3D(0.0f, 0.042f, 0.0f), QVector3D(0.006f, 0.030f, 0.011f), matIvoryChassis, &antXf);
        // Glowing telemetry tip beacon (partId == 4)
        mb.add_box(QVector3D(0.0f, 0.074f, 0.0f), QVector3D(0.0045f, 0.005f, 0.007f), matSubLed, &antXf);
    }

    // 5. Twin Hanging Articulated Manipulator Arms (partId == 3 -> subtle animated hover sway)
    for (float side : { -1.0f, 1.0f }) {
        const QVector3D sh(side * 0.056f, -0.088f,  0.012f);
        const QVector3D el(side * 0.064f, -0.148f,  0.002f);
        const QVector3D wr(side * 0.052f, -0.204f,  0.022f);

        // Shoulder swivel hinge
        mb.add_box(sh, QVector3D(0.012f, 0.012f, 0.012f), matArmMetal);
        // Upper arm mechanical strut
        mb.add_cylinder(sh, el, 0.0075f, 0.0065f, 6, false, false, false, matArmMetal);
        // Elbow joint cylinder
        mb.add_box(el, QVector3D(0.009f, 0.009f, 0.009f), matArmMetal);
        // Ivory-armored articulated forearm
        mb.add_cylinder(el, wr, 0.0085f, 0.0065f, 6, false, true, false, matArmSleeve);
        // Delicate twin YoRHa pincer claw tips
        const QVector3D clawA = wr + QVector3D(side * 0.006f, -0.022f,  0.008f);
        const QVector3D clawB = wr + QVector3D(-side * 0.006f, -0.022f, 0.008f);
        mb.add_cylinder(wr, clawA, 0.0038f, 0.0018f, 4, false, true, false, matArmMetal);
        mb.add_cylinder(wr, clawB, 0.0038f, 0.0018f, 4, false, true, false, matArmMetal);
    }

    // 6. Twin Bottom Hover Thruster Vents (y = -0.098 .. -0.122)
    for (float side : { -1.0f, 1.0f }) {
        const QVector3D top(side * 0.036f, -0.095f, -0.018f);
        const QVector3D bot(side * 0.036f, -0.120f, -0.018f);
        mb.add_cylinder(top, bot, 0.022f, 0.017f, 8, false, true, false, matGunmetal);
        // Recessed glowing thruster plasma emitter disc (partId == 2)
        mb.add_cylinder(bot + QVector3D(0.0f, 0.003f, 0.0f), bot - QVector3D(0.0f, 0.002f, 0.0f),
                        0.013f, 0.012f, 8, false, true, true, matThrusterGlow);
    }

    // Upload static Pod 042 mesh to GPU
    if (!m_pod_vao.create()) return false;
    m_pod_vao.bind();

    if (!m_pod_vbo.create()) return false;
    m_pod_vbo.bind();
    m_pod_vbo.setUsagePattern(QOpenGLBuffer::StaticDraw);
    m_pod_vbo.allocate(mb.verts.data(), static_cast<int>(mb.verts.size() * sizeof(PropVertex)));

    if (!m_pod_ebo.create()) return false;
    m_pod_ebo.bind();
    m_pod_ebo.setUsagePattern(QOpenGLBuffer::StaticDraw);
    m_pod_ebo.allocate(mb.indices.data(), static_cast<int>(mb.indices.size() * sizeof(uint32_t)));

    m_gl->glEnableVertexAttribArray(0);
    m_gl->glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(PropVertex),
                                reinterpret_cast<const void*>(offsetof(PropVertex, pos)));
    m_gl->glEnableVertexAttribArray(1);
    m_gl->glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(PropVertex),
                                reinterpret_cast<const void*>(offsetof(PropVertex, nrm)));
    m_gl->glEnableVertexAttribArray(2);
    m_gl->glVertexAttribPointer(2, 3, GL_FLOAT, GL_FALSE, sizeof(PropVertex),
                                reinterpret_cast<const void*>(offsetof(PropVertex, col)));
    m_gl->glEnableVertexAttribArray(3);
    m_gl->glVertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, sizeof(PropVertex),
                                reinterpret_cast<const void*>(offsetof(PropVertex, mat)));
    m_gl->glEnableVertexAttribArray(4);
    m_gl->glVertexAttribPointer(4, 3, GL_FLOAT, GL_FALSE, sizeof(PropVertex),
                                reinterpret_cast<const void*>(offsetof(PropVertex, emissive)));

    m_pod_vao.release();
    m_pod_vbo.release();
    m_pod_ebo.release();

    m_pod_index_count = static_cast<GLsizei>(mb.indices.size());
    return m_pod_index_count > 0;
}

bool welcome_3d_props::build_dynamic_buffers() {
    // 1. Pod beam dynamic VBO (18 verts = beam strip + muzzle quad + target reticle quad)
    if (!m_beam_vao.create()) return false;
    m_beam_vao.bind();
    if (!m_beam_vbo.create()) return false;
    m_beam_vbo.bind();
    m_beam_vbo.setUsagePattern(QOpenGLBuffer::DynamicDraw);
    m_beam_vbo.allocate(static_cast<int>(kMaxBeamVerts * sizeof(BeamVert)));
    m_gl->glEnableVertexAttribArray(0);
    m_gl->glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(BeamVert),
                                reinterpret_cast<const void*>(offsetof(BeamVert, pos)));
    m_gl->glEnableVertexAttribArray(1);
    m_gl->glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(BeamVert),
                                reinterpret_cast<const void*>(offsetof(BeamVert, uv)));
    m_gl->glEnableVertexAttribArray(2);
    m_gl->glVertexAttribPointer(2, 1, GL_FLOAT, GL_FALSE, sizeof(BeamVert),
                                reinterpret_cast<const void*>(offsetof(BeamVert, mode)));
    m_beam_vao.release();
    m_beam_vbo.release();

    // 2. Slash ribbon dynamic VBO
    if (!m_slash_vao.create()) return false;
    m_slash_vao.bind();
    if (!m_slash_vbo.create()) return false;
    m_slash_vbo.bind();
    m_slash_vbo.setUsagePattern(QOpenGLBuffer::DynamicDraw);
    m_slash_vbo.allocate(static_cast<int>(kMaxSlashVerts * sizeof(SlashVert)));
    m_gl->glEnableVertexAttribArray(0);
    m_gl->glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(SlashVert),
                                reinterpret_cast<const void*>(offsetof(SlashVert, pos)));
    m_gl->glEnableVertexAttribArray(1);
    m_gl->glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(SlashVert),
                                reinterpret_cast<const void*>(offsetof(SlashVert, uv)));
    m_gl->glEnableVertexAttribArray(2);
    m_gl->glVertexAttribPointer(2, 1, GL_FLOAT, GL_FALSE, sizeof(SlashVert),
                                reinterpret_cast<const void*>(offsetof(SlashVert, intensity)));
    m_slash_vao.release();
    m_slash_vbo.release();

    // 3. Batched particle dynamic VBO (up to 220 billboard quads in 1 draw call)
    if (!m_particle_vao.create()) return false;
    m_particle_vao.bind();
    if (!m_particle_vbo.create()) return false;
    m_particle_vbo.bind();
    m_particle_vbo.setUsagePattern(QOpenGLBuffer::DynamicDraw);
    m_particle_vbo.allocate(static_cast<int>(kMaxParticleVerts * sizeof(ParticleVert)));
    m_gl->glEnableVertexAttribArray(0);
    m_gl->glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(ParticleVert),
                                reinterpret_cast<const void*>(offsetof(ParticleVert, pos)));
    m_gl->glEnableVertexAttribArray(1);
    m_gl->glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(ParticleVert),
                                reinterpret_cast<const void*>(offsetof(ParticleVert, uv)));
    m_gl->glEnableVertexAttribArray(2);
    m_gl->glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, sizeof(ParticleVert),
                                reinterpret_cast<const void*>(offsetof(ParticleVert, col)));
    m_gl->glEnableVertexAttribArray(3);
    m_gl->glVertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, sizeof(ParticleVert),
                                reinterpret_cast<const void*>(offsetof(ParticleVert, meta)));
    m_particle_vao.release();
    m_particle_vbo.release();

    return true;
}

void welcome_3d_props::restore_gl_state() const {
    if (!m_gl) return;
    m_gl->glDepthMask(GL_TRUE);
    m_gl->glDisable(GL_BLEND);
    m_gl->glEnable(GL_DEPTH_TEST);
    m_gl->glDepthFunc(GL_LESS);
    m_gl->glDisable(GL_CULL_FACE);
}

// ============================================================================
// Drawing: (A) Virtuous Contract Katana
// ============================================================================
void welcome_3d_props::draw_katana(const SceneParams& scene,
                                   const QMatrix4x4& model,
                                   float holo_dissolve,
                                   float glow_boost) {
    if (!m_ready || !m_gl || m_katana_index_count <= 0) return;
    if (holo_dissolve >= 0.995f) return;

    m_gl->glEnable(GL_DEPTH_TEST);
    m_gl->glDepthMask(GL_TRUE);
    m_gl->glDisable(GL_BLEND);
    m_gl->glDisable(GL_CULL_FACE);

    if (m_katana_is_textured && m_tex_pbr_prog && m_tex_pbr_prog->bind()) {
        m_tex_pbr_prog->setUniformValue("uModel", model);
        m_tex_pbr_prog->setUniformValue("uNormalMat", model.normalMatrix());
        m_tex_pbr_prog->setUniformValue("uViewProj", scene.view_proj);
        m_tex_pbr_prog->setUniformValue("uCamPos", scene.cam_pos);
        m_tex_pbr_prog->setUniformValue("uBgColor", scene.bg_color);
        m_tex_pbr_prog->setUniformValue("uAccentColor", scene.accent_color);
        m_tex_pbr_prog->setUniformValue("uIsLight", scene.is_light);
        m_tex_pbr_prog->setUniformValue("uTime", scene.time);
        m_tex_pbr_prog->setUniformValue("uPropMode", 0);
        m_tex_pbr_prog->setUniformValue("uHoloDissolve", clamp01(holo_dissolve));
        m_tex_pbr_prog->setUniformValue("uGlowBoost", clamp01(glow_boost));
        m_tex_pbr_prog->setUniformValue("uAlertLevel", 0.0f);

        m_gl->glActiveTexture(GL_TEXTURE0);
        m_gl->glBindTexture(GL_TEXTURE_2D, m_vc_albedo_tex);
        m_tex_pbr_prog->setUniformValue("uAlbedoTex", 0);

        m_gl->glActiveTexture(GL_TEXTURE1);
        m_gl->glBindTexture(GL_TEXTURE_2D, m_vc_normal_tex);
        m_tex_pbr_prog->setUniformValue("uNormalTex", 1);

        m_gl->glActiveTexture(GL_TEXTURE2);
        m_gl->glBindTexture(GL_TEXTURE_2D, m_vc_orm_tex);
        m_tex_pbr_prog->setUniformValue("uOrmTex", 2);

        m_katana_vao.bind();
        m_gl->glDrawElements(GL_TRIANGLES, m_katana_index_count, GL_UNSIGNED_INT, nullptr);
        m_katana_vao.release();

        m_gl->glActiveTexture(GL_TEXTURE2); m_gl->glBindTexture(GL_TEXTURE_2D, 0);
        m_gl->glActiveTexture(GL_TEXTURE1); m_gl->glBindTexture(GL_TEXTURE_2D, 0);
        m_gl->glActiveTexture(GL_TEXTURE0); m_gl->glBindTexture(GL_TEXTURE_2D, 0);
        m_tex_pbr_prog->release();
    }
    else if (m_pbr_prog && m_pbr_prog->bind()) {
        m_pbr_prog->setUniformValue("uModel", model);
        m_pbr_prog->setUniformValue("uNormalMat", model.normalMatrix());
        m_pbr_prog->setUniformValue("uViewProj", scene.view_proj);
        m_pbr_prog->setUniformValue("uCamPos", scene.cam_pos);
        m_pbr_prog->setUniformValue("uBgColor", scene.bg_color);
        m_pbr_prog->setUniformValue("uAccentColor", scene.accent_color);
        m_pbr_prog->setUniformValue("uIsLight", scene.is_light);
        m_pbr_prog->setUniformValue("uTime", scene.time);
        m_pbr_prog->setUniformValue("uPropMode", 0);
        m_pbr_prog->setUniformValue("uHoloDissolve", clamp01(holo_dissolve));
        m_pbr_prog->setUniformValue("uGlowBoost", clamp01(glow_boost));
        m_pbr_prog->setUniformValue("uAlertLevel", 0.0f);

        m_katana_vao.bind();
        m_gl->glDrawElements(GL_TRIANGLES, m_katana_index_count, GL_UNSIGNED_INT, nullptr);
        m_katana_vao.release();
        m_pbr_prog->release();
    }

    restore_gl_state();
}

// ============================================================================
// Drawing: (B) Pod 042 & Scanning Beam
// ============================================================================
void welcome_3d_props::draw_pod(const SceneParams& scene,
                                const QMatrix4x4& model,
                                float time,
                                float alert_level,
                                const QVector3D& scan_target,
                                bool scan_active) {
    if (!m_ready || !m_gl || m_pod_index_count <= 0) return;

    const float alert = clamp01(alert_level);

    m_gl->glEnable(GL_DEPTH_TEST);
    m_gl->glDepthMask(GL_TRUE);
    m_gl->glDisable(GL_BLEND);
    m_gl->glDisable(GL_CULL_FACE);

    if (m_pod_is_textured && m_tex_pbr_prog && m_tex_pbr_prog->bind()) {
        m_tex_pbr_prog->setUniformValue("uModel", model);
        m_tex_pbr_prog->setUniformValue("uNormalMat", model.normalMatrix());
        m_tex_pbr_prog->setUniformValue("uViewProj", scene.view_proj);
        m_tex_pbr_prog->setUniformValue("uCamPos", scene.cam_pos);
        m_tex_pbr_prog->setUniformValue("uBgColor", scene.bg_color);
        m_tex_pbr_prog->setUniformValue("uAccentColor", scene.accent_color);
        m_tex_pbr_prog->setUniformValue("uIsLight", scene.is_light);
        m_tex_pbr_prog->setUniformValue("uTime", time);
        m_tex_pbr_prog->setUniformValue("uPropMode", 1);
        m_tex_pbr_prog->setUniformValue("uHoloDissolve", 0.0f);
        m_tex_pbr_prog->setUniformValue("uGlowBoost", 0.0f);
        m_tex_pbr_prog->setUniformValue("uAlertLevel", alert);

        m_gl->glActiveTexture(GL_TEXTURE0);
        m_gl->glBindTexture(GL_TEXTURE_2D, m_pod_albedo_tex);
        m_tex_pbr_prog->setUniformValue("uAlbedoTex", 0);

        m_gl->glActiveTexture(GL_TEXTURE1);
        m_gl->glBindTexture(GL_TEXTURE_2D, m_pod_normal_tex);
        m_tex_pbr_prog->setUniformValue("uNormalTex", 1);

        m_gl->glActiveTexture(GL_TEXTURE2);
        m_gl->glBindTexture(GL_TEXTURE_2D, m_pod_orm_tex);
        m_tex_pbr_prog->setUniformValue("uOrmTex", 2);

        m_pod_vao.bind();
        m_gl->glDrawElements(GL_TRIANGLES, m_pod_index_count, GL_UNSIGNED_INT, nullptr);
        m_pod_vao.release();

        m_gl->glActiveTexture(GL_TEXTURE2); m_gl->glBindTexture(GL_TEXTURE_2D, 0);
        m_gl->glActiveTexture(GL_TEXTURE1); m_gl->glBindTexture(GL_TEXTURE_2D, 0);
        m_gl->glActiveTexture(GL_TEXTURE0); m_gl->glBindTexture(GL_TEXTURE_2D, 0);
        m_tex_pbr_prog->release();
    }
    else if (m_pbr_prog && m_pbr_prog->bind()) {
        m_pbr_prog->setUniformValue("uModel", model);
        m_pbr_prog->setUniformValue("uNormalMat", model.normalMatrix());
        m_pbr_prog->setUniformValue("uViewProj", scene.view_proj);
        m_pbr_prog->setUniformValue("uCamPos", scene.cam_pos);
        m_pbr_prog->setUniformValue("uBgColor", scene.bg_color);
        m_pbr_prog->setUniformValue("uAccentColor", scene.accent_color);
        m_pbr_prog->setUniformValue("uIsLight", scene.is_light);
        m_pbr_prog->setUniformValue("uTime", time);
        m_pbr_prog->setUniformValue("uPropMode", 1);
        m_pbr_prog->setUniformValue("uHoloDissolve", 0.0f);
        m_pbr_prog->setUniformValue("uGlowBoost", 0.0f);
        m_pbr_prog->setUniformValue("uAlertLevel", alert);

        m_pod_vao.bind();
        m_gl->glDrawElements(GL_TRIANGLES, m_pod_index_count, GL_UNSIGNED_INT, nullptr);
        m_pod_vao.release();
        m_pbr_prog->release();
    }

    restore_gl_state();

    if (scan_active) {
        const QVector3D optic_world = model.map(pod_optic_local());
        SceneParams beam_scene = scene;
        beam_scene.time = time;
        draw_pod_beam(beam_scene, optic_world, scan_target, 0.85f, alert);
    }
}

void welcome_3d_props::draw_pod_beam(const SceneParams& scene,
                                     const QVector3D& origin,
                                     const QVector3D& target,
                                     float intensity,
                                     float alert_level) {
    if (!m_ready || !m_gl || !m_beam_prog || intensity <= 0.002f) return;

    const QVector3D delta = target - origin;
    const float beam_len = delta.length();
    if (beam_len < 0.02f) return;

    const QVector3D dir = delta / beam_len;
    const QVector3D mid = (origin + target) * 0.5f;
    QVector3D to_cam = scene.cam_pos - mid;
    if (to_cam.lengthSquared() < 1e-6f) to_cam = QVector3D(0.0f, 0.0f, 1.0f);
    to_cam.normalize();

    QVector3D side = QVector3D::crossProduct(dir, to_cam);
    if (side.lengthSquared() < 1e-6f) side = QVector3D(1.0f, 0.0f, 0.0f);
    side.normalize();

    // Camera right/up basis for muzzle flare and target reticle quads
    const QVector3D cam_right(scene.view(0, 0), scene.view(0, 1), scene.view(0, 2));
    const QVector3D cam_up(scene.view(1, 0), scene.view(1, 1), scene.view(1, 2));

    const float half_w = lerpf(0.013f, 0.020f, clamp01(alert_level));
    const float muzzle_r = 0.032f;
    const float reticle_r = 0.078f;

    std::array<BeamVert, 18> verts{};
    auto set_v = [](BeamVert& dst, const QVector3D& p, float u, float v, float mode) {
        dst.pos[0] = p.x(); dst.pos[1] = p.y(); dst.pos[2] = p.z();
        dst.uv[0]  = u;     dst.uv[1]  = v;
        dst.mode   = mode;
    };

    // 1. Beam ribbon quad (6 verts)
    const QVector3D b0 = origin - side * half_w;
    const QVector3D b1 = origin + side * half_w;
    const QVector3D b2 = target + side * half_w;
    const QVector3D b3 = target - side * half_w;
    set_v(verts[0], b0, 0.0f, -1.0f, 0.0f);
    set_v(verts[1], b1, 0.0f,  1.0f, 0.0f);
    set_v(verts[2], b2, 1.0f,  1.0f, 0.0f);
    set_v(verts[3], b0, 0.0f, -1.0f, 0.0f);
    set_v(verts[4], b2, 1.0f,  1.0f, 0.0f);
    set_v(verts[5], b3, 1.0f, -1.0f, 0.0f);

    // 2. Muzzle glow billboard (6 verts)
    const QVector3D m0 = origin - cam_right * muzzle_r - cam_up * muzzle_r;
    const QVector3D m1 = origin + cam_right * muzzle_r - cam_up * muzzle_r;
    const QVector3D m2 = origin + cam_right * muzzle_r + cam_up * muzzle_r;
    const QVector3D m3 = origin - cam_right * muzzle_r + cam_up * muzzle_r;
    set_v(verts[6],  m0, -1.0f, -1.0f, 1.0f);
    set_v(verts[7],  m1,  1.0f, -1.0f, 1.0f);
    set_v(verts[8],  m2,  1.0f,  1.0f, 1.0f);
    set_v(verts[9],  m0, -1.0f, -1.0f, 1.0f);
    set_v(verts[10], m2,  1.0f,  1.0f, 1.0f);
    set_v(verts[11], m3, -1.0f,  1.0f, 1.0f);

    // 3. Target YoRHa scanning reticle billboard (6 verts, lifted slightly toward camera to prevent z-fight)
    const QVector3D tc = target + to_cam * 0.03f;
    const QVector3D r0 = tc - cam_right * reticle_r - cam_up * reticle_r;
    const QVector3D r1 = tc + cam_right * reticle_r - cam_up * reticle_r;
    const QVector3D r2 = tc + cam_right * reticle_r + cam_up * reticle_r;
    const QVector3D r3 = tc - cam_right * reticle_r + cam_up * reticle_r;
    set_v(verts[12], r0, -1.0f, -1.0f, 2.0f);
    set_v(verts[13], r1,  1.0f, -1.0f, 2.0f);
    set_v(verts[14], r2,  1.0f,  1.0f, 2.0f);
    set_v(verts[15], r0, -1.0f, -1.0f, 2.0f);
    set_v(verts[16], r2,  1.0f,  1.0f, 2.0f);
    set_v(verts[17], r3, -1.0f,  1.0f, 2.0f);

    m_gl->glEnable(GL_DEPTH_TEST);
    m_gl->glDepthMask(GL_FALSE);
    m_gl->glDisable(GL_CULL_FACE);
    m_gl->glEnable(GL_BLEND);
    m_gl->glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

    if (m_beam_prog->bind()) {
        m_beam_prog->setUniformValue("uViewProj", scene.view_proj);
        m_beam_prog->setUniformValue("uTime", scene.time);
        m_beam_prog->setUniformValue("uIntensity", intensity);
        m_beam_prog->setUniformValue("uAlertLevel", clamp01(alert_level));
        m_beam_prog->setUniformValue("uIsLight", scene.is_light);

        m_beam_vao.bind();
        m_beam_vbo.bind();
        m_beam_vbo.write(0, verts.data(), static_cast<int>(verts.size() * sizeof(BeamVert)));
        m_gl->glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(verts.size()));
        m_beam_vbo.release();
        m_beam_vao.release();
        m_beam_prog->release();
    }

    restore_gl_state();
}

void welcome_3d_props::draw_pod_holo_ring(const SceneParams& scene,
                                          const QVector3D& center,
                                          const QVector3D& axis_u,
                                          const QVector3D& axis_v,
                                          float radius,
                                          float intensity,
                                          float alert_level) {
    if (!m_ready || !m_gl || !m_beam_prog || intensity <= 0.002f || radius <= 0.005f) return;

    const QVector3D u = axis_u * radius;
    const QVector3D v = axis_v * radius;
    const QVector3D p0 = center - u - v;
    const QVector3D p1 = center + u - v;
    const QVector3D p2 = center + u + v;
    const QVector3D p3 = center - u + v;

    std::array<BeamVert, 6> verts{};
    auto set_v = [](BeamVert& dst, const QVector3D& p, float ux, float vy) {
        dst.pos[0] = p.x(); dst.pos[1] = p.y(); dst.pos[2] = p.z();
        dst.uv[0]  = ux;    dst.uv[1]  = vy;
        dst.mode   = 3.0f;
    };
    set_v(verts[0], p0, -1.0f, -1.0f);
    set_v(verts[1], p1,  1.0f, -1.0f);
    set_v(verts[2], p2,  1.0f,  1.0f);
    set_v(verts[3], p0, -1.0f, -1.0f);
    set_v(verts[4], p2,  1.0f,  1.0f);
    set_v(verts[5], p3, -1.0f,  1.0f);

    m_gl->glEnable(GL_DEPTH_TEST);
    m_gl->glDepthMask(GL_FALSE);
    m_gl->glDisable(GL_CULL_FACE);
    m_gl->glEnable(GL_BLEND);
    m_gl->glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

    if (m_beam_prog->bind()) {
        m_beam_prog->setUniformValue("uViewProj", scene.view_proj);
        m_beam_prog->setUniformValue("uTime", scene.time);
        m_beam_prog->setUniformValue("uIntensity", intensity);
        m_beam_prog->setUniformValue("uAlertLevel", clamp01(alert_level));
        m_beam_prog->setUniformValue("uIsLight", scene.is_light);

        m_beam_vao.bind();
        m_beam_vbo.bind();
        m_beam_vbo.write(0, verts.data(), static_cast<int>(verts.size() * sizeof(BeamVert)));
        m_gl->glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(verts.size()));
        m_beam_vbo.release();
        m_beam_vao.release();
        m_beam_prog->release();
    }

    restore_gl_state();
}

void welcome_3d_props::draw_evade_ghost_ring(const SceneParams& scene,
                                             const QVector3D& center,
                                             const QVector3D& axis_u,
                                             const QVector3D& axis_v,
                                             float radius,
                                             float intensity) {
    if (!m_ready || !m_gl || !m_beam_prog || intensity <= 0.002f || radius <= 0.005f) return;

    const QVector3D u = axis_u * radius;
    const QVector3D v = axis_v * radius;
    const QVector3D p0 = center - u - v;
    const QVector3D p1 = center + u - v;
    const QVector3D p2 = center + u + v;
    const QVector3D p3 = center - u + v;

    std::array<BeamVert, 6> verts{};
    auto set_v = [](BeamVert& dst, const QVector3D& p, float ux, float vy) {
        dst.pos[0] = p.x(); dst.pos[1] = p.y(); dst.pos[2] = p.z();
        dst.uv[0]  = ux;    dst.uv[1]  = vy;
        dst.mode   = 4.0f;
    };
    set_v(verts[0], p0, -1.0f, -1.0f);
    set_v(verts[1], p1,  1.0f, -1.0f);
    set_v(verts[2], p2,  1.0f,  1.0f);
    set_v(verts[3], p0, -1.0f, -1.0f);
    set_v(verts[4], p2,  1.0f,  1.0f);
    set_v(verts[5], p3, -1.0f,  1.0f);

    m_gl->glEnable(GL_DEPTH_TEST);
    m_gl->glDepthMask(GL_FALSE);
    m_gl->glDisable(GL_CULL_FACE);
    m_gl->glEnable(GL_BLEND);
    m_gl->glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

    if (m_beam_prog->bind()) {
        m_beam_prog->setUniformValue("uViewProj", scene.view_proj);
        m_beam_prog->setUniformValue("uTime", scene.time);
        m_beam_prog->setUniformValue("uIntensity", intensity);
        m_beam_prog->setUniformValue("uAlertLevel", 0.0f);
        m_beam_prog->setUniformValue("uIsLight", scene.is_light);

        m_beam_vao.bind();
        m_beam_vbo.bind();
        m_beam_vbo.write(0, verts.data(), static_cast<int>(verts.size() * sizeof(BeamVert)));
        m_gl->glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(verts.size()));
        m_beam_vbo.release();
        m_beam_vao.release();
        m_beam_prog->release();
    }

    restore_gl_state();
}

void welcome_3d_props::draw_perfect_evade_flash(const SceneParams& scene,
                                                const QVector3D& center,
                                                float radius,
                                                float intensity) {
    if (!m_ready || !m_gl || !m_beam_prog || intensity <= 0.002f || radius <= 0.005f) return;

    const QVector3D cam_right(scene.view(0, 0), scene.view(0, 1), scene.view(0, 2));
    const QVector3D cam_up(scene.view(1, 0), scene.view(1, 1), scene.view(1, 2));
    const QVector3D u = cam_right * radius;
    const QVector3D v = cam_up * radius;

    const QVector3D p0 = center - u - v;
    const QVector3D p1 = center + u - v;
    const QVector3D p2 = center + u + v;
    const QVector3D p3 = center - u + v;

    std::array<BeamVert, 6> verts{};
    auto set_v = [](BeamVert& dst, const QVector3D& p, float ux, float vy) {
        dst.pos[0] = p.x(); dst.pos[1] = p.y(); dst.pos[2] = p.z();
        dst.uv[0]  = ux;    dst.uv[1]  = vy;
        dst.mode   = 5.0f;
    };
    set_v(verts[0], p0, -1.0f, -1.0f);
    set_v(verts[1], p1,  1.0f, -1.0f);
    set_v(verts[2], p2,  1.0f,  1.0f);
    set_v(verts[3], p0, -1.0f, -1.0f);
    set_v(verts[4], p2,  1.0f,  1.0f);
    set_v(verts[5], p3, -1.0f,  1.0f);

    m_gl->glEnable(GL_DEPTH_TEST);
    m_gl->glDepthMask(GL_FALSE);
    m_gl->glDisable(GL_CULL_FACE);
    m_gl->glEnable(GL_BLEND);
    m_gl->glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

    if (m_beam_prog->bind()) {
        m_beam_prog->setUniformValue("uViewProj", scene.view_proj);
        m_beam_prog->setUniformValue("uTime", scene.time);
        m_beam_prog->setUniformValue("uIntensity", intensity);
        m_beam_prog->setUniformValue("uAlertLevel", 0.0f);
        m_beam_prog->setUniformValue("uIsLight", scene.is_light);

        m_beam_vao.bind();
        m_beam_vbo.bind();
        m_beam_vbo.write(0, verts.data(), static_cast<int>(verts.size() * sizeof(BeamVert)));
        m_gl->glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(verts.size()));
        m_beam_vbo.release();
        m_beam_vao.release();
        m_beam_prog->release();
    }

    restore_gl_state();
}

// ============================================================================
// (C) Dynamic Glowing Katana Slash Ribbon Trail
// ============================================================================
void welcome_3d_props::push_slash_sample(const QVector3D& base_world,
                                         const QVector3D& tip_world,
                                         float intensity,
                                         float max_age) {
    bool break_before = false;
    if (!m_slash_samples.empty()) {
        const SlashSample& prev = m_slash_samples.back();
        const float tip_jump = (tip_world - prev.tip).length();
        if (prev.age > 0.085f || tip_jump > 1.35f) {
            break_before = true;
        }
        else if (tip_jump < 0.004f && (base_world - prev.base).length() < 0.004f) {
            // Avoid degenerate stacked samples when blade is stationary
            return;
        }
    }

    if (static_cast<int>(m_slash_samples.size()) >= kMaxSlashSamples) {
        m_slash_samples.erase(m_slash_samples.begin());
        if (!m_slash_samples.empty()) {
            m_slash_samples.front().break_before = false;
        }
    }

    SlashSample s{};
    s.base         = base_world;
    s.tip          = tip_world;
    s.age          = 0.0f;
    s.max_age      = (std::max)(0.05f, max_age);
    s.intensity    = std::clamp(intensity, 0.0f, 1.5f);
    s.break_before = break_before;
    m_slash_samples.push_back(s);
}

void welcome_3d_props::update_slash_trail(float dt) {
    if (m_slash_samples.empty()) return;
    const float safe_dt = (std::max)(0.0f, dt);

    for (SlashSample& s : m_slash_samples) {
        s.age += safe_dt;
    }

    // Prune fully expired leading/old samples while preserving stroke break markers
    size_t write_idx = 0;
    bool pending_break = false;
    for (size_t i = 0; i < m_slash_samples.size(); ++i) {
        if (m_slash_samples[i].age >= m_slash_samples[i].max_age) {
            pending_break = true;
            continue;
        }
        m_slash_samples[write_idx] = m_slash_samples[i];
        if (pending_break && write_idx > 0) {
            m_slash_samples[write_idx].break_before = true;
        }
        if (write_idx == 0) {
            m_slash_samples[write_idx].break_before = false;
        }
        pending_break = false;
        ++write_idx;
    }
    m_slash_samples.resize(write_idx);
}

void welcome_3d_props::clear_slash_trail() {
    m_slash_samples.clear();
}

void welcome_3d_props::draw_slash_trail(const SceneParams& scene) {
    if (!m_ready || !m_gl || !m_slash_prog || m_slash_samples.size() < 2) return;

    m_slash_vert_scratch.clear();

    const size_t total = m_slash_samples.size();
    size_t stroke_start = 0;

    while (stroke_start < total) {
        size_t stroke_end = stroke_start + 1;
        while (stroke_end < total && !m_slash_samples[stroke_end].break_before) {
            ++stroke_end;
        }

        const size_t stroke_len = stroke_end - stroke_start;
        if (stroke_len >= 2) {
            const size_t span_count = stroke_len - 1;
            const size_t total_steps = span_count * static_cast<size_t>(kSlashSubdiv);

            QVector3D prev_base, prev_tip;
            float prev_u = 1.0f;
            float prev_inten = 0.0f;
            bool has_prev = false;

            auto emit_slice = [&](const QVector3D& cur_base, const QVector3D& cur_tip,
                                  float cur_u, float cur_inten) {
                if (has_prev && static_cast<int>(m_slash_vert_scratch.size()) + 6 <= kMaxSlashVerts) {
                    const SlashVert v0{ { prev_base.x(), prev_base.y(), prev_base.z() }, { prev_u, 0.0f }, prev_inten };
                    const SlashVert v1{ { prev_tip.x(),  prev_tip.y(),  prev_tip.z()  }, { prev_u, 1.0f }, prev_inten };
                    const SlashVert v2{ { cur_tip.x(),   cur_tip.y(),   cur_tip.z()   }, { cur_u,  1.0f }, cur_inten  };
                    const SlashVert v3{ { cur_base.x(),  cur_base.y(),  cur_base.z()  }, { cur_u,  0.0f }, cur_inten  };

                    m_slash_vert_scratch.push_back(v0);
                    m_slash_vert_scratch.push_back(v1);
                    m_slash_vert_scratch.push_back(v2);
                    m_slash_vert_scratch.push_back(v0);
                    m_slash_vert_scratch.push_back(v2);
                    m_slash_vert_scratch.push_back(v3);
                }
                prev_base  = cur_base;
                prev_tip   = cur_tip;
                prev_u     = cur_u;
                prev_inten = cur_inten;
                has_prev   = true;
            };

            size_t step_idx = 0;
            for (size_t i = stroke_start; i + 1 < stroke_end; ++i) {
                const SlashSample& s0 = m_slash_samples[(i > stroke_start) ? (i - 1) : i];
                const SlashSample& s1 = m_slash_samples[i];
                const SlashSample& s2 = m_slash_samples[i + 1];
                const SlashSample& s3 = m_slash_samples[(i + 2 < stroke_end) ? (i + 2) : (i + 1)];

                const float f1 = s1.intensity * (1.0f - clamp01(s1.age / s1.max_age));
                const float f2 = s2.intensity * (1.0f - clamp01(s2.age / s2.max_age));

                const int sub_begin = (i == stroke_start) ? 0 : 1;
                for (int sub = sub_begin; sub <= kSlashSubdiv; ++sub) {
                    const float t = static_cast<float>(sub) / static_cast<float>(kSlashSubdiv);
                    const QVector3D b = catmull_rom(s0.base, s1.base, s2.base, s3.base, t);
                    const QVector3D tip = catmull_rom(s0.tip, s1.tip, s2.tip, s3.tip, t);

                    // u = 0 at newest leading edge (end of stroke), u = 1 at oldest tail (start of stroke)
                    const float prog = static_cast<float>(step_idx) / static_cast<float>((std::max)(size_t(1), total_steps));
                    const float u = 1.0f - prog;
                    const float inten = lerpf(f1, f2, t);

                    emit_slice(b, tip, u, inten);
                    ++step_idx;
                }
            }
        }

        stroke_start = stroke_end;
    }

    if (m_slash_vert_scratch.empty()) return;

    m_gl->glEnable(GL_DEPTH_TEST);
    m_gl->glDepthMask(GL_FALSE);
    m_gl->glDisable(GL_CULL_FACE);
    m_gl->glEnable(GL_BLEND);
    m_gl->glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

    if (m_slash_prog->bind()) {
        m_slash_prog->setUniformValue("uViewProj", scene.view_proj);
        m_slash_prog->setUniformValue("uTime", scene.time);
        m_slash_prog->setUniformValue("uIsLight", scene.is_light);

        m_slash_vao.bind();
        m_slash_vbo.bind();
        m_slash_vbo.write(0, m_slash_vert_scratch.data(),
                          static_cast<int>(m_slash_vert_scratch.size() * sizeof(SlashVert)));
        m_gl->glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(m_slash_vert_scratch.size()));
        m_slash_vbo.release();
        m_slash_vao.release();
        m_slash_prog->release();
    }

    restore_gl_state();
}

// ============================================================================
// (D) Atmospheric & Combat Particle System (220 batched billboard quads)
// ============================================================================
float welcome_3d_props::next_rand() {
    m_rng ^= m_rng << 13;
    m_rng ^= m_rng >> 17;
    m_rng ^= m_rng << 5;
    return static_cast<float>(m_rng & 0x00FFFFFFu) / 16777216.0f;
}

void welcome_3d_props::init_ambient_petals() {
    for (int i = 0; i < kAmbientPetalCount; ++i) {
        respawn_ambient_petal(m_particles[static_cast<size_t>(i)], true);
    }
}

void welcome_3d_props::respawn_ambient_petal(Particle& p, bool random_x_phase) {
    p = Particle{};
    p.active   = true;
    p.ambient  = true;
    p.type     = static_cast<int>(ParticleType::Petal);
    p.seed     = next_rand();
    p.life     = 6.5f + next_rand() * 5.5f;
    p.age      = random_x_phase ? (next_rand() * p.life) : 0.0f;

    const float x = random_x_phase ? lerpf(-5.4f, 5.4f, next_rand())
                                   : lerpf(-6.2f, -3.2f, next_rand());
    const float y = lerpf(0.18f, 2.35f, next_rand());
    const float z = lerpf(-5.8f, 3.6f, next_rand());
    p.pos = QVector3D(x, y, z);

    p.vel = QVector3D(lerpf(0.10f, 0.28f, next_rand()),
                      lerpf(-0.04f, 0.03f, next_rand()),
                      lerpf(-0.12f, 0.08f, next_rand()));

    const bool is_fluff = (p.seed >= 0.74f);
    p.size      = is_fluff ? lerpf(0.028f, 0.052f, next_rand()) : lerpf(0.026f, 0.054f, next_rand());
    p.end_size  = p.size;
    p.rotation  = next_rand() * kTwoPi;
    p.rot_speed = lerpf(-1.6f, 1.6f, next_rand());
    p.glow      = is_fluff ? 0.28f : 0.18f;
    p.stretch   = 1.0f;

    // Luminous Lunar Tear white-ivory with subtle cool silver/pale-gold natural tint
    const float tint = next_rand();
    p.color = QVector4D(lerpf(0.92f, 1.00f, tint),
                        lerpf(0.95f, 0.99f, tint),
                        lerpf(0.96f, 1.00f, 1.0f - tint * 0.4f),
                        lerpf(0.55f, 0.88f, next_rand()));
}

welcome_3d_props::Particle* welcome_3d_props::alloc_combat_particle() {
    // Prefer an inactive combat slot first
    for (int i = 0; i < (kMaxParticles - kAmbientPetalCount); ++i) {
        const int idx = kAmbientPetalCount + ((m_next_combat_slot - kAmbientPetalCount + i) % (kMaxParticles - kAmbientPetalCount));
        if (!m_particles[static_cast<size_t>(idx)].active) {
            m_next_combat_slot = kAmbientPetalCount + ((idx - kAmbientPetalCount + 1) % (kMaxParticles - kAmbientPetalCount));
            return &m_particles[static_cast<size_t>(idx)];
        }
    }

    // Pool full: recycle round-robin combat slot (ambient Lunar Tear pool stays untouched)
    const int idx = m_next_combat_slot;
    m_next_combat_slot = kAmbientPetalCount + ((idx - kAmbientPetalCount + 1) % (kMaxParticles - kAmbientPetalCount));
    return &m_particles[static_cast<size_t>(idx)];
}

void welcome_3d_props::emit_burst(const QVector3D& pos,
                                  const QVector3D& dir,
                                  ParticleType type,
                                  int count,
                                  float speed,
                                  float size,
                                  float life) {
    QVector3D base_dir = dir;
    if (base_dir.lengthSquared() > 1e-6f) base_dir.normalize();
    else base_dir = QVector3D(0.0f, 1.0f, 0.0f);

    const int n = std::clamp(count, 0, 64);
    for (int i = 0; i < n; ++i) {
        Particle* p = alloc_combat_particle();
        *p = Particle{};
        p->active  = true;
        p->ambient = false;
        p->type    = static_cast<int>(type);
        p->seed    = next_rand();
        p->age     = 0.0f;
        p->life    = (std::max)(0.08f, life * lerpf(0.70f, 1.30f, next_rand()));

        // Random spread direction around base_dir
        const float theta = next_rand() * kTwoPi;
        const float z_rnd = lerpf(-1.0f, 1.0f, next_rand());
        const float r_xy  = std::sqrt((std::max)(0.0f, 1.0f - z_rnd * z_rnd));
        const QVector3D rand_sphere(r_xy * std::cos(theta), z_rnd, r_xy * std::sin(theta));
        const QVector3D vdir = (base_dir + rand_sphere * 0.72f).normalized();

        p->pos       = pos + rand_sphere * (size * 0.65f);
        p->vel       = vdir * (speed * lerpf(0.55f, 1.35f, next_rand()));
        p->size      = size * lerpf(0.75f, 1.25f, next_rand());
        p->end_size  = (type == ParticleType::DustPuff) ? (p->size * 2.3f) : (p->size * 0.25f);
        p->rotation  = next_rand() * kTwoPi;
        p->rot_speed = lerpf(-4.5f, 4.5f, next_rand());

        if (type == ParticleType::SlashSpark) {
            p->vel_aligned = true;
            p->stretch     = lerpf(2.4f, 4.2f, next_rand());
            p->gravity     = -3.2f;
            p->drag        = 3.4f;
            p->glow        = 0.92f;
            p->color       = QVector4D(1.00f, lerpf(0.84f, 0.96f, next_rand()), lerpf(0.46f, 0.78f, next_rand()), 0.98f);
        }
        else if (type == ParticleType::YorhaShard) {
            p->gravity   = 0.45f; // gentle upward anti-gravity YoRHa drift
            p->drag      = 2.6f;
            p->glow      = 0.80f;
            p->color     = QVector4D(0.99f, lerpf(0.90f, 0.97f, next_rand()), lerpf(0.68f, 0.88f, next_rand()), 0.92f);
        }
        else if (type == ParticleType::DustPuff) {
            p->gravity   = 0.28f;
            p->drag      = 3.8f;
            p->glow      = 0.0f;
            p->color     = QVector4D(0.66f, 0.65f, 0.59f, 0.55f);
        }
        else {
            p->gravity   = -0.15f;
            p->drag      = 1.2f;
            p->glow      = 0.20f;
            p->color     = QVector4D(0.96f, 0.97f, 1.00f, 0.85f);
        }
    }
}

void welcome_3d_props::emit_slash_sparks(const QVector3D& pos, const QVector3D& dir, int count) {
    QVector3D d = dir;
    if (d.lengthSquared() > 1e-6f) d.normalize();
    else d = QVector3D(0.0f, 0.4f, 1.0f).normalized();

    const int n = std::clamp(count, 1, 40);
    for (int i = 0; i < n; ++i) {
        Particle* p = alloc_combat_particle();
        *p = Particle{};
        p->active      = true;
        p->type        = static_cast<int>(ParticleType::SlashSpark);
        p->seed        = next_rand();
        p->life        = lerpf(0.18f, 0.42f, next_rand());
        p->vel_aligned = true;
        p->stretch     = lerpf(2.2f, 3.6f, next_rand());
        p->gravity     = -4.4f;
        p->drag        = 3.2f;
        p->glow        = 0.95f;

        const float ang = next_rand() * kTwoPi;
        const float elev = lerpf(-0.55f, 0.85f, next_rand());
        const QVector3D spray(std::cos(ang), elev, std::sin(ang));
        const QVector3D vdir = (d * 0.95f + spray * 0.85f).normalized();

        p->pos      = pos + spray * 0.025f;
        p->vel      = vdir * lerpf(1.2f, 3.1f, next_rand());
        p->size     = lerpf(0.009f, 0.018f, next_rand());
        p->end_size = p->size * 0.18f;

        // Crisp golden-white & ivory-silver NieR spark mix
        const bool is_gold = (next_rand() < 0.65f);
        p->color = is_gold
            ? QVector4D(1.00f, lerpf(0.82f, 0.94f, next_rand()), lerpf(0.42f, 0.68f, next_rand()), 1.0f)
            : QVector4D(0.96f, 0.98f, 1.00f, 0.95f);
    }
}

void welcome_3d_props::emit_yorha_shards(const QVector3D& pos, float radius, int count) {
    const float rad = (std::max)(0.04f, radius);
    const int n = std::clamp(count, 1, 44);

    for (int i = 0; i < n; ++i) {
        Particle* p = alloc_combat_particle();
        *p = Particle{};
        p->active  = true;
        p->type    = static_cast<int>(ParticleType::YorhaShard);
        p->seed    = next_rand();
        p->life    = lerpf(0.32f, 0.72f, next_rand());
        p->gravity = lerpf(0.35f, 0.95f, next_rand()); // floats delicately upward like YoRHa data particles
        p->drag    = 2.8f;
        p->glow    = 0.82f;

        const float ang  = next_rand() * kTwoPi;
        const float r    = rad * std::sqrt(next_rand());
        const float yOff = lerpf(-rad * 0.65f, rad * 1.15f, next_rand());
        const QVector3D radial(std::cos(ang), 0.15f, std::sin(ang));

        p->pos       = pos + QVector3D(radial.x() * r, yOff, radial.z() * r);
        p->vel       = radial * lerpf(0.30f, 0.95f, next_rand()) + QVector3D(0.0f, lerpf(0.12f, 0.45f, next_rand()), 0.0f);
        p->size      = lerpf(0.012f, 0.029f, next_rand());
        p->end_size  = p->size * lerpf(0.15f, 0.45f, next_rand());
        p->rotation  = (next_rand() < 0.5f) ? (kPi * 0.25f) : 0.0f; // crisp YoRHa 45-deg diamond or axis square
        p->rot_speed = lerpf(-2.4f, 2.4f, next_rand());

        const bool pale_gold = (next_rand() < 0.62f);
        p->color = pale_gold
            ? QVector4D(0.99f, 0.91f, 0.68f, 0.92f)
            : QVector4D(0.95f, 0.97f, 1.00f, 0.88f);
    }
}

void welcome_3d_props::emit_meditation_motes(const QVector3D& center, float radius, int count) {
    const float rad = (std::max)(0.06f, radius);
    const int n = std::clamp(count, 1, 16);

    for (int i = 0; i < n; ++i) {
        Particle* p = alloc_combat_particle();
        *p = Particle{};
        p->active  = true;
        p->type    = static_cast<int>(ParticleType::YorhaShard);
        p->seed    = next_rand();
        p->life    = lerpf(1.25f, 2.20f, next_rand());
        p->gravity = lerpf(0.06f, 0.16f, next_rand());
        p->drag    = 1.15f;
        p->glow    = 0.72f;

        const float ang = next_rand() * kTwoPi;
        const float r   = rad * lerpf(0.55f, 1.05f, next_rand());
        const QVector3D tangent(-std::sin(ang), 0.0f, std::cos(ang));

        p->pos       = center + QVector3D(std::cos(ang) * r, lerpf(-0.04f, 0.06f, next_rand()), std::sin(ang) * r);
        p->vel       = tangent * lerpf(0.14f, 0.28f, next_rand()) + QVector3D(0.0f, lerpf(0.05f, 0.14f, next_rand()), 0.0f);
        p->size      = lerpf(0.008f, 0.017f, next_rand());
        p->end_size  = p->size * 0.25f;
        p->rotation  = kPi * 0.25f;
        p->rot_speed = lerpf(-1.2f, 1.2f, next_rand());
        p->color     = QVector4D(1.00f, lerpf(0.88f, 0.95f, next_rand()), lerpf(0.62f, 0.78f, next_rand()), 0.78f);
    }
}

void welcome_3d_props::emit_wake_petals(const QVector3D& pos, int count) {
    const int n = std::clamp(count, 1, 20);
    for (int i = 0; i < n; ++i) {
        Particle* p = alloc_combat_particle();
        *p = Particle{};
        p->active  = true;
        p->type    = static_cast<int>(ParticleType::Petal);
        p->seed    = lerpf(0.05f, 0.70f, next_rand()); // crisp Lunar Tear petal silhouette
        p->life    = lerpf(0.95f, 1.65f, next_rand());
        p->gravity = lerpf(0.08f, 0.22f, next_rand());
        p->drag    = 1.85f;
        p->glow    = 0.24f;

        const float ang = (kTwoPi * static_cast<float>(i) / static_cast<float>(n)) + lerpf(-0.25f, 0.25f, next_rand());
        const float rad = lerpf(0.08f, 0.26f, next_rand());
        const QVector3D out_dir(std::cos(ang), 0.0f, std::sin(ang));
        const QVector3D swirl(-std::sin(ang), 0.0f, std::cos(ang));

        p->pos       = pos + QVector3D(out_dir.x() * rad, lerpf(0.04f, 0.26f, next_rand()), out_dir.z() * rad);
        p->vel       = out_dir * lerpf(0.28f, 0.65f, next_rand())
                     + swirl * lerpf(0.24f, 0.52f, next_rand())
                     + QVector3D(0.0f, lerpf(0.28f, 0.62f, next_rand()), 0.0f);
        p->size      = lerpf(0.024f, 0.044f, next_rand());
        p->end_size  = p->size * 0.75f;
        p->rotation  = next_rand() * kTwoPi;
        p->rot_speed = lerpf(-3.2f, 3.2f, next_rand());
        p->color     = QVector4D(0.98f, 0.99f, 1.00f, 0.85f);
    }
}

void welcome_3d_props::emit_dust_puffs(const QVector3D& pos, float strength, int count) {
    const float str = std::clamp(strength, 0.15f, 1.5f);
    const int n = std::clamp(count, 1, 32);

    for (int i = 0; i < n; ++i) {
        Particle* p = alloc_combat_particle();
        *p = Particle{};
        p->active    = true;
        p->type      = static_cast<int>(ParticleType::DustPuff);
        p->seed      = next_rand();
        p->life      = lerpf(0.55f, 1.15f, next_rand()) * lerpf(0.8f, 1.2f, clamp01(str));
        p->gravity   = lerpf(0.18f, 0.42f, next_rand());
        p->drag      = lerpf(2.8f, 4.4f, next_rand());
        p->glow      = 0.0f;

        const float ang = (kTwoPi * static_cast<float>(i) / static_cast<float>(n)) + lerpf(-0.25f, 0.25f, next_rand());
        const QVector3D out_dir(std::cos(ang), lerpf(0.18f, 0.52f, next_rand()), std::sin(ang));

        p->pos       = pos + QVector3D(out_dir.x() * 0.06f, 0.03f, out_dir.z() * 0.06f);
        p->vel       = out_dir * (lerpf(0.55f, 1.45f, next_rand()) * str);
        p->size      = lerpf(0.065f, 0.125f, next_rand()) * lerpf(0.75f, 1.25f, clamp01(str));
        p->end_size  = p->size * lerpf(2.0f, 3.0f, next_rand());
        p->rotation  = next_rand() * kTwoPi;
        p->rot_speed = lerpf(-1.1f, 1.1f, next_rand());

        // Muted warm NieR City Ruins sage-stone dust
        const float shade = lerpf(0.88f, 1.06f, next_rand());
        p->color = QVector4D(0.66f * shade, 0.65f * shade, 0.58f * shade,
                             lerpf(0.32f, 0.54f, clamp01(str)));
    }
}

void welcome_3d_props::emit_pod_bolt(const QVector3D& start, const QVector3D& target) {
    const QVector3D delta = target - start;
    const float dist = delta.length();
    if (dist < 0.02f) return;

    const QVector3D dir = delta / dist;
    constexpr float kBoltSpeed = 7.8f;
    const float flight_time = std::clamp(dist / kBoltSpeed, 0.05f, 1.25f);

    // Main high-velocity amber-gold Pod 042 energy bolt
    Particle* bolt = alloc_combat_particle();
    *bolt = Particle{};
    bolt->active        = true;
    bolt->type          = static_cast<int>(ParticleType::SlashSpark);
    bolt->seed          = next_rand();
    bolt->pos           = start;
    bolt->vel           = dir * (dist / flight_time);
    bolt->life          = flight_time;
    bolt->size          = 0.044f;
    bolt->end_size      = 0.036f;
    bolt->vel_aligned   = true;
    bolt->stretch       = 4.6f;
    bolt->gravity       = 0.0f;
    bolt->drag          = 0.0f;
    bolt->glow          = 1.0f;
    bolt->impact_on_end = true;
    bolt->color         = QVector4D(1.00f, 0.80f, 0.34f, 1.0f);

    // Subtle crisp muzzle flash sparks right at Pod 042's barrel
    for (int i = 0; i < 3; ++i) {
        Particle* m = alloc_combat_particle();
        *m = Particle{};
        m->active      = true;
        m->type        = static_cast<int>(ParticleType::SlashSpark);
        m->seed        = next_rand();
        m->pos         = start;
        m->vel         = (dir + QVector3D(lerpf(-0.45f, 0.45f, next_rand()),
                                          lerpf(-0.35f, 0.45f, next_rand()),
                                          lerpf(-0.45f, 0.45f, next_rand()))).normalized() * lerpf(0.8f, 1.8f, next_rand());
        m->life        = lerpf(0.08f, 0.16f, next_rand());
        m->size        = lerpf(0.018f, 0.028f, next_rand());
        m->end_size    = 0.004f;
        m->vel_aligned = true;
        m->stretch     = 2.6f;
        m->drag        = 5.0f;
        m->glow        = 0.95f;
        m->color       = QVector4D(1.00f, 0.90f, 0.56f, 0.95f);
    }
}

void welcome_3d_props::tick_particles(float dt, float time, const QVector3D& wind_dir,
                                      const QVector3D& gather_pos, float gather_strength) {
    const float safe_dt = std::clamp(dt, 0.0f, 0.05f);
    if (safe_dt <= 0.0f) return;
    const float gather = clamp01(gather_strength);

    // Track expired Pod bolts so impact bursts spawn after the main loop without mutating mid-pass
    std::array<QVector3D, 8> bolt_impacts{};
    int impact_count = 0;

    for (int i = 0; i < kMaxParticles; ++i) {
        Particle& p = m_particles[static_cast<size_t>(i)];
        if (!p.active) continue;

        p.age += safe_dt;
        if (p.age >= p.life) {
            if (p.ambient) {
                respawn_ambient_petal(p, false);
                continue;
            }
            if (p.impact_on_end && impact_count < static_cast<int>(bolt_impacts.size())) {
                bolt_impacts[static_cast<size_t>(impact_count++)] = p.pos;
            }
            p.active = false;
            continue;
        }

        if (p.ambient) {
            // Sweeping NieR overcast meadow wind waves + delicate petal flutter turbulence
            const float phase = p.pos.x() * 0.55f - p.pos.z() * 0.42f + time * 1.15f + p.seed * kTwoPi;
            const float gust_x = wind_dir.x() * (0.70f + 0.45f * std::sin(phase));
            const float gust_y = wind_dir.y() + 0.11f * std::sin(time * 1.85f + p.seed * 11.3f);
            const float gust_z = wind_dir.z() + 0.14f * std::cos(phase * 0.72f + p.seed * 5.7f);

            QVector3D target_vel(gust_x, gust_y, gust_z);

            // While 2B meditates in the meadow, warm twilight fireflies & drifting petals gather softly nearby
            if (gather > 0.01f && p.seed > 0.46f) {
                const QVector3D anchor = gather_pos + QVector3D(0.0f, 0.36f + 0.38f * std::fmod(p.seed * 3.7f, 1.0f), 0.0f);
                const QVector3D to_anchor = anchor - p.pos;
                const float dist = to_anchor.length();
                if (dist > 0.04f && dist < 4.8f) {
                    const QVector3D dir_in = to_anchor / dist;
                    const QVector3D orbit(-dir_in.z(), 0.0f, dir_in.x());
                    const float radial_pull = (dist > 0.65f) ? 0.42f : -0.18f;
                    const QVector3D serene_vel = dir_in * radial_pull
                                               + orbit * (0.28f + 0.14f * std::sin(time * 1.1f + p.seed * 9.0f))
                                               + QVector3D(0.0f, 0.08f * std::sin(time * 2.1f + p.seed * 13.0f), 0.0f);
                    const float influence = gather * (1.0f - clamp01((dist - 1.2f) / 3.6f)) * 0.82f;
                    target_vel = target_vel * (1.0f - influence) + serene_vel * influence;
                }
            }

            // Warm twilight firefly shimmer on fluff/firefly subset during calm meadow meditation
            const bool is_firefly = (p.seed >= 0.74f);
            if (is_firefly) {
                const float blink = 0.55f + 0.45f * std::sin(time * 2.6f + p.seed * 27.0f);
                const float ff = gather * blink;
                p.glow = lerpf(0.28f, 0.92f, ff);
                p.color.setX(lerpf(0.96f, 1.00f, ff));
                p.color.setY(lerpf(0.97f, 0.89f, ff));
                p.color.setZ(lerpf(0.98f, 0.58f, ff));
            }

            const float wind_blend = 1.0f - std::exp(-2.2f * safe_dt);
            p.vel += (target_vel - p.vel) * wind_blend;
            p.pos += p.vel * safe_dt;
            p.rotation += p.rot_speed * safe_dt;

            // Wrap seamlessly across the visible meadow volume
            if (p.pos.x() > 6.2f)  p.pos.setX(-6.0f);
            if (p.pos.x() < -6.4f) p.pos.setX( 6.0f);
            if (p.pos.z() > 4.2f)  p.pos.setZ(-5.8f);
            if (p.pos.z() < -6.4f) p.pos.setZ( 3.8f);
            if (p.pos.y() < 0.08f) {
                p.pos.setY(lerpf(1.7f, 2.5f, next_rand()));
            }
            else if (p.pos.y() > 2.85f) {
                p.pos.setY(lerpf(0.25f, 0.85f, next_rand()));
            }
        }
        else {
            p.vel.setY(p.vel.y() + p.gravity * safe_dt);
            if (p.drag > 0.001f) {
                const float damp = std::exp(-p.drag * safe_dt);
                p.vel *= damp;
            }
            // Subtle wind drift on dust puffs & floating YoRHa shards
            if (p.type == static_cast<int>(ParticleType::DustPuff)) {
                p.vel += wind_dir * (0.35f * safe_dt);
            }
            p.pos += p.vel * safe_dt;
            p.rotation += p.rot_speed * safe_dt;
        }
    }

    for (int i = 0; i < impact_count; ++i) {
        emit_slash_sparks(bolt_impacts[static_cast<size_t>(i)], QVector3D(0.0f, 1.0f, 0.0f), 6);
    }
}

void welcome_3d_props::draw_particles(const SceneParams& scene) {
    if (!m_ready || !m_gl || !m_particle_prog) return;

    m_sort_order.clear();
    for (int i = 0; i < kMaxParticles; ++i) {
        if (m_particles[static_cast<size_t>(i)].active) {
            m_sort_order.push_back(i);
        }
    }
    if (m_sort_order.empty()) return;

    // Sort back-to-front by squared distance to camera for silky-clean dust & petal layering
    std::sort(m_sort_order.begin(), m_sort_order.end(), [&](int a, int b) {
        const float da = (m_particles[static_cast<size_t>(a)].pos - scene.cam_pos).lengthSquared();
        const float db = (m_particles[static_cast<size_t>(b)].pos - scene.cam_pos).lengthSquared();
        return da > db;
    });

    const QVector3D cam_right(scene.view(0, 0), scene.view(0, 1), scene.view(0, 2));
    const QVector3D cam_up(scene.view(1, 0), scene.view(1, 1), scene.view(1, 2));
    const QVector3D cam_fwd(-scene.view(2, 0), -scene.view(2, 1), -scene.view(2, 2));

    m_particle_vert_scratch.clear();

    for (int idx : m_sort_order) {
        const Particle& p = m_particles[static_cast<size_t>(idx)];
        const float life_frac = clamp01(p.age / (std::max)(1e-4f, p.life));

        // Smooth fade-in and fade-out envelope
        float alpha_env = 1.0f;
        if (p.ambient) {
            const float fade_in  = std::clamp(life_frac / 0.14f, 0.0f, 1.0f);
            const float fade_out = std::clamp((1.0f - life_frac) / 0.18f, 0.0f, 1.0f);
            alpha_env = fade_in * fade_out;
        }
        else if (p.impact_on_end) {
            // Pod bolt stays bright all the way to impact!
            alpha_env = std::clamp(life_frac / 0.08f, 0.35f, 1.0f);
        }
        else if (p.type == static_cast<int>(ParticleType::DustPuff)) {
            const float fade_in = std::clamp(life_frac / 0.15f, 0.0f, 1.0f);
            const float fade_out = 1.0f - life_frac;
            alpha_env = fade_in * fade_out * fade_out;
        }
        else {
            const float fade_in = std::clamp(life_frac / 0.08f, 0.0f, 1.0f);
            alpha_env = fade_in * (1.0f - life_frac * life_frac);
        }

        const float alpha = p.color.w() * alpha_env;
        if (alpha <= 0.003f) continue;

        const float cur_size = lerpf(p.size, p.end_size, life_frac);
        QVector3D axis_x;
        QVector3D axis_y;

        if (p.vel_aligned && p.vel.lengthSquared() > 1e-4f) {
            // Project world velocity onto camera image plane for razor-sharp motion streaks
            QVector3D v_proj = p.vel - cam_fwd * QVector3D::dotProduct(p.vel, cam_fwd);
            if (v_proj.lengthSquared() > 1e-6f) {
                axis_y = v_proj.normalized();
                axis_x = QVector3D::crossProduct(axis_y, cam_fwd);
                if (axis_x.lengthSquared() > 1e-6f) axis_x.normalize();
                else axis_x = cam_right;
            }
            else {
                axis_x = cam_right;
                axis_y = cam_up;
            }
            axis_x *= cur_size * 0.65f;
            axis_y *= cur_size * p.stretch;
        }
        else {
            const float c = std::cos(p.rotation);
            const float s = std::sin(p.rotation);
            axis_x = (cam_right * c + cam_up * s) * cur_size;
            axis_y = (-cam_right * s + cam_up * c) * cur_size;

            // Gentle 3D tumble foreshortening for drifting Lunar Tear petals
            if (p.ambient && p.seed < 0.74f) {
                const float flutter = 0.42f + 0.58f * std::abs(std::cos(scene.time * 2.1f + p.seed * 17.3f));
                axis_x *= flutter;
            }
        }

        const QVector3D c0 = p.pos - axis_x - axis_y;
        const QVector3D c1 = p.pos + axis_x - axis_y;
        const QVector3D c2 = p.pos + axis_x + axis_y;
        const QVector3D c3 = p.pos - axis_x + axis_y;

        // Slight light-theme dust darkening so puffs stay legible over light studio canvas
        float cr = p.color.x();
        float cg = p.color.y();
        float cb = p.color.z();
        if (p.type == static_cast<int>(ParticleType::DustPuff) && scene.is_light > 0.5f) {
            cr *= 0.84f; cg *= 0.84f; cb *= 0.82f;
        }
        else if (p.type == static_cast<int>(ParticleType::Petal) && scene.is_light > 0.5f) {
            // Subtle warm-ivory contrast against light canvas
            cr *= 0.96f; cg *= 0.94f; cb *= 0.89f;
        }

        const float f_type = static_cast<float>(p.type);
        const ParticleVert v0{ { c0.x(), c0.y(), c0.z() }, { -1.0f, -1.0f }, { cr, cg, cb, alpha }, { f_type, life_frac, p.seed, p.glow } };
        const ParticleVert v1{ { c1.x(), c1.y(), c1.z() }, {  1.0f, -1.0f }, { cr, cg, cb, alpha }, { f_type, life_frac, p.seed, p.glow } };
        const ParticleVert v2{ { c2.x(), c2.y(), c2.z() }, {  1.0f,  1.0f }, { cr, cg, cb, alpha }, { f_type, life_frac, p.seed, p.glow } };
        const ParticleVert v3{ { c3.x(), c3.y(), c3.z() }, { -1.0f,  1.0f }, { cr, cg, cb, alpha }, { f_type, life_frac, p.seed, p.glow } };

        m_particle_vert_scratch.push_back(v0);
        m_particle_vert_scratch.push_back(v1);
        m_particle_vert_scratch.push_back(v2);
        m_particle_vert_scratch.push_back(v0);
        m_particle_vert_scratch.push_back(v2);
        m_particle_vert_scratch.push_back(v3);
    }

    if (m_particle_vert_scratch.empty()) return;

    m_gl->glEnable(GL_DEPTH_TEST);
    m_gl->glDepthMask(GL_FALSE);
    m_gl->glDisable(GL_CULL_FACE);
    m_gl->glEnable(GL_BLEND);
    m_gl->glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

    if (m_particle_prog->bind()) {
        m_particle_prog->setUniformValue("uViewProj", scene.view_proj);
        m_particle_prog->setUniformValue("uTime", scene.time);
        m_particle_prog->setUniformValue("uIsLight", scene.is_light);

        m_particle_vao.bind();
        m_particle_vbo.bind();
        m_particle_vbo.write(0, m_particle_vert_scratch.data(),
                             static_cast<int>(m_particle_vert_scratch.size() * sizeof(ParticleVert)));
        m_gl->glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(m_particle_vert_scratch.size()));
        m_particle_vbo.release();
        m_particle_vao.release();
        m_particle_prog->release();
    }

    restore_gl_state();
}
