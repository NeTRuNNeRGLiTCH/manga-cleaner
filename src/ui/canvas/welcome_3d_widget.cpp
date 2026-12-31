#include "welcome_3d_widget.h"
#include "src/ui/theme/theme_manager.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMouseEvent>
#include <QOpenGLContext>
#include <QSurfaceFormat>
#include <QVector4D>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kRadToDeg = 180.0f / kPi;

enum BoneId : int {
    BonePelvis = 0,
    BoneSpineLower,
    BoneChest,
    BoneNeck,
    BoneHead,
    BoneLClavicle,
    BoneLUpperArm,
    BoneLForearm,
    BoneLHand,
    BoneRClavicle,
    BoneRUpperArm,
    BoneRForearm,
    BoneRHand,
    BoneLThigh,
    BoneLShin,
    BoneLFoot,
    BoneRThigh,
    BoneRShin,
    BoneRFoot,
    BoneSkirt
};

struct BoneDef {
    QVector3D pivot;
    int parent;
};

// Forensically measured 20-bone anatomical rig matching assets/3d/2b_hq.axmesh (150k tris, AXM2)
constexpr std::array<BoneDef, 20> kBoneDefs = {{
    { QVector3D( 0.000f, 1.060f,  0.000f), -1 }, //  0: Pelvis
    { QVector3D( 0.000f, 1.260f,  0.015f),  0 }, //  1: SpineLower (lumbar waist flex)
    { QVector3D( 0.000f, 1.440f,  0.020f),  1 }, //  2: Chest      (thoracic ribcage / bust)
    { QVector3D( 0.000f, 1.665f, -0.026f),  2 }, //  3: Neck       (turtleneck collar base)
    { QVector3D( 0.000f, 1.735f, -0.014f),  3 }, //  4: Head       (atlas / skull pivot)
    { QVector3D( 0.045f, 1.615f, -0.005f),  2 }, //  5: L_Clavicle (sternoclavicular joint)
    { QVector3D( 0.165f, 1.615f, -0.025f),  5 }, //  6: L_UpperArm (shoulder ball-socket)
    { QVector3D( 0.430f, 1.612f, -0.035f),  6 }, //  7: L_Forearm  (elbow hinge)
    { QVector3D( 0.590f, 1.611f, -0.036f),  7 }, //  8: L_Hand     (wrist crease at glove cuff)
    { QVector3D(-0.045f, 1.615f, -0.005f),  2 }, //  9: R_Clavicle
    { QVector3D(-0.165f, 1.615f, -0.025f),  9 }, // 10: R_UpperArm
    { QVector3D(-0.430f, 1.612f, -0.035f), 10 }, // 11: R_Forearm
    { QVector3D(-0.590f, 1.611f, -0.036f), 11 }, // 12: R_Hand
    { QVector3D( 0.108f, 1.040f,  0.010f),  0 }, // 13: L_Thigh    (hip ball-socket)
    { QVector3D( 0.128f, 0.675f, -0.012f), 13 }, // 14: L_Shin     (exact knee condyle axis)
    { QVector3D( 0.170f, 0.180f, -0.038f), 14 }, // 15: L_Foot     (ankle hinge above stiletto heel)
    { QVector3D(-0.108f, 1.040f,  0.010f),  0 }, // 16: R_Thigh
    { QVector3D(-0.128f, 0.675f, -0.012f), 16 }, // 17: R_Shin
    { QVector3D(-0.170f, 0.180f, -0.038f), 17 }, // 18: R_Foot
    { QVector3D( 0.000f, 1.260f,  0.015f),  0 }  // 19: Skirt      (geodesically isolated)
}};

// Bind-pose weapon mount anchors (measured directly on 150k mesh)
constexpr QVector3D kRightPalmGrip(-0.665f, 1.590f, -0.025f); // Parent: BoneRHand (12)
constexpr QVector3D kBackHolster(   0.000f, 1.540f, -0.145f); // Parent: BoneChest (2)

#pragma pack(push, 1)
struct Axm2Header {
    char magic[4];
    uint32_t vert_count;
    uint32_t index_count;
    uint32_t bone_count;
};

struct Axm2Vertex {
    float pos[3];
    float nrm[3];
    float tan[4];
    float uv[2];
    uint8_t bone_idx[4];
    uint8_t bone_w[4];
};
#pragma pack(pop)

static_assert(sizeof(Axm2Header) == 16, "AXM2 header must be 16 bytes");
static_assert(sizeof(Axm2Vertex) == 56, "AXM2 vertex must be 56 bytes");

float wrap_angle(float a) {
    while (a > kPi)  a -= 2.0f * kPi;
    while (a < -kPi) a += 2.0f * kPi;
    return a;
}

float lerp_f(float a, float b, float t) {
    return a + (b - a) * t;
}

float smoothstep_f(float e0, float e1, float x) {
    const float t = std::clamp((x - e0) / (std::max)(1e-5f, e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

QVector3D lerp_v3(const QVector3D& a, const QVector3D& b, float t) {
    return a + (b - a) * t;
}

QVector3D color_to_vec3(const QColor& c) {
    return QVector3D(
        static_cast<float>(c.redF()),
        static_cast<float>(c.greenF()),
        static_cast<float>(c.blueF()));
}

float ray_segment_distance(const QVector3D& ro, const QVector3D& rd,
                           const QVector3D& a, const QVector3D& b) {
    const QVector3D u = rd;
    const QVector3D v = b - a;
    const QVector3D w = ro - a;

    const float a_dot = QVector3D::dotProduct(u, u);
    const float b_dot = QVector3D::dotProduct(u, v);
    const float c_dot = QVector3D::dotProduct(v, v);
    const float d_dot = QVector3D::dotProduct(u, w);
    const float e_dot = QVector3D::dotProduct(v, w);
    const float denom = a_dot * c_dot - b_dot * b_dot;

    float s_n = 0.0f, s_d = denom;
    float t_n = 0.0f, t_d = denom;

    if (denom < 1e-6f) {
        s_n = 0.0f; s_d = 1.0f;
        t_n = e_dot; t_d = c_dot;
    }
    else {
        s_n = b_dot * e_dot - c_dot * d_dot;
        t_n = a_dot * e_dot - b_dot * d_dot;
        if (s_n < 0.0f) { s_n = 0.0f; t_n = e_dot; t_d = c_dot; }
    }

    if (t_n < 0.0f) {
        t_n = 0.0f;
        s_n = (-d_dot < 0.0f) ? 0.0f : -d_dot;
        s_d = a_dot;
    }
    else if (t_n > t_d) {
        t_n = t_d;
        s_n = ((-d_dot + b_dot) < 0.0f) ? 0.0f : (-d_dot + b_dot);
        s_d = a_dot;
    }

    const float sc = (std::abs(s_n) < 1e-6f) ? 0.0f : (s_n / (std::max)(1e-6f, s_d));
    const float tc = (std::abs(t_n) < 1e-6f) ? 0.0f : std::clamp(t_n / (std::max)(1e-6f, t_d), 0.0f, 1.0f);
    const QVector3D diff = w + (u * sc) - (v * tc);
    return diff.length();
}

void rigid_matrix_to_dual_quat(const QMatrix4x4& m, QVector4D& out_r, QVector4D& out_d) {
    const float m00 = m(0, 0), m01 = m(0, 1), m02 = m(0, 2);
    const float m10 = m(1, 0), m11 = m(1, 1), m12 = m(1, 2);
    const float m20 = m(2, 0), m21 = m(2, 1), m22 = m(2, 2);
    const float trace = m00 + m11 + m22;

    float qx = 0.0f, qy = 0.0f, qz = 0.0f, qw = 1.0f;
    if (trace > 0.0f) {
        const float s = 2.0f * std::sqrt(trace + 1.0f);
        qw = 0.25f * s;
        qx = (m21 - m12) / s;
        qy = (m02 - m20) / s;
        qz = (m10 - m01) / s;
    }
    else if (m00 > m11 && m00 > m22) {
        const float s = 2.0f * std::sqrt(1.0f + m00 - m11 - m22);
        qw = (m21 - m12) / s;
        qx = 0.25f * s;
        qy = (m01 + m10) / s;
        qz = (m02 + m20) / s;
    }
    else if (m11 > m22) {
        const float s = 2.0f * std::sqrt(1.0f + m11 - m00 - m22);
        qw = (m02 - m20) / s;
        qx = (m01 + m10) / s;
        qy = 0.25f * s;
        qz = (m12 + m21) / s;
    }
    else {
        const float s = 2.0f * std::sqrt(1.0f + m22 - m00 - m11);
        qw = (m10 - m01) / s;
        qx = (m02 + m20) / s;
        qy = (m12 + m21) / s;
        qz = 0.25f * s;
    }

    const float qlen = std::sqrt(qx * qx + qy * qy + qz * qz + qw * qw);
    if (qlen > 1e-6f) {
        const float inv = (qw < 0.0f ? -1.0f : 1.0f) / qlen;
        qx *= inv; qy *= inv; qz *= inv; qw *= inv;
    }
    else {
        qx = 0.0f; qy = 0.0f; qz = 0.0f; qw = 1.0f;
    }

    out_r = QVector4D(qx, qy, qz, qw);

    // Dual part: q_d = 0.5 * (tx, ty, tz, 0) * q_r
    const float tx = m(0, 3);
    const float ty = m(1, 3);
    const float tz = m(2, 3);
    out_d = QVector4D(
        0.5f * ( tx * qw + ty * qz - tz * qy),
        0.5f * (-tx * qz + ty * qw + tz * qx),
        0.5f * ( tx * qy - ty * qx + tz * qw),
        0.5f * (-tx * qx - ty * qy - tz * qz));
}

// ============================================================================
// GLSL 3.30 Core Shaders — 150K-Tri 20-Bone Dual-Quaternion Skinned 2B
// ============================================================================
constexpr const char* kCharVertSrc = R"(#version 330 core
layout(location = 0) in vec3  aPos;
layout(location = 1) in vec3  aNrm;
layout(location = 2) in vec4  aTan;
layout(location = 3) in vec2  aUv;
layout(location = 4) in uvec4 aBoneIdx;
layout(location = 5) in vec4  aBoneW;

uniform vec4 uBoneDqR[20];
uniform vec4 uBoneDqD[20];
uniform mat4 uModel;
uniform mat3 uNormalMat;
uniform mat4 uViewProj;

out vec3  vWorldPos;
out vec3  vWorldNrm;
out vec3  vWorldTan;
out float vTanW;
out vec2  vUv;

vec3 qRotate(vec4 q, vec3 v) {
    vec3 t = 2.0 * cross(q.xyz, v);
    return v + q.w * t + cross(q.xyz, t);
}

void main() {
    float wSum = aBoneW.x + aBoneW.y + aBoneW.z + aBoneW.w;
    vec4 w = (wSum > 0.0001) ? (aBoneW / wSum) : vec4(1.0, 0.0, 0.0, 0.0);

    uvec4 idx = min(aBoneIdx, uvec4(19u));
    vec4 r0 = uBoneDqR[int(idx.x)]; vec4 d0 = uBoneDqD[int(idx.x)];
    vec4 r1 = uBoneDqR[int(idx.y)]; vec4 d1 = uBoneDqD[int(idx.y)];
    vec4 r2 = uBoneDqR[int(idx.z)]; vec4 d2 = uBoneDqD[int(idx.z)];
    vec4 r3 = uBoneDqR[int(idx.w)]; vec4 d3 = uBoneDqD[int(idx.w)];

    // Shortest-path hemisphere sign alignment against dominant bone r0 (Kavan et al. DQS)
    float s1 = (dot(r0, r1) < 0.0) ? -1.0 : 1.0;
    float s2 = (dot(r0, r2) < 0.0) ? -1.0 : 1.0;
    float s3 = (dot(r0, r3) < 0.0) ? -1.0 : 1.0;

    vec4 bR = r0 * w.x + r1 * (w.y * s1) + r2 * (w.z * s2) + r3 * (w.w * s3);
    vec4 bD = d0 * w.x + d1 * (w.y * s1) + d2 * (w.z * s2) + d3 * (w.w * s3);

    float lenR = length(bR);
    if (lenR > 1e-6) {
        float invLen = 1.0 / lenR;
        bR *= invLen;
        bD *= invLen;
        bD -= bR * dot(bR, bD);
    } else {
        bR = vec4(0.0, 0.0, 0.0, 1.0);
        bD = vec4(0.0);
    }

    vec3 trans    = 2.0 * (bR.w * bD.xyz - bD.w * bR.xyz + cross(bR.xyz, bD.xyz));
    vec3 localPos = qRotate(bR, aPos) + trans;
    vec3 localNrm = qRotate(bR, aNrm);
    vec3 localTan = qRotate(bR, aTan.xyz);

    vec4 worldPos = uModel * vec4(localPos, 1.0);
    vWorldPos = worldPos.xyz;

    vec3 worldNrm = uNormalMat * localNrm;
    vec3 worldTan = mat3(uModel) * localTan;
    vWorldNrm = (dot(worldNrm, worldNrm) > 1e-8) ? normalize(worldNrm) : vec3(0.0, 1.0, 0.0);
    vWorldTan = (dot(worldTan, worldTan) > 1e-8) ? normalize(worldTan) : vec3(1.0, 0.0, 0.0);
    vTanW     = (aTan.w < 0.0) ? -1.0 : 1.0;
    vUv       = aUv;

    gl_Position = uViewProj * worldPos;
}
)";

constexpr const char* kCharFragSrc = R"(#version 330 core
in vec3  vWorldPos;
in vec3  vWorldNrm;
in vec3  vWorldTan;
in float vTanW;
in vec2  vUv;

uniform sampler2D uAlbedoTex;
uniform sampler2D uNormalTex;
uniform sampler2D uOrmTex;

uniform vec3  uCamPos;
uniform vec3  uBgColor;
uniform vec3  uAccentColor;
uniform float uIsLight;
uniform float uHoverGlow;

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

void main() {
    vec3 albedoSrgb = texture(uAlbedoTex, vUv).rgb;
    vec3 albedo = srgbToLinear(albedoSrgb);

    vec3 orm = texture(uOrmTex, vUv).rgb;
    float ao = mix(0.60, 1.0, orm.r);
    float roughness = clamp(orm.g, 0.25, 0.95);
    float metallic  = clamp(orm.b, 0.0, 1.0) * 0.50;

    vec3 geomN = normalize(vWorldNrm);
    if (!gl_FrontFacing) geomN = -geomN;
    vec3 orthoT = vWorldTan - geomN * dot(geomN, vWorldTan);
    vec3 N = geomN;
    if (dot(orthoT, orthoT) > 1e-8) {
        vec3 T = normalize(orthoT);
        vec3 B = cross(geomN, T) * vTanW;
        vec3 mapN = texture(uNormalTex, vUv).xyz * 2.0 - 1.0;
        mapN.xy *= 0.85;
        N = normalize(mat3(T, B, geomN) * normalize(mapN));
    }

    vec3 V = normalize(uCamPos - vWorldPos);
    float NdotV = max(dot(N, V), 0.0);

    vec3 F0 = mix(vec3(0.04), albedo, metallic);
    vec3 accentLin = srgbToLinear(uAccentColor);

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

    float hemi = N.y * 0.5 + 0.5;
    vec3 skyAmb    = mix(vec3(0.36, 0.38, 0.41), vec3(0.62, 0.64, 0.66), uIsLight);
    vec3 meadowAmb = mix(vec3(0.13, 0.15, 0.12), vec3(0.28, 0.31, 0.24), uIsLight);
    vec3 ambient   = mix(meadowAmb, skyAmb, hemi) * albedo * ao * 1.05;

    float oneMinusNV = max(1.0 - NdotV, 0.0001);
    float grazing = pow(oneMinusNV, 3.0);
    vec3 velvetSheen = vec3(0.14, 0.15, 0.17) * grazing * (1.0 - metallic) * smoothstep(0.45, 0.75, roughness) * ao * 0.48;

    float fresnel = pow(oneMinusNV, 3.2);
    vec3 rimGlow = vec3(0.80, 0.84, 0.88) * fresnel * mix(0.36, 0.12, uIsLight);

    vec3 hoverTint = mix(accentLin, vec3(0.88, 0.92, 0.96), 0.35)
                   * pow(oneMinusNV, 2.4) * uHoverGlow * 0.34;

    vec3 color = ambient + Lo + velvetSheen + rimGlow + hoverTint;
    color = linearToSrgb(acesToneMap(color));

    // Subtle distant horizon fog harmonization (keeps foreground 100% razor-crisp)
    float distCam = length(uCamPos - vWorldPos);
    float fog = smoothstep(10.5, 24.0, distCam) * 0.68;
    color = mix(color, uBgColor, fog);

    FragColor = vec4(color, 1.0);
}
)";

// ============================================================================
// GLSL 3.30 Core Shaders — Vast Undulating NieR: Automata City Ruins Ground
// ============================================================================
constexpr const char* kGroundVertSrc = R"(#version 330 core
layout(location = 0) in vec2 aXZ;

uniform float uTime;
uniform mat4  uViewProj;

out vec3 vWorldPos;
out vec3 vWorldNrm;

float groundHeight(vec2 p, float t) {
    float r = sqrt(dot(p, p) + 0.0001);
    return 0.18 * sin(p.x * 0.36 + t * 0.18) * cos(p.y * 0.32 - t * 0.12)
         + 0.13 * cos((p.x - p.y) * 0.24 + t * 0.14)
         + 0.05 * sin(r * 0.72 - t * 0.32);
}

void main() {
    float h = groundHeight(aXZ, uTime);
    const float eps = 0.14;
    float hx0 = groundHeight(aXZ - vec2(eps, 0.0), uTime);
    float hx1 = groundHeight(aXZ + vec2(eps, 0.0), uTime);
    float hz0 = groundHeight(aXZ - vec2(0.0, eps), uTime);
    float hz1 = groundHeight(aXZ + vec2(0.0, eps), uTime);

    vec3 n = normalize(vec3(hx0 - hx1, 2.0 * eps, hz0 - hz1));
    vWorldPos = vec3(aXZ.x, h, aXZ.y);
    vWorldNrm = n;

    gl_Position = uViewProj * vec4(vWorldPos, 1.0);
}
)";

constexpr const char* kGroundFragSrc = R"(#version 330 core
in vec3 vWorldPos;
in vec3 vWorldNrm;

uniform sampler2D uGroundTex;
uniform float uTime;
uniform vec3  uCamPos;
uniform vec3  uBgColor;
uniform vec3  uAccentColor;
uniform float uIsLight;
uniform vec3  uCharPos;
uniform float uCharHeightAboveGround;
uniform vec3  uCursorPos;
uniform float uCursorActive;
uniform float uDragHover;
uniform vec4  uRings[4];

out vec4 FragColor;

void main() {
    vec3 N = normalize(vWorldNrm);
    float distCam = length(uCamPos - vWorldPos);
    float radial  = length(vWorldPos.xz);

    vec2 uvMain   = vWorldPos.xz * 0.34;
    vec2 uvMacro  = vWorldPos.xz * 0.11 + vec2(0.37, 0.71);
    vec3 texNear  = texture(uGroundTex, uvMain).rgb;
    vec3 texMacro = texture(uGroundTex, uvMacro).rgb;
    vec3 baseCol  = mix(texNear, texMacro, 0.32);

    float windCloud = 0.5 + 0.5 * sin(vWorldPos.x * 0.38 - vWorldPos.z * 0.24 + uTime * 0.55);
    vec3 sunTint = mix(vec3(0.84, 0.87, 0.78), vec3(1.12, 1.14, 1.06), uIsLight);
    vec3 shadeTint = mix(vec3(0.56, 0.60, 0.55), vec3(0.82, 0.84, 0.78), uIsLight);
    baseCol *= mix(shadeTint, sunTint, 0.42 + 0.32 * windCloud);

    vec3 L_key  = normalize(vec3( 0.48, 0.80,  0.56));
    vec3 L_fill = normalize(vec3(-0.70, 0.48, -0.42));
    float diffK = max(dot(N, L_key), 0.0);
    float diffF = max(dot(N, L_fill), 0.0);
    vec3 terrain = baseCol * (0.48 + 0.56 * diffK + 0.16 * diffF);

    if (uCursorActive > 0.01) {
        float cd = length(vWorldPos.xz - uCursorPos.xz);
        float cDiff = (cd - 0.12) * 26.0;
        float ring = exp(-(cDiff * cDiff));
        float dotC = exp(-cd * cd * 220.0);
        vec3 markDark  = mix(vec3(0.88, 0.90, 0.82), uAccentColor, 0.30);
        vec3 markLight = mix(vec3(0.32, 0.36, 0.34), uAccentColor, 0.45);
        vec3 markCol   = mix(markDark, markLight, uIsLight);
        terrain = mix(terrain, markCol, clamp((ring * 0.30 + dotC * 0.22) * uCursorActive, 0.0, 0.48));
    }

    for (int i = 0; i < 4; ++i) {
        vec4 rInfo = uRings[i];
        if (rInfo.z < 1.0 && rInfo.w > 0.001) {
            float d = length(vWorldPos.xz - rInfo.xy);
            float rad = 0.10 + rInfo.z * (0.65 + 0.70 * rInfo.w);
            float thickness = mix(0.05, 0.16, rInfo.z);
            float rDiff = (d - rad) / thickness;
            float wave = exp(-(rDiff * rDiff));
            float fade = (1.0 - rInfo.z) * (1.0 - rInfo.z) * rInfo.w;
            vec3 dustCol = mix(vec3(0.78, 0.77, 0.70), vec3(0.46, 0.47, 0.42), uIsLight);
            terrain = mix(terrain, dustCol, clamp(wave * fade * 0.68, 0.0, 0.75));
        }
    }

    float hAbove = max(uCharHeightAboveGround, 0.0);
    float shadowDist = length(vWorldPos.xz - uCharPos.xz);
    float shadowRadius = 0.18 + hAbove * 0.18;
    float coreShadow = exp(-(shadowDist * shadowDist) / (shadowRadius * shadowRadius * 0.42));
    float softShadow = exp(-(shadowDist * shadowDist) / (shadowRadius * shadowRadius * 1.55));
    float altAtten = exp(-hAbove * 0.58);
    float shadowStrength = (coreShadow * 0.56 + softShadow * 0.28) * altAtten * mix(0.85, 0.52, uIsLight);
    terrain *= (1.0 - clamp(shadowStrength, 0.0, 0.80));

    if (uDragHover > 0.01) {
        terrain = mix(terrain, uAccentColor, uDragHover * 0.14);
    }

    float fogDist = smoothstep(8.5, 22.5, distCam);
    float fogRad  = smoothstep(11.0, 23.0, radial);
    float fog = clamp(max(fogDist, fogRad), 0.0, 1.0);
    FragColor = vec4(mix(terrain, uBgColor, fog), 1.0);
}
)";

// ============================================================================
// GLSL 3.30 Core Shaders — Crossed Botanical NieR Grass Clumps
// ============================================================================
constexpr const char* kGrassVertSrc = R"(#version 330 core
layout(location = 0) in vec2 aBaseXZ;
layout(location = 1) in vec3 aLocalPos;
layout(location = 2) in vec2 aAtlasUv;
layout(location = 3) in vec3 aMeta;

uniform float uTime;
uniform mat4  uViewProj;
uniform vec3  uCharPos;
uniform float uCharHeightAboveGround;
uniform vec3  uCursorPos;
uniform float uCursorActive;
uniform vec2  uShockPos;
uniform float uShockAge;
uniform float uShockStrength;

out vec2  vUv;
out float vFrac;
out float vSeed;
out vec3  vWorldPos;

float groundHeight(vec2 p, float t) {
    float r = sqrt(dot(p, p) + 0.0001);
    return 0.18 * sin(p.x * 0.36 + t * 0.18) * cos(p.y * 0.32 - t * 0.12)
         + 0.13 * cos((p.x - p.y) * 0.24 + t * 0.14)
         + 0.05 * sin(r * 0.72 - t * 0.32);
}

void main() {
    float gh   = groundHeight(aBaseXZ, uTime);
    float frac = aMeta.y;
    float bend = frac * frac;
    float yaw  = aMeta.x;
    float cy   = cos(yaw);
    float sy   = sin(yaw);

    vec3 local = vec3(
        aLocalPos.x * cy,
        aLocalPos.y,
        aLocalPos.x * sy
    );

    float wPhase = aBaseXZ.x * 0.65 - aBaseXZ.y * 0.48 + uTime * 1.45 + aMeta.z * 2.4;
    float gust   = sin(wPhase) * 0.085 + cos(wPhase * 0.52 + 1.1) * 0.045;
    vec2 windOff = vec2(gust, gust * 0.45) * bend;

    vec2 fromChar = aBaseXZ - uCharPos.xz;
    float dChar = length(fromChar);
    float groundContact = exp(-max(uCharHeightAboveGround, 0.0) * 3.0);
    float charPush = (1.0 - smoothstep(0.06, 0.36, dChar)) * groundContact;
    vec2 pushDir = (dChar > 0.001) ? (fromChar / dChar) : vec2(1.0, 0.0);
    vec2 interactOff = pushDir * (charPush * 0.15 * bend);
    float pushDown = charPush * 0.055 * bend;

    if (uShockAge < 1.0 && uShockStrength > 0.01) {
        vec2 fromS = aBaseXZ - uShockPos;
        float dS = length(fromS);
        float front = 0.12 + uShockAge * 2.35;
        float band = exp(-pow((dS - front) / 0.42, 2.0));
        float blast = (band + (1.0 - smoothstep(0.0, 0.75, dS)) * (1.0 - uShockAge)) * (1.0 - uShockAge) * uShockStrength;
        vec2 sDir = (dS > 0.001) ? (fromS / dS) : vec2(0.0, 1.0);
        interactOff += sDir * (blast * 0.30 * bend);
        pushDown += blast * 0.13 * bend;
    }

    if (uCursorActive > 0.01) {
        vec2 fromCur = aBaseXZ - uCursorPos.xz;
        float dCur = length(fromCur);
        float curPush = (1.0 - smoothstep(0.04, 0.28, dCur)) * uCursorActive;
        vec2 cDir = (dCur > 0.001) ? (fromCur / dCur) : vec2(0.0, 1.0);
        interactOff += cDir * (curPush * 0.06 * bend);
    }

    vec3 wp = vec3(
        aBaseXZ.x + local.x + windOff.x + interactOff.x,
        gh - 0.02 + max(0.0, local.y - pushDown),
        aBaseXZ.y + local.z + windOff.y + interactOff.y
    );

    vUv       = aAtlasUv;
    vFrac     = frac;
    vSeed     = aMeta.z;
    vWorldPos = wp;
    gl_Position = uViewProj * vec4(wp, 1.0);
}
)";

constexpr const char* kGrassFragSrc = R"(#version 330 core
in vec2  vUv;
in float vFrac;
in float vSeed;
in vec3  vWorldPos;

uniform sampler2D uGrassAtlas;
uniform float uTime;
uniform vec3  uCamPos;
uniform vec3  uBgColor;
uniform float uIsLight;
uniform vec3  uCharPos;
uniform float uCharHeightAboveGround;

out vec4 FragColor;

void main() {
    vec4 tex = texture(uGrassAtlas, vUv);
    if (tex.a < 0.34) discard;

    float distCam = length(uCamPos - vWorldPos);
    float radial  = length(vWorldPos.xz);

    float rootAO = mix(0.52, 1.04, smoothstep(0.0, 0.74, vFrac));
    float windSheen = 0.5 + 0.5 * sin(vWorldPos.x * 0.45 - vWorldPos.z * 0.30 + uTime * 0.9);
    vec3 tint = mix(vec3(0.80, 0.85, 0.76), vec3(1.00, 1.02, 0.92), vSeed);

    float reedMask = step(0.25, vUv.x) * step(vUv.x, 0.50);
    vec3 graded = tex.rgb * mix(vec3(1.0), vec3(0.72, 0.78, 0.66), reedMask);

    vec3 col = graded * tint * rootAO * mix(0.72, 1.06, uIsLight);

    float tearMask = step(0.75, vUv.x);
    col += graded * (0.12 * vFrac * windSheen + 0.16 * tearMask * vFrac);

    float hAbove = max(uCharHeightAboveGround, 0.0);
    float sd = length(vWorldPos.xz - uCharPos.xz);
    float sr = 0.18 + hAbove * 0.18;
    float sh = exp(-(sd * sd) / (sr * sr * 0.85)) * exp(-hAbove * 0.58) * 0.56;
    col *= (1.0 - sh);

    float fogDist = smoothstep(8.2, 20.5, distCam);
    float fogRad  = smoothstep(10.5, 20.5, radial);
    float fog = clamp(max(fogDist, fogRad), 0.0, 1.0);
    FragColor = vec4(mix(col, uBgColor, fog), 1.0);
}
)";

} // namespace

QString welcome_3d_widget::resolve_3d_asset_dir() {
    const QString app_dir = QCoreApplication::applicationDirPath();
    const QStringList candidates = {
        QDir(app_dir).filePath("assets/3d"),
        QDir(app_dir).filePath("../../assets/3d"),
        QDir(app_dir).filePath("../assets/3d"),
        QDir::current().filePath("assets/3d")
    };
    for (const QString& dir : candidates) {
        if (QFileInfo::exists(QDir(dir).filePath("2b_hq.axmesh"))) {
            return QDir(dir).canonicalPath();
        }
    }
    return QDir(app_dir).filePath("assets/3d");
}

welcome_3d_widget::welcome_3d_widget(QWidget* parent) : QOpenGLWidget(parent) {
    QSurfaceFormat fmt;
    fmt.setVersion(3, 3);
    fmt.setProfile(QSurfaceFormat::CoreProfile);
    fmt.setDepthBufferSize(24);
    fmt.setSamples(4);
    fmt.setSwapBehavior(QSurfaceFormat::DoubleBuffer);
    setFormat(fmt);

    setMouseTracking(true);
    setAcceptDrops(false);

    for (int i = 0; i < kBoneCount; ++i) {
        m_bone_matrices[i].setToIdentity();
        m_bone_dq_real[i] = QVector4D(0.0f, 0.0f, 0.0f, 1.0f);
        m_bone_dq_dual[i] = QVector4D(0.0f, 0.0f, 0.0f, 0.0f);
    }

    // Natural relaxed 20-bone neutral stance on frame 0
    m_cur_pose.rot[BonePelvis]     = QVector3D( 0.00f,  0.04f,  0.02f);
    m_cur_pose.rot[BoneSpineLower] = QVector3D( 0.02f, -0.04f, -0.02f);
    m_cur_pose.rot[BoneChest]      = QVector3D( 0.02f, -0.03f,  0.00f);
    m_cur_pose.rot[BoneNeck]       = QVector3D(-0.02f, -0.05f,  0.02f);
    m_cur_pose.rot[BoneHead]       = QVector3D(-0.03f, -0.07f,  0.02f);
    m_cur_pose.rot[BoneLClavicle]  = QVector3D( 0.00f,  0.00f, -0.06f);
    m_cur_pose.rot[BoneLUpperArm]  = QVector3D( 0.04f,  0.00f, -1.16f);
    m_cur_pose.rot[BoneLForearm]   = QVector3D( 0.00f, -0.26f,  0.00f);
    m_cur_pose.rot[BoneLHand]      = QVector3D( 0.00f,  0.00f, -0.14f);
    m_cur_pose.rot[BoneRClavicle]  = QVector3D( 0.00f,  0.00f,  0.06f);
    m_cur_pose.rot[BoneRUpperArm]  = QVector3D( 0.04f,  0.00f,  1.16f);
    m_cur_pose.rot[BoneRForearm]   = QVector3D( 0.00f,  0.26f,  0.00f);
    m_cur_pose.rot[BoneRHand]      = QVector3D( 0.00f,  0.00f,  0.14f);
    m_cur_pose.rot[BoneLThigh]     = QVector3D(-0.04f,  0.00f,  0.03f);
    m_cur_pose.rot[BoneLShin]      = QVector3D( 0.06f,  0.00f,  0.00f);
    m_cur_pose.rot[BoneLFoot]      = QVector3D(-0.02f,  0.00f,  0.00f);
    m_cur_pose.rot[BoneRThigh]     = QVector3D( 0.02f,  0.00f, -0.03f);
    m_cur_pose.rot[BoneRShin]      = QVector3D( 0.04f,  0.00f,  0.00f);
    m_cur_pose.rot[BoneRFoot]      = QVector3D(-0.04f,  0.00f,  0.00f);
    update_skeleton_matrices();

    m_pos.setY(ground_height(m_pos.x(), m_pos.z(), m_time));
    m_cursor_ground_pos = m_pos;
    m_prev_cursor_ground_pos = m_pos;
    m_pod_pos = m_pos + QVector3D(0.36f, 0.58f, -0.24f);
    m_pod_scan_target = m_pos + QVector3D(0.25f, 0.05f, 0.70f);
    for (DashGhostRing& g : m_dash_ghosts) {
        g.age = g.max_age;
    }

    sync_theme_colors();
    connect(&theme_manager::instance(), &theme_manager::theme_changed, this, [this]() {
        sync_theme_colors();
        if (m_active && isVisible()) update();
    });

    m_elapsed.start();
    m_frame_timer = new QTimer(this);
    m_frame_timer->setTimerType(Qt::PreciseTimer);
    m_frame_timer->setInterval(16);
    connect(m_frame_timer, &QTimer::timeout, this, &welcome_3d_widget::tick);
    m_frame_timer->start();
}

welcome_3d_widget::~welcome_3d_widget() {
    if (m_frame_timer) m_frame_timer->stop();
    if (context()) {
        makeCurrent();
        cleanup_gl();
        doneCurrent();
    }
}

void welcome_3d_widget::set_active(bool active) {
    if (m_active == active) return;
    m_active = active;
    if (m_active) {
        m_elapsed.restart();
        if (m_frame_timer && !m_frame_timer->isActive()) m_frame_timer->start();
        update();
    }
    else {
        if (m_frame_timer && m_frame_timer->isActive()) m_frame_timer->stop();
        if (m_state == CharState::Grabbed) {
            m_state = CharState::Grounded;
            m_pos.setY(ground_height(m_pos.x(), m_pos.z(), m_time));
            m_vel = QVector3D(0.0f, 0.0f, 0.0f);
            m_body_pitch = 0.0f;
            m_body_roll = 0.0f;
            m_body_pitch_vel = 0.0f;
            m_body_roll_vel = 0.0f;
            m_struggle_level = 0.0f;
            m_struggle_offset = QVector3D(0.0f, 0.0f, 0.0f);
            m_hovering_char = false;
            m_hovering_pod = false;
            unsetCursor();
        }
    }
}

void welcome_3d_widget::set_drag_hover(bool hovering) {
    if (m_drag_hover == hovering) return;
    m_drag_hover = hovering;
    if (m_active && isVisible()) update();
}

QImage welcome_3d_widget::capture_frame() {
    if (!m_gl_ready || !isValid()) return QImage();
    return grabFramebuffer();
}

void welcome_3d_widget::set_preview_showcase_state(int mode) {
    if (!m_gl_ready) return;
    m_showcase_frozen = (mode != 0);
    m_props.clear_slash_trail();

    const float gh = ground_height(0.0f, 0.25f, m_time);
    m_cam_shake_amp = 0.0f;
    m_cam_jolt_y = 0.0f;
    m_body_pitch = 0.0f;
    m_body_roll = 0.0f;
    m_air_flip_active = false;
    m_air_flip_angle = 0.0f;
    m_attack_spin_yaw = 0.0f;
    m_squash = 1.0f;
    m_idle_still_time = 0.0f;
    m_idle_vigilant_t = 0.0f;
    m_rest_meditate_t = 0.0f;
    m_rest_sword_planted = false;
    m_rest_sword_target = false;
    m_rest_sword_swap_t = 0.0f;
    m_dash_flourish_mode = false;
    m_dash_crouch_timer = 0.0f;
    m_dash_arrival_flourish_timer = 0.0f;
    m_grab_evade_mode = false;
    m_grab_evade_elapsed = 0.0f;
    m_grab_evade_skid_spawned = false;
    m_grab_evade_poise_timer = 0.0f;
    m_perfect_evade_flash_timer = 0.0f;
    m_pod_evade_reticle_timer = 0.0f;
    m_evade_grab_pity = false;
    m_guaranteed_grab_window = 0.0f;
    m_pod_spin_timer = 0.0f;
    m_pod_reticle_timer = 0.0f;
    m_look_at_pod_timer = 0.0f;
    for (DashGhostRing& g : m_dash_ghosts) g.age = g.max_age;

    if (mode == 0) {
        // Restore normal live idle meadow camera & state
        m_cam_eye = QVector3D(0.0f, 2.25f, 5.85f);
        m_cam_target = QVector3D(0.0f, 0.20f, -0.45f);
        m_state = CharState::Grounded;
        m_pos = QVector3D(0.0f, gh, 0.25f);
        m_vel = QVector3D(0.0f, 0.0f, 0.0f);
        m_yaw = 0.14f;
        m_sword_in_hand = false;
        m_sword_target_hand = false;
        m_sword_swap_t = 0.0f;
        m_pod_alert = 0.0f;
        m_pod_scan_intensity = 0.0f;
        m_pod_pos = m_pos + QVector3D(0.36f, 0.58f, -0.22f);
        update_camera_matrices();
        for (int i = 0; i < 20; ++i) update_pose(0.04f);
        update_skeleton_matrices();
        update();
        return;
    }

    // Closer studio inspection framing for live OpenGL showcase verification
    if (mode == 1) {
        // Grabbed Overhead Push/Pry + Crimson Alert Pod 042 scanning beam
        m_cam_eye = QVector3D(0.45f, 1.48f, 2.55f);
        m_cam_target = QVector3D(0.0f, 0.88f, 0.25f);
        m_state = CharState::Grabbed;
        m_pos = QVector3D(0.0f, gh + 0.52f, 0.25f);
        m_yaw = 0.16f;
        m_grab_time = 1.35f;
        m_struggle_level = 0.62f;
        m_sword_in_hand = false;
        m_sword_target_hand = false;
        m_sword_swap_t = 0.0f;
        m_pod_pos = m_pos + QVector3D(0.42f, 0.52f, 0.05f);
        m_pod_alert = 1.0f;
        m_pod_scan_intensity = 0.92f;
        m_pod_scan_target = m_pos + QVector3D(0.0f, 0.82f, 0.05f);
        m_pod_yaw = std::atan2(m_pod_scan_target.x() - m_pod_pos.x(), m_pod_scan_target.z() - m_pod_pos.z());
        m_pod_pitch = -0.35f;
        update_camera_matrices();
        for (int i = 0; i < 45; ++i) { m_time += 0.016f; update_pose(0.025f); }
        update_skeleton_matrices();
        m_props.emit_yorha_shards(m_pos + QVector3D(0.0f, 0.65f, 0.0f), 0.18f, 12);
    }
    else if (mode == 2) {
        // Natural 20-Bone NieR Sprint Stride (3/4 side view showing arms, wrists, knees, ankles)
        m_cam_eye = QVector3D(1.35f, 0.92f, 2.25f);
        m_cam_target = QVector3D(0.0f, 0.36f, 0.25f);
        m_state = CharState::Grounded;
        m_pos = QVector3D(0.0f, gh, 0.25f);
        m_vel = QVector3D(1.95f, 0.0f, 0.25f);
        m_yaw = 1.18f;
        m_stride_phase = 1.48f;
        m_sword_in_hand = false;
        m_sword_target_hand = false;
        m_sword_swap_t = 0.0f;
        m_pod_pos = m_pos + QVector3D(-0.44f, 0.56f, -0.18f);
        m_pod_yaw = 1.18f;
        m_pod_pitch = 0.05f;
        m_pod_alert = 0.0f;
        m_pod_scan_intensity = 0.0f;
        update_camera_matrices();
        for (int i = 0; i < 45; ++i) {
            m_stride_phase = 1.48f;
            update_pose(0.025f);
        }
        update_skeleton_matrices();
    }
    else if (mode == 3) {
        // Aggressive Virtuous Contract Katana Slash + Glowing Crescent Ribbon + Sparks!
        m_cam_eye = QVector3D(0.65f, 1.05f, 2.38f);
        m_cam_target = QVector3D(0.0f, 0.38f, 0.25f);
        m_state = CharState::Attack;
        m_pos = QVector3D(0.0f, gh, 0.25f);
        m_yaw = 0.28f;
        m_combo_step = 0;
        m_combo_max_hits = 3;
        m_attack_duration = 0.44f;
        m_attack_target = m_pos + QVector3D(0.22f, 0.15f, 0.58f);
        m_sword_in_hand = true;
        m_sword_target_hand = true;
        m_sword_swap_t = 0.0f;
        m_sword_glow = 0.95f;
        m_pod_pos = m_pos + QVector3D(0.46f, 0.58f, -0.18f);
        m_pod_yaw = 0.10f;
        m_pod_pitch = 0.14f;
        m_pod_alert = 0.85f;
        m_pod_scan_intensity = 0.65f;
        m_pod_scan_target = m_attack_target;
        update_camera_matrices();

        // Sweep through active slash arc so the real Catmull-Rom glowing blade ribbon builds organically!
        m_attack_timer = 0.08f;
        for (int s = 0; s < 16; ++s) {
            m_attack_timer += 0.012f;
            m_time += 0.012f;
            update_pose(0.04f);
            update_skeleton_matrices();
            const QMatrix4x4 cm = build_character_model_matrix();
            const QMatrix4x4 km = compute_katana_world_matrix(cm, true);
            m_props.update_slash_trail(0.012f);
            m_props.push_slash_sample(
                km.map(welcome_3d_props::katana_blade_base_local()),
                km.map(welcome_3d_props::katana_blade_tip_local()),
                1.0f, 0.34f);
        }
        const QMatrix4x4 cm = build_character_model_matrix();
        const QMatrix4x4 km = compute_katana_world_matrix(cm, true);
        const QVector3D tip = km.map(welcome_3d_props::katana_blade_tip_local());
        m_props.emit_slash_sparks(tip, QVector3D(0.8f, 0.35f, 0.45f), 24);
        m_props.emit_yorha_shards(m_pos + QVector3D(0.0f, 0.36f, 0.0f), 0.24f, 16);
        m_props.tick_particles(0.025f, m_time);
    }
    else if (mode == 4) {
        // Flush any transient combat sparks/shards from previous showcase frames
        for (int k = 0; k < 28; ++k) {
            m_props.tick_particles(0.12f, m_time);
        }
        // Seated Meadow Rest / One-Knee Meditation Pose + Planted Virtuous Contract + Pod 042 Hologram
        m_cam_eye = QVector3D(0.92f, 0.84f, 1.98f);
        m_cam_target = QVector3D(0.04f, 0.25f, 0.25f);
        m_state = CharState::Grounded;
        m_pos = QVector3D(0.0f, gh, 0.25f);
        m_vel = QVector3D(0.0f, 0.0f, 0.0f);
        m_yaw = 0.24f;
        m_idle_still_time = 12.5f;
        m_idle_vigilant_t = 1.0f;
        m_rest_meditate_t = 1.0f;
        m_rest_sword_planted = true;
        m_rest_sword_target = true;
        m_rest_sword_swap_t = 0.0f;
        m_sword_in_hand = false;
        m_sword_target_hand = false;
        m_sword_swap_t = 0.0f;
        m_sword_glow = 0.14f;
        const float cy = std::cos(m_yaw);
        const float sy = std::sin(m_yaw);
        m_pod_pos = QVector3D(
            m_pos.x() + 0.38f * cy + 0.08f * sy,
            m_pos.y() + 0.37f,
            m_pos.z() - 0.38f * sy + 0.08f * cy);
        m_pod_vel = QVector3D(0.0f, 0.0f, 0.0f);
        m_pod_yaw = m_yaw - 0.55f;
        m_pod_pitch = 0.14f;
        m_pod_alert = 0.0f;
        m_pod_scan_intensity = 0.0f;
        update_camera_matrices();
        for (int i = 0; i < 65; ++i) {
            m_time += 0.016f;
            update_pose(0.03f);
        }
        update_skeleton_matrices();
        m_props.emit_meditation_motes(m_pod_pos + QVector3D(0.0f, -0.07f, 0.0f), 0.22f, 10);
        m_props.tick_particles(0.03f, m_time, QVector3D(0.55f, 0.03f, -0.22f), m_pos, 1.0f);
    }
    else if (mode == 5) {
        // Flush any transient particles from previous showcase frames
        for (int k = 0; k < 28; ++k) {
            m_props.tick_particles(0.12f, m_time);
        }
        // Signature NieR:Automata Mid-Perfect-Evade Showcase Frame!
        // Dynamic coiled vault pose + silver-white optical flash burst + 4 YoRHa ghost rings
        // + dissolving YoRHa shards + flashing Virtuous Contract + alert Pod 042 tactical reticle!
        m_cam_eye = QVector3D(0.42f, 1.06f, 2.68f);
        m_cam_target = QVector3D(-0.08f, 0.36f, 0.10f);
        const float gh_orig = ground_height(-0.62f, 0.34f, m_time);
        const float gh_pos  = ground_height( 0.36f, -0.04f, m_time);

        m_grab_evade_origin = QVector3D(-0.62f, gh_orig, 0.34f);
        m_grab_evade_target = QVector3D( 0.72f, ground_height(0.72f, -0.18f, m_time), -0.18f);
        m_pos = QVector3D(0.36f, gh_pos + 0.095f, -0.04f);
        m_vel = QVector3D(3.4f, 0.0f, -1.35f);

        m_state = CharState::Evade;
        m_grab_evade_mode = true;
        m_grab_evade_side = 1.0f;
        m_evade_duration = 0.38f;
        m_evade_timer = 0.19f;
        m_grab_evade_elapsed = 0.19f;
        m_evade_dir = QVector2D(0.93f, -0.37f).normalized();
        m_yaw = 0.42f;
        m_evade_target_yaw = 0.42f;
        m_body_pitch = 0.08f;
        m_body_roll = -0.10f;

        // Virtuous Contract flashing cleanly into hand via YoRHa holo-materialize (93% solid + glowing tip!)
        m_sword_in_hand = true;
        m_sword_target_hand = true;
        m_sword_swap_t = 0.93f;
        m_sword_glow = 0.98f;

        // Silver-white optical flash burst right at dodge origin where cursor clicked
        m_perfect_evade_flash_pos = m_grab_evade_origin + QVector3D(0.0f, 0.33f, 0.0f);
        m_perfect_evade_flash_timer = m_perfect_evade_flash_dur * 0.80f;

        // Alert Pod 042 snapping into crimson-amber lock & projecting tactical reticle at origin
        m_pod_pos = m_pos + QVector3D(0.36f, 0.48f, -0.18f);
        m_pod_vel = QVector3D(0.0f, 0.0f, 0.0f);
        m_pod_alert = 0.92f;
        m_pod_scan_intensity = 0.86f;
        m_pod_evade_reticle_pos = m_grab_evade_origin + QVector3D(0.0f, 0.22f, 0.0f);
        m_pod_evade_reticle_timer = m_pod_evade_reticle_dur * 0.75f;
        m_pod_scan_target = m_pod_evade_reticle_pos;
        const QVector3D to_orig = m_pod_scan_target - m_pod_pos;
        m_pod_yaw = std::atan2(to_orig.x(), to_orig.z());
        m_pod_pitch = std::clamp(std::atan2(-to_orig.y(), std::hypot(to_orig.x(), to_orig.z())), -0.55f, 0.60f);

        // 4 staggered translucent silver-white YoRHa motion ghost rings along escape path
        const float ring_t[4]   = { 0.04f, 0.32f, 0.60f, 0.86f };
        const float ring_age[4] = { 0.22f, 0.16f, 0.10f, 0.03f };
        for (int i = 0; i < 4; ++i) {
            const QVector3D rp = lerp_v3(m_grab_evade_origin, m_pos, ring_t[i]);
            spawn_dash_ghost(rp, m_evade_dir);
            const int slot = (m_next_dash_ghost + kMaxDashGhosts - 1) % kMaxDashGhosts;
            m_dash_ghosts[static_cast<size_t>(slot)].age = ring_age[i];
            m_dash_ghosts[static_cast<size_t>(slot)].base_radius = 0.24f;
        }
        spawn_ring(m_grab_evade_origin.x(), m_grab_evade_origin.z(), 0.68f);

        update_camera_matrices();
        for (int i = 0; i < 42; ++i) {
            m_time += 0.016f;
            update_pose(0.03f);
        }
        update_skeleton_matrices();

        // Dissolving YoRHa data shards trailing along escape path + meadow takeoff dust puffs
        m_props.emit_yorha_shards(m_grab_evade_origin + QVector3D(0.0f, 0.34f, 0.0f), 0.25f, 14);
        m_props.emit_yorha_shards(lerp_v3(m_grab_evade_origin, m_pos, 0.52f) + QVector3D(0.0f, 0.34f, 0.0f), 0.22f, 12);
        m_props.emit_dust_puffs(m_grab_evade_origin, 0.52f, 7);
        m_props.tick_particles(0.03f, m_time);
    }

    update();
}

void welcome_3d_widget::sync_theme_colors() {
    const StudioTheme& t = theme_manager::instance().current();
    m_bg_color = t.canvas_bg;
    m_accent_color = t.accent_redraw;
    m_is_light_theme = t.is_light;
}

float welcome_3d_widget::ground_height(float x, float z, float t) {
    const float r = std::sqrt(x * x + z * z + 0.0001f);
    return 0.18f * std::sin(x * 0.36f + t * 0.18f) * std::cos(z * 0.32f - t * 0.12f)
         + 0.13f * std::cos((x - z) * 0.24f + t * 0.14f)
         + 0.05f * std::sin(r * 0.72f - t * 0.32f);
}

QMatrix4x4 welcome_3d_widget::make_bone_local(const QVector3D& pivot, const QVector3D& euler_rad,
                                              const QVector3D& offset) {
    QMatrix4x4 m;
    m.translate(pivot + offset);
    if (std::abs(euler_rad.y()) > 1e-6f) m.rotate(euler_rad.y() * kRadToDeg, 0.0f, 1.0f, 0.0f);
    if (std::abs(euler_rad.x()) > 1e-6f) m.rotate(euler_rad.x() * kRadToDeg, 1.0f, 0.0f, 0.0f);
    if (std::abs(euler_rad.z()) > 1e-6f) m.rotate(euler_rad.z() * kRadToDeg, 0.0f, 0.0f, 1.0f);
    m.translate(-pivot);
    return m;
}

void welcome_3d_widget::cleanup_gl() {
    if (!m_gl_funcs_ok) {
        m_char_prog.reset();
        m_ground_prog.reset();
        m_grass_prog.reset();
        m_gl_ready = false;
        return;
    }

    m_props.cleanup();

    auto del_tex = [this](GLuint& tex) {
        if (tex) { glDeleteTextures(1, &tex); tex = 0; }
    };
    del_tex(m_tex_albedo);
    del_tex(m_tex_normal);
    del_tex(m_tex_orm);
    del_tex(m_tex_ground);
    del_tex(m_tex_grass_atlas);

    if (m_char_vao.isCreated()) m_char_vao.destroy();
    if (m_char_vbo.isCreated()) m_char_vbo.destroy();
    if (m_char_ebo.isCreated()) m_char_ebo.destroy();
    m_char_index_count = 0;

    if (m_ground_vao.isCreated()) m_ground_vao.destroy();
    if (m_ground_vbo.isCreated()) m_ground_vbo.destroy();
    if (m_ground_ebo.isCreated()) m_ground_ebo.destroy();
    m_ground_index_count = 0;

    if (m_grass_vao.isCreated()) m_grass_vao.destroy();
    if (m_grass_vbo.isCreated()) m_grass_vbo.destroy();
    m_grass_vertex_count = 0;

    m_char_prog.reset();
    m_ground_prog.reset();
    m_grass_prog.reset();
    m_gl_ready = false;
}

void welcome_3d_widget::initializeGL() {
    m_gl_ready = false;
    m_gl_funcs_ok = initializeOpenGLFunctions();
    if (!m_gl_funcs_ok) {
        emit gl_failed();
        return;
    }

    if (context()) {
        connect(context(), &QOpenGLContext::aboutToBeDestroyed, this, [this]() {
            makeCurrent();
            cleanup_gl();
            doneCurrent();
        }, Qt::DirectConnection);
    }

    const QString asset_dir = resolve_3d_asset_dir();
    if (!build_shaders() || !load_character_mesh(asset_dir) || !build_ground_mesh() || !build_grass_mesh()) {
        cleanup_gl();
        emit gl_failed();
        return;
    }

    m_props.init(this, asset_dir);

    const QDir ad(asset_dir);
    m_tex_albedo      = load_texture_2d(ad.filePath("2b_albedo.png"),       false, true);
    m_tex_normal      = load_texture_2d(ad.filePath("2b_normal.png"),       false, true);
    m_tex_orm         = load_texture_2d(ad.filePath("2b_orm.png"),          false, true);
    m_tex_ground      = load_texture_2d(ad.filePath("nier_ground_tex.png"), false, true);
    m_tex_grass_atlas = load_texture_2d(ad.filePath("nier_grass_atlas.png"), true, true);

    if (!m_tex_albedo || !m_tex_normal || !m_tex_orm || !m_tex_ground || !m_tex_grass_atlas) {
        cleanup_gl();
        emit gl_failed();
        return;
    }

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDisable(GL_CULL_FACE);
    glEnable(GL_MULTISAMPLE);

    m_gl_ready = true;
    update_camera_matrices();
    update_skeleton_matrices();
    update();
}

bool welcome_3d_widget::build_shaders() {
    m_char_prog = std::make_unique<QOpenGLShaderProgram>();
    if (!m_char_prog->addShaderFromSourceCode(QOpenGLShader::Vertex, kCharVertSrc)) return false;
    if (!m_char_prog->addShaderFromSourceCode(QOpenGLShader::Fragment, kCharFragSrc)) return false;
    if (!m_char_prog->link()) return false;

    m_ground_prog = std::make_unique<QOpenGLShaderProgram>();
    if (!m_ground_prog->addShaderFromSourceCode(QOpenGLShader::Vertex, kGroundVertSrc)) return false;
    if (!m_ground_prog->addShaderFromSourceCode(QOpenGLShader::Fragment, kGroundFragSrc)) return false;
    if (!m_ground_prog->link()) return false;

    m_grass_prog = std::make_unique<QOpenGLShaderProgram>();
    if (!m_grass_prog->addShaderFromSourceCode(QOpenGLShader::Vertex, kGrassVertSrc)) return false;
    if (!m_grass_prog->addShaderFromSourceCode(QOpenGLShader::Fragment, kGrassFragSrc)) return false;
    if (!m_grass_prog->link()) return false;

    return true;
}

bool welcome_3d_widget::load_character_mesh(const QString& asset_dir) {
    QFile file(QDir(asset_dir).filePath("2b_hq.axmesh"));
    if (!file.open(QIODevice::ReadOnly)) return false;
    const QByteArray raw = file.readAll();
    if (raw.size() < static_cast<qsizetype>(sizeof(Axm2Header))) return false;

    Axm2Header hdr{};
    std::memcpy(&hdr, raw.constData(), sizeof(Axm2Header));
    if (std::memcmp(hdr.magic, "AXM2", 4) != 0 || hdr.bone_count != kBoneCount) {
        return false;
    }

    const size_t vert_bytes = static_cast<size_t>(hdr.vert_count) * sizeof(Axm2Vertex);
    const size_t idx_bytes  = static_cast<size_t>(hdr.index_count) * sizeof(uint32_t);
    const size_t total_expected = sizeof(Axm2Header) + vert_bytes + idx_bytes;
    if (static_cast<size_t>(raw.size()) < total_expected || hdr.vert_count == 0 || hdr.index_count == 0) {
        return false;
    }

    const char* verts_ptr = raw.constData() + sizeof(Axm2Header);
    const char* idx_ptr   = verts_ptr + vert_bytes;

    if (!m_char_vao.create()) return false;
    m_char_vao.bind();

    if (!m_char_vbo.create()) return false;
    m_char_vbo.bind();
    m_char_vbo.setUsagePattern(QOpenGLBuffer::StaticDraw);
    m_char_vbo.allocate(verts_ptr, static_cast<int>(vert_bytes));

    if (!m_char_ebo.create()) return false;
    m_char_ebo.bind();
    m_char_ebo.setUsagePattern(QOpenGLBuffer::StaticDraw);
    m_char_ebo.allocate(idx_ptr, static_cast<int>(idx_bytes));

    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Axm2Vertex),
                          reinterpret_cast<const void*>(offsetof(Axm2Vertex, pos)));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(Axm2Vertex),
                          reinterpret_cast<const void*>(offsetof(Axm2Vertex, nrm)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, sizeof(Axm2Vertex),
                          reinterpret_cast<const void*>(offsetof(Axm2Vertex, tan)));
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, sizeof(Axm2Vertex),
                          reinterpret_cast<const void*>(offsetof(Axm2Vertex, uv)));
    glEnableVertexAttribArray(4);
    glVertexAttribIPointer(4, 4, GL_UNSIGNED_BYTE, sizeof(Axm2Vertex),
                           reinterpret_cast<const void*>(offsetof(Axm2Vertex, bone_idx)));
    glEnableVertexAttribArray(5);
    glVertexAttribPointer(5, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(Axm2Vertex),
                          reinterpret_cast<const void*>(offsetof(Axm2Vertex, bone_w)));

    m_char_vao.release();
    m_char_vbo.release();
    m_char_ebo.release();

    m_char_index_count = static_cast<GLsizei>(hdr.index_count);
    return true;
}

bool welcome_3d_widget::build_ground_mesh() {
    constexpr int kCells = 140;
    constexpr int kVertsPerSide = kCells + 1;
    constexpr float kHalfSpan = 24.0f;

    auto warp = [](float u) -> float {
        return u * (0.45f + 0.55f * u * u) * kHalfSpan;
    };

    std::vector<float> xz;
    xz.reserve(static_cast<size_t>(kVertsPerSide * kVertsPerSide * 2));
    for (int iz = 0; iz < kVertsPerSide; ++iz) {
        const float uz = -1.0f + 2.0f * (static_cast<float>(iz) / kCells);
        const float z = warp(uz);
        for (int ix = 0; ix < kVertsPerSide; ++ix) {
            const float ux = -1.0f + 2.0f * (static_cast<float>(ix) / kCells);
            const float x = warp(ux);
            xz.push_back(x);
            xz.push_back(z);
        }
    }

    std::vector<uint32_t> indices;
    indices.reserve(static_cast<size_t>(kCells * kCells * 6));
    for (int iz = 0; iz < kCells; ++iz) {
        for (int ix = 0; ix < kCells; ++ix) {
            const uint32_t i0 = static_cast<uint32_t>(iz * kVertsPerSide + ix);
            const uint32_t i1 = i0 + 1;
            const uint32_t i2 = i0 + static_cast<uint32_t>(kVertsPerSide);
            const uint32_t i3 = i2 + 1;
            indices.push_back(i0); indices.push_back(i2); indices.push_back(i1);
            indices.push_back(i1); indices.push_back(i2); indices.push_back(i3);
        }
    }

    if (!m_ground_vao.create()) return false;
    m_ground_vao.bind();

    if (!m_ground_vbo.create()) return false;
    m_ground_vbo.bind();
    m_ground_vbo.setUsagePattern(QOpenGLBuffer::StaticDraw);
    m_ground_vbo.allocate(xz.data(), static_cast<int>(xz.size() * sizeof(float)));

    if (!m_ground_ebo.create()) return false;
    m_ground_ebo.bind();
    m_ground_ebo.setUsagePattern(QOpenGLBuffer::StaticDraw);
    m_ground_ebo.allocate(indices.data(), static_cast<int>(indices.size() * sizeof(uint32_t)));

    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);

    m_ground_vao.release();
    m_ground_vbo.release();
    m_ground_ebo.release();

    m_ground_index_count = static_cast<GLsizei>(indices.size());
    return true;
}

bool welcome_3d_widget::build_grass_mesh() {
    struct ClumpVert {
        float bx, bz;
        float lx, ly, lz;
        float u, v;
        float yaw, frac, seed;
    };

    constexpr int kClumpCount = 4600;
    std::vector<ClumpVert> verts;
    verts.reserve(static_cast<size_t>(kClumpCount * 12));

    uint32_t rng = 0x2B9E41D3u;
    auto randf = [&rng]() -> float {
        rng ^= rng << 13;
        rng ^= rng >> 17;
        rng ^= rng << 5;
        return static_cast<float>(rng & 0x00FFFFFFu) / 16777216.0f;
    };

    for (int i = 0; i < kClumpCount; ++i) {
        float bx = 0.0f;
        float bz = 0.0f;
        if (i < 2900) {
            bx = (randf() * 2.0f - 1.0f) * 8.6f;
            bz = -6.2f + randf() * 10.6f;
        }
        else {
            bx = (randf() * 2.0f - 1.0f) * 15.0f;
            bz = -14.2f + randf() * 18.4f;
        }

        const float patch = 0.5f + 0.5f * std::sin(bx * 0.85f + std::cos(bz * 0.72f) * 1.4f);
        if (patch < 0.20f && randf() < 0.62f) {
            bx += (randf() * 2.0f - 1.0f) * 0.9f;
            bz += (randf() * 2.0f - 1.0f) * 0.9f;
        }

        const float d_spawn = std::hypot(bx, bz - 0.25f);
        const float clear_scale = lerp_f(0.62f, 1.0f, smoothstep_f(0.18f, 0.95f, d_spawn));

        const float pick = randf();
        int slot = 0;
        float h = 0.14f;
        float hw = 0.10f;
        if (pick < 0.62f) {
            slot = 0;
            h  = (0.10f + randf() * 0.095f) * clear_scale;
            hw = h * (0.58f + randf() * 0.16f);
        }
        else if (pick < 0.85f) {
            slot = 2;
            h  = (0.085f + randf() * 0.070f) * clear_scale;
            hw = h * (0.68f + randf() * 0.16f);
        }
        else if (pick < 0.952f && d_spawn > 0.65f) {
            slot = 1;
            h  = 0.155f + randf() * 0.095f;
            hw = h * (0.38f + randf() * 0.10f);
        }
        else {
            slot = 3;
            h  = (0.125f + randf() * 0.075f) * clear_scale;
            hw = h * 0.50f;
        }

        const float pad = 0.003f;
        const float u0 = slot * 0.25f + pad;
        const float u1 = (slot + 1) * 0.25f - pad;
        const float base_yaw = randf() * kPi;
        const float seed = randf();

        const float yaws[2] = { base_yaw, base_yaw + 1.08f };
        for (int c = 0; c < 2; ++c) {
            const float yw = yaws[c];
            const float su0 = (c == 0) ? u0 : u1;
            const float su1 = (c == 0) ? u1 : u0;
            const ClumpVert bl{ bx, bz, -hw, 0.0f, 0.0f, su0, 0.995f, yw, 0.0f, seed };
            const ClumpVert br{ bx, bz,  hw, 0.0f, 0.0f, su1, 0.995f, yw, 0.0f, seed };
            const ClumpVert tl{ bx, bz, -hw, h,    0.0f, su0, 0.005f, yw, 1.0f, seed };
            const ClumpVert tr{ bx, bz,  hw, h,    0.0f, su1, 0.005f, yw, 1.0f, seed };

            verts.push_back(bl); verts.push_back(br); verts.push_back(tr);
            verts.push_back(bl); verts.push_back(tr); verts.push_back(tl);
        }
    }

    if (!m_grass_vao.create()) return false;
    m_grass_vao.bind();

    if (!m_grass_vbo.create()) return false;
    m_grass_vbo.bind();
    m_grass_vbo.setUsagePattern(QOpenGLBuffer::StaticDraw);
    m_grass_vbo.allocate(verts.data(), static_cast<int>(verts.size() * sizeof(ClumpVert)));

    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(ClumpVert),
                          reinterpret_cast<const void*>(offsetof(ClumpVert, bx)));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(ClumpVert),
                          reinterpret_cast<const void*>(offsetof(ClumpVert, lx)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(ClumpVert),
                          reinterpret_cast<const void*>(offsetof(ClumpVert, u)));
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 3, GL_FLOAT, GL_FALSE, sizeof(ClumpVert),
                          reinterpret_cast<const void*>(offsetof(ClumpVert, yaw)));

    m_grass_vao.release();
    m_grass_vbo.release();

    m_grass_vertex_count = static_cast<GLsizei>(verts.size());
    return true;
}

GLuint welcome_3d_widget::load_texture_2d(const QString& filepath, bool clamp_edge, bool mipmaps) {
    QImage img(filepath);
    if (img.isNull()) return 0;

    const QImage rgba = img.convertToFormat(QImage::Format_RGBA8888);

    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, rgba.width(), rgba.height(), 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, rgba.constBits());
    if (mipmaps) {
        glGenerateMipmap(GL_TEXTURE_2D);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    }
    else {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    const GLint wrap = clamp_edge ? GL_CLAMP_TO_EDGE : GL_REPEAT;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);
    glBindTexture(GL_TEXTURE_2D, 0);
    return tex;
}

void welcome_3d_widget::resizeGL(int w, int h) {
    Q_UNUSED(w);
    Q_UNUSED(h);
    update_camera_matrices();
}

void welcome_3d_widget::update_camera_matrices() {
    const float aspect = static_cast<float>((std::max)(1, width()))
                       / static_cast<float>((std::max)(1, height()));
    m_proj.setToIdentity();
    m_proj.perspective(38.0f, aspect, 0.1f, 65.0f);

    QVector3D shake_off(0.0f, m_cam_jolt_y, 0.0f);
    if (m_cam_shake_amp > 0.0005f) {
        shake_off.setX(std::sin(m_cam_shake_phase * 1.00f) * m_cam_shake_amp * 0.75f);
        shake_off.setY(shake_off.y() + std::cos(m_cam_shake_phase * 1.37f) * m_cam_shake_amp);
    }

    m_view.setToIdentity();
    m_view.lookAt(m_cam_eye + shake_off, m_cam_target + shake_off * 0.65f, QVector3D(0.0f, 1.0f, 0.0f));
    m_view_proj = m_proj * m_view;
}

float welcome_3d_widget::frustum_half_width_at_z(float z) const {
    const float aspect = static_cast<float>((std::max)(1, width()))
                       / static_cast<float>((std::max)(1, height()));
    const float dz = (std::max)(1.0f, m_cam_eye.z() - z);
    const float half_h = dz * std::tan(19.0f * kPi / 180.0f);
    return (std::max)(2.4f, half_h * aspect - 0.35f);
}

QMatrix4x4 welcome_3d_widget::build_character_model_matrix() const {
    QMatrix4x4 model;
    model.translate(m_pos);
    model.rotate((m_yaw + m_attack_spin_yaw) * kRadToDeg, 0.0f, 1.0f, 0.0f);
    model.scale(kCharScale);

    const float total_pitch = m_body_pitch + (m_air_flip_active ? m_air_flip_angle : 0.0f);
    if (std::abs(total_pitch) > 1e-4f || std::abs(m_body_roll) > 1e-4f) {
        model.translate(0.0f, 1.06f, 0.0f);
        model.rotate(total_pitch * kRadToDeg, 1.0f, 0.0f, 0.0f);
        model.rotate(m_body_roll * kRadToDeg, 0.0f, 0.0f, 1.0f);
        model.translate(0.0f, -1.06f, 0.0f);
    }

    if (std::abs(m_squash - 1.0f) > 1e-4f) {
        const float inv_xz = 1.0f / std::sqrt((std::max)(0.70f, m_squash));
        model.scale(inv_xz, m_squash, inv_xz);
    }
    return model;
}

QMatrix4x4 welcome_3d_widget::compute_katana_world_matrix(const QMatrix4x4& char_model, bool in_hand) const {
    if (in_hand) {
        QMatrix4x4 grip;
        grip.translate(kRightPalmGrip);
        // Align katana local +Y blade along right hand's +Z grip forward axis, cutting edge outward
        grip.rotate(90.0f, 1.0f, 0.0f, 0.0f);
        grip.rotate(-10.0f, 0.0f, 0.0f, 1.0f);
        return char_model * m_bone_matrices[BoneRHand] * grip;
    }

    if (m_rest_sword_planted) {
        // Planted vertically into the meadow grass beside her right hip/knee, hilt poised cleanly in her right hand
        const QVector3D palm_char = m_bone_matrices[BoneRHand].map(kRightPalmGrip);
        QMatrix4x4 planted;
        planted.translate(palm_char + QVector3D(-0.015f, 0.02f, 0.015f));
        planted.rotate(18.0f,  0.0f, 1.0f, 0.0f);
        planted.rotate(171.0f, 1.0f, 0.0f, 0.0f);
        planted.rotate(-7.0f,  0.0f, 0.0f, 1.0f);
        return char_model * planted;
    }

    // Floating diagonally behind 2B's upper back (verified 7.1cm clearance, zero hair/dress/skirt clipping!)
    const float bob   = 0.024f * std::sin(m_time * 2.15f);
    const float drift = 3.2f * std::sin(m_time * 1.35f);
    QMatrix4x4 back;
    back.translate(0.00f, 1.48f + bob, -0.22f);
    back.rotate(-8.0f + drift * 0.35f,  1.0f, 0.0f, 0.0f);
    back.rotate(-142.0f + drift * 0.25f, 0.0f, 0.0f, 1.0f);
    back.rotate(90.0f,                  0.0f, 1.0f, 0.0f);
    back.translate(0.00f, -0.45f, 0.00f);
    return char_model * m_bone_matrices[BoneChest] * back;
}

QMatrix4x4 welcome_3d_widget::compute_pod_world_matrix() const {
    float spin_yaw = 0.0f;
    float spin_pitch = 0.0f;
    float spin_roll = 0.0f;
    float spin_hop = 0.0f;
    if (m_pod_spin_timer > 0.0f) {
        const float p = 1.0f - std::clamp(m_pod_spin_timer / (std::max)(0.05f, m_pod_spin_duration), 0.0f, 1.0f);
        // Smooth ease-out-back 360 telemetry spin + charming playful tilt wobble + tiny vertical hop
        const float ease = 1.0f - std::pow(1.0f - p, 3.0f);
        const float wobble = std::sin(p * kPi);
        spin_yaw   = ease * 2.0f * kPi;
        spin_pitch = -0.24f * std::sin(p * 2.0f * kPi) * wobble;
        spin_roll  =  0.34f * std::sin(p * kPi * 1.5f) * wobble;
        spin_hop   =  0.068f * std::sin(p * kPi);
    }

    QMatrix4x4 m;
    m.translate(m_pod_pos + QVector3D(0.0f, spin_hop, 0.0f));
    m.rotate((m_pod_yaw + spin_yaw) * kRadToDeg, 0.0f, 1.0f, 0.0f);
    m.rotate((m_pod_pitch + spin_pitch) * kRadToDeg, 1.0f, 0.0f, 0.0f);
    // Subtle banking roll proportional to lateral velocity + click tilt
    const float bank = std::clamp(-m_pod_vel.x() * 0.08f, -0.22f, 0.22f) + spin_roll;
    m.rotate(bank * kRadToDeg, 0.0f, 0.0f, 1.0f);
    // Miniature scale harmonizing with miniature 0.68m 2B
    m.scale(0.62f);
    return m;
}

void welcome_3d_widget::paintGL() {
    if (!m_gl_funcs_ok) return;

    const QVector3D bg = color_to_vec3(m_bg_color);
    glClearColor(bg.x(), bg.y(), bg.z(), 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    if (!m_gl_ready) return;

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDisable(GL_CULL_FACE);

    const QVector3D accent = color_to_vec3(m_accent_color);
    const float is_light = m_is_light_theme ? 1.0f : 0.0f;
    const float gh_under_char = ground_height(m_pos.x(), m_pos.z(), m_time);
    const float char_alt = (std::max)(0.0f, m_pos.y() - gh_under_char);
    const float show_cursor = (m_cursor_in_widget && m_has_ground_target && m_state != CharState::Grabbed)
        ? 1.0f : 0.0f;

    // 1. Vast Undulating NieR: Automata City Ruins Meadow Ground
    if (m_ground_prog && m_ground_prog->bind()) {
        m_ground_prog->setUniformValue("uTime", m_time);
        m_ground_prog->setUniformValue("uViewProj", m_view_proj);
        m_ground_prog->setUniformValue("uCamPos", m_cam_eye);
        m_ground_prog->setUniformValue("uBgColor", bg);
        m_ground_prog->setUniformValue("uAccentColor", accent);
        m_ground_prog->setUniformValue("uIsLight", is_light);
        m_ground_prog->setUniformValue("uCharPos", m_pos);
        m_ground_prog->setUniformValue("uCharHeightAboveGround", char_alt);
        m_ground_prog->setUniformValue("uCursorPos", m_cursor_ground_pos);
        m_ground_prog->setUniformValue("uCursorActive", show_cursor);
        m_ground_prog->setUniformValue("uDragHover", m_drag_hover_mix);

        QVector4D ring_uniforms[kMaxRings];
        for (int i = 0; i < kMaxRings; ++i) {
            ring_uniforms[i] = QVector4D(m_rings[i].pos.x(), m_rings[i].pos.y(),
                                         m_rings[i].age, m_rings[i].intensity);
        }
        m_ground_prog->setUniformValueArray("uRings", ring_uniforms, kMaxRings);

        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, m_tex_ground);
        m_ground_prog->setUniformValue("uGroundTex", 0);

        m_ground_vao.bind();
        glDrawElements(GL_TRIANGLES, m_ground_index_count, GL_UNSIGNED_INT, nullptr);
        m_ground_vao.release();

        glBindTexture(GL_TEXTURE_2D, 0);
        m_ground_prog->release();
    }

    // 2. Botanical NieR Grass Clumps, Reeds, Ferns & Lunar Tear Blossoms
    if (m_grass_prog && m_grass_vertex_count > 0 && m_grass_prog->bind()) {
        m_grass_prog->setUniformValue("uTime", m_time);
        m_grass_prog->setUniformValue("uViewProj", m_view_proj);
        m_grass_prog->setUniformValue("uCamPos", m_cam_eye);
        m_grass_prog->setUniformValue("uBgColor", bg);
        m_grass_prog->setUniformValue("uIsLight", is_light);
        m_grass_prog->setUniformValue("uCharPos", m_pos);
        m_grass_prog->setUniformValue("uCharHeightAboveGround", char_alt);
        m_grass_prog->setUniformValue("uCursorPos", m_cursor_ground_pos);
        m_grass_prog->setUniformValue("uCursorActive", show_cursor);
        m_grass_prog->setUniformValue("uShockPos", m_shock_pos);
        m_grass_prog->setUniformValue("uShockAge", m_shock_age);
        m_grass_prog->setUniformValue("uShockStrength", m_shock_strength);

        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, m_tex_grass_atlas);
        m_grass_prog->setUniformValue("uGrassAtlas", 0);

        m_grass_vao.bind();
        glDrawArrays(GL_TRIANGLES, 0, m_grass_vertex_count);
        m_grass_vao.release();

        glBindTexture(GL_TEXTURE_2D, 0);
        m_grass_prog->release();
    }

    // 3. 150K-Tri 20-Bone Dual-Quaternion Skinned 2B
    const QMatrix4x4 char_model = build_character_model_matrix();
    if (m_char_prog && m_char_prog->bind()) {
        m_char_prog->setUniformValueArray("uBoneDqR", m_bone_dq_real.data(), kBoneCount);
        m_char_prog->setUniformValueArray("uBoneDqD", m_bone_dq_dual.data(), kBoneCount);
        m_char_prog->setUniformValue("uModel", char_model);
        m_char_prog->setUniformValue("uNormalMat", char_model.normalMatrix());
        m_char_prog->setUniformValue("uViewProj", m_view_proj);
        m_char_prog->setUniformValue("uCamPos", m_cam_eye);
        m_char_prog->setUniformValue("uBgColor", bg);
        m_char_prog->setUniformValue("uAccentColor", accent);
        m_char_prog->setUniformValue("uIsLight", is_light);
        m_char_prog->setUniformValue("uHoverGlow", m_hover_glow);

        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, m_tex_albedo);
        m_char_prog->setUniformValue("uAlbedoTex", 0);

        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, m_tex_normal);
        m_char_prog->setUniformValue("uNormalTex", 1);

        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, m_tex_orm);
        m_char_prog->setUniformValue("uOrmTex", 2);

        m_char_vao.bind();
        glDrawElements(GL_TRIANGLES, m_char_index_count, GL_UNSIGNED_INT, nullptr);
        m_char_vao.release();

        glActiveTexture(GL_TEXTURE2); glBindTexture(GL_TEXTURE_2D, 0);
        glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, 0);
        glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, 0);

        m_char_prog->release();
    }

    // 4. Solid NieR Props (Virtuous Contract Katana + Companion Drone Pod 042) & Translucent VFX
    if (m_props.is_ready()) {
        welcome_3d_props::SceneParams sp;
        sp.view         = m_view;
        sp.proj         = m_proj;
        sp.view_proj    = m_view_proj;
        sp.cam_pos      = m_cam_eye;
        sp.bg_color     = bg;
        sp.accent_color = accent;
        sp.is_light     = is_light;
        sp.time         = m_time;

        // Holo dissolve profile during weapon swap or seated meadow sword planting
        float holo = 0.0f;
        if (m_sword_swap_t > 0.0f) {
            holo = (m_sword_swap_t < 0.5f)
                ? (m_sword_swap_t * 2.0f)
                : ((1.0f - m_sword_swap_t) * 2.0f);
        }
        else if (m_rest_sword_swap_t > 0.0f) {
            holo = (m_rest_sword_swap_t < 0.5f)
                ? (m_rest_sword_swap_t * 2.0f)
                : ((1.0f - m_rest_sword_swap_t) * 2.0f);
        }
        const QMatrix4x4 katana_model = compute_katana_world_matrix(char_model, m_sword_in_hand);
        m_props.draw_katana(sp, katana_model, holo, m_sword_glow);

        const QMatrix4x4 pod_model = compute_pod_world_matrix();
        m_props.draw_pod(sp, pod_model, m_time, m_pod_alert, m_pod_scan_target, false);

        // Translucent VFX Pass (ordered back-to-front visually: rings -> beam -> slash ribbon -> particles)
        // 1) Pod 042 subtle pale-gold holographic scanner ring during Meadow Rest / Seated Meditation
        const float med_ring = smoothstep_f(0.42f, 0.92f, m_rest_meditate_t);
        if (med_ring > 0.01f) {
            const float breathe_r = 0.23f + 0.014f * std::sin(m_time * 1.8f);
            const QVector3D ring_c = m_pod_pos + QVector3D(0.0f, -0.10f, 0.0f);
            // Slightly tilted horizontal scanner plane so concentric arcs read crisply from meadow camera
            const QVector3D ring_u(1.0f, 0.0f, 0.0f);
            const QVector3D ring_v = QVector3D(0.0f, 0.24f, 0.97f).normalized();
            m_props.draw_pod_holo_ring(sp, ring_c, ring_u, ring_v, breathe_r, med_ring * 0.78f, m_pod_alert);
        }

        // 2) Pod 042 click-triggered tactical reticle ring flash
        if (m_pod_reticle_timer > 0.0f) {
            const float rp = 1.0f - std::clamp(m_pod_reticle_timer / (std::max)(0.05f, m_pod_reticle_duration), 0.0f, 1.0f);
            const float r_env = smoothstep_f(0.0f, 0.14f, rp) * (1.0f - smoothstep_f(0.55f, 1.0f, rp));
            const float r_rad = lerp_f(0.14f, 0.28f, smoothstep_f(0.0f, 0.55f, rp));
            const QVector3D cam_r(m_view(0, 0), m_view(0, 1), m_view(0, 2));
            const QVector3D cam_u(m_view(1, 0), m_view(1, 1), m_view(1, 2));
            m_props.draw_pod_holo_ring(sp, m_pod_pos + QVector3D(0.0f, 0.01f, 0.0f), cam_r, cam_u, r_rad, r_env * 0.96f, 0.0f);
        }

        // 2b) Pod 042 tactical alert reticle ring locked onto Grab Perfect Evade origin
        if (m_pod_evade_reticle_timer > 0.0f) {
            const float ep = 1.0f - std::clamp(m_pod_evade_reticle_timer / (std::max)(0.05f, m_pod_evade_reticle_dur), 0.0f, 1.0f);
            const float e_env = smoothstep_f(0.0f, 0.10f, ep) * (1.0f - smoothstep_f(0.58f, 1.0f, ep));
            const float e_rad = lerp_f(0.15f, 0.30f, smoothstep_f(0.0f, 0.40f, ep));
            const QVector3D cam_r(m_view(0, 0), m_view(0, 1), m_view(0, 2));
            const QVector3D cam_u(m_view(1, 0), m_view(1, 1), m_view(1, 2));
            m_props.draw_pod_holo_ring(sp, m_pod_evade_reticle_pos, cam_r, cam_u, e_rad, e_env * 0.94f, (std::max)(0.68f, m_pod_alert));
        }

        // 2c) Signature NieR:Automata Perfect Evade silver-white optical flash burst at dodge origin!
        if (m_perfect_evade_flash_timer > 0.0f) {
            const float fp = 1.0f - std::clamp(m_perfect_evade_flash_timer / (std::max)(0.05f, m_perfect_evade_flash_dur), 0.0f, 1.0f);
            // Instant peak optical flash on frame 0 (including 35ms hitstop!), crisp exponential decay
            const float f_env = std::pow(1.0f - fp, 1.55f);
            const float f_rad = lerp_f(0.32f, 0.64f, smoothstep_f(0.0f, 0.60f, fp));
            m_props.draw_perfect_evade_flash(sp, m_perfect_evade_flash_pos, f_rad, f_env * 1.28f);
        }

        // 3) YoRHa Evade Dash translucent silver-white motion afterimage ghost rings
        for (const DashGhostRing& g : m_dash_ghosts) {
            if (g.age < g.max_age) {
                const float gp = std::clamp(g.age / (std::max)(0.05f, g.max_age), 0.0f, 1.0f);
                const float inten = (1.0f - gp) * (1.0f - gp) * 0.82f;
                const float rad = lerp_f(g.base_radius * 0.72f, g.base_radius * 1.48f, gp);
                m_props.draw_evade_ghost_ring(sp, g.pos, g.right, g.up, rad, inten);
            }
        }

        if (m_pod_scan_intensity > 0.02f) {
            const QVector3D optic_world = pod_model.map(welcome_3d_props::pod_optic_local());
            m_props.draw_pod_beam(sp, optic_world, m_pod_scan_target, m_pod_scan_intensity, m_pod_alert);
        }
        m_props.draw_slash_trail(sp);
        m_props.draw_particles(sp);
    }
}

void welcome_3d_widget::tick() {
    if (!m_active || !isVisible() || m_showcase_frozen) return;

    const float raw_dt = static_cast<float>(m_elapsed.restart()) * 0.001f;
    const float dt = std::clamp(raw_dt, 0.001f, 0.045f);

    if (m_cam_shake_amp > 0.0004f || std::abs(m_cam_jolt_y) > 0.0004f) {
        m_cam_shake_phase += dt * 52.0f;
        m_cam_shake_amp *= std::exp(-11.5f * dt);
        m_cam_jolt_y    *= std::exp(-14.0f * dt);
        update_camera_matrices();
    }

    if (m_hitstop_timer > 0.0f) {
        m_hitstop_timer = (std::max)(0.0f, m_hitstop_timer - dt);
        if (m_props.is_ready()) m_props.tick_particles(dt * 0.25f, m_time);
        update();
        return;
    }

    m_time += dt;
    m_prev_yaw = m_yaw;

    update_physics(dt);
    update_pose(dt);
    update_skeleton_matrices();
    update_pod_and_sword(dt);

    if (m_props.is_ready()) {
        m_props.update_slash_trail(dt);
        const float gather_k = smoothstep_f(0.15f, 0.90f, m_rest_meditate_t);
        m_props.tick_particles(dt, m_time, QVector3D(0.55f, 0.03f, -0.22f), m_pos, gather_k);
    }

    update();
}

float welcome_3d_widget::next_rand() {
    m_rng ^= m_rng << 13;
    m_rng ^= m_rng >> 17;
    m_rng ^= m_rng << 5;
    return static_cast<float>(m_rng & 0x00FFFFFFu) / 16777216.0f;
}

void welcome_3d_widget::request_sword_in_hand(bool in_hand, float hold_seconds) {
    if (in_hand) {
        m_sword_hold_timer = (std::max)(m_sword_hold_timer, hold_seconds);
    }
    if (m_sword_target_hand == in_hand && m_sword_in_hand == in_hand) return;
    m_sword_target_hand = in_hand;
    if (m_sword_swap_t <= 0.0f) {
        m_sword_swap_t = 0.001f;
        m_sword_glow = 0.90f;
        if (m_props.is_ready()) {
            const QMatrix4x4 cm = build_character_model_matrix();
            const QMatrix4x4 km = compute_katana_world_matrix(cm, m_sword_in_hand);
            m_props.emit_yorha_shards(km.map(QVector3D(0.0f, 0.55f, 0.0f)), 0.16f, 12);
        }
    }
}

void welcome_3d_widget::wake_from_rest(bool emit_swirl) {
    const bool was_meditating = (m_rest_meditate_t > 0.14f);
    m_idle_still_time = 0.0f;
    m_cursor_still_time = 0.0f;

    if (m_rest_sword_planted || m_rest_sword_target) {
        m_rest_sword_target = false;
        if (m_rest_sword_swap_t <= 0.0f && m_rest_sword_planted) {
            m_rest_sword_swap_t = 0.001f;
            m_sword_glow = (std::max)(m_sword_glow, 0.72f);
        }
    }

    if (was_meditating && emit_swirl && m_props.is_ready()) {
        m_props.emit_wake_petals(m_pos, 9);
        m_props.emit_dust_puffs(m_pos, 0.34f, 5);
        spawn_ring(m_pos.x(), m_pos.z(), 0.28f);
    }
}

void welcome_3d_widget::trigger_pod_click_reaction() {
    m_pod_spin_timer    = m_pod_spin_duration;
    m_pod_reticle_timer = m_pod_reticle_duration;
    m_look_at_pod_timer = m_look_at_pod_duration;

    if (m_props.is_ready()) {
        m_props.emit_meditation_motes(m_pod_pos, 0.14f, 8);
    }
}

void welcome_3d_widget::spawn_dash_ghost(const QVector3D& world_pos, const QVector2D& travel_dir) {
    DashGhostRing& g = m_dash_ghosts[static_cast<size_t>(m_next_dash_ghost)];
    m_next_dash_ghost = (m_next_dash_ghost + 1) % kMaxDashGhosts;

    QVector2D d = travel_dir;
    if (d.lengthSquared() < 1e-4f) d = QVector2D(std::sin(m_yaw), std::cos(m_yaw));
    d.normalize();

    // Plane perpendicular to travel vector (slightly raked backward for kinetic wind-cone feel)
    const QVector3D side(-d.y(), 0.0f, d.x());
    const QVector3D up = QVector3D(-d.x() * 0.22f, 0.975f, -d.y() * 0.22f).normalized();

    g.pos         = world_pos + QVector3D(0.0f, 0.32f, 0.0f);
    g.right       = side;
    g.up          = up;
    g.age         = 0.0f;
    g.max_age     = 0.42f;
    g.base_radius = 0.23f;
}

void welcome_3d_widget::start_evade(const QVector2D& evade_dir) {
    wake_from_rest(false);
    QVector2D dir = evade_dir;
    if (dir.lengthSquared() < 1e-4f) dir = QVector2D(1.0f, 0.0f);
    dir.normalize();

    m_state = CharState::Evade;
    m_evade_dir = dir;
    m_evade_duration = 0.30f;
    m_evade_timer = m_evade_duration;
    m_evade_cooldown = 1.35f;
    m_evade_chain_counter = (m_aggro >= 0.45f);
    m_dash_flourish_mode = false;
    m_grab_evade_mode = false;
    m_grab_evade_poise_timer = 0.0f;
    m_dash_crouch_timer = 0.0f;
    m_dash_arrival_flourish_timer = 0.0f;
    m_idle_quirk = IdleQuirk::None;

    m_vel.setX(dir.x() * 4.65f);
    m_vel.setZ(dir.y() * 4.65f);
    m_vel.setY(0.0f);
    m_evade_target_yaw = std::atan2(dir.x(), dir.y());
    m_yaw = wrap_angle(m_yaw + wrap_angle(m_evade_target_yaw - m_yaw) * 0.45f);
    m_prev_yaw = m_yaw;

    spawn_ring(m_pos.x(), m_pos.z(), 0.48f);
    if (m_props.is_ready()) {
        m_props.emit_yorha_shards(m_pos + QVector3D(0.0f, 0.34f, 0.0f), 0.24f, 20);
        m_props.emit_dust_puffs(m_pos, 0.45f, 7);
    }
    request_sword_in_hand(true, 2.8f);
}

void welcome_3d_widget::start_grab_perfect_evade(const QVector3D& click_world) {
    wake_from_rest(true);

    // Anti-frustration pity: NEVER evade twice in a row, and guarantee next chase grab (~3.2s window)!
    m_evade_grab_pity = true;
    m_guaranteed_grab_window = 3.20f;

    const QVector3D origin = m_pos;
    m_grab_evade_origin = origin;

    // Smart athletic side-vault / backstep escape direction kept comfortably inside visible meadow bounds!
    const float cur_max_x = frustum_half_width_at_z(origin.z());
    float side = (next_rand() < 0.5f) ? 1.0f : -1.0f;
    if (origin.x() >  cur_max_x * 0.42f) side = -1.0f;
    else if (origin.x() < -cur_max_x * 0.42f) side = 1.0f;
    m_grab_evade_side = side;

    // Step diagonally away from camera/cursor unless already near rear meadow edge
    float back_z = (origin.z() < -3.2f) ? lerp_f(0.28f, 0.48f, next_rand())
                                        : -lerp_f(0.26f, 0.46f, next_rand());
    QVector2D raw_dir(side * lerp_f(0.84f, 0.96f, next_rand()), back_z);
    // Subtle push away from exact click offset if user clicked off-center
    const QVector2D away_click(origin.x() - click_world.x(), origin.z() - click_world.z());
    if (away_click.lengthSquared() > 1e-4f) {
        raw_dir += away_click.normalized() * 0.18f;
    }
    if (raw_dir.lengthSquared() < 1e-4f) raw_dir = QVector2D(side, -0.32f);
    raw_dir.normalize();

    const float desired_dist = lerp_f(1.28f, 1.62f, next_rand());
    float tgt_z = std::clamp(origin.z() + raw_dir.y() * desired_dist, -5.6f, 3.25f);
    const float tgt_max_x = frustum_half_width_at_z(tgt_z) * 0.86f;
    float tgt_x = std::clamp(origin.x() + raw_dir.x() * desired_dist, -tgt_max_x, tgt_max_x);

    // Guarantee crisp lateral travel even if clamped near a screen edge
    QVector2D actual_delta(tgt_x - origin.x(), tgt_z - origin.z());
    if (actual_delta.length() < 1.15f) {
        side = -side;
        m_grab_evade_side = side;
        tgt_x = std::clamp(origin.x() + side * 1.40f, -tgt_max_x, tgt_max_x);
        actual_delta = QVector2D(tgt_x - origin.x(), tgt_z - origin.z());
    }
    const QVector2D escape_dir = (actual_delta.lengthSquared() > 1e-4f)
        ? actual_delta.normalized()
        : QVector2D(side, -0.30f).normalized();

    m_grab_evade_target = QVector3D(tgt_x, ground_height(tgt_x, tgt_z, m_time), tgt_z);

    m_state = CharState::Evade;
    m_grab_evade_mode = true;
    m_dash_flourish_mode = false;
    m_evade_chain_counter = false;
    m_evade_dir = escape_dir;
    m_evade_duration = 0.38f;
    m_evade_timer = m_evade_duration;
    m_grab_evade_elapsed = 0.0f;
    m_grab_evade_skid_spawned = false;
    m_dash_ghost_accum = 0.0f;
    m_dash_crouch_timer = 0.0f;
    m_dash_arrival_flourish_timer = 0.0f;
    m_grab_evade_poise_timer = 0.0f;
    m_evade_cooldown = 0.85f;
    m_grab_cooldown = 0.34f; // Prevents accidental same-burst cancel; immediately grabbable on landing!
    m_idle_quirk = IdleQuirk::None;
    m_hovering_char = false;
    unsetCursor();

    // Face dynamically ~45 deg between travel vector & dodge origin so silhouette reads dramatically!
    const float travel_yaw = std::atan2(escape_dir.x(), escape_dir.y());
    const float face_origin_yaw = std::atan2(-escape_dir.x(), -escape_dir.y());
    m_evade_target_yaw = wrap_angle(travel_yaw + wrap_angle(face_origin_yaw - travel_yaw) * 0.28f);
    m_yaw = wrap_angle(m_yaw + wrap_angle(m_evade_target_yaw - m_yaw) * 0.50f);
    m_prev_yaw = m_yaw;
    m_vel = QVector3D(escape_dir.x() * 4.4f, 0.0f, escape_dir.y() * 4.4f);
    m_squash = 1.08f;

    // Playful spirit bump (raises next evade probability up toward 52% after a grab succeeds)
    m_aggro = (std::min)(1.0f, m_aggro + 0.16f);

    // Crisp 35 ms NieR:Automata Perfect Evade micro-hitstop + subtle camera punch!
    m_hitstop_timer = 0.035f;
    m_cam_shake_amp = (std::max)(m_cam_shake_amp, 0.016f);
    m_cam_jolt_y    = -0.012f;
    update_camera_matrices();

    // Luminous silver-white optical flash burst right where the cursor clicked!
    m_perfect_evade_flash_pos = origin + QVector3D(0.0f, 0.34f, 0.0f);
    m_perfect_evade_flash_timer = m_perfect_evade_flash_dur;

    // Pod 042 snaps into alert glow & projects crisp tactical reticle ring at the dodge origin!
    m_pod_alert = (std::max)(m_pod_alert, 0.92f);
    m_pod_scan_intensity = (std::max)(m_pod_scan_intensity, 0.88f);
    m_pod_evade_reticle_pos = origin + QVector3D(0.0f, 0.22f, 0.0f);
    m_pod_evade_reticle_timer = m_pod_evade_reticle_dur;
    m_pod_scan_target = m_pod_evade_reticle_pos;

    // Quick holo-materialize flash of Virtuous Contract into hand during the dodge!
    m_rest_sword_planted = false;
    m_rest_sword_target = false;
    m_rest_sword_swap_t = 0.0f;
    m_sword_in_hand = true;
    m_sword_target_hand = true;
    m_sword_swap_t = 0.56f;
    m_sword_glow = 1.0f;
    m_sword_hold_timer = 1.35f;

    // Origin YoRHa ghost ring + dissolving YoRHa data shards + meadow takeoff dust!
    spawn_ring(origin.x(), origin.z(), 0.60f);
    spawn_dash_ghost(origin, escape_dir);
    if (m_props.is_ready()) {
        m_props.emit_yorha_shards(origin + QVector3D(0.0f, 0.34f, 0.0f), 0.26f, 22);
        m_props.emit_dust_puffs(origin, 0.48f, 6);
    }
}

void welcome_3d_widget::start_meadow_evade_dash(const QVector3D& target_world) {
    wake_from_rest(true);

    QVector2D delta(target_world.x() - m_pos.x(), target_world.z() - m_pos.z());
    float dist = delta.length();
    QVector2D dir = (dist > 0.06f) ? (delta / dist) : QVector2D(std::sin(m_yaw), std::cos(m_yaw));
    dist = std::clamp(dist, 0.85f, 3.85f);

    m_state = CharState::Evade;
    m_evade_dir = dir;
    m_dash_target = target_world;
    m_dash_flourish_mode = true;
    m_grab_evade_mode = false;
    m_grab_evade_poise_timer = 0.0f;
    m_evade_chain_counter = false;
    m_dash_crouch_duration = 0.095f;
    m_dash_crouch_timer = m_dash_crouch_duration;
    m_evade_duration = std::clamp(0.26f + dist * 0.095f, 0.30f, 0.56f);
    m_evade_timer = m_evade_duration;
    m_dash_launch_speed = std::clamp(dist * 3.15f, 4.1f, 6.8f);
    m_dash_ghost_accum = 0.0f;
    m_dash_arrival_flourish_timer = 0.0f;
    m_dash_sheath_requested = false;
    m_evade_cooldown = 0.55f;
    m_idle_quirk = IdleQuirk::None;

    m_evade_target_yaw = std::atan2(dir.x(), dir.y());
    m_yaw = wrap_angle(m_yaw + wrap_angle(m_evade_target_yaw - m_yaw) * 0.55f);
    m_prev_yaw = m_yaw;
    m_vel = QVector3D(0.0f, 0.0f, 0.0f);
    m_squash = 0.86f;

    // Immediate poised draw of Virtuous Contract for the evade glide + arrival spin-sheath
    m_rest_sword_planted = false;
    m_rest_sword_target = false;
    m_rest_sword_swap_t = 0.0f;
    request_sword_in_hand(true, 1.4f);

    if (m_props.is_ready()) {
        m_props.emit_yorha_shards(m_pos + QVector3D(0.0f, 0.28f, 0.0f), 0.20f, 14);
    }
}

void welcome_3d_widget::start_attack_combo(const QVector3D& target_world, int max_hits) {
    wake_from_rest(false);
    m_dash_flourish_mode = false;
    m_grab_evade_mode = false;
    m_grab_evade_poise_timer = 0.0f;
    m_dash_crouch_timer = 0.0f;
    m_dash_arrival_flourish_timer = 0.0f;
    m_rest_sword_planted = false;
    m_rest_sword_target = false;
    m_rest_sword_swap_t = 0.0f;

    m_state = CharState::Attack;
    m_attack_target = target_world;
    m_combo_step = 0;
    m_combo_max_hits = std::clamp(max_hits, 1, 3);
    m_attack_duration = 0.42f;
    m_attack_timer = 0.0f;
    m_attack_hit_sparked = false;
    m_attack_spin_yaw = 0.0f;
    m_idle_quirk = IdleQuirk::None;

    const float dx = target_world.x() - m_pos.x();
    const float dz = target_world.z() - m_pos.z();
    if (dx * dx + dz * dz > 1e-4f) {
        const float target_yaw = std::atan2(dx, dz);
        m_yaw = wrap_angle(m_yaw + wrap_angle(target_yaw - m_yaw) * 0.55f);
        m_prev_yaw = m_yaw;
    }

    // Snap Virtuous Contract immediately into hand with a dramatic YoRHa shard flash!
    if (!m_sword_in_hand) {
        m_sword_in_hand = true;
        m_sword_target_hand = true;
        m_sword_swap_t = 0.52f;
        m_sword_glow = 1.0f;
        if (m_props.is_ready()) {
            m_props.emit_yorha_shards(m_pos + QVector3D(0.0f, 0.44f, 0.0f), 0.20f, 16);
        }
    }
    m_sword_hold_timer = 3.0f;
    m_props.clear_slash_trail();
}

void welcome_3d_widget::spawn_ring(float x, float z, float intensity) {
    DustRing& r = m_rings[m_next_ring];
    m_next_ring = (m_next_ring + 1) % kMaxRings;
    r.pos = QVector2D(x, z);
    r.age = 0.0f;
    r.intensity = std::clamp(intensity, 0.12f, 1.0f);
}

void welcome_3d_widget::trigger_heavy_impact(float impact_speed, float fall_height) {
    const float severity = std::clamp((impact_speed - 2.5f) / 10.5f + fall_height * 0.22f, 0.35f, 1.0f);

    if (impact_speed > 6.8f || fall_height > 1.35f) {
        m_hitstop_timer = lerp_f(0.028f, 0.055f, severity);
    }

    m_cam_shake_amp = (std::max)(m_cam_shake_amp, lerp_f(0.015f, 0.075f, severity));
    m_cam_jolt_y    = -lerp_f(0.018f, 0.085f, severity);
    update_camera_matrices();

    m_shock_pos = QVector2D(m_pos.x(), m_pos.z());
    m_shock_age = 0.0f;
    m_shock_strength = severity;
    spawn_ring(m_pos.x(), m_pos.z(), severity);
    if (severity > 0.65f) {
        spawn_ring(m_pos.x() + 0.06f, m_pos.z() - 0.05f, severity * 0.72f);
    }
    if (m_props.is_ready()) {
        m_props.emit_dust_puffs(m_pos, severity, severity > 0.65f ? 14 : 8);
    }

    m_state = CharState::Landing;
    m_air_flip_active = false;
    m_air_flip_angle = 0.0f;
    m_landing_duration = lerp_f(0.40f, 0.78f, severity);
    m_landing_timer = m_landing_duration;
    m_landing_strength = severity;
    m_vel.setY(0.0f);
    m_vel.setX(m_vel.x() * 0.32f);
    m_vel.setZ(m_vel.z() * 0.32f);
    m_squash = lerp_f(0.86f, 0.74f, severity);
}

void welcome_3d_widget::update_physics(float dt) {
    for (DustRing& r : m_rings) {
        if (r.age < 1.0f) {
            r.age = (std::min)(1.0f, r.age + dt * 1.15f);
        }
    }
    for (DashGhostRing& g : m_dash_ghosts) {
        if (g.age < g.max_age) {
            g.age = (std::min)(g.max_age, g.age + dt);
        }
    }
    if (m_shock_age < 1.0f) {
        m_shock_age = (std::min)(1.0f, m_shock_age + dt * 1.35f);
    }
    if (m_grab_cooldown > 0.0f)               m_grab_cooldown               = (std::max)(0.0f, m_grab_cooldown - dt);
    if (m_evade_cooldown > 0.0f)              m_evade_cooldown              = (std::max)(0.0f, m_evade_cooldown - dt);
    if (m_attack_cooldown > 0.0f)             m_attack_cooldown             = (std::max)(0.0f, m_attack_cooldown - dt);
    if (m_quirk_cooldown > 0.0f)              m_quirk_cooldown              = (std::max)(0.0f, m_quirk_cooldown - dt);
    if (m_pod_spin_timer > 0.0f)              m_pod_spin_timer              = (std::max)(0.0f, m_pod_spin_timer - dt);
    if (m_pod_reticle_timer > 0.0f)           m_pod_reticle_timer           = (std::max)(0.0f, m_pod_reticle_timer - dt);
    if (m_look_at_pod_timer > 0.0f)           m_look_at_pod_timer           = (std::max)(0.0f, m_look_at_pod_timer - dt);
    if (m_dash_arrival_flourish_timer > 0.0f) m_dash_arrival_flourish_timer = (std::max)(0.0f, m_dash_arrival_flourish_timer - dt);
    if (m_guaranteed_grab_window > 0.0f)      m_guaranteed_grab_window      = (std::max)(0.0f, m_guaranteed_grab_window - dt);
    if (m_grab_evade_poise_timer > 0.0f)      m_grab_evade_poise_timer      = (std::max)(0.0f, m_grab_evade_poise_timer - dt);
    if (m_perfect_evade_flash_timer > 0.0f)   m_perfect_evade_flash_timer   = (std::max)(0.0f, m_perfect_evade_flash_timer - dt);
    if (m_pod_evade_reticle_timer > 0.0f)     m_pod_evade_reticle_timer     = (std::max)(0.0f, m_pod_evade_reticle_timer - dt);
    m_cursor_still_time += dt;

    // Gentle aggro decay when unprovoked
    if (m_state == CharState::Grounded && !m_hovering_char) {
        m_aggro = (std::max)(0.0f, m_aggro - dt * 0.085f);
    }

    const float target_hover = (m_hovering_char || m_state == CharState::Grabbed) ? 1.0f : 0.0f;
    m_hover_glow += (target_hover - m_hover_glow) * (1.0f - std::exp(-12.0f * dt));
    const float target_drag = m_drag_hover ? 1.0f : 0.0f;
    m_drag_hover_mix += (target_drag - m_drag_hover_mix) * (1.0f - std::exp(-10.0f * dt));

    // Track cursor world ground position + velocity (for Perfect Evade swipe detection & teasing aggro)
    if (m_cursor_in_widget && m_state != CharState::Grabbed) {
        QVector3D hit;
        if (raycast_ground(m_cursor_widget_pos, hit)) {
            const QVector2D inst_cv((hit.x() - m_prev_cursor_ground_pos.x()) / (std::max)(dt, 0.008f),
                                    (hit.z() - m_prev_cursor_ground_pos.z()) / (std::max)(dt, 0.008f));
            const float cv_blend = 1.0f - std::exp(-18.0f * dt);
            m_cursor_ground_vel = m_cursor_ground_vel + (inst_cv - m_cursor_ground_vel) * cv_blend;
            m_prev_cursor_ground_pos = hit;
            m_cursor_ground_pos = hit;
            m_has_ground_target = true;
        }
    }
    else {
        m_cursor_ground_vel *= std::exp(-12.0f * dt);
    }

    m_squash += (1.0f - m_squash) * (1.0f - std::exp(-10.5f * dt));

    // === STATE: GROUNDED ===
    if (m_state == CharState::Grounded) {
        m_struggle_level = 0.0f;
        m_attack_spin_yaw = 0.0f;

        const bool allow_cursor_pursue = m_has_ground_target && m_cursor_in_widget
            && (m_rest_meditate_t < 0.08f || m_cursor_still_time < 0.35f);

        if (allow_cursor_pursue) {
            const float dx = m_cursor_ground_pos.x() - m_pos.x();
            const float dz = m_cursor_ground_pos.z() - m_pos.z();
            const float dist = std::sqrt(dx * dx + dz * dz);

            // Detect fast mouse swipe straight toward 2B -> NieR Perfect Evade!
            const float cspeed = m_cursor_ground_vel.length();
            if (m_evade_cooldown <= 0.0f && dist < 1.10f && cspeed > 5.8f) {
                const QVector2D to_2b(-dx, -dz);
                const float to_len = to_2b.length();
                if (to_len > 0.02f) {
                    const float toward = QVector2D::dotProduct(m_cursor_ground_vel / cspeed, to_2b / to_len);
                    if (toward > 0.45f) {
                        // Sleek perpendicular + slight backward dodge vector
                        const float side = (std::sin(m_time * 9.7f) >= 0.0f) ? 1.0f : -1.0f;
                        const QVector2D swipe_dir = m_cursor_ground_vel / cspeed;
                        const QVector2D perp(-swipe_dir.y() * side, swipe_dir.x() * side);
                        m_aggro = (std::min)(1.0f, m_aggro + 0.36f);
                        start_evade(perp * 0.82f + (to_2b / to_len) * 0.48f);
                        return;
                    }
                }
            }

            // Build irritation/aggro when user pokes/teases close around her!
            if (m_hovering_char || (dist < 0.72f && cspeed > 0.9f)) {
                m_tease_accum += dt;
                m_aggro = (std::min)(1.0f, m_aggro + dt * (m_hovering_char ? 0.38f : 0.24f));
            }
            else {
                m_tease_accum = (std::max)(0.0f, m_tease_accum - dt * 0.4f);
            }

            // Aggressive melee strike when irritated & within strike range!
            if (m_aggro >= 0.62f && m_attack_cooldown <= 0.0f && dist < 0.96f && dist > 0.08f) {
                const int hits = (m_aggro >= 0.85f) ? 3 : 2;
                m_aggro = (std::max)(0.18f, m_aggro - 0.55f);
                start_attack_combo(m_cursor_ground_pos, hits);
                return;
            }

            // If strongly provoked, draw Virtuous Contract while rushing toward cursor!
            const bool hunting = (m_aggro >= 0.62f && dist < 3.6f);
            if (hunting && !m_sword_target_hand) {
                request_sword_in_hand(true, 3.0f);
            }

            // Pause pursuit briefly during a graceful post-dash flourish or post-Perfect-Evade ready-stance
            const float stop_radius = hunting ? 0.48f : 0.28f;
            float desired_speed = 0.0f;
            if ((m_dash_arrival_flourish_timer > 0.16f || m_grab_evade_poise_timer > 0.10f) && !hunting) {
                desired_speed = 0.0f;
            }
            else if (hunting && dist >= stop_radius) {
                desired_speed = lerp_f(1.55f, 2.55f, smoothstep_f(0.48f, 2.2f, dist));
            }
            else if (dist >= 1.65f) {
                const float run_t = std::clamp((dist - 1.65f) / 3.40f, 0.0f, 1.0f);
                desired_speed = lerp_f(0.95f, 2.05f, run_t);
            }
            else if (dist >= stop_radius) {
                const float walk_t = (dist - stop_radius) / (1.65f - stop_radius);
                desired_speed = lerp_f(0.32f, 0.95f, walk_t);
            }

            QVector2D desired_vel(0.0f, 0.0f);
            if (desired_speed > 0.01f && dist > 1e-4f) {
                desired_vel = QVector2D(dx / dist, dz / dist) * desired_speed;
            }

            const float accel = (desired_speed > 0.01f) ? (hunting ? 7.8f : 5.2f) : 7.8f;
            const float blend = 1.0f - std::exp(-accel * dt);
            m_vel.setX(m_vel.x() + (desired_vel.x() - m_vel.x()) * blend);
            m_vel.setZ(m_vel.z() + (desired_vel.y() - m_vel.z()) * blend);

            const float horiz_speed = std::sqrt(m_vel.x() * m_vel.x() + m_vel.z() * m_vel.z());
            if (horiz_speed > 0.12f) {
                const float target_yaw = std::atan2(m_vel.x(), m_vel.z());
                const float diff = wrap_angle(target_yaw - m_yaw);
                m_yaw = wrap_angle(m_yaw + diff * (1.0f - std::exp(-8.2f * dt)));
                m_idle_still_time = 0.0f;
                m_idle_quirk = IdleQuirk::None;
            }
            else if (dist > 0.10f && (m_cursor_still_time < 0.75f || m_grab_evade_poise_timer > 0.0f)) {
                const float target_yaw = std::atan2(dx, dz);
                const float diff = wrap_angle(target_yaw - m_yaw);
                const float turn_k = (m_grab_evade_poise_timer > 0.0f) ? 11.5f : 3.8f;
                m_yaw = wrap_angle(m_yaw + diff * (1.0f - std::exp(-turn_k * dt)));
                m_idle_still_time += dt;
            }
            else {
                m_idle_still_time += dt;
            }
        }
        else {
            const float stop_blend = 1.0f - std::exp(-5.5f * dt);
            m_vel.setX(m_vel.x() * (1.0f - stop_blend));
            m_vel.setZ(m_vel.z() * (1.0f - stop_blend));
            const float rest_yaw = (m_rest_meditate_t > 0.05f) ? 0.24f : 0.14f;
            const float diff = wrap_angle(rest_yaw - m_yaw);
            m_yaw = wrap_angle(m_yaw + diff * (1.0f - std::exp(-2.0f * dt)));
            m_idle_still_time += dt;
        }

        // Smooth Tiered Idle Rest Progression:
        // Phase A (~3.5s): Vigilant breathing, contrapposto weight shift, glances, sword check
        // Phase B (~9.0s): Graceful one-knee meadow kneel / seated meditation + planted Virtuous Contract
        const float horiz_spd_now = std::hypot(m_vel.x(), m_vel.z());
        const bool calm_still = (horiz_spd_now < 0.12f) && (m_aggro < 0.25f)
            && (m_dash_arrival_flourish_timer <= 0.0f) && (m_grab_evade_poise_timer <= 0.0f);
        const float want_vigilant = calm_still ? smoothstep_f(3.5f, 5.2f, m_idle_still_time) : 0.0f;
        m_idle_vigilant_t += (want_vigilant - m_idle_vigilant_t) * (1.0f - std::exp((want_vigilant > m_idle_vigilant_t ? -2.4f : -7.5f) * dt));

        const bool want_meditate = calm_still && (m_idle_still_time >= 9.0f) && (m_idle_quirk == IdleQuirk::None);
        const float med_target = want_meditate ? 1.0f : 0.0f;
        const float med_rate   = want_meditate ? 1.65f : 5.4f; // serene kneel-down, agile instant wake-up!
        m_rest_meditate_t += (med_target - m_rest_meditate_t) * (1.0f - std::exp(-med_rate * dt));
        if (m_rest_meditate_t < 0.002f && !want_meditate) m_rest_meditate_t = 0.0f;

        // Calm idle personality quirks during Phase A before settling into Phase B meditation
        if (m_idle_quirk != IdleQuirk::None) {
            m_quirk_timer += dt;
            if (m_quirk_timer >= m_quirk_duration) {
                m_idle_quirk = IdleQuirk::None;
                m_quirk_cooldown = 4.2f + 1.8f * (0.5f + 0.5f * std::sin(m_time * 1.9f));
            }
        }
        else if (m_idle_still_time >= 3.5f && m_idle_still_time < 7.8f
                 && m_quirk_cooldown <= 0.0f && m_aggro < 0.35f && m_rest_meditate_t < 0.05f) {
            const int q = m_next_quirk_idx % 3;
            m_next_quirk_idx++;
            m_quirk_timer = 0.0f;
            if (q == 0) {
                m_idle_quirk = IdleQuirk::PodGlance;
                m_quirk_duration = 2.4f;
            }
            else if (q == 1) {
                m_idle_quirk = IdleQuirk::HairBrush;
                m_quirk_duration = 2.2f;
            }
            else {
                m_idle_quirk = IdleQuirk::SwordFlourish;
                m_quirk_duration = 2.6f;
                request_sword_in_hand(true, 2.2f);
            }
        }

        const float next_z = std::clamp(m_pos.z() + m_vel.z() * dt, -10.5f, 4.15f);
        const float max_x  = frustum_half_width_at_z(next_z);
        m_pos.setX(std::clamp(m_pos.x() + m_vel.x() * dt, -max_x, max_x));
        m_pos.setZ(next_z);
        m_vel.setY(0.0f);

        const float gh = ground_height(m_pos.x(), m_pos.z(), m_time);
        m_pos.setY(m_pos.y() + (gh - m_pos.y()) * (1.0f - std::exp(-20.0f * dt)));

        const float horiz_speed = std::sqrt(m_vel.x() * m_vel.x() + m_vel.z() * m_vel.z());
        if (horiz_speed > 1.35f) {
            m_step_dust_accum += dt * horiz_speed;
            if (m_step_dust_accum >= 1.25f) {
                m_step_dust_accum = 0.0f;
                spawn_ring(m_pos.x(), m_pos.z(), 0.22f);
            }
        }
        else {
            m_step_dust_accum = 0.0f;
        }

        const float bank = std::clamp(-m_yaw_vel * 0.025f, -0.09f, 0.09f);
        m_body_pitch += (0.0f - m_body_pitch) * (1.0f - std::exp(-10.0f * dt));
        m_body_roll  += (bank - m_body_roll)  * (1.0f - std::exp(-10.0f * dt));
        m_body_pitch_vel = 0.0f;
        m_body_roll_vel  = 0.0f;
    }
    // === STATE: GRABBED (ACTIVE HANDS-UP PRYING & BREAK-FREE) ===
    else if (m_state == CharState::Grabbed) {
        m_grab_time += dt;
        m_struggle_level = smoothstep_f(0.22f, m_grab_break_limit, m_grab_time);
        m_aggro = (std::min)(1.0f, m_aggro + dt * 0.42f);

        // Holster sword if grabbed so both hands are free to pry/push at the cursor!
        if (m_sword_target_hand) request_sword_in_hand(false, 0.0f);

        QVector3D desired = m_pos;
        if (ray_to_grab_point(m_cursor_widget_pos, desired)) {
            desired += m_grab_offset;
        }

        // Physical prying push-pull resistance against the cursor grip
        const float tug_freq = lerp_f(5.5f, 11.5f, m_struggle_level);
        const float pulse = std::pow(0.5f + 0.5f * std::sin(m_grab_time * 5.2f), 2.0f);
        const float tug_amp = (0.022f + 0.11f * m_struggle_level) * (0.50f + 0.85f * pulse);
        QVector3D target_resist(
            std::sin(m_time * tug_freq) * tug_amp,
            -0.035f * m_struggle_level + std::cos(m_time * tug_freq * 1.25f) * tug_amp * 0.48f,
            std::cos(m_time * tug_freq * 0.85f) * tug_amp * 0.30f);
        m_struggle_offset += (target_resist - m_struggle_offset) * (1.0f - std::exp(-16.0f * dt));
        desired += m_struggle_offset;

        const float max_x = frustum_half_width_at_z(desired.z());
        desired.setX(std::clamp(desired.x(), -max_x, max_x));
        desired.setZ(std::clamp(desired.z(), -8.0f, 3.8f));
        const float min_y = ground_height(desired.x(), desired.z(), m_time) + 0.18f;
        desired.setY(std::clamp(desired.y(), min_y, 3.85f));

        const QVector3D prev_pos = m_pos;
        const float follow = 1.0f - std::exp(-22.0f * dt);
        m_pos = m_pos + (desired - m_pos) * follow;

        const QVector3D inst_vel = (m_pos - prev_pos) / (std::max)(dt, 0.004f);
        const QVector3D accel = (inst_vel - m_throw_vel) / (std::max)(dt, 0.008f);
        const float vel_smooth = 1.0f - std::exp(-16.0f * dt);
        m_throw_vel = m_throw_vel + (inst_vel - m_throw_vel) * vel_smooth;
        m_vel = m_throw_vel;
        m_peak_air_y = m_pos.y();

        const float cy = std::cos(-m_yaw);
        const float sy = std::sin(-m_yaw);
        const float local_ax = accel.x() * cy + accel.z() * sy;
        const float local_az = -accel.x() * sy + accel.z() * cy;

        constexpr float kPendStiff = 46.0f;
        constexpr float kPendDamp  = 5.6f;
        const float resist_twist = std::sin(m_time * lerp_f(6.5f, 13.0f, m_struggle_level)) * 0.26f * m_struggle_level;
        const float target_roll_drive  = std::clamp(-local_ax * 0.025f + resist_twist, -1.4f, 1.4f);
        const float target_pitch_drive = std::clamp( local_az * 0.025f - 0.14f * m_struggle_level, -1.2f, 1.2f);

        m_body_roll_vel  += (target_roll_drive * 18.0f - kPendStiff * m_body_roll  - kPendDamp * m_body_roll_vel)  * dt;
        m_body_pitch_vel += (target_pitch_drive * 18.0f - kPendStiff * m_body_pitch - kPendDamp * m_body_pitch_vel) * dt;
        m_body_roll  = std::clamp(m_body_roll  + m_body_roll_vel  * dt, -0.75f, 0.75f);
        m_body_pitch = std::clamp(m_body_pitch + m_body_pitch_vel * dt, -0.68f, 0.68f);

        const float target_yaw = 0.24f * std::sin(m_time * (2.8f + 3.8f * m_struggle_level));
        m_yaw = wrap_angle(m_yaw + wrap_angle(target_yaw - m_yaw) * (1.0f - std::exp(-5.0f * dt)));

        // Break free from cursor grip with an agile mid-air flip & retaliation aggro!
        if (m_grab_time >= m_grab_break_limit) {
            m_state = CharState::Airborne;
            m_grab_cooldown = 0.90f;
            m_hovering_char = false;
            m_aggro = 1.0f; // Ready to draw Virtuous Contract & hunt down the cursor after landing!
            unsetCursor();

            const float escape_dir = (std::sin(m_time * 7.3f) >= 0.0f) ? 1.0f : -1.0f;
            m_vel = QVector3D(
                escape_dir * 2.55f + std::clamp(m_throw_vel.x() * 0.35f, -2.5f, 2.5f),
                4.65f,
                -0.60f);
            m_peak_air_y = m_pos.y() + 0.50f;
            m_air_flip_active = true;
            m_air_flip_angle = 0.0f;
            m_air_flip_speed = -10.8f; // Crisp agile NieR backflip!
            m_body_pitch_vel = 0.0f;
            m_body_roll_vel  = escape_dir * 2.5f;
            m_squash = 1.14f;

            if (m_props.is_ready()) {
                m_props.emit_yorha_shards(m_pos + QVector3D(0.0f, 0.45f, 0.0f), 0.26f, 22);
            }
        }
    }
    // === STATE: PERFECT EVADE DASH / GRAB PERFECT EVADE / DOUBLE-CLICK YORHA EVADE DASH ===
    else if (m_state == CharState::Evade) {
        if (m_grab_evade_mode) {
            // Signature NieR:Automata Grab Perfect Evade: agile side-vault glide -> landing skid -> poised stance!
            m_evade_timer -= dt;
            m_grab_evade_elapsed += dt;
            const float gp = std::clamp(1.0f - m_evade_timer / (std::max)(0.05f, m_evade_duration), 0.0f, 1.0f);

            // Explosive initial vault decelerating organically into staggered skid
            const float eased = 1.0f - std::pow(1.0f - gp, 2.65f);
            const QVector3D prev_p = m_pos;
            const float nx = lerp_f(m_grab_evade_origin.x(), m_grab_evade_target.x(), eased);
            const float nz = lerp_f(m_grab_evade_origin.z(), m_grab_evade_target.z(), eased);
            const float gh = ground_height(nx, nz, m_time);
            const float vault_y = (gp < 0.78f) ? (0.125f * std::sin((gp / 0.78f) * kPi)) : 0.0f;

            m_pos = QVector3D(nx, gh + vault_y, nz);
            const QVector3D step_v = (m_pos - prev_p) / (std::max)(dt, 0.005f);
            m_vel = QVector3D(step_v.x(), 0.0f, step_v.z());

            // Agile yaw: look dynamically along escape during vault, then snap toward cursor/origin on skid!
            float want_yaw = m_evade_target_yaw;
            if (gp > 0.68f) {
                const QVector3D look_pt = (m_has_ground_target && m_cursor_in_widget)
                    ? m_cursor_ground_pos : m_grab_evade_origin;
                const float ldx = look_pt.x() - m_pos.x();
                const float ldz = look_pt.z() - m_pos.z();
                if (ldx * ldx + ldz * ldz > 1e-4f) want_yaw = std::atan2(ldx, ldz);
            }
            m_yaw = wrap_angle(m_yaw + wrap_angle(want_yaw - m_yaw) * (1.0f - std::exp(-16.0f * dt)));

            const float want_pitch = (gp < 0.76f) ? 0.10f : 0.02f;
            const float want_roll  = (gp < 0.76f) ? (-0.12f * m_grab_evade_side) : 0.0f;
            m_body_pitch += (want_pitch - m_body_pitch) * (1.0f - std::exp(-18.0f * dt));
            m_body_roll  += (want_roll  - m_body_roll)  * (1.0f - std::exp(-16.0f * dt));

            // Spawn 3 translucent silver-white YoRHa motion ghost rings + dissolving shards along escape wake!
            m_dash_ghost_accum += dt;
            if (m_dash_ghost_accum >= 0.072f && gp < 0.80f) {
                m_dash_ghost_accum = 0.0f;
                spawn_dash_ghost(m_pos, m_evade_dir);
                if (m_props.is_ready()) {
                    m_props.emit_yorha_shards(m_pos + QVector3D(0.0f, 0.32f, 0.0f), 0.18f, 6);
                }
            }

            // Athletic staggered landing skid with meadow dust puffs
            if (gp >= 0.76f && !m_grab_evade_skid_spawned) {
                m_grab_evade_skid_spawned = true;
                m_squash = 0.90f;
                spawn_ring(m_pos.x(), m_pos.z(), 0.44f);
                if (m_props.is_ready()) {
                    m_props.emit_dust_puffs(m_pos, 0.46f, 8);
                }
            }

            if (m_evade_timer <= 0.0f) {
                m_grab_evade_mode = false;
                m_state = CharState::Grounded;
                m_grab_evade_poise_timer = m_grab_evade_poise_dur;
                m_vel.setX(m_vel.x() * 0.24f);
                m_vel.setZ(m_vel.z() * 0.24f);
                m_vel.setY(0.0f);
                m_pos.setY(ground_height(m_pos.x(), m_pos.z(), m_time));
                // Allow blade to holo-sheath gracefully right as poised stance relaxes (unless aggro is high)
                if (m_aggro < 0.60f) m_sword_hold_timer = 0.52f;
            }
            return;
        }

        if (m_dash_flourish_mode && m_dash_crouch_timer > 0.0f) {
            // Brief coiled crouch impulse before sleek YoRHa dash launch
            m_dash_crouch_timer -= dt;
            m_vel.setX(m_vel.x() * std::exp(-14.0f * dt));
            m_vel.setZ(m_vel.z() * std::exp(-14.0f * dt));
            m_vel.setY(0.0f);
            m_pos.setY(ground_height(m_pos.x(), m_pos.z(), m_time));
            m_yaw = wrap_angle(m_yaw + wrap_angle(m_evade_target_yaw - m_yaw) * (1.0f - std::exp(-22.0f * dt)));
            m_body_pitch += (0.18f - m_body_pitch) * (1.0f - std::exp(-20.0f * dt));
            m_body_roll  += (0.0f  - m_body_roll)  * (1.0f - std::exp(-16.0f * dt));

            if (m_dash_crouch_timer <= 0.0f) {
                m_dash_crouch_timer = 0.0f;
                m_vel.setX(m_evade_dir.x() * m_dash_launch_speed);
                m_vel.setZ(m_evade_dir.y() * m_dash_launch_speed);
                m_squash = 1.10f;
                spawn_ring(m_pos.x(), m_pos.z(), 0.56f);
                spawn_dash_ghost(m_pos, m_evade_dir);
                if (m_props.is_ready()) {
                    m_props.emit_dust_puffs(m_pos, 0.52f, 8);
                    m_props.emit_yorha_shards(m_pos + QVector3D(0.0f, 0.34f, 0.0f), 0.24f, 16);
                }
            }
            return;
        }

        m_evade_timer -= dt;
        const float decay_rate = m_dash_flourish_mode ? 3.8f : 5.8f;
        const float decay = std::exp(-decay_rate * dt);
        m_vel.setX(m_vel.x() * decay);
        m_vel.setZ(m_vel.z() * decay);
        m_vel.setY(0.0f);

        const float next_z = std::clamp(m_pos.z() + m_vel.z() * dt, -10.5f, 4.15f);
        const float max_x  = frustum_half_width_at_z(next_z);
        m_pos.setX(std::clamp(m_pos.x() + m_vel.x() * dt, -max_x, max_x));
        m_pos.setZ(next_z);
        m_pos.setY(ground_height(m_pos.x(), m_pos.z(), m_time));
        m_yaw = wrap_angle(m_yaw + wrap_angle(m_evade_target_yaw - m_yaw) * (1.0f - std::exp(-20.0f * dt)));

        m_body_pitch += (0.14f - m_body_pitch) * (1.0f - std::exp(-18.0f * dt));
        m_body_roll  += (0.0f  - m_body_roll)  * (1.0f - std::exp(-14.0f * dt));

        // Spawn sleek translucent silver-white motion afterimage ghost rings along dash wake!
        if (m_dash_flourish_mode) {
            m_dash_ghost_accum += dt;
            if (m_dash_ghost_accum >= 0.064f && m_evade_timer > 0.06f) {
                m_dash_ghost_accum = 0.0f;
                spawn_dash_ghost(m_pos, m_evade_dir);
                if (m_props.is_ready()) {
                    m_props.emit_yorha_shards(m_pos + QVector3D(0.0f, 0.30f, 0.0f), 0.15f, 4);
                }
            }
            // Arrive smoothly if we reach the clicked spot early
            const float rem_d = std::hypot(m_dash_target.x() - m_pos.x(), m_dash_target.z() - m_pos.z());
            if (rem_d < 0.24f && m_evade_timer > 0.04f) {
                m_evade_timer = 0.0f;
            }
        }
        else if (m_props.is_ready() && m_evade_timer > 0.08f && std::fmod(m_time, 0.06f) < dt) {
            m_props.emit_yorha_shards(m_pos + QVector3D(0.0f, 0.30f, 0.0f), 0.14f, 4);
        }

        if (m_evade_timer <= 0.0f) {
            if (m_dash_flourish_mode) {
                // Arrive cleanly into a graceful Virtuous Contract spin-sheath flourish!
                m_dash_flourish_mode = false;
                m_state = CharState::Grounded;
                m_dash_arrival_flourish_timer = m_dash_arrival_flourish_dur;
                m_dash_sheath_requested = false;
                m_sword_hold_timer = 0.45f;
                m_vel.setX(m_vel.x() * 0.22f);
                m_vel.setZ(m_vel.z() * 0.22f);
                spawn_ring(m_pos.x(), m_pos.z(), 0.34f);
                m_props.clear_slash_trail();
                if (m_props.is_ready()) {
                    m_props.emit_dust_puffs(m_pos, 0.35f, 6);
                }
                return;
            }
            // Turn swiftly back toward cursor and optionally chain straight into counter-slash!
            if (m_evade_chain_counter && m_has_ground_target && m_cursor_in_widget && m_attack_cooldown <= 0.0f) {
                const float d = std::hypot(m_cursor_ground_pos.x() - m_pos.x(), m_cursor_ground_pos.z() - m_pos.z());
                if (d < 1.65f) {
                    start_attack_combo(m_cursor_ground_pos, 2);
                    return;
                }
            }
            m_state = CharState::Grounded;
        }
    }
    // === STATE: 3-HIT VIRTUOUS CONTRACT KATANA COMBO ===
    else if (m_state == CharState::Attack) {
        m_attack_timer += dt;
        const float p = std::clamp(m_attack_timer / (std::max)(0.05f, m_attack_duration), 0.0f, 1.0f);

        // Track live cursor between windups so slashes pursue the mouse aggressively!
        if (m_has_ground_target && m_cursor_in_widget && p < 0.25f) {
            m_attack_target = m_cursor_ground_pos;
            const float dx = m_attack_target.x() - m_pos.x();
            const float dz = m_attack_target.z() - m_pos.z();
            if (dx * dx + dz * dz > 1e-4f) {
                const float want_yaw = std::atan2(dx, dz);
                m_yaw = wrap_angle(m_yaw + wrap_angle(want_yaw - m_yaw) * (1.0f - std::exp(-18.0f * dt)));
            }
        }

        // Lunge impulse during strike window
        float lunge_speed = 0.0f;
        float hop_h = 0.0f;
        if (m_combo_step == 0) {
            lunge_speed = (p > 0.15f && p < 0.50f) ? 2.45f * std::sin((p - 0.15f) / 0.35f * kPi) : 0.0f;
            m_attack_spin_yaw = 0.0f;
        }
        else if (m_combo_step == 1) {
            lunge_speed = (p > 0.12f && p < 0.52f) ? 2.90f * std::sin((p - 0.12f) / 0.40f * kPi) : 0.0f;
            hop_h = (p > 0.20f && p < 0.72f) ? 0.11f * std::sin((p - 0.20f) / 0.52f * kPi) : 0.0f;
            m_attack_spin_yaw = 0.0f;
        }
        else {
            // Hit 3: 360-degree spinning finishing cleave!
            lunge_speed = (p > 0.12f && p < 0.58f) ? 2.60f * std::sin((p - 0.12f) / 0.46f * kPi) : 0.0f;
            hop_h = (p > 0.16f && p < 0.74f) ? 0.16f * std::sin((p - 0.16f) / 0.58f * kPi) : 0.0f;
            const float spin_t = smoothstep_f(0.16f, 0.74f, p);
            m_attack_spin_yaw = spin_t * 2.0f * kPi;
        }

        const QVector2D fwd(std::sin(m_yaw), std::cos(m_yaw));
        m_vel.setX(fwd.x() * lunge_speed);
        m_vel.setZ(fwd.y() * lunge_speed);
        m_vel.setY(0.0f);

        const float next_z = std::clamp(m_pos.z() + m_vel.z() * dt, -10.5f, 4.15f);
        const float max_x  = frustum_half_width_at_z(next_z);
        m_pos.setX(std::clamp(m_pos.x() + m_vel.x() * dt, -max_x, max_x));
        m_pos.setZ(next_z);
        m_pos.setY(ground_height(m_pos.x(), m_pos.z(), m_time) + hop_h);

        m_body_pitch += (0.0f - m_body_pitch) * (1.0f - std::exp(-14.0f * dt));
        m_body_roll  += (0.0f - m_body_roll)  * (1.0f - std::exp(-14.0f * dt));

        // Transition to next combo hit or finish cleanly
        if (p >= 1.0f) {
            const float dist_to_cur = (m_has_ground_target && m_cursor_in_widget)
                ? std::hypot(m_cursor_ground_pos.x() - m_pos.x(), m_cursor_ground_pos.z() - m_pos.z())
                : 99.0f;
            const bool can_chain = (m_combo_step + 1 < m_combo_max_hits) && (dist_to_cur < 2.25f || m_combo_max_hits == 3);
            if (can_chain) {
                m_combo_step++;
                m_attack_timer = 0.0f;
                m_attack_duration = (m_combo_step == 1) ? 0.44f : 0.56f;
                m_attack_hit_sparked = false;
                m_attack_spin_yaw = 0.0f;
                m_props.clear_slash_trail();
            }
            else {
                m_state = CharState::Grounded;
                m_attack_spin_yaw = 0.0f;
                m_attack_cooldown = 0.85f;
                m_sword_hold_timer = 2.6f;
            }
        }
    }
    // === STATE: AIRBORNE ===
    else if (m_state == CharState::Airborne) {
        constexpr float kGravity = -25.5f;
        m_vel.setY(m_vel.y() + kGravity * dt);
        m_vel.setX(m_vel.x() * std::exp(-0.14f * dt));
        m_vel.setZ(m_vel.z() * std::exp(-0.14f * dt));

        m_pos += m_vel * dt;
        m_peak_air_y = (std::max)(m_peak_air_y, m_pos.y());

        if (m_air_flip_active) {
            m_air_flip_angle += m_air_flip_speed * dt;
            if (std::abs(m_air_flip_angle) >= 2.0f * kPi) {
                m_air_flip_active = false;
                m_air_flip_angle = 0.0f;
            }
        }

        const float max_x = frustum_half_width_at_z(m_pos.z());
        if (m_pos.x() > max_x) {
            m_pos.setX(max_x);
            m_vel.setX(-std::abs(m_vel.x()) * 0.58f);
            m_body_roll_vel -= 3.8f;
        }
        else if (m_pos.x() < -max_x) {
            m_pos.setX(-max_x);
            m_vel.setX(std::abs(m_vel.x()) * 0.58f);
            m_body_roll_vel += 3.8f;
        }

        if (m_pos.z() < -10.0f) {
            m_pos.setZ(-10.0f);
            m_vel.setZ(std::abs(m_vel.z()) * 0.55f);
        }
        else if (m_pos.z() > 4.05f) {
            m_pos.setZ(4.05f);
            m_vel.setZ(-std::abs(m_vel.z()) * 0.55f);
        }

        if (m_pos.y() > 4.5f) {
            m_pos.setY(4.5f);
            if (m_vel.y() > 0.0f) m_vel.setY(-m_vel.y() * 0.22f);
        }

        const float horiz_speed = std::sqrt(m_vel.x() * m_vel.x() + m_vel.z() * m_vel.z());
        if (horiz_speed > 0.45f) {
            const float travel_yaw = std::atan2(m_vel.x(), m_vel.z());
            m_yaw = wrap_angle(m_yaw + wrap_angle(travel_yaw - m_yaw) * (1.0f - std::exp(-3.6f * dt)));
        }
        const float target_air_pitch = std::clamp(horiz_speed * 0.07f - m_vel.y() * 0.036f, -0.58f, 0.78f);
        m_body_pitch_vel += ((target_air_pitch - m_body_pitch) * 14.0f - 3.4f * m_body_pitch_vel) * dt;
        m_body_roll_vel  += ((0.0f - m_body_roll) * 10.0f - 3.2f * m_body_roll_vel) * dt;
        m_body_pitch = std::clamp(m_body_pitch + m_body_pitch_vel * dt, -1.10f, 1.15f);
        m_body_roll  = std::clamp(m_body_roll  + m_body_roll_vel  * dt, -1.05f, 1.05f);

        const float gh = ground_height(m_pos.x(), m_pos.z(), m_time);
        if (m_pos.y() <= gh) {
            const float impact = -m_vel.y();
            const float fall_h = (std::max)(0.0f, m_peak_air_y - gh);
            m_pos.setY(gh);

            if (impact > 9.5f) {
                m_cam_shake_amp = (std::max)(m_cam_shake_amp, 0.075f);
                m_cam_jolt_y    = -0.075f;
                m_hitstop_timer = 0.045f;
                update_camera_matrices();
                m_shock_pos = QVector2D(m_pos.x(), m_pos.z());
                m_shock_age = 0.0f;
                m_shock_strength = 1.0f;
                spawn_ring(m_pos.x(), m_pos.z(), 1.0f);
                if (m_props.is_ready()) m_props.emit_dust_puffs(m_pos, 1.0f, 16);

                m_vel.setY(impact * 0.22f);
                m_vel.setX(m_vel.x() * 0.52f);
                m_vel.setZ(m_vel.z() * 0.52f);
                m_peak_air_y = gh + 0.5f;
                m_squash = 0.72f;
                m_air_flip_active = false;
                m_air_flip_angle = 0.0f;
            }
            else {
                trigger_heavy_impact(impact, fall_h);
            }
        }
    }
    // === STATE: LANDING ===
    else if (m_state == CharState::Landing) {
        m_landing_timer -= dt;
        const float slide_decay = std::exp(-10.5f * dt);
        m_vel.setX(m_vel.x() * slide_decay);
        m_vel.setZ(m_vel.z() * slide_decay);
        const float next_z = std::clamp(m_pos.z() + m_vel.z() * dt, -10.5f, 4.15f);
        const float max_x  = frustum_half_width_at_z(next_z);
        m_pos.setX(std::clamp(m_pos.x() + m_vel.x() * dt, -max_x, max_x));
        m_pos.setZ(next_z);
        m_pos.setY(ground_height(m_pos.x(), m_pos.z(), m_time));

        m_body_pitch += (0.0f - m_body_pitch) * (1.0f - std::exp(-12.0f * dt));
        m_body_roll  += (0.0f - m_body_roll)  * (1.0f - std::exp(-12.0f * dt));

        if (m_landing_timer <= 0.0f) {
            m_landing_timer = 0.0f;
            m_state = CharState::Grounded;
        }
    }

    // Smooth angular velocity tracker for skirt & body banking (clamped to prevent spring whiplash)
    const float raw_yaw_vel = std::clamp(wrap_angle(m_yaw - m_prev_yaw) / (std::max)(dt, 0.005f), -12.0f, 12.0f);
    m_yaw_vel += (raw_yaw_vel - m_yaw_vel) * (1.0f - std::exp(-12.0f * dt));
}

void welcome_3d_widget::update_pod_and_sword(float dt) {
    // 1. Virtuous Contract holo-swap timer & glow decay
    m_sword_glow *= std::exp(-4.5f * dt);
    if (m_sword_hold_timer > 0.0f && m_state != CharState::Attack) {
        m_sword_hold_timer = (std::max)(0.0f, m_sword_hold_timer - dt);
        if (m_sword_hold_timer <= 0.0f && m_sword_target_hand && m_aggro < 0.55f) {
            request_sword_in_hand(false, 0.0f);
        }
    }
    if (m_sword_swap_t > 0.0f) {
        const float prev_t = m_sword_swap_t;
        m_sword_swap_t += dt * 4.8f; // ~0.21s crisp YoRHa teleport
        if (prev_t < 0.5f && m_sword_swap_t >= 0.5f) {
            m_sword_in_hand = m_sword_target_hand;
            m_sword_glow = 1.0f;
            if (m_props.is_ready()) {
                const QMatrix4x4 cm = build_character_model_matrix();
                const QMatrix4x4 km = compute_katana_world_matrix(cm, m_sword_in_hand);
                m_props.emit_yorha_shards(km.map(QVector3D(0.0f, 0.58f, 0.0f)), 0.18f, 14);
            }
        }
        if (m_sword_swap_t >= 1.0f) {
            m_sword_swap_t = 0.0f;
        }
    }

    // 1b. Seated Meadow Rest: smooth YoRHa holo transfer of Virtuous Contract to/from planted meadow stance
    const float med_k_sword = smoothstep_f(0.0f, 1.0f, m_rest_meditate_t);
    const bool want_planted = (m_state == CharState::Grounded && med_k_sword > 0.36f && !m_sword_in_hand && !m_sword_target_hand);
    if (want_planted != m_rest_sword_target && m_rest_sword_swap_t <= 0.0f) {
        m_rest_sword_target = want_planted;
        if (m_rest_sword_planted != m_rest_sword_target) {
            m_rest_sword_swap_t = 0.001f;
            m_sword_glow = (std::max)(m_sword_glow, 0.68f);
        }
    }
    if (m_rest_sword_swap_t > 0.0f) {
        const float prev_rt = m_rest_sword_swap_t;
        m_rest_sword_swap_t += dt * 3.6f;
        if (prev_rt < 0.5f && m_rest_sword_swap_t >= 0.5f) {
            m_rest_sword_planted = m_rest_sword_target;
            m_sword_glow = (std::max)(m_sword_glow, 0.78f);
            if (m_props.is_ready()) {
                const QMatrix4x4 cm = build_character_model_matrix();
                const QMatrix4x4 km = compute_katana_world_matrix(cm, false);
                m_props.emit_yorha_shards(km.map(QVector3D(0.0f, 0.45f, 0.0f)), 0.14f, 10);
            }
        }
        if (m_rest_sword_swap_t >= 1.0f) {
            m_rest_sword_swap_t = 0.0f;
        }
    }

    // 1c. Double-Click Evade Dash arrival spin-sheath flourish: crisp luminous crescent + smooth holo-sheath
    if (m_state == CharState::Grounded && m_dash_arrival_flourish_timer > 0.0f) {
        const float fp = 1.0f - std::clamp(m_dash_arrival_flourish_timer / (std::max)(0.05f, m_dash_arrival_flourish_dur), 0.0f, 1.0f);
        if (m_sword_in_hand && fp >= 0.08f && fp <= 0.54f && m_props.is_ready()) {
            const QMatrix4x4 cm = build_character_model_matrix();
            const QMatrix4x4 km = compute_katana_world_matrix(cm, true);
            const float env = std::sin(((fp - 0.08f) / 0.46f) * kPi);
            m_props.push_slash_sample(
                km.map(welcome_3d_props::katana_blade_base_local()),
                km.map(welcome_3d_props::katana_blade_tip_local()),
                0.35f + 0.42f * env, 0.22f);
            m_sword_glow = (std::max)(m_sword_glow, 0.48f * env);
        }
        if (fp >= 0.62f && !m_dash_sheath_requested) {
            m_dash_sheath_requested = true;
            request_sword_in_hand(false, 0.0f);
        }
    }

    // 2. Push real-time world-space slash ribbon samples & combat hit sparks during active sword swings!
    if (m_state == CharState::Attack && m_sword_in_hand && m_props.is_ready()) {
        const float p = std::clamp(m_attack_timer / (std::max)(0.05f, m_attack_duration), 0.0f, 1.0f);
        const float s_start = (m_combo_step == 2) ? 0.16f : 0.22f;
        const float s_end   = (m_combo_step == 2) ? 0.78f : 0.64f;
        if (p >= s_start && p <= s_end) {
            const QMatrix4x4 cm = build_character_model_matrix();
            const QMatrix4x4 km = compute_katana_world_matrix(cm, true);
            const QVector3D base_w = km.map(welcome_3d_props::katana_blade_base_local());
            const QVector3D tip_w  = km.map(welcome_3d_props::katana_blade_tip_local());
            const float env = std::sin(((p - s_start) / (s_end - s_start)) * kPi);
            m_props.push_slash_sample(base_w, tip_w, 0.55f + 0.55f * env, (m_combo_step == 2) ? 0.34f : 0.25f);
            m_sword_glow = (std::max)(m_sword_glow, 0.65f + 0.35f * env);

            // Impact spark burst & crisp micro camera punch at apex of each swing!
            const float apex = (m_combo_step == 2) ? 0.56f : 0.44f;
            if (!m_attack_hit_sparked && p >= apex) {
                m_attack_hit_sparked = true;
                const QVector3D fwd_dir(std::sin(m_yaw), 0.28f, std::cos(m_yaw));
                m_props.emit_slash_sparks(tip_w, fwd_dir, (m_combo_step == 2) ? 26 : 16);
                m_cam_shake_amp = (std::max)(m_cam_shake_amp, (m_combo_step == 2) ? 0.028f : 0.014f);
                update_camera_matrices();

                if (m_combo_step == 2) {
                    // Finishing 360 cleave blasts a subtle grass shockwave & dust ring!
                    m_shock_pos = QVector2D(m_pos.x(), m_pos.z());
                    m_shock_age = 0.0f;
                    m_shock_strength = 0.58f;
                    spawn_ring(m_pos.x(), m_pos.z(), 0.55f);
                    m_props.emit_yorha_shards(m_pos + QVector3D(0.0f, 0.36f, 0.0f), 0.26f, 16);
                }
                else if (m_combo_step == 1 && m_pod_bolt_cooldown <= 0.0f) {
                    // Synchronized Pod 042 support fire!
                    const QMatrix4x4 pm = compute_pod_world_matrix();
                    m_props.emit_pod_bolt(pm.map(welcome_3d_props::pod_muzzle_local()),
                                          m_attack_target + QVector3D(0.0f, 0.12f, 0.0f));
                    m_pod_bolt_cooldown = 0.45f;
                }
            }
        }
    }

    // 3. Companion Drone Pod 042 Spring-Follow, Hover Bob & Tactical Support AI
    if (m_pod_bolt_cooldown > 0.0f) m_pod_bolt_cooldown = (std::max)(0.0f, m_pod_bolt_cooldown - dt);

    const float cy = std::cos(m_yaw);
    const float sy = std::sin(m_yaw);
    const float med_pod = smoothstep_f(0.0f, 1.0f, m_rest_meditate_t);
    // Hover behind and slightly above 2B's left shoulder, drifting gently down beside her during meadow meditation
    QVector3D rel_home = lerp_v3(QVector3D(0.36f, 0.58f, -0.22f),
                                 QVector3D(0.38f, 0.37f,  0.08f), med_pod);
    if (m_state == CharState::Grabbed) {
        // Panic orbit closer to 2B when she's grabbed!
        rel_home = QVector3D(
            0.38f * std::cos(m_time * 3.2f) + 0.16f,
            0.52f + 0.08f * std::sin(m_time * 5.0f),
            0.18f * std::sin(m_time * 3.2f));
    }
    else if (m_idle_quirk == IdleQuirk::PodGlance) {
        // Drift affectionately slightly forward into her glance!
        rel_home = QVector3D(0.38f, 0.56f, 0.06f);
    }

    // Orbiting pale-gold YoRHa data motes around Pod's holographic scanner ring during meadow rest
    if (med_pod > 0.55f && m_props.is_ready()) {
        m_pod_holo_mote_accum += dt;
        if (m_pod_holo_mote_accum >= 0.34f) {
            m_pod_holo_mote_accum = 0.0f;
            m_props.emit_meditation_motes(m_pod_pos + QVector3D(0.0f, -0.10f, 0.0f), 0.21f, 2);
        }
    }
    else {
        m_pod_holo_mote_accum = 0.0f;
    }

    // Figure-8 gentle thruster hover drift (calmer amplitude while resting)
    const float hover_scale = lerp_f(1.0f, 0.55f, med_pod);
    const QVector3D fig8(
        0.045f * hover_scale * std::sin(m_time * 1.45f),
        0.036f * hover_scale * std::sin(m_time * 2.35f),
        0.030f * hover_scale * std::cos(m_time * 1.45f));

    QVector3D desired_pod(
        m_pos.x() + rel_home.x() * cy + rel_home.z() * sy + fig8.x(),
        m_pos.y() + rel_home.y() + fig8.y(),
        m_pos.z() - rel_home.x() * sy + rel_home.z() * cy + fig8.z());
    const float pod_gh = ground_height(desired_pod.x(), desired_pod.z(), m_time);
    desired_pod.setY((std::max)(desired_pod.y(), pod_gh + 0.34f));

    // Critically damped 3D spring follow
    const float k_pod = (m_state == CharState::Grabbed) ? 38.0f : 18.0f;
    const float d_pod = (m_state == CharState::Grabbed) ? 8.8f  : 6.2f;
    const QVector3D pod_acc = (desired_pod - m_pod_pos) * k_pod - m_pod_vel * d_pod;
    m_pod_vel += pod_acc * dt;
    m_pod_pos += m_pod_vel * dt;

    // Alert level & scanning target
    float target_alert = 0.0f;
    float target_scan = 0.0f;
    if (m_state == CharState::Grabbed) {
        target_alert = 1.0f;
        target_scan = 0.85f;
        m_pod_scan_target = m_pos + QVector3D(0.0f, 0.78f, 0.04f); // Lock onto cursor holding 2B!
        if (m_grab_time > 0.75f && m_pod_bolt_cooldown <= 0.0f && m_props.is_ready()) {
            const QMatrix4x4 pm = compute_pod_world_matrix();
            m_props.emit_pod_bolt(pm.map(welcome_3d_props::pod_muzzle_local()), m_pod_scan_target);
            m_pod_bolt_cooldown = 0.65f;
        }
    }
    else if (m_grab_evade_mode || m_pod_evade_reticle_timer > 0.12f) {
        // Pod 042 snaps into brief tactical alert & locks beam onto the cursor spot she dodged from!
        const float ret_fade = m_grab_evade_mode
            ? 1.0f
            : smoothstep_f(0.12f, 0.65f, m_pod_evade_reticle_timer / (std::max)(0.05f, m_pod_evade_reticle_dur));
        target_alert = 0.90f * ret_fade;
        target_scan  = 0.86f * ret_fade;
        m_pod_scan_target = m_pod_evade_reticle_pos;
    }
    else if (m_state == CharState::Attack || m_state == CharState::Evade) {
        target_alert = 0.85f;
        target_scan = 0.55f;
        m_pod_scan_target = m_attack_target + QVector3D(0.0f, 0.08f, 0.0f);
    }
    else if (m_cursor_in_widget && m_has_ground_target) {
        target_alert = std::clamp(m_aggro * 0.75f, 0.0f, 0.75f);
        // Subtle ambient scan pulse when cursor rests nearby on meadow
        const float cd = std::hypot(m_cursor_ground_pos.x() - m_pos.x(), m_cursor_ground_pos.z() - m_pos.z());
        const float pulse = smoothstep_f(0.45f, 0.85f, 0.5f + 0.5f * std::sin(m_time * 0.95f));
        target_scan = (cd < 2.2f ? 0.32f * pulse : 0.0f) + m_aggro * 0.28f;
        m_pod_scan_target = m_cursor_ground_pos + QVector3D(0.0f, 0.04f, 0.0f);
    }
    else {
        m_pod_scan_target = m_pos + QVector3D(std::sin(m_yaw) * 1.4f, 0.30f, std::cos(m_yaw) * 1.4f);
    }

    m_pod_alert += (target_alert - m_pod_alert) * (1.0f - std::exp(-7.5f * dt));
    m_pod_scan_intensity += (target_scan - m_pod_scan_intensity) * (1.0f - std::exp(-8.0f * dt));

    // Smooth optic aim toward scan target
    const QVector3D to_scan = m_pod_scan_target - m_pod_pos;
    const float horiz_s = std::hypot(to_scan.x(), to_scan.z());
    if (horiz_s > 0.05f) {
        const float want_pyaw = std::atan2(to_scan.x(), to_scan.z());
        const float want_ppitch = std::clamp(std::atan2(-to_scan.y(), horiz_s), -0.58f, 0.65f);
        m_pod_yaw   = wrap_angle(m_pod_yaw + wrap_angle(want_pyaw - m_pod_yaw) * (1.0f - std::exp(-7.5f * dt)));
        m_pod_pitch += (want_ppitch - m_pod_pitch) * (1.0f - std::exp(-7.5f * dt));
    }
}

void welcome_3d_widget::update_pose(float dt) {
    Pose target{};
    const float t = m_time;

    // Natural 20-bone relaxed baseline
    target.rot[BoneLClavicle] = QVector3D(0.00f, 0.00f, -0.06f);
    target.rot[BoneLUpperArm] = QVector3D(0.04f, 0.00f, -1.16f);
    target.rot[BoneLForearm]  = QVector3D(0.00f, -0.26f, 0.00f);
    target.rot[BoneLHand]     = QVector3D(0.00f, 0.00f, -0.14f);
    target.rot[BoneRClavicle] = QVector3D(0.00f, 0.00f,  0.06f);
    target.rot[BoneRUpperArm] = QVector3D(0.04f, 0.00f,  1.16f);
    target.rot[BoneRForearm]  = QVector3D(0.00f,  0.26f, 0.00f);
    target.rot[BoneRHand]     = QVector3D(0.00f, 0.00f,  0.14f);

    // Expressive gaze split naturally 40% Neck / 60% Head
    float look_yaw = -0.10f + 0.05f * std::sin(t * 0.52f);
    float look_pitch = -0.03f;
    if (m_cursor_in_widget && m_has_ground_target && m_rest_meditate_t < 0.25f) {
        const QVector3D head_pos = m_pos + QVector3D(0.0f, 1.72f * kCharScale, 0.0f);
        const QVector3D to_target = m_cursor_ground_pos - head_pos;
        const float horiz = std::hypot(to_target.x(), to_target.z());
        if (horiz > 0.06f) {
            const float world_yaw = std::atan2(to_target.x(), to_target.z());
            look_yaw = std::clamp(wrap_angle(world_yaw - m_yaw), -0.82f, 0.82f);
            look_pitch = std::clamp(std::atan2(-to_target.y(), horiz) * 0.45f, -0.32f, 0.36f);
        }
    }

    // Direct head-turn up toward Pod 042 whenever the user clicks Pod!
    float pod_look_blend = 0.0f;
    float pod_look_yaw = 0.0f;
    float pod_look_pitch = 0.0f;
    if (m_look_at_pod_timer > 0.0f) {
        const float lp = 1.0f - std::clamp(m_look_at_pod_timer / (std::max)(0.05f, m_look_at_pod_duration), 0.0f, 1.0f);
        pod_look_blend = smoothstep_f(0.0f, 0.16f, lp) * (1.0f - smoothstep_f(0.70f, 1.0f, lp));
        const float head_h = (1.72f + m_cur_pose.pelvis_y) * kCharScale;
        const QVector3D head_pos = m_pos + QVector3D(0.0f, head_h, 0.0f);
        const QVector3D to_pod = m_pod_pos - head_pos;
        const float horiz_p = std::hypot(to_pod.x(), to_pod.z());
        if (horiz_p > 0.04f) {
            pod_look_yaw   = std::clamp(wrap_angle(std::atan2(to_pod.x(), to_pod.z()) - m_yaw), -0.88f, 0.88f);
            pod_look_pitch = std::clamp(std::atan2(-to_pod.y(), horiz_p) * 0.72f, -0.46f, 0.24f);
        }
        look_yaw   = lerp_f(look_yaw,   pod_look_yaw,   pod_look_blend);
        look_pitch = lerp_f(look_pitch, pod_look_pitch, pod_look_blend);
    }

    // Meadow wind oscillation synced directly with kGrassVertSrc wind wave
    const float grass_wphase = m_pos.x() * 0.65f - m_pos.z() * 0.48f + t * 1.45f;
    const float grass_wind   = std::sin(grass_wphase) * 0.65f + std::cos(grass_wphase * 0.52f + 1.1f) * 0.35f;

    float blend_rate = 13.0f;

    // === 1. GROUNDED: NATURAL IDLE + QUIRKS + 20-BONE WALK / NIER SPRINT ===
    if (m_state == CharState::Grounded) {
        const float speed = std::hypot(m_vel.x(), m_vel.z());
        const float walk_t = smoothstep_f(0.06f, 0.85f, speed);
        const float run_t  = smoothstep_f(0.85f, 1.95f, speed);
        const float idle_t = 1.0f - walk_t;

        if (walk_t > 0.01f) {
            m_stride_phase += dt * (2.65f + speed * 4.35f);
        }
        const float s  = std::sin(m_stride_phase);
        const float c  = std::cos(m_stride_phase);
        const float s_wrist = std::sin(m_stride_phase - 0.65f); // Phase-lagged wrist flow!
        const float breathe = std::sin(t * 1.85f);
        const float sway    = std::sin(t * 0.72f);

        const float leg_amp = lerp_f(0.32f, 0.82f, run_t) * walk_t;

        // Pelvis: contrapposto idle shift + athletic double-frequency bounce & hip drop in stride
        target.pelvis_y = (0.018f + 0.038f * run_t) * std::abs(c) * walk_t - 0.042f * run_t;
        target.rot[BonePelvis] = QVector3D(
            0.035f * run_t,
            0.045f * idle_t + 0.15f * s * walk_t,
            0.025f * sway * idle_t + 0.055f * s * walk_t);

        // SpineLower + Chest: real human S-curve breathing & true counter-rotation against pelvis!
        target.rot[BoneSpineLower] = QVector3D(
            0.015f + 0.014f * breathe * idle_t + 0.05f * walk_t + 0.13f * run_t,
            -0.03f * idle_t - 0.10f * s * walk_t,
            -0.022f * sway * idle_t - 0.025f * s * walk_t);

        target.rot[BoneChest] = QVector3D(
            0.015f + 0.018f * breathe * idle_t + 0.04f * walk_t + 0.14f * run_t,
            -0.025f * idle_t - 0.17f * s * walk_t,
            -0.012f * sway * idle_t - 0.028f * s * walk_t);

        // Neck + Head: smooth stabilized gaze with counter-compensation for forward sprint lean
        const float gaze_comp_x = -0.05f * walk_t - 0.20f * run_t;
        const float gaze_comp_y = 0.15f * s * walk_t;
        target.rot[BoneNeck] = QVector3D(
            (look_pitch * 0.42f + gaze_comp_x * 0.48f) + 0.010f * breathe * idle_t,
            look_yaw * 0.40f * (1.0f - 0.25f * run_t) + gaze_comp_y * 0.45f,
            0.016f * sway * idle_t);
        target.rot[BoneHead] = QVector3D(
            (look_pitch * 0.58f + gaze_comp_x * 0.52f) + 0.012f * breathe * idle_t,
            look_yaw * 0.60f * (1.0f - 0.25f * run_t) + gaze_comp_y * 0.55f,
            0.020f * std::sin(t * 0.92f) * idle_t);

        // Clavicles + Arms + Wrists: natural counter-swing, inward chest cross, flowing wrists!
        const float arm_swing = leg_amp * 0.86f;
        const float l_fwd = (std::max)(0.0f, -s) * walk_t;
        const float r_fwd = (std::max)(0.0f,  s) * walk_t;

        target.rot[BoneLClavicle] = QVector3D(
            0.0f,
            0.13f * s * walk_t,
            -0.06f + 0.018f * breathe * idle_t + 0.05f * l_fwd * run_t);
        target.rot[BoneLUpperArm] = QVector3D(
            0.04f * idle_t + s * arm_swing,
            -0.14f * l_fwd * (0.5f + 0.5f * run_t), // Natural inward swing across torso
            -1.16f + 0.020f * breathe * idle_t + 0.12f * run_t);
        target.rot[BoneLForearm] = QVector3D(
            0.0f,
            -(0.26f + 0.46f * walk_t + 0.44f * run_t + 0.26f * l_fwd),
            0.0f);
        target.rot[BoneLHand] = QVector3D(
            0.0f,
            0.10f * s_wrist * walk_t,
            -0.14f - 0.14f * s_wrist * walk_t);

        if (m_sword_in_hand) {
            // Iconic NieR: Automata weapon-drawn posture! Katana held swept back-right beside hip!
            target.rot[BoneRClavicle] = QVector3D(0.0f, -0.14f - 0.06f * run_t, 0.04f);
            target.rot[BoneRUpperArm] = QVector3D(
                0.28f + 0.34f * run_t + 0.08f * s * walk_t,
                -0.22f - 0.18f * run_t,
                0.88f + 0.12f * idle_t);
            target.rot[BoneRForearm]  = QVector3D(0.0f, 0.34f + 0.14f * idle_t, 0.0f);
            target.rot[BoneRHand]     = QVector3D(0.0f, -0.18f, 0.28f + 0.10f * run_t);
        }
        else {
            target.rot[BoneRClavicle] = QVector3D(
                0.0f,
                -0.13f * s * walk_t,
                0.06f - 0.018f * breathe * idle_t - 0.05f * r_fwd * run_t);
            target.rot[BoneRUpperArm] = QVector3D(
                0.04f * idle_t - s * arm_swing,
                0.14f * r_fwd * (0.5f + 0.5f * run_t),
                1.16f - 0.020f * breathe * idle_t - 0.12f * run_t);
            target.rot[BoneRForearm] = QVector3D(
                0.0f,
                0.26f + 0.46f * walk_t + 0.44f * run_t + 0.26f * r_fwd,
                0.0f);
            target.rot[BoneRHand] = QVector3D(
                0.0f,
                -0.10f * s_wrist * walk_t,
                0.14f - 0.14f * s_wrist * walk_t);
        }

        // Legs + Exact Y=0.675 Knees + Stiletto Ankle Roll (heel-strike dorsiflexion -> toe-off push!)
        const float l_thigh_x = -0.04f * idle_t - s * leg_amp - 0.10f * run_t;
        const float r_thigh_x =  0.02f * idle_t + s * leg_amp - 0.10f * run_t;
        const float l_shin_x  = (std::max)(0.05f, ( c * 0.56f + 0.48f) * leg_amp * 1.36f) + 0.05f * idle_t;
        const float r_shin_x  = (std::max)(0.05f, (-c * 0.56f + 0.48f) * leg_amp * 1.36f) + 0.03f * idle_t;
        // Ankle: when leg swings forward (s > 0 -> l_thigh forward), dorsiflex (-0.28); when pushing back (s < 0), plantarflex (+0.42)!
        const float l_foot_x  = (-0.30f * (std::max)(0.0f, s) + 0.42f * (std::max)(0.0f, -s)) * walk_t * (0.6f + 0.4f * run_t);
        const float r_foot_x  = (-0.30f * (std::max)(0.0f, -s) + 0.42f * (std::max)(0.0f, s)) * walk_t * (0.6f + 0.4f * run_t);

        target.rot[BoneLThigh] = QVector3D(l_thigh_x, 0.0f,  0.028f * idle_t);
        target.rot[BoneRThigh] = QVector3D(r_thigh_x, 0.0f, -0.028f * idle_t);
        target.rot[BoneLShin]  = QVector3D(l_shin_x,  0.0f, 0.0f);
        target.rot[BoneRShin]  = QVector3D(r_shin_x,  0.0f, 0.0f);
        target.rot[BoneLFoot]  = QVector3D(l_foot_x,  0.0f, 0.0f);
        target.rot[BoneRFoot]  = QVector3D(r_foot_x,  0.0f, 0.0f);

        // Phase A (~3.5s idle): Vigilant breathing, gentle foot-to-foot weight shift, slow meadow glances & wind sway
        const float med_k = smoothstep_f(0.0f, 1.0f, m_rest_meditate_t) * idle_t;
        const float vig_k = smoothstep_f(0.0f, 1.0f, m_idle_vigilant_t) * idle_t * (1.0f - med_k);
        if (vig_k > 0.005f) {
            const float slow_br  = std::sin(t * 1.38f);
            const float w_shift  = std::sin(t * 0.44f); // smooth contrapposto shift between left & right foot
            const float glance_w = smoothstep_f(0.58f, 0.94f, 0.5f + 0.5f * std::sin(t * 0.36f - 0.8f));
            const float glance_dir = (std::sin(t * 0.18f) >= 0.0f) ? 1.0f : -0.75f; // toward Pod (+Y) or drifting petals (-Y)

            target.pelvis_y -= 0.014f * std::abs(w_shift) * vig_k;
            target.rot[BonePelvis]     += QVector3D(0.010f * vig_k, 0.055f * w_shift * vig_k, 0.036f * w_shift * vig_k);
            target.rot[BoneSpineLower] += QVector3D(0.012f * slow_br * vig_k, -0.045f * w_shift * vig_k, -0.030f * w_shift * vig_k);
            target.rot[BoneChest]      += QVector3D(0.018f * slow_br * vig_k, -0.035f * w_shift * vig_k, -0.018f * w_shift * vig_k);

            if (pod_look_blend < 0.1f && m_idle_quirk == IdleQuirk::None) {
                target.rot[BoneNeck] += QVector3D(-0.04f * glance_w * vig_k, 0.16f * glance_dir * glance_w * vig_k, 0.014f * grass_wind * vig_k);
                target.rot[BoneHead] += QVector3D(-0.06f * glance_w * vig_k, 0.24f * glance_dir * glance_w * vig_k, 0.022f * grass_wind * vig_k);
            }

            // Weight-bearing leg stays composed; unloaded leg softens its knee slightly (strictly positive Shin.x!)
            const float l_relax = (std::max)(0.0f, -w_shift) * vig_k;
            const float r_relax = (std::max)(0.0f,  w_shift) * vig_k;
            target.rot[BoneLThigh] += QVector3D(-0.08f * l_relax, 0.0f,  0.025f * l_relax);
            target.rot[BoneLShin]  += QVector3D( 0.12f * l_relax, 0.0f,  0.0f);
            target.rot[BoneLFoot]  += QVector3D(-0.04f * l_relax, 0.0f,  0.0f);
            target.rot[BoneRThigh] += QVector3D(-0.08f * r_relax, 0.0f, -0.025f * r_relax);
            target.rot[BoneRShin]  += QVector3D( 0.12f * r_relax, 0.0f,  0.0f);
            target.rot[BoneRFoot]  += QVector3D(-0.04f * r_relax, 0.0f,  0.0f);
        }

        // Apply calm idle personality quirks when standing still
        if (m_idle_quirk != IdleQuirk::None && idle_t > 0.7f && med_k < 0.2f) {
            const float qp = std::clamp(m_quirk_timer / (std::max)(0.1f, m_quirk_duration), 0.0f, 1.0f);
            const float env = smoothstep_f(0.0f, 0.22f, qp) * (1.0f - smoothstep_f(0.76f, 1.0f, qp)) * idle_t * (1.0f - med_k);
            if (m_idle_quirk == IdleQuirk::PodGlance) {
                target.rot[BoneChest].setY(target.rot[BoneChest].y() + 0.14f * env);
                target.rot[BoneNeck].setY(target.rot[BoneNeck].y() + 0.24f * env);
                target.rot[BoneHead].setY(target.rot[BoneHead].y() + 0.34f * env);
                target.rot[BoneHead].setX(target.rot[BoneHead].x() - 0.14f * env);
                target.rot[BoneHead].setZ(0.08f * env);
            }
            else if (m_idle_quirk == IdleQuirk::HairBrush) {
                // Graceful left hand brush up toward hair bob / blindfold edge
                const float brush = std::sin(qp * kPi * 3.0f) * 0.08f;
                target.rot[BoneLClavicle] = lerp_v3(target.rot[BoneLClavicle], QVector3D(0.0f, -0.08f, 0.10f), env);
                target.rot[BoneLUpperArm] = lerp_v3(target.rot[BoneLUpperArm], QVector3D(-0.55f, -0.42f, -0.22f), env);
                target.rot[BoneLForearm]  = lerp_v3(target.rot[BoneLForearm],  QVector3D(0.0f, -1.68f + brush, 0.18f), env);
                target.rot[BoneLHand]     = lerp_v3(target.rot[BoneLHand],     QVector3D(0.0f, -0.22f, -0.35f + brush), env);
                target.rot[BoneHead]     += QVector3D(0.06f * env, -0.14f * env, -0.12f * env);
            }
            else if (m_idle_quirk == IdleQuirk::SwordFlourish && m_sword_in_hand) {
                const float twirl = std::sin(qp * kPi * 2.0f);
                target.rot[BoneChest].setY(target.rot[BoneChest].y() + 0.16f * env);
                target.rot[BoneRClavicle] = lerp_v3(target.rot[BoneRClavicle], QVector3D(0.0f, 0.14f, -0.06f), env);
                target.rot[BoneRUpperArm] = lerp_v3(target.rot[BoneRUpperArm], QVector3D(-0.35f, 0.45f, 0.62f), env);
                target.rot[BoneRForearm]  = lerp_v3(target.rot[BoneRForearm],  QVector3D(0.0f, 0.85f, 0.0f), env);
                target.rot[BoneRHand]     = lerp_v3(target.rot[BoneRHand],     QVector3D(0.45f * twirl, 0.25f, -0.20f), env);
                target.rot[BoneHead]     += QVector3D(0.10f * env, -0.22f * env, 0.0f);
            }
        }

        // Graceful post-Evade-Dash Virtuous Contract spin-sheath flourish on arrival
        if (m_dash_arrival_flourish_timer > 0.0f) {
            const float fp = 1.0f - std::clamp(m_dash_arrival_flourish_timer / (std::max)(0.05f, m_dash_arrival_flourish_dur), 0.0f, 1.0f);
            const float f_env = smoothstep_f(0.0f, 0.16f, fp) * (1.0f - smoothstep_f(0.76f, 1.0f, fp));
            const float arc   = smoothstep_f(0.05f, 0.56f, fp);
            const float spin  = std::sin(fp * kPi * 2.4f);

            target.pelvis_y = lerp_f(target.pelvis_y, -0.09f, f_env);
            target.rot[BonePelvis]     = lerp_v3(target.rot[BonePelvis],     QVector3D( 0.05f, lerp_f(-0.22f,  0.16f, arc), 0.02f), f_env);
            target.rot[BoneSpineLower] = lerp_v3(target.rot[BoneSpineLower], QVector3D( 0.07f, lerp_f( 0.20f, -0.14f, arc), 0.00f), f_env);
            target.rot[BoneChest]      = lerp_v3(target.rot[BoneChest],      QVector3D( 0.06f, lerp_f( 0.28f, -0.22f, arc), 0.00f), f_env);
            target.rot[BoneLClavicle]  = lerp_v3(target.rot[BoneLClavicle],  QVector3D( 0.00f,  0.10f, -0.05f), f_env);
            target.rot[BoneLUpperArm]  = lerp_v3(target.rot[BoneLUpperArm],  QVector3D( 0.26f,  0.12f, -0.90f), f_env);
            target.rot[BoneLForearm]   = lerp_v3(target.rot[BoneLForearm],   QVector3D( 0.00f, -0.42f,  0.00f), f_env);

            target.rot[BoneRClavicle]  = lerp_v3(target.rot[BoneRClavicle],  QVector3D( 0.00f, lerp_f( 0.16f, -0.18f, arc), -0.05f), f_env);
            target.rot[BoneRUpperArm]  = lerp_v3(target.rot[BoneRUpperArm],  QVector3D(lerp_f(-0.34f,  0.42f, arc),
                                                                                       lerp_f( 0.55f, -0.34f, arc),
                                                                                       lerp_f( 0.52f,  0.86f, arc)), f_env);
            target.rot[BoneRForearm]   = lerp_v3(target.rot[BoneRForearm],   QVector3D( 0.00f, lerp_f( 0.72f,  0.34f, arc),  0.00f), f_env);
            target.rot[BoneRHand]      = lerp_v3(target.rot[BoneRHand],      QVector3D( 0.52f * spin, lerp_f(0.28f, -0.22f, arc), -0.18f), f_env);

            target.rot[BoneLThigh]     = lerp_v3(target.rot[BoneLThigh],     QVector3D(-0.40f,  0.06f,  0.08f), f_env);
            target.rot[BoneLShin]      = lerp_v3(target.rot[BoneLShin],      QVector3D( 0.52f,  0.00f,  0.00f), f_env);
            target.rot[BoneLFoot]      = lerp_v3(target.rot[BoneLFoot],      QVector3D(-0.12f,  0.00f,  0.00f), f_env);
            target.rot[BoneRThigh]     = lerp_v3(target.rot[BoneRThigh],     QVector3D( 0.18f, -0.06f, -0.08f), f_env);
            target.rot[BoneRShin]      = lerp_v3(target.rot[BoneRShin],      QVector3D( 0.34f,  0.00f,  0.00f), f_env);
            target.rot[BoneRFoot]      = lerp_v3(target.rot[BoneRFoot],      QVector3D( 0.18f,  0.00f,  0.00f), f_env);
        }

        // Poised YoRHa ready-stance right after landing from Grab Perfect Evade (locked sharply onto cursor!)
        if (m_grab_evade_poise_timer > 0.0f) {
            const float pp = 1.0f - std::clamp(m_grab_evade_poise_timer / (std::max)(0.05f, m_grab_evade_poise_dur), 0.0f, 1.0f);
            const float p_env = smoothstep_f(0.0f, 0.12f, pp) * (1.0f - smoothstep_f(0.62f, 1.0f, pp));

            target.pelvis_y = lerp_f(target.pelvis_y, -0.14f, p_env);
            target.rot[BonePelvis]     = lerp_v3(target.rot[BonePelvis],     QVector3D( 0.08f, -0.22f,  0.03f), p_env);
            target.rot[BoneSpineLower] = lerp_v3(target.rot[BoneSpineLower], QVector3D( 0.11f,  0.14f, -0.02f), p_env);
            target.rot[BoneChest]      = lerp_v3(target.rot[BoneChest],      QVector3D( 0.10f,  0.18f, -0.02f), p_env);
            target.rot[BoneNeck]       = lerp_v3(target.rot[BoneNeck],       QVector3D(-0.10f + look_pitch * 0.38f, look_yaw * 0.38f - 0.06f, 0.0f), p_env);
            target.rot[BoneHead]       = lerp_v3(target.rot[BoneHead],       QVector3D(-0.12f + look_pitch * 0.58f, look_yaw * 0.58f - 0.08f, 0.0f), p_env);

            target.rot[BoneLClavicle]  = lerp_v3(target.rot[BoneLClavicle],  QVector3D( 0.00f,  0.10f, -0.04f), p_env);
            target.rot[BoneLUpperArm]  = lerp_v3(target.rot[BoneLUpperArm],  QVector3D(-0.34f, -0.20f, -0.68f), p_env);
            target.rot[BoneLForearm]   = lerp_v3(target.rot[BoneLForearm],   QVector3D( 0.00f, -0.96f,  0.00f), p_env);
            target.rot[BoneLHand]      = lerp_v3(target.rot[BoneLHand],      QVector3D( 0.00f,  0.08f, -0.18f), p_env);

            target.rot[BoneRClavicle]  = lerp_v3(target.rot[BoneRClavicle],  QVector3D( 0.00f, -0.16f,  0.04f), p_env);
            target.rot[BoneRUpperArm]  = lerp_v3(target.rot[BoneRUpperArm],  QVector3D( 0.28f, -0.26f,  0.84f), p_env);
            target.rot[BoneRForearm]   = lerp_v3(target.rot[BoneRForearm],   QVector3D( 0.00f,  0.42f,  0.00f), p_env);
            target.rot[BoneRHand]      = lerp_v3(target.rot[BoneRHand],      QVector3D( 0.02f, -0.24f,  0.24f), p_env);

            target.rot[BoneLThigh]     = lerp_v3(target.rot[BoneLThigh],     QVector3D(-0.56f,  0.08f,  0.10f), p_env);
            target.rot[BoneLShin]      = lerp_v3(target.rot[BoneLShin],      QVector3D( 0.74f,  0.00f,  0.00f), p_env);
            target.rot[BoneLFoot]      = lerp_v3(target.rot[BoneLFoot],      QVector3D(-0.18f,  0.00f,  0.00f), p_env);
            target.rot[BoneRThigh]     = lerp_v3(target.rot[BoneRThigh],     QVector3D( 0.26f, -0.08f, -0.10f), p_env);
            target.rot[BoneRShin]      = lerp_v3(target.rot[BoneRShin],      QVector3D( 0.44f,  0.00f,  0.00f), p_env);
            target.rot[BoneRFoot]      = lerp_v3(target.rot[BoneRFoot],      QVector3D( 0.22f,  0.00f,  0.00f), p_env);
        }

        // Phase B (~9.0s idle): Graceful One-Knee Meadow Rest / YoRHa Seated Meditation Pose
        // Numerically verified 20-bone FK: strictly positive knee bends (LShin=+1.04, RShin=+1.48),
        // L_Sole & L_Heel flat at y=0.00, R_Knee & R_Toe resting on meadow, L_Palm resting on raised
        // left thigh/knee, R_Palm poised gently on planted Virtuous Contract hilt!
        if (med_k > 0.002f) {
            const float med_br = std::sin(t * 1.25f);
            const float serene_glance = 0.06f * std::sin(t * 0.38f);

            Pose med{};
            med.pelvis_y            = -0.585f + 0.006f * med_br;
            med.rot[BonePelvis]     = QVector3D( 0.08f, -0.14f,  0.04f);
            med.rot[BoneSpineLower] = QVector3D( 0.08f + 0.015f * med_br,  0.06f, -0.02f);
            med.rot[BoneChest]      = QVector3D( 0.06f + 0.020f * med_br,  0.08f, -0.02f);

            const float base_neck_x = 0.09f + 0.010f * med_br;
            const float base_head_x = 0.14f + 0.012f * med_br;
            const float base_neck_y = -0.04f + serene_glance * 0.42f;
            const float base_head_y = -0.06f + serene_glance * 0.58f;
            med.rot[BoneNeck]       = QVector3D(
                lerp_f(base_neck_x, pod_look_pitch * 0.42f, pod_look_blend),
                lerp_f(base_neck_y, pod_look_yaw   * 0.40f, pod_look_blend),
                0.01f + 0.016f * grass_wind);
            med.rot[BoneHead]       = QVector3D(
                lerp_f(base_head_x, pod_look_pitch * 0.58f, pod_look_blend),
                lerp_f(base_head_y, pod_look_yaw   * 0.60f, pod_look_blend),
                0.02f + 0.022f * grass_wind);

            // Left arm resting softly on raised left thigh / knee
            med.rot[BoneLClavicle]  = QVector3D( 0.00f, -0.06f, -0.10f + 0.014f * med_br);
            med.rot[BoneLUpperArm]  = QVector3D(-0.42f, -0.02f, -1.24f);
            med.rot[BoneLForearm]   = QVector3D( 0.00f, -0.46f,  0.00f);
            med.rot[BoneLHand]      = QVector3D( 0.14f,  0.00f, -0.20f);

            // Right arm poised gracefully on the hilt of planted Virtuous Contract
            med.rot[BoneRClavicle]  = QVector3D( 0.00f,  0.06f,  0.04f - 0.014f * med_br);
            med.rot[BoneRUpperArm]  = QVector3D(-0.56f,  0.16f,  0.84f);
            med.rot[BoneRForearm]   = QVector3D( 0.00f,  0.56f, -0.10f);
            med.rot[BoneRHand]      = QVector3D( 0.16f,  0.12f,  0.10f);

            // Left leg: front knee raised gracefully, left stiletto sole flat on meadow (y = 0.00)
            med.rot[BoneLThigh]     = QVector3D(-1.92f,  0.14f,  0.14f);
            med.rot[BoneLShin]      = QVector3D( 1.04f,  0.00f,  0.00f);
            med.rot[BoneLFoot]      = QVector3D( 0.78f,  0.00f,  0.00f);

            // Right leg: right knee nestled on meadow grass, shin & toes resting cleanly along earth
            med.rot[BoneRThigh]     = QVector3D( 0.08f, -0.06f, -0.06f);
            med.rot[BoneRShin]      = QVector3D( 1.48f,  0.00f,  0.00f);
            med.rot[BoneRFoot]      = QVector3D( 0.06f,  0.00f,  0.00f);

            target.pelvis_y = lerp_f(target.pelvis_y, med.pelvis_y, med_k);
            for (int b = 0; b < BoneSkirt; ++b) {
                target.rot[b] = lerp_v3(target.rot[b], med.rot[b], med_k);
            }
        }

        blend_rate = (med_k > 0.02f) ? 8.5f : 13.5f;
    }
    // === 2. GRABBED: ACTIVE 3-PHASE OVERHEAD HAND-PRYING & STRUGGLE TO BREAK FREE ===
    else if (m_state == CharState::Grabbed) {
        const float sLvl = m_struggle_level;
        const float reach_env = smoothstep_f(0.0f, 0.38f, m_grab_time);
        const float pry_env   = smoothstep_f(0.35f, 0.85f, m_grab_time);

        const float pry_freq  = lerp_f(4.6f, 9.8f, sLvl);
        const float pry       = std::sin(m_grab_time * pry_freq);
        const float pry_cos   = std::cos(m_grab_time * pry_freq);
        const float kick_freq = lerp_f(5.8f, 12.8f, sLvl);
        const float kick      = std::sin(m_grab_time * kick_freq);
        const float kick_lag  = std::sin(m_grab_time * kick_freq - 0.85f);

        // Pelvis & torso actively twisting left/right to wrench shoulders out of cursor grip
        target.pelvis_y = 0.025f * std::sin(m_grab_time * kick_freq * 0.65f);
        target.rot[BonePelvis]     = QVector3D( 0.08f + 0.06f * sLvl,  0.18f * pry * pry_env, -m_body_roll * 0.20f);
        target.rot[BoneSpineLower] = QVector3D(-0.06f - 0.04f * sLvl, -0.22f * pry * pry_env, -m_body_roll * 0.16f);
        target.rot[BoneChest]      = QVector3D(-0.10f - 0.06f * sLvl, -0.28f * pry * pry_env, -m_body_roll * 0.18f);

        // Neck & head tilt sharply UP glaring right at your cursor!
        target.rot[BoneNeck] = QVector3D(-0.18f * reach_env, 0.14f * pry * pry_env, 0.0f);
        target.rot[BoneHead] = QVector3D(
            -0.28f * reach_env + 0.06f * pry_cos,
            0.22f * pry * pry_env,
            -0.08f * pry * pry_env - m_body_roll * 0.20f);

        // BOTH HANDS REACH HIGH OVERHEAD AND ALTERNATELY PUSH / PRY AT THE CURSOR!
        // Verified zero-pinch angles from 2b_20bone_audit.png Panel 2!
        const float l_push = 0.5f + 0.5f * pry;        // [0..1] alternating left hand upward shove
        const float r_push = 0.5f - 0.5f * pry;        // [0..1] alternating right hand upward shove
        const float burst_flare = smoothstep_f(0.84f, 1.0f, m_grab_time / (std::max)(0.5f, m_grab_break_limit));

        // Left arm reaching overhead & prying cursor away
        target.rot[BoneLClavicle] = QVector3D(
            0.0f,
            -0.12f * reach_env - 0.08f * l_push * pry_env,
            lerp_f(-0.06f, 0.24f + 0.05f * l_push * pry_env, reach_env));
        target.rot[BoneLUpperArm] = QVector3D(
            -0.36f * reach_env - 0.18f * l_push * pry_env,
            -0.22f * reach_env + 0.22f * pry_cos * pry_env,
            lerp_f(-1.16f, 0.90f + 0.12f * l_push * pry_env - 0.35f * burst_flare, reach_env));
        target.rot[BoneLForearm] = QVector3D(
            0.0f,
            lerp_f(-0.26f, -0.92f + 0.36f * l_push * pry_env + 0.45f * burst_flare, reach_env),
            0.30f * reach_env);
        target.rot[BoneLHand] = QVector3D(
            0.14f * pry_cos * pry_env,
            -0.16f * reach_env,
            lerp_f(-0.14f, -0.58f - 0.22f * l_push * pry_env, reach_env));

        // Right arm reaching overhead & prying cursor away (out of phase with left!)
        target.rot[BoneRClavicle] = QVector3D(
            0.0f,
            0.12f * reach_env + 0.08f * r_push * pry_env,
            lerp_f(0.06f, -0.24f - 0.05f * r_push * pry_env, reach_env));
        target.rot[BoneRUpperArm] = QVector3D(
            -0.36f * reach_env - 0.18f * r_push * pry_env,
            0.22f * reach_env + 0.22f * pry_cos * pry_env,
            lerp_f(1.16f, -0.90f - 0.12f * r_push * pry_env + 0.35f * burst_flare, reach_env));
        target.rot[BoneRForearm] = QVector3D(
            0.0f,
            lerp_f(0.26f, 0.92f - 0.36f * r_push * pry_env - 0.45f * burst_flare, reach_env),
            -0.30f * reach_env);
        target.rot[BoneRHand] = QVector3D(
            -0.14f * pry_cos * pry_env,
            0.16f * reach_env,
            lerp_f(0.14f, 0.58f + 0.22f * r_push * pry_env, reach_env));

        // Athletic alternating leg kicks & pointed stilettos trying to kick free
        const float leg_kick = lerp_f(0.26f, 0.56f, sLvl);
        target.rot[BoneLThigh] = QVector3D(-0.28f + leg_kick * kick + m_body_pitch * 0.32f, 0.0f,  0.10f + m_body_roll * 0.28f);
        target.rot[BoneRThigh] = QVector3D(-0.28f - leg_kick * kick + m_body_pitch * 0.32f, 0.0f, -0.10f + m_body_roll * 0.28f);
        target.rot[BoneLShin]  = QVector3D(0.55f + (0.34f + 0.28f * sLvl) * (0.5f + 0.5f * kick_lag), 0.0f, 0.0f);
        target.rot[BoneRShin]  = QVector3D(0.55f + (0.34f + 0.28f * sLvl) * (0.5f - 0.5f * kick_lag), 0.0f, 0.0f);
        target.rot[BoneLFoot]  = QVector3D(0.32f + 0.16f * kick_lag, 0.0f, 0.0f);
        target.rot[BoneRFoot]  = QVector3D(0.32f - 0.16f * kick_lag, 0.0f, 0.0f);

        blend_rate = 18.0f;
    }
    // === 3. PERFECT EVADE DASH (GRAB PERFECT EVADE / COILED CROUCH -> SLEEK WIND-STREAMLINED SILHOUETTE) ===
    else if (m_state == CharState::Evade) {
        if (m_grab_evade_mode) {
            // Blender-verified v3 20-bone NieR:Automata Perfect Evade:
            // [0..0.72] Low coiled mid-vault with +18-26 deg torso twist, dynamic knee tuck & trailing Virtuous Contract
            // [0.72..1.0] Smooth transition into athletic staggered landing skid!
            const float gp = std::clamp(1.0f - m_evade_timer / (std::max)(0.05f, m_evade_duration), 0.0f, 1.0f);
            const float skid_k = smoothstep_f(0.68f, 0.96f, gp);
            const float bank_s = m_grab_evade_side;

            Pose vault{};
            vault.pelvis_y            = -0.18f;
            vault.rot[BonePelvis]     = QVector3D( 0.18f, -0.26f * bank_s,  0.10f * bank_s);
            vault.rot[BoneSpineLower] = QVector3D( 0.24f,  0.22f * bank_s, -0.06f * bank_s);
            vault.rot[BoneChest]      = QVector3D( 0.22f,  0.30f * bank_s, -0.06f * bank_s);
            vault.rot[BoneNeck]       = QVector3D(-0.20f, -0.16f * bank_s, -0.04f * bank_s);
            vault.rot[BoneHead]       = QVector3D(-0.24f, -0.22f * bank_s, -0.05f * bank_s);

            // Tucked front guard arm (clean silhouette separation verified in Blender!)
            vault.rot[BoneLClavicle]  = QVector3D( 0.00f,  0.14f,  0.04f);
            vault.rot[BoneLUpperArm]  = QVector3D(-0.42f, -0.22f, -0.54f);
            vault.rot[BoneLForearm]   = QVector3D( 0.00f, -1.24f,  0.00f);
            vault.rot[BoneLHand]      = QVector3D( 0.00f,  0.10f, -0.18f);

            // Right sword arm swept cleanly along diagonal flank holding flashing Virtuous Contract
            vault.rot[BoneRClavicle]  = QVector3D( 0.00f, -0.14f,  0.02f);
            vault.rot[BoneRUpperArm]  = QVector3D( 0.18f, -0.30f,  0.76f);
            vault.rot[BoneRForearm]   = QVector3D( 0.00f,  0.36f,  0.00f);
            vault.rot[BoneRHand]      = QVector3D( 0.04f, -0.46f,  0.20f);

            // Dynamic mid-vault knee tuck + sleek trailing leg (strictly positive Shin.x flexion!)
            vault.rot[BoneLThigh]     = QVector3D(-1.18f,  0.08f,  0.14f);
            vault.rot[BoneLShin]      = QVector3D( 1.68f,  0.00f,  0.00f);
            vault.rot[BoneLFoot]      = QVector3D( 0.36f,  0.00f,  0.00f);
            vault.rot[BoneRThigh]     = QVector3D( 0.44f, -0.08f, -0.12f);
            vault.rot[BoneRShin]      = QVector3D( 1.06f,  0.00f,  0.00f);
            vault.rot[BoneRFoot]      = QVector3D( 0.44f,  0.00f,  0.00f);

            // Athletic staggered landing skid resolving seamlessly into poised YoRHa ready-stance
            Pose skid{};
            skid.pelvis_y            = -0.15f;
            skid.rot[BonePelvis]     = QVector3D( 0.10f, -0.22f,  0.04f);
            skid.rot[BoneSpineLower] = QVector3D( 0.13f,  0.16f, -0.02f);
            skid.rot[BoneChest]      = QVector3D( 0.12f,  0.20f, -0.02f);
            skid.rot[BoneNeck]       = QVector3D(-0.12f + look_pitch * 0.35f, look_yaw * 0.35f - 0.06f, 0.0f);
            skid.rot[BoneHead]       = QVector3D(-0.14f + look_pitch * 0.52f, look_yaw * 0.52f - 0.08f, 0.0f);
            skid.rot[BoneLClavicle]  = QVector3D( 0.00f,  0.10f, -0.04f);
            skid.rot[BoneLUpperArm]  = QVector3D(-0.34f, -0.20f, -0.68f);
            skid.rot[BoneLForearm]   = QVector3D( 0.00f, -0.96f,  0.00f);
            skid.rot[BoneLHand]      = QVector3D( 0.00f,  0.08f, -0.18f);
            skid.rot[BoneRClavicle]  = QVector3D( 0.00f, -0.16f,  0.04f);
            skid.rot[BoneRUpperArm]  = QVector3D( 0.28f, -0.26f,  0.84f);
            skid.rot[BoneRForearm]   = QVector3D( 0.00f,  0.42f,  0.00f);
            skid.rot[BoneRHand]      = QVector3D( 0.02f, -0.24f,  0.24f);
            skid.rot[BoneLThigh]     = QVector3D(-0.62f,  0.08f,  0.11f);
            skid.rot[BoneLShin]      = QVector3D( 0.82f,  0.00f,  0.00f);
            skid.rot[BoneLFoot]      = QVector3D(-0.20f,  0.00f,  0.00f);
            skid.rot[BoneRThigh]     = QVector3D( 0.28f, -0.08f, -0.11f);
            skid.rot[BoneRShin]      = QVector3D( 0.48f,  0.00f,  0.00f);
            skid.rot[BoneRFoot]      = QVector3D( 0.24f,  0.00f,  0.00f);

            target.pelvis_y = lerp_f(vault.pelvis_y, skid.pelvis_y, skid_k);
            for (int b = 0; b < BoneSkirt; ++b) {
                target.rot[b] = lerp_v3(vault.rot[b], skid.rot[b], skid_k);
            }
            blend_rate = 28.0f;
        }
        else if (m_dash_flourish_mode && m_dash_crouch_timer > 0.0f) {
            // Brief spring-loaded YoRHa crouch impulse before launching into dash (flush foot contact!)
            target.pelvis_y = -0.195f;
            target.rot[BonePelvis]     = QVector3D( 0.20f, -0.16f,  0.04f);
            target.rot[BoneSpineLower] = QVector3D( 0.28f,  0.14f, -0.02f);
            target.rot[BoneChest]      = QVector3D( 0.28f,  0.18f, -0.02f);
            target.rot[BoneNeck]       = QVector3D(-0.28f, -0.10f,  0.00f);
            target.rot[BoneHead]       = QVector3D(-0.32f, -0.12f,  0.00f);

            target.rot[BoneLClavicle]  = QVector3D( 0.00f,  0.12f, -0.06f);
            target.rot[BoneLUpperArm]  = QVector3D(-0.42f, -0.18f, -0.84f);
            target.rot[BoneLForearm]   = QVector3D( 0.00f, -0.92f,  0.00f);
            target.rot[BoneLHand]      = QVector3D( 0.00f,  0.00f, -0.20f);

            target.rot[BoneRClavicle]  = QVector3D( 0.00f, -0.18f,  0.04f);
            target.rot[BoneRUpperArm]  = QVector3D( 0.56f, -0.24f,  0.84f);
            target.rot[BoneRForearm]   = QVector3D( 0.00f,  0.54f,  0.00f);
            target.rot[BoneRHand]      = QVector3D( 0.00f, -0.18f,  0.28f);

            target.rot[BoneLThigh]     = QVector3D(-0.98f,  0.00f,  0.12f);
            target.rot[BoneLShin]      = QVector3D( 1.28f,  0.00f,  0.00f);
            target.rot[BoneLFoot]      = QVector3D(-0.34f,  0.00f,  0.00f);
            target.rot[BoneRThigh]     = QVector3D(-0.56f,  0.00f, -0.12f);
            target.rot[BoneRShin]      = QVector3D( 1.05f,  0.00f,  0.00f);
            target.rot[BoneRFoot]      = QVector3D( 0.24f,  0.00f,  0.00f);
            blend_rate = 30.0f;
        }
        else {
            target.pelvis_y = -0.15f;
            target.rot[BonePelvis]     = QVector3D(0.16f, -0.24f, 0.06f);
            target.rot[BoneSpineLower] = QVector3D(0.22f,  0.18f, -0.04f);
            target.rot[BoneChest]      = QVector3D(0.24f,  0.22f, -0.04f);
            target.rot[BoneNeck]       = QVector3D(-0.24f, -0.12f, 0.0f);
            target.rot[BoneHead]       = QVector3D(-0.26f, -0.14f, 0.0f);

            target.rot[BoneLClavicle] = QVector3D(0.0f, 0.16f, -0.04f);
            target.rot[BoneLUpperArm] = QVector3D(0.62f, 0.18f, -0.78f);
            target.rot[BoneLForearm]  = QVector3D(0.0f, -0.58f, 0.0f);
            target.rot[BoneLHand]     = QVector3D(0.0f, 0.0f, -0.25f);

            target.rot[BoneRClavicle] = QVector3D(0.0f, -0.16f, 0.04f);
            target.rot[BoneRUpperArm] = QVector3D(0.58f, -0.22f, 0.80f);
            target.rot[BoneRForearm]  = QVector3D(0.0f, 0.45f, 0.0f);
            target.rot[BoneRHand]     = QVector3D(0.0f, -0.15f, 0.26f);

            target.rot[BoneLThigh] = QVector3D(-0.92f, 0.0f,  0.10f);
            target.rot[BoneLShin]  = QVector3D( 1.05f, 0.0f,  0.0f);
            target.rot[BoneLFoot]  = QVector3D(-0.28f, 0.0f,  0.0f);
            target.rot[BoneRThigh] = QVector3D( 0.58f, 0.0f, -0.10f);
            target.rot[BoneRShin]  = QVector3D( 0.72f, 0.0f,  0.0f);
            target.rot[BoneRFoot]  = QVector3D( 0.42f, 0.0f,  0.0f);

            blend_rate = 26.0f;
        }
    }
    // === 4. AGGRESSIVE 3-HIT VIRTUOUS CONTRACT KATANA COMBO ===
    else if (m_state == CharState::Attack) {
        const float p = std::clamp(m_attack_timer / (std::max)(0.05f, m_attack_duration), 0.0f, 1.0f);
        // Fast PlatinumGames snap easing: coil [0..0.22] -> explosive strike [0.22..0.56] -> crisp follow-through
        const float swing = smoothstep_f(0.20f, 0.54f, p);

        if (m_combo_step == 0) {
            // HIT 1: Wide Horizontal Cleave (Right -> Left across front chest, verified Panel 4!)
            target.pelvis_y = -0.11f;
            target.rot[BonePelvis]     = QVector3D( 0.08f, lerp_f( 0.24f, -0.22f, swing),  0.04f);
            target.rot[BoneSpineLower] = QVector3D( 0.14f, lerp_f(-0.34f,  0.28f, swing), -0.04f);
            target.rot[BoneChest]      = QVector3D( 0.16f, lerp_f(-0.48f,  0.46f, swing), -0.05f);
            target.rot[BoneNeck]       = QVector3D(-0.08f, lerp_f( 0.24f, -0.22f, swing),  0.00f);
            target.rot[BoneHead]       = QVector3D(-0.08f, lerp_f( 0.30f, -0.28f, swing),  0.04f);

            target.rot[BoneLClavicle]  = QVector3D( 0.00f, lerp_f(-0.14f,  0.18f, swing),  0.06f);
            target.rot[BoneLUpperArm]  = QVector3D(lerp_f(-0.22f, 0.44f, swing), lerp_f(-0.24f, 0.30f, swing), -0.66f);
            target.rot[BoneLForearm]   = QVector3D( 0.00f, -0.62f, 0.00f);
            target.rot[BoneLHand]      = QVector3D( 0.00f,  0.00f, 0.22f);

            // Right sword arm coils far back-right (-Ry) then whips across chest (+Ry = forward/left!)
            target.rot[BoneRClavicle]  = QVector3D( 0.00f, lerp_f(-0.18f,  0.24f, swing), -0.04f);
            target.rot[BoneRUpperArm]  = QVector3D(lerp_f( 0.16f, -0.18f, swing),
                                                   lerp_f(-0.52f,  0.98f, swing),
                                                   lerp_f( 0.26f,  0.52f, swing));
            target.rot[BoneRForearm]   = QVector3D( 0.00f, lerp_f( 0.88f,  0.32f, swing),  0.00f);
            target.rot[BoneRHand]      = QVector3D( 0.00f, lerp_f(-0.20f,  0.38f, swing), -0.16f);

            target.rot[BoneLThigh]     = QVector3D(-0.58f,  0.10f,  0.16f);
            target.rot[BoneLShin]      = QVector3D( 0.76f,  0.00f,  0.00f);
            target.rot[BoneLFoot]      = QVector3D(-0.20f,  0.00f,  0.00f);
            target.rot[BoneRThigh]     = QVector3D( 0.34f, -0.12f, -0.14f);
            target.rot[BoneRShin]      = QVector3D( 0.48f,  0.00f,  0.00f);
            target.rot[BoneRFoot]      = QVector3D( 0.32f,  0.00f,  0.00f);
        }
        else if (m_combo_step == 1) {
            // HIT 2: Rising Diagonal Uppercut Slash (Low-Left -> High-Right!)
            target.pelvis_y = lerp_f(-0.14f, 0.02f, swing);
            target.rot[BonePelvis]     = QVector3D(lerp_f( 0.14f, -0.06f, swing), lerp_f(-0.22f,  0.22f, swing), -0.04f);
            target.rot[BoneSpineLower] = QVector3D(lerp_f( 0.20f, -0.08f, swing), lerp_f( 0.26f, -0.24f, swing),  0.05f);
            target.rot[BoneChest]      = QVector3D(lerp_f( 0.20f, -0.14f, swing), lerp_f( 0.38f, -0.36f, swing),  0.06f);
            target.rot[BoneNeck]       = QVector3D(lerp_f(-0.12f,  0.08f, swing), lerp_f(-0.20f,  0.20f, swing),  0.00f);
            target.rot[BoneHead]       = QVector3D(lerp_f(-0.14f,  0.10f, swing), lerp_f(-0.24f,  0.24f, swing), -0.04f);

            target.rot[BoneLClavicle]  = QVector3D(0.0f, 0.14f, -0.05f);
            target.rot[BoneLUpperArm]  = QVector3D(0.35f, 0.18f, -0.78f);
            target.rot[BoneLForearm]   = QVector3D(0.0f, -0.70f, 0.0f);
            target.rot[BoneLHand]      = QVector3D(0.0f, 0.0f, -0.20f);

            // Right sword arm sweeps from low across chest up to high-right!
            target.rot[BoneRClavicle]  = QVector3D(0.0f, lerp_f( 0.20f, -0.12f, swing), lerp_f( 0.06f, -0.22f, swing));
            target.rot[BoneRUpperArm]  = QVector3D(lerp_f(-0.15f, -0.45f, swing),
                                                   lerp_f( 0.92f, -0.22f, swing),
                                                   lerp_f( 0.72f, -0.74f, swing));
            target.rot[BoneRForearm]   = QVector3D(0.0f, lerp_f( 0.55f,  0.28f, swing), 0.0f);
            target.rot[BoneRHand]      = QVector3D(0.0f, lerp_f( 0.35f, -0.24f, swing), lerp_f(-0.18f, 0.30f, swing));

            target.rot[BoneLThigh]     = QVector3D(lerp_f(-0.42f,  0.28f, swing), 0.0f,  0.12f);
            target.rot[BoneLShin]      = QVector3D(lerp_f( 0.74f,  0.52f, swing), 0.0f,  0.0f);
            target.rot[BoneLFoot]      = QVector3D(lerp_f(-0.15f,  0.34f, swing), 0.0f,  0.0f);
            target.rot[BoneRThigh]     = QVector3D(lerp_f(-0.66f, -0.50f, swing), 0.0f, -0.14f);
            target.rot[BoneRShin]      = QVector3D(lerp_f( 0.82f,  0.64f, swing), 0.0f,  0.0f);
            target.rot[BoneRFoot]      = QVector3D(-0.18f, 0.0f, 0.0f);
        }
        else {
            // HIT 3: 360-Degree Airborne Spinning Finishing Cleave!
            const float spin_env = std::sin(smoothstep_f(0.14f, 0.78f, p) * kPi);
            target.pelvis_y = -0.06f - 0.14f * smoothstep_f(0.66f, 0.95f, p);
            target.rot[BonePelvis]     = QVector3D( 0.14f, -0.18f,  0.08f * spin_env);
            target.rot[BoneSpineLower] = QVector3D( 0.18f,  0.26f, -0.06f * spin_env);
            target.rot[BoneChest]      = QVector3D( 0.22f,  0.38f, -0.06f * spin_env);
            target.rot[BoneNeck]       = QVector3D(-0.14f, -0.18f,  0.00f);
            target.rot[BoneHead]       = QVector3D(-0.16f, -0.22f,  0.00f);

            target.rot[BoneLClavicle]  = QVector3D(0.0f, 0.14f, 0.08f);
            target.rot[BoneLUpperArm]  = QVector3D(0.28f, 0.26f, -0.45f);
            target.rot[BoneLForearm]   = QVector3D(0.0f, -0.48f, 0.0f);
            target.rot[BoneLHand]      = QVector3D(0.0f, 0.0f, 0.22f);

            // Extended full-reach spinning horizontal blade arc!
            target.rot[BoneRClavicle]  = QVector3D(0.0f, 0.16f, -0.08f);
            target.rot[BoneRUpperArm]  = QVector3D(-0.08f, lerp_f(-0.15f, 0.55f, swing), lerp_f(0.10f, 0.35f, swing));
            target.rot[BoneRForearm]   = QVector3D(0.0f, 0.22f, 0.0f);
            target.rot[BoneRHand]      = QVector3D(0.0f, 0.24f, -0.12f);

            target.rot[BoneLThigh]     = QVector3D(-0.68f, 0.0f,  0.14f);
            target.rot[BoneLShin]      = QVector3D( 1.04f, 0.0f,  0.0f);
            target.rot[BoneLFoot]      = QVector3D( 0.22f * spin_env - 0.20f * (1.0f - spin_env), 0.0f, 0.0f);
            target.rot[BoneRThigh]     = QVector3D(-0.48f, 0.0f, -0.14f);
            target.rot[BoneRShin]      = QVector3D( 0.88f, 0.0f,  0.0f);
            target.rot[BoneRFoot]      = QVector3D( 0.26f * spin_env - 0.18f * (1.0f - spin_env), 0.0f, 0.0f);
        }

        blend_rate = 30.0f;
    }
    // === 5. AIRBORNE (TUCKED AERIAL FLIP OR POISED FALL) ===
    else if (m_state == CharState::Airborne) {
        const float fall_k = smoothstep_f(1.2f, -6.5f, m_vel.y());
        const float flutter = std::sin(t * 9.5f);

        if (m_air_flip_active) {
            // Crisp acrobatic tucked backflip!
            target.pelvis_y = 0.0f;
            target.rot[BonePelvis]     = QVector3D( 0.18f, 0.0f, 0.0f);
            target.rot[BoneSpineLower] = QVector3D( 0.24f, 0.0f, 0.0f);
            target.rot[BoneChest]      = QVector3D( 0.26f, 0.0f, 0.0f);
            target.rot[BoneNeck]       = QVector3D( 0.12f, 0.0f, 0.0f);
            target.rot[BoneHead]       = QVector3D( 0.16f, 0.0f, 0.0f);
            target.rot[BoneLClavicle]  = QVector3D(0.0f, -0.10f, 0.06f);
            target.rot[BoneLUpperArm]  = QVector3D(-0.55f, -0.25f, -0.78f);
            target.rot[BoneLForearm]   = QVector3D(0.0f, -1.25f, 0.0f);
            target.rot[BoneLHand]      = QVector3D(0.0f, 0.0f, -0.24f);
            target.rot[BoneRClavicle]  = QVector3D(0.0f,  0.10f, -0.06f);
            target.rot[BoneRUpperArm]  = QVector3D(-0.55f,  0.25f,  0.78f);
            target.rot[BoneRForearm]   = QVector3D(0.0f,  1.25f, 0.0f);
            target.rot[BoneRHand]      = QVector3D(0.0f, 0.0f,  0.24f);
            target.rot[BoneLThigh]     = QVector3D(-1.02f, 0.0f,  0.12f);
            target.rot[BoneLShin]      = QVector3D( 1.38f, 0.0f,  0.0f);
            target.rot[BoneLFoot]      = QVector3D( 0.36f, 0.0f,  0.0f);
            target.rot[BoneRThigh]     = QVector3D(-0.92f, 0.0f, -0.12f);
            target.rot[BoneRShin]      = QVector3D( 1.32f, 0.0f,  0.0f);
            target.rot[BoneRFoot]      = QVector3D( 0.36f, 0.0f,  0.0f);
        }
        else {
            target.pelvis_y = 0.0f;
            target.rot[BonePelvis]     = QVector3D(lerp_f(-0.10f, 0.16f, fall_k), 0.0f, 0.0f);
            target.rot[BoneSpineLower] = QVector3D(lerp_f(-0.08f, 0.14f, fall_k), 0.05f * flutter, 0.0f);
            target.rot[BoneChest]      = QVector3D(lerp_f(-0.08f, 0.16f, fall_k), 0.06f * flutter, 0.0f);
            target.rot[BoneNeck]       = QVector3D(lerp_f(-0.08f, 0.12f, fall_k), 0.0f, 0.0f);
            target.rot[BoneHead]       = QVector3D(lerp_f(-0.10f, 0.16f, fall_k), 0.0f, 0.0f);

            target.rot[BoneLClavicle]  = QVector3D(0.0f, 0.0f, lerp_f(0.04f, 0.14f, fall_k));
            target.rot[BoneLUpperArm]  = QVector3D(-0.22f + 0.10f * flutter, 0.0f, lerp_f(-0.56f, -0.22f, fall_k));
            target.rot[BoneLForearm]   = QVector3D(0.0f, -0.46f, 0.0f);
            target.rot[BoneLHand]      = QVector3D(0.0f, 0.0f, 0.24f);

            target.rot[BoneRClavicle]  = QVector3D(0.0f, 0.0f, lerp_f(-0.04f, -0.14f, fall_k));
            target.rot[BoneRUpperArm]  = QVector3D(-0.22f - 0.10f * flutter, 0.0f, lerp_f( 0.56f,  0.22f, fall_k));
            target.rot[BoneRForearm]   = QVector3D(0.0f,  0.46f, 0.0f);
            target.rot[BoneRHand]      = QVector3D(0.0f, 0.0f, -0.24f);

            target.rot[BoneLThigh]     = QVector3D(lerp_f(-0.52f, -0.76f, fall_k) + 0.06f * flutter, 0.0f,  0.14f);
            target.rot[BoneRThigh]     = QVector3D(lerp_f(-0.18f, -0.46f, fall_k) - 0.06f * flutter, 0.0f, -0.14f);
            target.rot[BoneLShin]      = QVector3D(lerp_f( 0.92f,  1.22f, fall_k), 0.0f, 0.0f);
            target.rot[BoneRShin]      = QVector3D(lerp_f( 0.38f,  0.94f, fall_k), 0.0f, 0.0f);
            target.rot[BoneLFoot]      = QVector3D(0.32f, 0.0f, 0.0f);
            target.rot[BoneRFoot]      = QVector3D(0.28f, 0.0f, 0.0f);
        }

        blend_rate = 16.0f;
    }
    // === 6. HEAVY THREE-POINT LANDING CROUCH ===
    else if (m_state == CharState::Landing) {
        const float prog = 1.0f - std::clamp(m_landing_timer / (std::max)(0.05f, m_landing_duration), 0.0f, 1.0f);
        float crouch_env = 0.0f;
        if (prog < 0.16f)      crouch_env = smoothstep_f(0.0f, 0.16f, prog);
        else if (prog < 0.42f) crouch_env = 1.0f;
        else                   crouch_env = 1.0f - smoothstep_f(0.42f, 1.0f, prog);
        const float c = crouch_env * m_landing_strength;

        target.pelvis_y = -0.22f * c;
        target.rot[BonePelvis]     = QVector3D( 0.18f * c, -0.18f * c, 0.0f);
        target.rot[BoneSpineLower] = QVector3D( 0.24f * c,  0.10f * c, 0.0f);
        target.rot[BoneChest]      = QVector3D( 0.24f * c,  0.12f * c, 0.0f);
        target.rot[BoneNeck]       = QVector3D(-0.16f * c + look_pitch * 0.2f, look_yaw * 0.2f, 0.0f);
        target.rot[BoneHead]       = QVector3D(-0.18f * c + look_pitch * 0.3f, look_yaw * 0.3f, 0.0f);

        target.rot[BoneRClavicle]  = QVector3D(0.0f, 0.12f * c, -0.06f * c);
        target.rot[BoneRUpperArm]  = QVector3D(-0.68f * c, 0.18f * c, lerp_f(1.16f, 0.84f, c));
        target.rot[BoneRForearm]   = QVector3D(0.0f, lerp_f(0.26f, 0.48f, c), 0.0f);
        target.rot[BoneRHand]      = QVector3D(0.0f, 0.0f, lerp_f(0.14f, 0.42f, c));

        target.rot[BoneLClavicle]  = QVector3D(0.0f, 0.14f * c, 0.08f * c);
        target.rot[BoneLUpperArm]  = QVector3D( 0.56f * c, 0.16f * c, lerp_f(-1.16f, -0.58f, c));
        target.rot[BoneLForearm]   = QVector3D(0.0f, -lerp_f(0.26f, 0.54f, c), 0.0f);
        target.rot[BoneLHand]      = QVector3D(0.0f, 0.0f, -lerp_f(0.14f, 0.34f, c));

        target.rot[BoneLThigh]     = QVector3D(-0.92f * c, 0.0f,  0.14f * c);
        target.rot[BoneLShin]      = QVector3D(lerp_f(0.05f, 1.38f, c), 0.0f, 0.0f);
        target.rot[BoneLFoot]      = QVector3D(-0.40f * c, 0.0f,  0.0f);
        target.rot[BoneRThigh]     = QVector3D(-0.62f * c, 0.0f, -0.14f * c);
        target.rot[BoneRShin]      = QVector3D(lerp_f(0.04f, 1.24f, c), 0.0f, 0.0f);
        target.rot[BoneRFoot]      = QVector3D(-0.32f * c, 0.0f,  0.0f);

        blend_rate = (prog < 0.25f) ? 26.0f : 12.0f;
    }

    // === SECONDARY DYNAMIC SPRING SKIRT PHYSICS (SYNCED WITH MEADOW WIND) ===
    const float h_speed = std::hypot(m_vel.x(), m_vel.z());
    const float med_sk  = smoothstep_f(0.0f, 1.0f, m_rest_meditate_t);
    float want_sk_pitch = 0.036f * grass_wind + std::clamp(h_speed * 0.13f, 0.0f, 0.34f);
    if (med_sk > 0.01f)                 want_sk_pitch = lerp_f(want_sk_pitch, 0.16f + 0.025f * grass_wind, med_sk);
    if (m_state == CharState::Airborne) want_sk_pitch += std::clamp(-m_vel.y() * 0.055f, -0.10f, 0.45f);
    if (m_state == CharState::Landing)  want_sk_pitch += 0.28f * m_landing_strength;
    if (m_state == CharState::Attack)   want_sk_pitch += 0.24f;
    if (m_state == CharState::Evade)    want_sk_pitch += 0.36f;

    const float want_sk_roll = std::clamp(m_body_roll * 0.55f - m_yaw_vel * 0.045f + 0.030f * grass_wind, -0.36f, 0.36f);
    const float want_sk_yaw  = std::clamp(-m_yaw_vel * 0.06f + (m_state == CharState::Attack ? 0.22f : 0.0f), -0.35f, 0.35f);

    constexpr float kSkStiff = 52.0f;
    constexpr float kSkDamp  = 7.2f;
    m_skirt_pitch_vel += ((want_sk_pitch - m_skirt_pitch) * kSkStiff - m_skirt_pitch_vel * kSkDamp) * dt;
    m_skirt_roll_vel  += ((want_sk_roll  - m_skirt_roll)  * kSkStiff - m_skirt_roll_vel  * kSkDamp) * dt;
    m_skirt_yaw_vel   += ((want_sk_yaw   - m_skirt_yaw)   * kSkStiff - m_skirt_yaw_vel   * kSkDamp) * dt;
    m_skirt_pitch = std::clamp(m_skirt_pitch + m_skirt_pitch_vel * dt, -0.25f, 0.58f);
    m_skirt_roll  = std::clamp(m_skirt_roll  + m_skirt_roll_vel  * dt, -0.45f, 0.45f);
    m_skirt_yaw   = std::clamp(m_skirt_yaw   + m_skirt_yaw_vel   * dt, -0.42f, 0.42f);
    target.rot[BoneSkirt] = QVector3D(m_skirt_pitch, m_skirt_yaw, m_skirt_roll);

    // Anatomical knee safety invariant: strictly positive knee flexion across every pose & blend!
    target.rot[BoneLShin].setX((std::max)(0.03f, target.rot[BoneLShin].x()));
    target.rot[BoneRShin].setX((std::max)(0.03f, target.rot[BoneRShin].x()));

    const float alpha = 1.0f - std::exp(-blend_rate * dt);
    m_cur_pose.pelvis_y += (target.pelvis_y - m_cur_pose.pelvis_y) * alpha;
    for (int i = 0; i < kBoneCount; ++i) {
        if (i == BoneSkirt) {
            m_cur_pose.rot[i] = target.rot[i];
        }
        else {
            m_cur_pose.rot[i] += (target.rot[i] - m_cur_pose.rot[i]) * alpha;
        }
    }
}

void welcome_3d_widget::update_skeleton_matrices() {
    for (int i = 0; i < kBoneCount; ++i) {
        const BoneDef& b = kBoneDefs[i];
        const QVector3D offset = (i == BonePelvis) ? QVector3D(0.0f, m_cur_pose.pelvis_y, 0.0f)
                                                   : QVector3D(0.0f, 0.0f, 0.0f);
        const QMatrix4x4 local = make_bone_local(b.pivot, m_cur_pose.rot[i], offset);
        if (b.parent < 0) m_bone_matrices[i] = local;
        else              m_bone_matrices[i] = m_bone_matrices[b.parent] * local;
        rigid_matrix_to_dual_quat(m_bone_matrices[i], m_bone_dq_real[i], m_bone_dq_dual[i]);
    }
}

bool welcome_3d_widget::screen_ray(const QPointF& pos, QVector3D& out_orig, QVector3D& out_dir) const {
    const int w = width();
    const int h = height();
    if (w <= 0 || h <= 0) return false;

    bool invertible = false;
    const QMatrix4x4 inv_vp = m_view_proj.inverted(&invertible);
    if (!invertible) return false;

    const float ndc_x = (2.0f * static_cast<float>(pos.x()) / static_cast<float>(w)) - 1.0f;
    const float ndc_y = 1.0f - (2.0f * static_cast<float>(pos.y()) / static_cast<float>(h));

    const QVector4D p_near4 = inv_vp * QVector4D(ndc_x, ndc_y, -1.0f, 1.0f);
    const QVector4D p_far4  = inv_vp * QVector4D(ndc_x, ndc_y,  1.0f, 1.0f);
    if (std::abs(p_near4.w()) < 1e-6f || std::abs(p_far4.w()) < 1e-6f) return false;

    const QVector3D p_near = p_near4.toVector3DAffine();
    const QVector3D p_far  = p_far4.toVector3DAffine();
    out_orig = m_cam_eye;
    out_dir = (p_far - p_near).normalized();
    return true;
}

bool welcome_3d_widget::raycast_ground(const QPointF& pos, QVector3D& out_pt) const {
    QVector3D orig, dir;
    if (!screen_ray(pos, orig, dir)) return false;

    if (dir.y() >= -0.05f) {
        dir.setY(-0.05f);
        dir.normalize();
    }

    float y_est = 0.0f;
    QVector3D p(0.0f, 0.0f, 0.0f);
    for (int iter = 0; iter < 3; ++iter) {
        const float t_hit = (y_est - orig.y()) / dir.y();
        if (t_hit <= 0.0f) return false;
        p = orig + dir * t_hit;
        y_est = ground_height(p.x(), p.z(), m_time);
    }

    p.setZ(std::clamp(p.z(), -10.5f, 4.15f));
    const float max_x = frustum_half_width_at_z(p.z());
    p.setX(std::clamp(p.x(), -max_x, max_x));
    p.setY(ground_height(p.x(), p.z(), m_time));
    out_pt = p;
    return true;
}

bool welcome_3d_widget::hit_test_character(const QPointF& pos) const {
    QVector3D orig, dir;
    if (!screen_ray(pos, orig, dir)) return false;

    const float top_h = lerp_f(1.98f, 1.38f, smoothstep_f(0.0f, 1.0f, m_rest_meditate_t));
    const QVector3D cap_a = m_pos + QVector3D(0.0f, 0.12f * kCharScale, 0.0f);
    const QVector3D cap_b = m_pos + QVector3D(0.0f, top_h * kCharScale, 0.0f);
    const float dist = ray_segment_distance(orig, dir, cap_a, cap_b);
    return dist < 0.30f;
}

bool welcome_3d_widget::hit_test_pod(const QPointF& pos) const {
    QVector3D orig, dir;
    if (!screen_ray(pos, orig, dir)) return false;

    const QVector3D pod_center = m_pod_pos + QVector3D(0.0f, -0.02f, 0.0f);
    const QVector3D w = pod_center - orig;
    const float t = (std::max)(0.0f, QVector3D::dotProduct(w, dir));
    const QVector3D closest = orig + dir * t;
    return (closest - pod_center).length() < 0.16f;
}

bool welcome_3d_widget::ray_to_grab_point(const QPointF& pos, QVector3D& out_pt) const {
    QVector3D orig, dir;
    if (!screen_ray(pos, orig, dir)) return false;

    if (std::abs(dir.z()) < 1e-4f) return false;
    const float t_hit = (m_grab_plane_z - orig.z()) / dir.z();
    if (t_hit <= 0.1f) return false;

    out_pt = orig + dir * t_hit;
    return true;
}

void welcome_3d_widget::mousePressEvent(QMouseEvent* event) {
    m_cursor_in_widget = true;
    m_cursor_widget_pos = event->position();
    m_last_cursor_widget_pos = event->position();
    m_cursor_still_time = 0.0f;

    // Right-click triggers an on-demand Virtuous Contract combat slash toward the clicked spot!
    if (event->button() == Qt::RightButton && m_state != CharState::Grabbed && m_state != CharState::Airborne) {
        wake_from_rest(true);
        QVector3D hit = m_cursor_ground_pos;
        if (raycast_ground(m_cursor_widget_pos, hit)) {
            m_cursor_ground_pos = hit;
            m_has_ground_target = true;
            const float dist = std::hypot(hit.x() - m_pos.x(), hit.z() - m_pos.z());
            if (dist > 1.35f) {
                // Close distance with a sleek evade dash then chain right into a 3-hit combo!
                m_aggro = 1.0f;
                start_evade(QVector2D(hit.x() - m_pos.x(), hit.z() - m_pos.z()));
            }
            else {
                start_attack_combo(hit, 3);
            }
            event->accept();
            return;
        }
    }

    if (event->button() == Qt::LeftButton && m_grab_cooldown <= 0.0f && hit_test_character(m_cursor_widget_pos)) {
        // Signature NieR:Automata playful Grab Perfect Evade!
        // Base 32% when standing/running, scales to 52% when aggro is elevated, drops to 15% when meditating.
        // Anti-frustration rule: NEVER evades twice in a row (pity flag + ~3.2s guaranteed grab window)!
        if (m_state != CharState::Airborne && !m_evade_grab_pity && m_guaranteed_grab_window <= 0.0f) {
            float evade_chance = lerp_f(0.32f, 0.52f, std::clamp(m_aggro, 0.0f, 1.0f));
            evade_chance = lerp_f(evade_chance, 0.15f, smoothstep_f(0.20f, 0.65f, m_rest_meditate_t));
            if (next_rand() < evade_chance) {
                QVector3D click_world = m_pos;
                raycast_ground(m_cursor_widget_pos, click_world);
                start_grab_perfect_evade(click_world);
                event->accept();
                return;
            }
        }

        // Grab succeeded -> clear pity/guaranteed window cleanly!
        m_evade_grab_pity = false;
        m_guaranteed_grab_window = 0.0f;
        m_grab_evade_mode = false;
        m_grab_evade_poise_timer = 0.0f;

        wake_from_rest(false);
        m_state = CharState::Grabbed;
        m_hovering_char = true;
        m_hovering_pod = false;
        m_grab_time = 0.0f;
        m_struggle_level = 0.0f;
        m_struggle_offset = QVector3D(0.0f, 0.0f, 0.0f);
        m_grab_break_limit = 2.35f + 0.70f * (0.5f + 0.5f * std::sin(m_time * 3.17f));
        m_grab_plane_z = std::clamp(m_pos.z(), -5.5f, 3.2f);
        m_throw_vel = QVector3D(0.0f, 0.0f, 0.0f);
        m_body_pitch_vel = 0.0f;
        m_body_roll_vel = 0.0f;
        m_air_flip_active = false;
        m_air_flip_angle = 0.0f;
        m_attack_spin_yaw = 0.0f;
        m_idle_quirk = IdleQuirk::None;
        m_dash_flourish_mode = false;
        m_dash_crouch_timer = 0.0f;
        m_dash_arrival_flourish_timer = 0.0f;
        m_rest_sword_planted = false;
        m_rest_sword_target = false;
        m_rest_sword_swap_t = 0.0f;

        QVector3D ray_pt;
        if (ray_to_grab_point(m_cursor_widget_pos, ray_pt)) {
            m_grab_offset = m_pos - ray_pt;
            m_grab_offset.setY(std::clamp(m_grab_offset.y(), -1.75f * kCharScale, -0.95f * kCharScale));
            m_grab_offset.setX(std::clamp(m_grab_offset.x(), -0.35f * kCharScale, 0.35f * kCharScale));
            m_grab_offset.setZ(0.0f);
        }
        else {
            m_grab_offset = QVector3D(0.0f, -1.35f * kCharScale, 0.0f);
        }

        setCursor(Qt::ClosedHandCursor);
        event->accept();
        return;
    }

    // Click directly on Pod 042 -> charming telemetry tilt-spin + holographic reticle flash + 2B glance!
    if (event->button() == Qt::LeftButton && hit_test_pod(m_cursor_widget_pos)) {
        trigger_pod_click_reaction();
        event->accept();
        return;
    }

    // Clicking anywhere on the meadow naturally wakes 2B from seated meditation
    if (event->button() == Qt::LeftButton && m_rest_meditate_t > 0.10f) {
        wake_from_rest(true);
    }

    QOpenGLWidget::mousePressEvent(event);
}

void welcome_3d_widget::mouseDoubleClickEvent(QMouseEvent* event) {
    m_cursor_in_widget = true;
    m_cursor_widget_pos = event->position();
    m_last_cursor_widget_pos = event->position();
    m_cursor_still_time = 0.0f;

    if (event->button() == Qt::LeftButton && m_state != CharState::Grabbed && m_state != CharState::Airborne
        && !(m_state == CharState::Evade && m_grab_evade_mode)) {
        if (hit_test_pod(m_cursor_widget_pos)) {
            trigger_pod_click_reaction();
            event->accept();
            return;
        }

        QVector3D hit;
        if (raycast_ground(m_cursor_widget_pos, hit)) {
            m_cursor_ground_pos = hit;
            m_has_ground_target = true;
            start_meadow_evade_dash(hit);
            event->accept();
            return;
        }
    }

    QOpenGLWidget::mouseDoubleClickEvent(event);
}

void welcome_3d_widget::mouseMoveEvent(QMouseEvent* event) {
    const QPointF pos = event->position();
    const qreal move_px = (pos - m_last_cursor_widget_pos).manhattanLength();
    m_cursor_in_widget = true;
    m_cursor_widget_pos = pos;

    if (move_px > 2.5) {
        m_last_cursor_widget_pos = pos;
        m_cursor_still_time = 0.0f;
    }

    if (m_state == CharState::Grabbed) {
        setCursor(Qt::ClosedHandCursor);
        event->accept();
        return;
    }

    QVector3D hit;
    if (raycast_ground(m_cursor_widget_pos, hit)) {
        m_cursor_ground_pos = hit;
        m_has_ground_target = true;

        // Instant natural wake-up when user moves cursor near her (or briskly across stage)
        if (m_rest_meditate_t > 0.08f && move_px > 2.5) {
            const float dist_2b = std::hypot(hit.x() - m_pos.x(), hit.z() - m_pos.z());
            if (dist_2b < 1.85f || move_px > 16.0) {
                wake_from_rest(true);
            }
        }
    }

    const bool hover_char = (m_grab_cooldown <= 0.0f) && hit_test_character(m_cursor_widget_pos);
    const bool hover_pod  = !hover_char && hit_test_pod(m_cursor_widget_pos);
    if (hover_char != m_hovering_char || hover_pod != m_hovering_pod) {
        m_hovering_char = hover_char;
        m_hovering_pod  = hover_pod;
        if (hover_char)      setCursor(Qt::OpenHandCursor);
        else if (hover_pod)  setCursor(Qt::PointingHandCursor);
        else                 unsetCursor();
    }

    QOpenGLWidget::mouseMoveEvent(event);
}

void welcome_3d_widget::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton && m_state == CharState::Grabbed) {
        m_state = CharState::Airborne;
        m_aggro = (std::min)(1.0f, m_aggro + 0.65f); // Tossing her makes her want to counter-attack!

        QVector3D v = m_throw_vel;
        v.setX(std::clamp(v.x(), -13.0f, 13.0f));
        v.setZ(std::clamp(v.z(), -10.0f, 10.0f));
        v.setY(std::clamp(v.y(), -7.0f, 13.5f));

        const float speed_xy = std::sqrt(v.x() * v.x() + v.y() * v.y());
        if (speed_xy > 2.0f) {
            const float arc_boost = (std::min)(speed_xy * 0.48f, 6.8f);
            v.setY((std::max)(v.y(), arc_boost));
        }
        else if (v.y() < 0.6f) {
            v.setY(0.6f);
        }

        m_vel = v;
        m_peak_air_y = m_pos.y();
        m_hovering_char = hit_test_character(event->position());
        if (m_hovering_char) setCursor(Qt::OpenHandCursor);
        else unsetCursor();

        event->accept();
        return;
    }

    QOpenGLWidget::mouseReleaseEvent(event);
}

void welcome_3d_widget::leaveEvent(QEvent* event) {
    QOpenGLWidget::leaveEvent(event);
    m_cursor_in_widget = false;
    if (m_state != CharState::Grabbed) {
        m_hovering_char = false;
        m_hovering_pod = false;
        unsetCursor();
    }
}
