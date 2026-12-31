#include "adaptive_cleaner.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numeric>
#include <vector>

#include "src/core/pipeline/task_queue.h"
#include "src/diagnostics/logger.h"

namespace axis_cleaner_ops {
namespace {

constexpr int kTightRingRadiusPx = 4;
constexpr int kMidRingRadiusPx = 6;
constexpr int kOuterRingInnerPx = 4;
constexpr int kOuterRingOuterPx = 12;
constexpr int kFallbackRingRadiusPx = 10;
constexpr int kMergeGlyphRadiusPx = 7; // 15x15 ellipse -> merges glyphs within ~14 px
constexpr int kPatchContextPadPx = 16;
constexpr float kTrimFraction = 0.12f; // Reject top/bottom 12% outlier border pixels
constexpr float kDominantInlierDeltaE = 5.5f;
constexpr float kMeanShiftRadiusDeltaE = 6.5f;
constexpr float kClusterMergeRadiusDeltaE = 14.0f;

struct Plane3 {
    double c0 = 0.0;
    double c1 = 0.0;
    double c2 = 0.0;

    inline double eval(double nx, double ny) const noexcept {
        return c0 + c1 * nx + c2 * ny;
    }
};

struct RingSample {
    float nx = 0.0f;
    float ny = 0.0f;
    float v0 = 0.0f;
    float v1 = 0.0f;
    float v2 = 0.0f;
};

// Ensures input image is CV_8UC3 RGB.
bool normalize_rgb_image(const cv::Mat& src, cv::Mat& dst) {
    if (src.empty()) return false;
    if (src.type() == CV_8UC3) {
        dst = src;
        return true;
    }
    if (src.type() == CV_8UC4) {
        cv::cvtColor(src, dst, cv::COLOR_RGBA2RGB);
        return true;
    }
    if (src.type() == CV_8UC1) {
        cv::cvtColor(src, dst, cv::COLOR_GRAY2RGB);
        return true;
    }
    return false;
}

// Ensures mask is binary CV_8UC1 (0 or 255) matching expected size.
bool normalize_binary_mask(const cv::Mat& src, const cv::Size& expected, cv::Mat& dst) {
    if (src.empty() || src.size() != expected) return false;
    cv::Mat gray;
    if (src.type() == CV_8UC1) {
        gray = src;
    }
    else if (src.channels() == 3) {
        cv::cvtColor(src, gray, cv::COLOR_RGB2GRAY);
    }
    else if (src.channels() == 4) {
        cv::cvtColor(src, gray, cv::COLOR_RGBA2GRAY);
    }
    else {
        return false;
    }
    cv::threshold(gray, dst, 127.0, 255.0, cv::THRESH_BINARY);
    return true;
}

// Computes exact percentile in [0, 1] using O(N) nth_element on a scratch vector.
float compute_percentile(std::vector<float>& vals, float p) {
    if (vals.empty()) return 0.0f;
    const size_t n = vals.size();
    const float clamped = std::clamp(p, 0.0f, 1.0f);
    const size_t idx = std::min(n - 1, static_cast<size_t>(clamped * static_cast<float>(n - 1) + 0.5f));
    std::nth_element(vals.begin(), vals.begin() + static_cast<std::ptrdiff_t>(idx), vals.end());
    return vals[idx];
}

// Computes trimmed mean after rejecting bottom `trim_frac` and top `trim_frac` outliers.
float compute_trimmed_center(std::vector<float>& vals, float trim_frac) {
    if (vals.empty()) return 0.0f;
    std::sort(vals.begin(), vals.end());
    const size_t n = vals.size();
    size_t trim = static_cast<size_t>(std::floor(static_cast<float>(n) * trim_frac));
    if (2 * trim >= n) {
        return vals[n / 2];
    }
    double sum = 0.0;
    const size_t begin_i = trim;
    const size_t end_i = n - trim;
    for (size_t i = begin_i; i < end_i; ++i) {
        sum += static_cast<double>(vals[i]);
    }
    return static_cast<float>(sum / static_cast<double>(end_i - begin_i));
}

// Solves symmetric 3x3 linear system A * x = b in double precision with stability guard.
bool solve_3x3_sym(
    double a00, double a01, double a02,
    double a11, double a12, double a22,
    double b0, double b1, double b2,
    Plane3& out) noexcept
{
    const double c00 = a11 * a22 - a12 * a12;
    const double c01 = -(a01 * a22 - a12 * a02);
    const double c02 = a01 * a12 - a11 * a02;
    const double det = a00 * c00 + a01 * c01 + a02 * c02;
    if (std::abs(det) < 1e-12) {
        return false;
    }
    const double c11 = a00 * a22 - a02 * a02;
    const double c12 = -(a00 * a12 - a01 * a02);
    const double c22 = a00 * a11 - a01 * a01;
    const double inv_det = 1.0 / det;

    out.c0 = (c00 * b0 + c01 * b1 + c02 * b2) * inv_det;
    out.c1 = (c01 * b0 + c11 * b1 + c12 * b2) * inv_det;
    out.c2 = (c02 * b0 + c12 * b1 + c22 * b2) * inv_det;
    return true;
}

// Checks whether ring samples have sufficient 2D spatial spread (non-collinear) for plane fitting.
bool has_good_spatial_spread(const std::vector<RingSample>& samples) {
    if (samples.size() < 24) return false;

    double mx = 0.0;
    double my = 0.0;
    for (const auto& s : samples) {
        mx += static_cast<double>(s.nx);
        my += static_cast<double>(s.ny);
    }
    const double inv_n = 1.0 / static_cast<double>(samples.size());
    mx *= inv_n;
    my *= inv_n;

    double sxx = 0.0;
    double sxy = 0.0;
    double syy = 0.0;
    int quad_mask = 0;

    for (const auto& s : samples) {
        const double dx = static_cast<double>(s.nx) - mx;
        const double dy = static_cast<double>(s.ny) - my;
        sxx += dx * dx;
        sxy += dx * dy;
        syy += dy * dy;
        const int q = (dx >= 0.0 ? 1 : 0) | (dy >= 0.0 ? 2 : 0);
        quad_mask |= (1 << q);
    }
    sxx *= inv_n;
    sxy *= inv_n;
    syy *= inv_n;

    const double trace = sxx + syy;
    const double disc = std::sqrt(std::max(0.0, (sxx - syy) * (sxx - syy) + 4.0 * sxy * sxy));
    const double lam1 = 0.5 * (trace + disc);
    const double lam2 = 0.5 * (trace - disc);

    int quads_occupied = 0;
    for (int b = 0; b < 4; ++b) {
        if ((quad_mask & (1 << b)) != 0) ++quads_occupied;
    }

    return (quads_occupied >= 2) && (lam2 >= 0.015) && (lam2 >= 0.025 * std::max(lam1, 1e-6));
}

// Fits joint Huber-IRLS 2D linear planes across 3 channels with outlier-resistant weighting.
bool fit_irls_planes_3ch(
    const std::vector<RingSample>& samples,
    Plane3 out_planes[3],
    float& out_robust_sigma,
    int iterations = 5)
{
    const size_t n = samples.size();
    if (n < 6) return false;

    std::vector<double> weights(n, 1.0);
    std::vector<float> residuals(n, 0.0f);
    out_robust_sigma = 2.0f;

    constexpr double kRidge = 1e-4;

    for (int iter = 0; iter < iterations; ++iter) {
        double a00 = 0.0, a01 = 0.0, a02 = 0.0;
        double a11 = 0.0, a12 = 0.0, a22 = 0.0;
        double b0[3] = { 0.0, 0.0, 0.0 };
        double b1[3] = { 0.0, 0.0, 0.0 };
        double b2[3] = { 0.0, 0.0, 0.0 };

        for (size_t i = 0; i < n; ++i) {
            const double w = weights[i];
            const double x = static_cast<double>(samples[i].nx);
            const double y = static_cast<double>(samples[i].ny);
            const double wx = w * x;
            const double wy = w * y;

            a00 += w;
            a01 += wx;
            a02 += wy;
            a11 += wx * x;
            a12 += wx * y;
            a22 += wy * y;

            const double v[3] = {
                static_cast<double>(samples[i].v0),
                static_cast<double>(samples[i].v1),
                static_cast<double>(samples[i].v2)
            };
            for (int c = 0; c < 3; ++c) {
                b0[c] += w * v[c];
                b1[c] += wx * v[c];
                b2[c] += wy * v[c];
            }
        }

        // Mild ridge regularization on slope terms keeps matrix positive definite near edges.
        const double ridge = kRidge * std::max(1.0, a00);
        for (int c = 0; c < 3; ++c) {
            if (!solve_3x3_sym(
                    a00, a01, a02,
                    a11 + ridge, a12, a22 + ridge,
                    b0[c], b1[c], b2[c],
                    out_planes[c])) {
                return false;
            }
        }

        for (size_t i = 0; i < n; ++i) {
            const double x = static_cast<double>(samples[i].nx);
            const double y = static_cast<double>(samples[i].ny);
            const double d0 = static_cast<double>(samples[i].v0) - out_planes[0].eval(x, y);
            const double d1 = static_cast<double>(samples[i].v1) - out_planes[1].eval(x, y);
            const double d2 = static_cast<double>(samples[i].v2) - out_planes[2].eval(x, y);
            residuals[i] = static_cast<float>(std::sqrt(d0 * d0 + d1 * d1 + d2 * d2));
        }

        std::vector<float> res_copy = residuals;
        const float med = compute_percentile(res_copy, 0.5f);
        const float sigma = std::max(1.25f, 1.4826f * med);
        out_robust_sigma = sigma;
        const float huber_delta = 1.345f * sigma;
        const float strong_cut = 3.5f * huber_delta;

        for (size_t i = 0; i < n; ++i) {
            const float r = residuals[i];
            if (r <= huber_delta) {
                weights[i] = 1.0;
            }
            else if (r <= strong_cut) {
                weights[i] = static_cast<double>(huber_delta / r);
            }
            else {
                // Strongly suppress hard ink outlines touching the border ring.
                const double ratio = static_cast<double>(huber_delta / r);
                weights[i] = ratio * ratio * 0.25;
            }
        }
    }

    return true;
}

// Builds a morphological border ring at an exact pixel radius outside target_mask,
// strictly excluding any masked pixels in exclude_mask.
cv::Mat make_ring_at_radius(
    const cv::Mat& target_mask,
    const cv::Mat& exclude_mask,
    int radius)
{
    const int ksize = radius * 2 + 1;
    cv::Mat kernel = cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(ksize, ksize));
    cv::Mat dilated;
    cv::dilate(target_mask, dilated, kernel);
    cv::Mat ring = dilated & (~target_mask);
    if (!exclude_mask.empty() && exclude_mask.size() == target_mask.size()) {
        ring &= (~exclude_mask);
    }
    return ring;
}

// Extracts tight inner border ring (1..4 px, expanding to 6 px then 10 px only if sparse),
// excluding any pixels in exclude_mask.
cv::Mat build_border_ring(
    const cv::Mat& target_mask,
    const cv::Mat& exclude_mask,
    int min_pixels = 24)
{
    cv::Mat ring = make_ring_at_radius(target_mask, exclude_mask, kTightRingRadiusPx);
    int cnt = cv::countNonZero(ring);
    if (cnt < std::max(min_pixels, 36)) {
        cv::Mat mid = make_ring_at_radius(target_mask, exclude_mask, kMidRingRadiusPx);
        const int mid_cnt = cv::countNonZero(mid);
        if (mid_cnt > cnt) {
            ring = std::move(mid);
            cnt = mid_cnt;
        }
    }
    if (cnt < min_pixels) {
        cv::Mat wide = make_ring_at_radius(target_mask, exclude_mask, kFallbackRingRadiusPx);
        if (cv::countNonZero(wide) > cnt) {
            ring = std::move(wide);
        }
    }
    return ring;
}

// Finds the continuous dominant color mode in CIELAB using a shifted coarse density seed
// (immune to neutral a=0, b=0 bin-boundary splitting) followed by 4 mean-shift iterations.
cv::Vec3f find_dominant_lab_mode(const std::vector<cv::Vec3f>& lab_pts) {
    if (lab_pts.empty()) {
        return cv::Vec3f(0.0f, 0.0f, 0.0f);
    }

    constexpr size_t kMaxSub = 512u;
    std::vector<cv::Vec3f> sub;
    if (lab_pts.size() <= kMaxSub) {
        sub = lab_pts;
    }
    else {
        sub.reserve(kMaxSub);
        const double step = static_cast<double>(lab_pts.size() - 1) / static_cast<double>(kMaxSub - 1);
        for (size_t i = 0; i < kMaxSub; ++i) {
            const size_t idx = std::min(lab_pts.size() - 1, static_cast<size_t>(std::llround(static_cast<double>(i) * step)));
            sub.push_back(lab_pts[idx]);
        }
    }

    // Coarse shifted grid: 11 x 23 x 23 = 5819 cells; shift avoids a=0, b=0 boundaries.
    constexpr int kBinsL = 11;
    constexpr int kBinsAB = 23;
    std::array<int, kBinsL * kBinsAB * kBinsAB> counts{};
    std::vector<int> keys(sub.size(), 0);

    int best_key = 0;
    int best_cnt = 0;
    for (size_t i = 0; i < sub.size(); ++i) {
        const int bL = std::clamp(static_cast<int>(std::floor((sub[i][0] + 5.0f) / 10.0f)), 0, kBinsL - 1);
        const int ba = std::clamp(static_cast<int>(std::floor((sub[i][1] + 134.0f) / 12.0f)), 0, kBinsAB - 1);
        const int bb = std::clamp(static_cast<int>(std::floor((sub[i][2] + 134.0f) / 12.0f)), 0, kBinsAB - 1);
        const int key = (bL * kBinsAB + ba) * kBinsAB + bb;
        keys[i] = key;
        const int c = ++counts[static_cast<size_t>(key)];
        if (c > best_cnt) {
            best_cnt = c;
            best_key = key;
        }
    }

    cv::Vec3d acc(0.0, 0.0, 0.0);
    int n_seed = 0;
    for (size_t i = 0; i < sub.size(); ++i) {
        if (keys[i] == best_key) {
            acc[0] += static_cast<double>(sub[i][0]);
            acc[1] += static_cast<double>(sub[i][1]);
            acc[2] += static_cast<double>(sub[i][2]);
            ++n_seed;
        }
    }

    cv::Vec3f center = (n_seed > 0)
        ? cv::Vec3f(
            static_cast<float>(acc[0] / static_cast<double>(n_seed)),
            static_cast<float>(acc[1] / static_cast<double>(n_seed)),
            static_cast<float>(acc[2] / static_cast<double>(n_seed)))
        : sub[0];

    const float r2 = kMeanShiftRadiusDeltaE * kMeanShiftRadiusDeltaE;
    for (int iter = 0; iter < 4; ++iter) {
        cv::Vec3d msum(0.0, 0.0, 0.0);
        int mcnt = 0;
        for (const auto& p : sub) {
            const float d0 = p[0] - center[0];
            const float d1 = p[1] - center[1];
            const float d2 = p[2] - center[2];
            if (d0 * d0 + d1 * d1 + d2 * d2 <= r2) {
                msum[0] += static_cast<double>(p[0]);
                msum[1] += static_cast<double>(p[1]);
                msum[2] += static_cast<double>(p[2]);
                ++mcnt;
            }
        }
        if (mcnt == 0) break;
        center[0] = static_cast<float>(msum[0] / static_cast<double>(mcnt));
        center[1] = static_cast<float>(msum[1] / static_cast<double>(mcnt));
        center[2] = static_cast<float>(msum[2] / static_cast<double>(mcnt));
    }

    return center;
}

// Bin-boundary-free greedy spherical clustering in CIELAB (counts perceptually distinct modes).
int count_distinct_lab_clusters(
    const std::vector<cv::Vec3f>& pts,
    float radius = kClusterMergeRadiusDeltaE,
    float min_frac = 0.05f)
{
    if (pts.empty()) return 0;

    constexpr size_t kMaxSub = 512u;
    std::vector<cv::Vec3f> sub;
    if (pts.size() <= kMaxSub) {
        sub = pts;
    }
    else {
        sub.reserve(kMaxSub);
        const double step = static_cast<double>(pts.size() - 1) / static_cast<double>(kMaxSub - 1);
        for (size_t i = 0; i < kMaxSub; ++i) {
            const size_t idx = std::min(pts.size() - 1, static_cast<size_t>(std::llround(static_cast<double>(i) * step)));
            sub.push_back(pts[idx]);
        }
    }

    const float r2 = radius * radius;
    std::vector<cv::Vec3f> centers;
    std::vector<int> counts;
    centers.reserve(16);
    counts.reserve(16);

    for (const auto& p : sub) {
        int best_i = -1;
        float best_d2 = r2 + 1.0f;
        for (size_t ci = 0; ci < centers.size(); ++ci) {
            const float d0 = p[0] - centers[ci][0];
            const float d1 = p[1] - centers[ci][1];
            const float d2 = p[2] - centers[ci][2];
            const float dist2 = d0 * d0 + d1 * d1 + d2 * d2;
            if (dist2 < best_d2) {
                best_d2 = dist2;
                best_i = static_cast<int>(ci);
            }
        }
        if (best_i >= 0 && best_d2 <= r2) {
            const size_t idx = static_cast<size_t>(best_i);
            const int cnt = counts[idx];
            const float inv_n = 1.0f / static_cast<float>(cnt + 1);
            centers[idx] = (centers[idx] * static_cast<float>(cnt) + p) * inv_n;
            counts[idx] = cnt + 1;
        }
        else {
            centers.push_back(p);
            counts.push_back(1);
        }
    }

    // Merge any clusters whose running centers drifted within radius.
    bool merged = true;
    while (merged) {
        merged = false;
        for (size_t i = 0; i < centers.size() && !merged; ++i) {
            for (size_t j = i + 1; j < centers.size(); ++j) {
                const float d0 = centers[i][0] - centers[j][0];
                const float d1 = centers[i][1] - centers[j][1];
                const float d2 = centers[i][2] - centers[j][2];
                if (d0 * d0 + d1 * d1 + d2 * d2 <= r2) {
                    const int tot = counts[i] + counts[j];
                    const float inv_t = 1.0f / static_cast<float>(tot);
                    centers[i] = (centers[i] * static_cast<float>(counts[i]) + centers[j] * static_cast<float>(counts[j])) * inv_t;
                    counts[i] = tot;
                    centers.erase(centers.begin() + static_cast<std::ptrdiff_t>(j));
                    counts.erase(counts.begin() + static_cast<std::ptrdiff_t>(j));
                    merged = true;
                    break;
                }
            }
        }
    }

    const int min_sup = std::max(4, static_cast<int>(std::ceil(static_cast<double>(min_frac) * static_cast<double>(sub.size()))));
    int distinct = 0;
    for (int c : counts) {
        if (c >= min_sup) {
            ++distinct;
        }
    }
    return distinct;
}

// Computes robust dominant-cluster inlier RGB color from ring pixels so grazed dark
// bubble outlines are completely ignored (never tinting white bubbles grey).
bool compute_dominant_ring_rgb(
    const cv::Mat& roi_rgb,
    const cv::Mat& ring_mask,
    const cv::Mat& fallback_unmasked,
    const cv::Scalar* hint_rgb,
    cv::Vec3f& out_rgb)
{
    std::vector<cv::Vec3b> sample_rgb;
    auto collect = [&](const cv::Mat& sample_mask) {
        sample_rgb.clear();
        for (int y = 0; y < roi_rgb.rows; ++y) {
            const uint8_t* mp = sample_mask.ptr<uint8_t>(y);
            const cv::Vec3b* rp = roi_rgb.ptr<cv::Vec3b>(y);
            for (int x = 0; x < roi_rgb.cols; ++x) {
                if (mp[x] > 127) {
                    sample_rgb.push_back(rp[x]);
                }
            }
        }
    };

    collect(ring_mask);
    if (sample_rgb.empty() && !fallback_unmasked.empty()) {
        collect(fallback_unmasked);
    }

    if (sample_rgb.empty()) {
        if (hint_rgb != nullptr) {
            out_rgb = cv::Vec3f(
                static_cast<float>((*hint_rgb)[0]),
                static_cast<float>((*hint_rgb)[1]),
                static_cast<float>((*hint_rgb)[2]));
            return true;
        }
        return false;
    }

    // Convert collected RGB samples (1 x N strip) to floating-point CIELAB.
    const int n = static_cast<int>(sample_rgb.size());
    cv::Mat strip_u8(1, n, CV_8UC3, sample_rgb.data());
    cv::Mat strip_f32;
    strip_u8.convertTo(strip_f32, CV_32FC3, 1.0 / 255.0);
    cv::Mat strip_lab;
    cv::cvtColor(strip_f32, strip_lab, cv::COLOR_RGB2Lab);

    std::vector<cv::Vec3f> lab_pts;
    lab_pts.reserve(sample_rgb.size());
    const cv::Vec3f* lp = strip_lab.ptr<cv::Vec3f>(0);
    for (int i = 0; i < n; ++i) {
        lab_pts.push_back(lp[i]);
    }

    const cv::Vec3f dom_lab = find_dominant_lab_mode(lab_pts);
    const float inlier_r2 = kDominantInlierDeltaE * kDominantInlierDeltaE;

    std::vector<float> rs;
    std::vector<float> gs;
    std::vector<float> bs;
    rs.reserve(sample_rgb.size());
    gs.reserve(sample_rgb.size());
    bs.reserve(sample_rgb.size());

    for (size_t i = 0; i < sample_rgb.size(); ++i) {
        const float d0 = lab_pts[i][0] - dom_lab[0];
        const float d1 = lab_pts[i][1] - dom_lab[1];
        const float d2 = lab_pts[i][2] - dom_lab[2];
        if (d0 * d0 + d1 * d1 + d2 * d2 <= inlier_r2) {
            rs.push_back(static_cast<float>(sample_rgb[i][0]));
            gs.push_back(static_cast<float>(sample_rgb[i][1]));
            bs.push_back(static_cast<float>(sample_rgb[i][2]));
        }
    }

    if (rs.size() < 4u) {
        rs.clear();
        gs.clear();
        bs.clear();
        for (const auto& px : sample_rgb) {
            rs.push_back(static_cast<float>(px[0]));
            gs.push_back(static_cast<float>(px[1]));
            bs.push_back(static_cast<float>(px[2]));
        }
    }

    out_rgb[0] = compute_trimmed_center(rs, kTrimFraction);
    out_rgb[1] = compute_trimmed_center(gs, kTrimFraction);
    out_rgb[2] = compute_trimmed_center(bs, kTrimFraction);
    return true;
}

// Edge-aware ~1.5 px feathered anti-aliased boundary blend mask:
// - 100% fill strictly inside the eroded interior (zero text ghosting)
// - Smooth sub-pixel feather on the 1.5 px boundary rim
// - Zero bleed outside the mask onto high-contrast ink outlines / borders or other masked regions
void compute_edge_aware_alpha(
    const cv::Mat& orig_rgb,
    const cv::Mat& fill_rgb,
    const cv::Mat& bin_mask,
    cv::Mat& out_alpha_f32,
    const cv::Mat& exclude_mask = cv::Mat())
{
    cv::Mat mask_f;
    bin_mask.convertTo(mask_f, CV_32FC1, 1.0 / 255.0);

    // Gaussian sigma=0.9 over 5x5 yields a clean ~1.5 px visual feather across the boundary.
    cv::GaussianBlur(mask_f, out_alpha_f32, cv::Size(5, 5), 0.9, 0.9, cv::BORDER_REPLICATE);

    cv::Mat eroded;
    cv::Mat k3 = cv::getStructuringElement(cv::MORPH_CROSS, cv::Size(3, 3));
    cv::erode(bin_mask, eroded, k3);
    const bool has_excl = !exclude_mask.empty() && exclude_mask.size() == bin_mask.size() && exclude_mask.type() == CV_8UC1;

    for (int y = 0; y < bin_mask.rows; ++y) {
        const uint8_t* mp = bin_mask.ptr<uint8_t>(y);
        const uint8_t* ep = eroded.ptr<uint8_t>(y);
        const uint8_t* xp = has_excl ? exclude_mask.ptr<uint8_t>(y) : nullptr;
        const cv::Vec3b* op = orig_rgb.ptr<cv::Vec3b>(y);
        const cv::Vec3b* fp = fill_rgb.ptr<cv::Vec3b>(y);
        float* ap = out_alpha_f32.ptr<float>(y);

        for (int x = 0; x < bin_mask.cols; ++x) {
            if (ep[x] > 127) {
                ap[x] = 1.0f;
                continue;
            }

            const float diff = (
                std::abs(static_cast<float>(op[x][0]) - static_cast<float>(fp[x][0])) +
                std::abs(static_cast<float>(op[x][1]) - static_cast<float>(fp[x][1])) +
                std::abs(static_cast<float>(op[x][2]) - static_cast<float>(fp[x][2]))) / 3.0f;

            if (mp[x] > 127) {
                // Outer 1 px rim inside the mask:
                // Force full replacement if ink touches the mask edge, otherwise smooth anti-alias.
                if (diff > 22.0f) {
                    ap[x] = 1.0f;
                }
                else {
                    ap[x] = std::max(ap[x], 0.72f);
                }
            }
            else if (xp && xp[x] > 127) {
                // Never bleed into a neighboring masked region cleaned by LaMa/Moebius.
                ap[x] = 0.0f;
            }
            else {
                // Outside the mask: protect dark bubble borders / linework from any feather bleed.
                float a = ap[x];
                if (a < 0.02f || diff >= 28.0f) {
                    a = 0.0f;
                }
                else if (diff > 14.0f) {
                    a *= (28.0f - diff) / 14.0f;
                }
                ap[x] = a;
            }
        }
    }
}

void blend_fill_onto_rgb(
    cv::Mat& dst_rgb,
    const cv::Mat& fill_rgb,
    const cv::Mat& alpha_f32)
{
    for (int y = 0; y < dst_rgb.rows; ++y) {
        cv::Vec3b* dp = dst_rgb.ptr<cv::Vec3b>(y);
        const cv::Vec3b* fp = fill_rgb.ptr<cv::Vec3b>(y);
        const float* ap = alpha_f32.ptr<float>(y);

        for (int x = 0; x < dst_rgb.cols; ++x) {
            const float a = ap[x];
            if (a <= 0.0f) continue;
            if (a >= 0.999f) {
                dp[x] = fp[x];
                continue;
            }
            const float inv_a = 1.0f - a;
            for (int c = 0; c < 3; ++c) {
                const float v = static_cast<float>(fp[x][c]) * a + static_cast<float>(dp[x][c]) * inv_a;
                dp[x][c] = static_cast<uint8_t>(std::clamp(static_cast<int>(v + 0.5f), 0, 255));
            }
        }
    }
}

// Red-Black SOR Laplace solver for 3-channel harmonic residual diffusion.
// state grid: 0 = fixed Dirichlet boundary, 1 = unknown interior to solve, 2 = Neumann ignored (other masks).
void run_red_black_sor(
    cv::Mat& u_f32c3,
    const cv::Mat& state_u8,
    int iterations,
    float omega,
    const cv::Vec3f& min_res,
    const cv::Vec3f& max_res)
{
    const int H = u_f32c3.rows;
    const int W = u_f32c3.cols;
    if (H < 2 || W < 2) return;

    // Collect row bounds of active (state == 1) pixels to skip empty rows entirely.
    std::vector<int> row_min_x(static_cast<size_t>(H), W);
    std::vector<int> row_max_x(static_cast<size_t>(H), -1);
    int y_start = H;
    int y_end = -1;

    for (int y = 0; y < H; ++y) {
        const uint8_t* sp = state_u8.ptr<uint8_t>(y);
        for (int x = 0; x < W; ++x) {
            if (sp[x] == 1) {
                if (x < row_min_x[static_cast<size_t>(y)]) row_min_x[static_cast<size_t>(y)] = x;
                if (x > row_max_x[static_cast<size_t>(y)]) row_max_x[static_cast<size_t>(y)] = x;
                if (y < y_start) y_start = y;
                if (y > y_end) y_end = y;
            }
        }
    }
    if (y_start > y_end) return;

    for (int it = 0; it < iterations; ++it) {
        for (int parity = 0; parity < 2; ++parity) {
            for (int y = y_start; y <= y_end; ++y) {
                const int xmin = row_min_x[static_cast<size_t>(y)];
                const int xmax = row_max_x[static_cast<size_t>(y)];
                if (xmin > xmax) continue;

                const uint8_t* sp_cur = state_u8.ptr<uint8_t>(y);
                const uint8_t* sp_up = (y > 0) ? state_u8.ptr<uint8_t>(y - 1) : nullptr;
                const uint8_t* sp_dn = (y + 1 < H) ? state_u8.ptr<uint8_t>(y + 1) : nullptr;

                cv::Vec3f* up_cur = u_f32c3.ptr<cv::Vec3f>(y);
                const cv::Vec3f* up_up = (y > 0) ? u_f32c3.ptr<cv::Vec3f>(y - 1) : nullptr;
                const cv::Vec3f* up_dn = (y + 1 < H) ? u_f32c3.ptr<cv::Vec3f>(y + 1) : nullptr;

                int x = xmin;
                if (((y + x) & 1) != parity) ++x;

                for (; x <= xmax; x += 2) {
                    if (sp_cur[x] != 1) continue;

                    cv::Vec3f sum(0.0f, 0.0f, 0.0f);
                    int cnt = 0;

                    if (sp_up && sp_up[x] != 2) {
                        sum += up_up[x];
                        ++cnt;
                    }
                    if (sp_dn && sp_dn[x] != 2) {
                        sum += up_dn[x];
                        ++cnt;
                    }
                    if (x > 0 && sp_cur[x - 1] != 2) {
                        sum += up_cur[x - 1];
                        ++cnt;
                    }
                    if (x + 1 < W && sp_cur[x + 1] != 2) {
                        sum += up_cur[x + 1];
                        ++cnt;
                    }

                    if (cnt > 0) {
                        const float inv_cnt = 1.0f / static_cast<float>(cnt);
                        cv::Vec3f next = up_cur[x] + omega * (sum * inv_cnt - up_cur[x]);
                        next[0] = std::clamp(next[0], min_res[0], max_res[0]);
                        next[1] = std::clamp(next[1], min_res[1], max_res[1]);
                        next[2] = std::clamp(next[2], min_res[2], max_res[2]);
                        up_cur[x] = next;
                    }
                }
            }
        }
    }
}

// Multi-scale coarse-to-fine wrapper around Red-Black SOR so even large 200x200+ radial
// gradient bubbles converge seamlessly in < 1 ms.
void solve_harmonic_multiscale(
    cv::Mat& u_f32c3,
    const cv::Mat& state_u8,
    const cv::Vec3f& min_res,
    const cv::Vec3f& max_res,
    int depth = 0)
{
    const int H = u_f32c3.rows;
    const int W = u_f32c3.cols;

    if (depth < 2 && std::max(H, W) >= 48 && std::min(H, W) >= 16) {
        const int cH = (H + 1) / 2;
        const int cW = (W + 1) / 2;
        cv::Mat cu(cH, cW, CV_32FC3, cv::Scalar(0.0f, 0.0f, 0.0f));
        cv::Mat cstate(cH, cW, CV_8UC1, cv::Scalar(2));

        for (int cy = 0; cy < cH; ++cy) {
            cv::Vec3f* cup = cu.ptr<cv::Vec3f>(cy);
            uint8_t* csp = cstate.ptr<uint8_t>(cy);
            const int fy0 = cy * 2;
            const int fy1 = std::min(fy0 + 1, H - 1);

            for (int cx = 0; cx < cW; ++cx) {
                const int fx0 = cx * 2;
                const int fx1 = std::min(fx0 + 1, W - 1);

                cv::Vec3f dir_sum(0.0f, 0.0f, 0.0f);
                int dir_cnt = 0;
                bool has_unknown = false;

                for (int fy = fy0; fy <= fy1; ++fy) {
                    const uint8_t* fsp = state_u8.ptr<uint8_t>(fy);
                    const cv::Vec3f* fup = u_f32c3.ptr<cv::Vec3f>(fy);
                    for (int fx = fx0; fx <= fx1; ++fx) {
                        if (fsp[fx] == 0) {
                            dir_sum += fup[fx];
                            ++dir_cnt;
                        }
                        else if (fsp[fx] == 1) {
                            has_unknown = true;
                        }
                    }
                }

                if (dir_cnt > 0) {
                    csp[cx] = 0;
                    cup[cx] = dir_sum * (1.0f / static_cast<float>(dir_cnt));
                }
                else if (has_unknown) {
                    csp[cx] = 1;
                    cup[cx] = cv::Vec3f(0.0f, 0.0f, 0.0f);
                }
                else {
                    csp[cx] = 2;
                }
            }
        }

        solve_harmonic_multiscale(cu, cstate, min_res, max_res, depth + 1);

        cv::Mat up;
        cv::resize(cu, up, cv::Size(W, H), 0.0, 0.0, cv::INTER_LINEAR);
        for (int y = 0; y < H; ++y) {
            const uint8_t* sp = state_u8.ptr<uint8_t>(y);
            const cv::Vec3f* srcp = up.ptr<cv::Vec3f>(y);
            cv::Vec3f* dstp = u_f32c3.ptr<cv::Vec3f>(y);
            for (int x = 0; x < W; ++x) {
                if (sp[x] == 1) {
                    dstp[x] = srcp[x];
                }
            }
        }
    }

    const int iters = (depth == 0) ? 50 : 45;
    run_red_black_sor(u_f32c3, state_u8, iters, 1.72f, min_res, max_res);
}

// Computes raw reconstructed solid fill image (using dominant-cluster inlier RGB).
bool compute_solid_fill_image(
    const cv::Mat& roi_rgb,
    const cv::Mat& bin_mask,
    const cv::Mat& exclude_mask,
    const cv::Scalar* hint_rgb,
    cv::Mat& out_fill_rgb)
{
    cv::Mat ring = build_border_ring(bin_mask, exclude_mask, 8);
    cv::Mat fallback_unmasked = ~bin_mask;
    if (!exclude_mask.empty() && exclude_mask.size() == bin_mask.size()) {
        fallback_unmasked &= (~exclude_mask);
    }

    cv::Vec3f solid_f;
    if (!compute_dominant_ring_rgb(roi_rgb, ring, fallback_unmasked, hint_rgb, solid_f)) {
        return false;
    }

    const cv::Scalar fill_color(
        static_cast<double>(std::clamp(static_cast<int>(solid_f[0] + 0.5f), 0, 255)),
        static_cast<double>(std::clamp(static_cast<int>(solid_f[1] + 0.5f), 0, 255)),
        static_cast<double>(std::clamp(static_cast<int>(solid_f[2] + 0.5f), 0, 255)));

    out_fill_rgb.create(roi_rgb.size(), CV_8UC3);
    out_fill_rgb.setTo(fill_color);
    return true;
}

// Computes raw reconstructed IRLS 2D linear plane + harmonic residual fill image.
bool compute_gradient_fill_image(
    const cv::Mat& roi_rgb,
    const cv::Mat& bin_mask,
    const cv::Mat& exclude_mask,
    cv::Mat& out_fill_rgb)
{
    cv::Mat ring = build_border_ring(bin_mask, exclude_mask, 16);

    const double cx = static_cast<double>(roi_rgb.cols - 1) * 0.5;
    const double cy = static_cast<double>(roi_rgb.rows - 1) * 0.5;
    const double inv_hx = 1.0 / std::max(1.0, static_cast<double>(roi_rgb.cols) * 0.5);
    const double inv_hy = 1.0 / std::max(1.0, static_cast<double>(roi_rgb.rows) * 0.5);

    std::vector<RingSample> samples;
    samples.reserve(static_cast<size_t>(std::max(64, cv::countNonZero(ring))));

    for (int y = 0; y < roi_rgb.rows; ++y) {
        const uint8_t* rp_m = ring.ptr<uint8_t>(y);
        const cv::Vec3b* rp_c = roi_rgb.ptr<cv::Vec3b>(y);
        const float ny = static_cast<float>((static_cast<double>(y) - cy) * inv_hy);
        for (int x = 0; x < roi_rgb.cols; ++x) {
            if (rp_m[x] > 127) {
                RingSample s;
                s.nx = static_cast<float>((static_cast<double>(x) - cx) * inv_hx);
                s.ny = ny;
                s.v0 = static_cast<float>(rp_c[x][0]);
                s.v1 = static_cast<float>(rp_c[x][1]);
                s.v2 = static_cast<float>(rp_c[x][2]);
                samples.push_back(s);
            }
        }
    }

    Plane3 planes[3];
    float robust_sigma = 2.0f;
    const bool plane_ok = has_good_spatial_spread(samples) &&
        fit_irls_planes_3ch(samples, planes, robust_sigma, 5);

    if (!plane_ok) {
        // Degenerate geometry fallback: solid trimmed fill is always safer than unstable extrapolation.
        return compute_solid_fill_image(roi_rgb, bin_mask, exclude_mask, nullptr, out_fill_rgb);
    }

    // Step 2: Prepare boundary residuals (orig - plane) with Huber/outlier gating so
    // any black bubble outline touching the mask edge cannot bleed dark streaks inward.
    const float soft_tau = std::max(14.0f, 3.0f * robust_sigma);
    const float hard_cut = std::max(46.0f, 6.0f * robust_sigma);

    cv::Mat u_res(roi_rgb.size(), CV_32FC3, cv::Scalar(0.0f, 0.0f, 0.0f));
    cv::Mat state(roi_rgb.size(), CV_8UC1, cv::Scalar(0));
    const bool has_excl = !exclude_mask.empty() && exclude_mask.size() == bin_mask.size();

    cv::Vec3f min_res(0.0f, 0.0f, 0.0f);
    cv::Vec3f max_res(0.0f, 0.0f, 0.0f);

    for (int y = 0; y < roi_rgb.rows; ++y) {
        const uint8_t* mp = bin_mask.ptr<uint8_t>(y);
        const uint8_t* xp = has_excl ? exclude_mask.ptr<uint8_t>(y) : nullptr;
        const cv::Vec3b* cp = roi_rgb.ptr<cv::Vec3b>(y);
        uint8_t* sp = state.ptr<uint8_t>(y);
        cv::Vec3f* up = u_res.ptr<cv::Vec3f>(y);
        const double ny = (static_cast<double>(y) - cy) * inv_hy;

        for (int x = 0; x < roi_rgb.cols; ++x) {
            if (mp[x] > 127) {
                sp[x] = 1; // Solve interior
                continue;
            }
            if (xp && xp[x] > 127) {
                sp[x] = 2; // Another masked region -> Neumann ignored
                continue;
            }

            sp[x] = 0; // Fixed Dirichlet boundary
            const double nx = (static_cast<double>(x) - cx) * inv_hx;
            const float d0 = static_cast<float>(cp[x][0]) - static_cast<float>(planes[0].eval(nx, ny));
            const float d1 = static_cast<float>(cp[x][1]) - static_cast<float>(planes[1].eval(nx, ny));
            const float d2 = static_cast<float>(cp[x][2]) - static_cast<float>(planes[2].eval(nx, ny));
            const float norm = std::sqrt(d0 * d0 + d1 * d1 + d2 * d2);

            float scale = 1.0f;
            if (norm >= hard_cut) {
                scale = 0.0f;
            }
            else if (norm > soft_tau) {
                // Smoothly taper outlier boundary residuals down to 0 before hard_cut.
                const float t = (hard_cut - norm) / std::max(1.0f, hard_cut - soft_tau);
                scale = t * t;
            }

            const cv::Vec3f r(d0 * scale, d1 * scale, d2 * scale);
            up[x] = r;
            for (int c = 0; c < 3; ++c) {
                if (r[c] < min_res[c]) min_res[c] = r[c];
                if (r[c] > max_res[c]) max_res[c] = r[c];
            }
        }
    }

    solve_harmonic_multiscale(u_res, state, min_res, max_res, 0);

    out_fill_rgb.create(roi_rgb.size(), CV_8UC3);
    for (int y = 0; y < roi_rgb.rows; ++y) {
        const cv::Vec3f* up = u_res.ptr<cv::Vec3f>(y);
        cv::Vec3b* outp = out_fill_rgb.ptr<cv::Vec3b>(y);
        const double ny = (static_cast<double>(y) - cy) * inv_hy;

        for (int x = 0; x < roi_rgb.cols; ++x) {
            const double nx = (static_cast<double>(x) - cx) * inv_hx;
            for (int c = 0; c < 3; ++c) {
                const double val = planes[c].eval(nx, ny) + static_cast<double>(up[x][c]);
                outp[x][c] = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(val)), 0, 255));
            }
        }
    }
    return true;
}

} // namespace

std::vector<CleanRegionPlan> classify_regions(
    const cv::Mat& page_rgb,
    const cv::Mat& page_mask,
    InpaintEngine mode,
    const AppSettings& settings,
    const std::vector<cv::Rect>& hint_boxes,
    const std::vector<RegionHint>& region_hints)
{
    std::vector<CleanRegionPlan> plans;

    cv::Mat rgb;
    if (!normalize_rgb_image(page_rgb, rgb)) {
        LOG_WARN("adaptive_cleaner::classify_regions: empty or unsupported RGB image");
        return plans;
    }

    cv::Mat bin_mask;
    if (!normalize_binary_mask(page_mask, rgb.size(), bin_mask)) {
        LOG_WARN("adaptive_cleaner::classify_regions: empty or mismatched page_mask");
        return plans;
    }

    if (cv::countNonZero(bin_mask) == 0) {
        return plans;
    }

    const int W = rgb.cols;
    const int H = rgb.rows;
    const cv::Rect page_bounds(0, 0, W, H);

    // ------------------------------------------------------------------
    // 1. Cluster masked pixels cohesively (by region_hints / hint_boxes + ~14 px merge)
    // ------------------------------------------------------------------
    cv::Mat cc_labels;
    cv::Mat cc_stats;
    cv::Mat cc_centroids;
    const int num_cc = cv::connectedComponentsWithStats(
        bin_mask, cc_labels, cc_stats, cc_centroids, 8, CV_32S);

    struct ValidHint {
        cv::Rect rect;
        bool has_semantic = false;
        bool enclosed_bubble = false;
        bool borderless_or_sfx = false;
    };

    std::vector<ValidHint> valid_hints;
    if (!region_hints.empty()) {
        valid_hints.reserve(region_hints.size());
        for (const auto& rh : region_hints) {
            const cv::Rect clamped = rh.bbox & page_bounds;
            if (clamped.width <= 0 || clamped.height <= 0) continue;
            ValidHint vh;
            vh.rect = clamped;
            vh.has_semantic = true;
            const bool free_slot = (rh.ocr_btype_id == 4 || rh.ocr_btype_id == 8 || rh.ocr_btype_id == 16);
            vh.borderless_or_sfx = rh.is_sfx || rh.is_borderless || free_slot;
            vh.enclosed_bubble = !vh.borderless_or_sfx;
            valid_hints.push_back(vh);
        }
    }
    else {
        valid_hints.reserve(hint_boxes.size());
        for (const auto& hb : hint_boxes) {
            const cv::Rect clamped = hb & page_bounds;
            if (clamped.width > 0 && clamped.height > 0) {
                ValidHint vh;
                vh.rect = clamped;
                valid_hints.push_back(vh);
            }
        }
    }

    // cluster_map assigns every masked pixel to a 1-based cluster ID (0 = unmasked).
    cv::Mat cluster_map(H, W, CV_32SC1, cv::Scalar(0));
    int next_cluster_id = 1;

    std::vector<int> cc_to_hint(static_cast<size_t>(num_cc), -1);
    std::vector<ValidHint> cid_semantics(1); // 1-indexed by cluster ID
    bool has_unassigned = false;

    if (!valid_hints.empty()) {
        std::vector<int> hint_cluster_id(valid_hints.size(), 0);
        for (int k = 1; k < num_cc; ++k) {
            const int x = cc_stats.at<int>(k, cv::CC_STAT_LEFT);
            const int y = cc_stats.at<int>(k, cv::CC_STAT_TOP);
            const int w = cc_stats.at<int>(k, cv::CC_STAT_WIDTH);
            const int h = cc_stats.at<int>(k, cv::CC_STAT_HEIGHT);
            const cv::Rect cc_rect(x, y, w, h);
            const cv::Point centroid(
                static_cast<int>(std::lround(cc_centroids.at<double>(k, 0))),
                static_cast<int>(std::lround(cc_centroids.at<double>(k, 1))));

            int best_hint = -1;
            int best_overlap = 0;
            for (size_t hi = 0; hi < valid_hints.size(); ++hi) {
                const cv::Rect& hr = valid_hints[hi].rect;
                const cv::Rect expanded(
                    std::max(0, hr.x - 4),
                    std::max(0, hr.y - 4),
                    std::min(W, hr.x + hr.width + 4) - std::max(0, hr.x - 4),
                    std::min(H, hr.y + hr.height + 4) - std::max(0, hr.y - 4));
                const cv::Rect inter = cc_rect & expanded;
                const int area = inter.width * inter.height;
                if (area > best_overlap) {
                    best_overlap = area;
                    best_hint = static_cast<int>(hi);
                }
                else if (best_overlap == 0 && expanded.contains(centroid)) {
                    best_hint = static_cast<int>(hi);
                }
            }

            if (best_hint >= 0) {
                if (hint_cluster_id[static_cast<size_t>(best_hint)] == 0) {
                    hint_cluster_id[static_cast<size_t>(best_hint)] = next_cluster_id++;
                    cid_semantics.push_back(valid_hints[static_cast<size_t>(best_hint)]);
                }
                cc_to_hint[static_cast<size_t>(k)] = hint_cluster_id[static_cast<size_t>(best_hint)];
            }
            else {
                has_unassigned = true;
            }
        }

        cv::Mat unassigned_mask;
        if (has_unassigned) {
            unassigned_mask = cv::Mat::zeros(H, W, CV_8UC1);
        }

        for (int y = 0; y < H; ++y) {
            const int* lp = cc_labels.ptr<int>(y);
            int* cp = cluster_map.ptr<int>(y);
            uint8_t* up = has_unassigned ? unassigned_mask.ptr<uint8_t>(y) : nullptr;
            for (int x = 0; x < W; ++x) {
                const int lbl = lp[x];
                if (lbl <= 0) continue;
                const int cid = cc_to_hint[static_cast<size_t>(lbl)];
                if (cid > 0) {
                    cp[x] = cid;
                }
                else if (up) {
                    up[x] = 255;
                }
            }
        }

        if (has_unassigned) {
            const int mk = kMergeGlyphRadiusPx * 2 + 1;
            cv::Mat merge_kernel = cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(mk, mk));
            cv::Mat merged;
            cv::dilate(unassigned_mask, merged, merge_kernel);
            cv::Mat dil_labels;
            const int num_dil = cv::connectedComponents(merged, dil_labels, 8, CV_32S);
            const int base_id = next_cluster_id;
            next_cluster_id += std::max(0, num_dil - 1);
            cid_semantics.resize(static_cast<size_t>(next_cluster_id));

            for (int y = 0; y < H; ++y) {
                const uint8_t* up = unassigned_mask.ptr<uint8_t>(y);
                const int* dp = dil_labels.ptr<int>(y);
                int* cp = cluster_map.ptr<int>(y);
                for (int x = 0; x < W; ++x) {
                    if (up[x] > 127 && dp[x] > 0) {
                        cp[x] = base_id + (dp[x] - 1);
                    }
                }
            }
        }
    }
    else {
        const int mk = kMergeGlyphRadiusPx * 2 + 1;
        cv::Mat merge_kernel = cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(mk, mk));
        cv::Mat merged;
        cv::dilate(bin_mask, merged, merge_kernel);
        cv::Mat dil_labels;
        const int num_dil = cv::connectedComponents(merged, dil_labels, 8, CV_32S);
        next_cluster_id = num_dil;
        cid_semantics.resize(static_cast<size_t>(std::max(1, next_cluster_id)));

        for (int y = 0; y < H; ++y) {
            const uint8_t* mp = bin_mask.ptr<uint8_t>(y);
            const int* dp = dil_labels.ptr<int>(y);
            int* cp = cluster_map.ptr<int>(y);
            for (int x = 0; x < W; ++x) {
                if (mp[x] > 127 && dp[x] > 0) {
                    cp[x] = dp[x];
                }
            }
        }
    }

    const int max_cid = next_cluster_id - 1;
    if (max_cid <= 0) {
        return plans;
    }

    // Compute tight bounding boxes per cluster ID in one linear pass.
    std::vector<int> min_x(static_cast<size_t>(max_cid + 1), W);
    std::vector<int> min_y(static_cast<size_t>(max_cid + 1), H);
    std::vector<int> max_x(static_cast<size_t>(max_cid + 1), -1);
    std::vector<int> max_y(static_cast<size_t>(max_cid + 1), -1);
    std::vector<int> pix_cnt(static_cast<size_t>(max_cid + 1), 0);

    for (int y = 0; y < H; ++y) {
        const int* cp = cluster_map.ptr<int>(y);
        for (int x = 0; x < W; ++x) {
            const int cid = cp[x];
            if (cid <= 0 || cid > max_cid) continue;
            const size_t idx = static_cast<size_t>(cid);
            if (x < min_x[idx]) min_x[idx] = x;
            if (y < min_y[idx]) min_y[idx] = y;
            if (x > max_x[idx]) max_x[idx] = x;
            if (y > max_y[idx]) max_y[idx] = y;
            ++pix_cnt[idx];
        }
    }

    struct RawCluster {
        int cid = 0;
        cv::Rect bbox;
        int masked_area = 0;
        bool enclosed_hint = false;
        bool borderless_hint = false;
    };
    std::vector<RawCluster> clusters;
    clusters.reserve(static_cast<size_t>(max_cid));

    for (int cid = 1; cid <= max_cid; ++cid) {
        const size_t idx = static_cast<size_t>(cid);
        if (pix_cnt[idx] <= 0 || max_x[idx] < min_x[idx] || max_y[idx] < min_y[idx]) {
            continue;
        }
        RawCluster rc;
        rc.cid = cid;
        rc.bbox = cv::Rect(
            min_x[idx],
            min_y[idx],
            max_x[idx] - min_x[idx] + 1,
            max_y[idx] - min_y[idx] + 1);
        rc.masked_area = pix_cnt[idx];
        if (idx < cid_semantics.size() && cid_semantics[idx].has_semantic) {
            rc.enclosed_hint = cid_semantics[idx].enclosed_bubble;
            rc.borderless_hint = cid_semantics[idx].borderless_or_sfx;
        }
        clusters.push_back(rc);
    }

    // Deterministic top-to-bottom, left-to-right ordering.
    std::sort(clusters.begin(), clusters.end(), [](const RawCluster& a, const RawCluster& b) {
        const int row_a = a.bbox.y / 64;
        const int row_b = b.bbox.y / 64;
        if (row_a != row_b) return row_a < row_b;
        if (a.bbox.x != b.bbox.x) return a.bbox.x < b.bbox.x;
        return a.bbox.y < b.bbox.y;
    });

    // ------------------------------------------------------------------
    // 2. Multi-scale CIELAB Halo + Directional Contour-Crossing Analysis
    //    (Tier 0: CpuSolid | Tier 1: Lama | Tier 2: Moebius)
    // ------------------------------------------------------------------
    plans.reserve(clusters.size());

    const int base_steps = std::clamp(settings.moebius_default_steps, 4, 80);
    // Adaptive diffusion steps: 12..20 at default base_steps=20, scaling cleanly if user overrides.
    const int hi_steps = base_steps;
    const int lo_steps = (base_steps >= 16)
        ? std::max(12, base_steps - 8)
        : std::max(4, base_steps - 4);

    // Default var_solid_thresh=0.04 -> 4.0 DeltaE (calibrated for WebP/JPEG compression noise).
    const float solid_de_limit = std::clamp(static_cast<float>(settings.var_solid_thresh) * 100.0f, 1.5f, 10.0f);
    const float base_heavy_thresh = std::clamp(static_cast<float>(settings.var_heavy_thresh), 0.15f, 0.95f);

    const cv::Mat k3_rect = cv::getStructuringElement(cv::MORPH_RECT, cv::Size(3, 3));
    const cv::Mat k_clean_outer = cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(11, 11));
    const cv::Mat k_outer_lo = cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(kOuterRingInnerPx * 2 + 1, kOuterRingInnerPx * 2 + 1));
    const cv::Mat k_outer_hi = cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(kOuterRingOuterPx * 2 + 1, kOuterRingOuterPx * 2 + 1));

    int solid_cnt = 0;
    int lama_cnt = 0;
    int moebius_cnt = 0;

    for (size_t ci = 0; ci < clusters.size(); ++ci) {
        if (task_cancel_requested()) {
            break;
        }

        const RawCluster& rc = clusters[ci];
        CleanRegionPlan plan;
        plan.id = static_cast<int>(ci);
        plan.bbox = rc.bbox;
        plan.local_mask = cv::Mat::zeros(rc.bbox.size(), CV_8UC1);

        // Extract disjoint local_mask strictly for this cluster ID.
        for (int ly = 0; ly < rc.bbox.height; ++ly) {
            const int* cp = cluster_map.ptr<int>(rc.bbox.y + ly) + rc.bbox.x;
            uint8_t* mp = plan.local_mask.ptr<uint8_t>(ly);
            for (int lx = 0; lx < rc.bbox.width; ++lx) {
                if (cp[lx] == rc.cid) {
                    mp[lx] = 255;
                }
            }
        }

        // Build padded ROI around cluster bbox for multi-scale halo & contour inspection.
        const int px0 = std::max(0, rc.bbox.x - kPatchContextPadPx);
        const int py0 = std::max(0, rc.bbox.y - kPatchContextPadPx);
        const int px1 = std::min(W, rc.bbox.x + rc.bbox.width + kPatchContextPadPx);
        const int py1 = std::min(H, rc.bbox.y + rc.bbox.height + kPatchContextPadPx);
        const cv::Rect padded_rect(px0, py0, px1 - px0, py1 - py0);

        cv::Mat roi_cluster_mask = cv::Mat::zeros(padded_rect.size(), CV_8UC1);
        plan.local_mask.copyTo(roi_cluster_mask(cv::Rect(
            rc.bbox.x - padded_rect.x,
            rc.bbox.y - padded_rect.y,
            rc.bbox.width,
            rc.bbox.height)));

        const cv::Mat roi_page_mask = bin_mask(padded_rect);

        // 2a. Tight inner halo (1..4 px, expands to 6 then 10 if sparse) — avoids bubble outline grazing.
        const cv::Mat inner_ring = build_border_ring(roi_cluster_mask, roi_page_mask, 24);
        const int inner_pixels = cv::countNonZero(inner_ring);

        if (inner_pixels < 8) {
            // Degenerate case (mask fills nearly the entire image): route to neural model.
            plan.variance_score = 0.5f;
            plan.tier = (mode == InpaintEngine::Heavy) ? RegionCleanTier::Moebius : RegionCleanTier::Lama;
            plan.moebius_steps = base_steps;
            plans.push_back(std::move(plan));
            if (plan.tier == RegionCleanTier::Moebius) ++moebius_cnt;
            else ++lama_cnt;
            continue;
        }

        // 2b. Outer halo (5..12 px outside cluster) for glow-resistant enclosed bubble interior check.
        cv::Mat dil_o_lo;
        cv::Mat dil_o_hi;
        cv::dilate(roi_cluster_mask, dil_o_lo, k_outer_lo);
        cv::dilate(roi_cluster_mask, dil_o_hi, k_outer_hi);
        const cv::Mat outer_ring = (dil_o_hi & (~dil_o_lo)) & (~roi_page_mask);

        // 2c. Analysis halo (1..6 px, or 1..8 px for borderless/SFX) for plane-detrending & clustering.
        const int ana_radius = rc.borderless_hint ? 8 : 6;
        cv::Mat ana_ring = make_ring_at_radius(roi_cluster_mask, roi_page_mask, ana_radius);
        if (cv::countNonZero(ana_ring) < 36) {
            cv::Mat wide = make_ring_at_radius(roi_cluster_mask, roi_page_mask, kFallbackRingRadiusPx);
            if (cv::countNonZero(wide) > cv::countNonZero(ana_ring)) {
                ana_ring = std::move(wide);
            }
        }
        const int ana_pixels = cv::countNonZero(ana_ring);

        // 2d. Clean edge ring (2..5 px outside mask; strictly excludes 1 px adjacent to ANY mask
        //     so 3x3 Scharr gradients NEVER read text stroke ink inside the mask!).
        cv::Mat unsafe_1px;
        cv::dilate(roi_page_mask, unsafe_1px, k3_rect);
        cv::Mat dil_5px;
        cv::dilate(roi_cluster_mask, dil_5px, k_clean_outer);
        const cv::Mat clean_ring = dil_5px & (~unsafe_1px);
        const int clean_pixels = cv::countNonZero(clean_ring);

        // Convert padded RGB ROI to true floating-point CIELAB (L* in [0,100], a*,b* in [-127,127]).
        const cv::Mat roi_rgb = rgb(padded_rect);
        cv::Mat roi_rgb_f32;
        roi_rgb.convertTo(roi_rgb_f32, CV_32FC3, 1.0 / 255.0);
        cv::Mat roi_lab;
        cv::cvtColor(roi_rgb_f32, roi_lab, cv::COLOR_RGB2Lab);

        // --- Collect tight inner-halo samples & continuous dominant CIELAB mode ---
        std::vector<cv::Vec3f> inner_lab;
        std::vector<cv::Vec3b> inner_rgb;
        inner_lab.reserve(static_cast<size_t>(inner_pixels));
        inner_rgb.reserve(static_cast<size_t>(inner_pixels));

        for (int y = 0; y < padded_rect.height; ++y) {
            const uint8_t* mp = inner_ring.ptr<uint8_t>(y);
            const cv::Vec3f* lp = roi_lab.ptr<cv::Vec3f>(y);
            const cv::Vec3b* rp = roi_rgb.ptr<cv::Vec3b>(y);
            for (int x = 0; x < padded_rect.width; ++x) {
                if (mp[x] > 127) {
                    inner_lab.push_back(lp[x]);
                    inner_rgb.push_back(rp[x]);
                }
            }
        }

        const cv::Vec3f dom_lab = find_dominant_lab_mode(inner_lab);
        std::vector<float> inner_de;
        inner_de.reserve(inner_lab.size());
        std::vector<float> inlier_r;
        std::vector<float> inlier_g;
        std::vector<float> inlier_b;
        inlier_r.reserve(inner_lab.size());
        inlier_g.reserve(inner_lab.size());
        inlier_b.reserve(inner_lab.size());

        int dom_inliers = 0;
        for (size_t i = 0; i < inner_lab.size(); ++i) {
            const float d0 = inner_lab[i][0] - dom_lab[0];
            const float d1 = inner_lab[i][1] - dom_lab[1];
            const float d2 = inner_lab[i][2] - dom_lab[2];
            const float de = std::sqrt(d0 * d0 + d1 * d1 + d2 * d2);
            inner_de.push_back(de);
            if (de <= kDominantInlierDeltaE) {
                ++dom_inliers;
                inlier_r.push_back(static_cast<float>(inner_rgb[i][0]));
                inlier_g.push_back(static_cast<float>(inner_rgb[i][1]));
                inlier_b.push_back(static_cast<float>(inner_rgb[i][2]));
            }
        }

        const float dom_inlier_ratio = static_cast<float>(dom_inliers) / static_cast<float>(inner_lab.size());
        std::vector<float> inner_de_copy = inner_de;
        const float p85_inner_de = compute_percentile(inner_de, 0.85f);
        const float p92_inner_de = compute_percentile(inner_de_copy, 0.92f);

        // Dominant-cluster inlier RGB for clean, outline-free CPU Solid fill!
        if (inlier_r.size() >= 4u) {
            plan.solid_rgb = cv::Scalar(
                compute_trimmed_center(inlier_r, kTrimFraction),
                compute_trimmed_center(inlier_g, kTrimFraction),
                compute_trimmed_center(inlier_b, kTrimFraction),
                0.0);
        }
        else {
            std::vector<float> all_r;
            std::vector<float> all_g;
            std::vector<float> all_b;
            all_r.reserve(inner_rgb.size());
            all_g.reserve(inner_rgb.size());
            all_b.reserve(inner_rgb.size());
            for (const auto& px : inner_rgb) {
                all_r.push_back(static_cast<float>(px[0]));
                all_g.push_back(static_cast<float>(px[1]));
                all_b.push_back(static_cast<float>(px[2]));
            }
            plan.solid_rgb = cv::Scalar(
                compute_trimmed_center(all_r, kTrimFraction),
                compute_trimmed_center(all_g, kTrimFraction),
                compute_trimmed_center(all_b, kTrimFraction),
                0.0);
        }

        // --- Outer halo (5..12 px) dominant mode (detects glow-around-text inside flat bubbles) ---
        float outer_dom_inlier = dom_inlier_ratio;
        const int outer_pixels = cv::countNonZero(outer_ring);
        if (outer_pixels >= 32) {
            std::vector<cv::Vec3f> outer_lab;
            outer_lab.reserve(static_cast<size_t>(outer_pixels));
            for (int y = 0; y < padded_rect.height; ++y) {
                const uint8_t* mp = outer_ring.ptr<uint8_t>(y);
                const cv::Vec3f* lp = roi_lab.ptr<cv::Vec3f>(y);
                for (int x = 0; x < padded_rect.width; ++x) {
                    if (mp[x] > 127) {
                        outer_lab.push_back(lp[x]);
                    }
                }
            }
            const cv::Vec3f odom = find_dominant_lab_mode(outer_lab);
            constexpr float kOuterInlierR2 = 6.5f * 6.5f;
            int o_inliers = 0;
            for (const auto& p : outer_lab) {
                const float d0 = p[0] - odom[0];
                const float d1 = p[1] - odom[1];
                const float d2 = p[2] - odom[2];
                if (d0 * d0 + d1 * d1 + d2 * d2 <= kOuterInlierR2) {
                    ++o_inliers;
                }
            }
            outer_dom_inlier = static_cast<float>(o_inliers) / static_cast<float>(outer_lab.size());
        }

        // --- Directional boundary-crossing edge flux on clean 2..5 px ring ---
        float cross_edge_frac = 0.0f;
        float cross_edge_p94 = 0.0f;
        if (clean_pixels >= 16) {
            std::vector<cv::Mat> lab_planes;
            cv::split(roi_lab, lab_planes);
            cv::Mat gxL, gyL, gxa, gya, gxb, gyb;
            cv::Scharr(lab_planes[0], gxL, CV_32F, 1, 0, 1.0 / 32.0);
            cv::Scharr(lab_planes[0], gyL, CV_32F, 0, 1, 1.0 / 32.0);
            cv::Scharr(lab_planes[1], gxa, CV_32F, 1, 0, 1.0 / 32.0);
            cv::Scharr(lab_planes[1], gya, CV_32F, 0, 1, 1.0 / 32.0);
            cv::Scharr(lab_planes[2], gxb, CV_32F, 1, 0, 1.0 / 32.0);
            cv::Scharr(lab_planes[2], gyb, CV_32F, 0, 1, 1.0 / 32.0);

            // Outward normal of mask contour from distance transform of unmasked pixels.
            cv::Mat unmasked_u8 = (roi_cluster_mask == 0);
            cv::Mat dist_f32;
            cv::distanceTransform(unmasked_u8, dist_f32, cv::DIST_L2, 5);
            cv::Mat dnx, dny;
            cv::Sobel(dist_f32, dnx, CV_32F, 1, 0, 3);
            cv::Sobel(dist_f32, dny, CV_32F, 0, 1, 3);

            std::vector<float> cross_vals;
            cross_vals.reserve(static_cast<size_t>(clean_pixels));
            int strong_cross = 0;

            for (int y = 0; y < padded_rect.height; ++y) {
                const uint8_t* cp = clean_ring.ptr<uint8_t>(y);
                const float* gxLp = gxL.ptr<float>(y);
                const float* gyLp = gyL.ptr<float>(y);
                const float* gxap = gxa.ptr<float>(y);
                const float* gyap = gya.ptr<float>(y);
                const float* gxbp = gxb.ptr<float>(y);
                const float* gybp = gyb.ptr<float>(y);
                const float* nx_p = dnx.ptr<float>(y);
                const float* ny_p = dny.ptr<float>(y);

                for (int x = 0; x < padded_rect.width; ++x) {
                    if (cp[x] <= 127) continue;
                    const float dn = std::sqrt(nx_p[x] * nx_p[x] + ny_p[x] * ny_p[x]) + 1e-6f;
                    const float nx = nx_p[x] / dn;
                    const float ny = ny_p[x] / dn;
                    // Tangential component = edges/lineart crossing INTO the mask (ignores parallel bubble borders!).
                    const float cL = std::abs(gxLp[x] * (-ny) + gyLp[x] * nx);
                    const float ca = std::abs(gxap[x] * (-ny) + gyap[x] * nx);
                    const float cb = std::abs(gxbp[x] * (-ny) + gybp[x] * nx);
                    const float gc = std::sqrt(cL * cL + 0.5f * (ca * ca + cb * cb));
                    cross_vals.push_back(gc);
                    if (gc >= 3.8f) {
                        ++strong_cross;
                    }
                }
            }

            if (!cross_vals.empty()) {
                cross_edge_frac = static_cast<float>(strong_cross) / static_cast<float>(cross_vals.size());
                cross_edge_p94 = compute_percentile(cross_vals, 0.94f);
            }
        }

        // --- Plane detrending & bin-boundary-free cluster count on analysis halo ---
        const double cx = static_cast<double>(padded_rect.width - 1) * 0.5;
        const double cy = static_cast<double>(padded_rect.height - 1) * 0.5;
        const double inv_hx = 1.0 / std::max(1.0, static_cast<double>(padded_rect.width) * 0.5);
        const double inv_hy = 1.0 / std::max(1.0, static_cast<double>(padded_rect.height) * 0.5);

        std::vector<RingSample> ana_samples;
        ana_samples.reserve(static_cast<size_t>(std::max(16, ana_pixels)));
        for (int y = 0; y < padded_rect.height; ++y) {
            const uint8_t* mp = ana_ring.ptr<uint8_t>(y);
            const cv::Vec3f* lp = roi_lab.ptr<cv::Vec3f>(y);
            const float ny = static_cast<float>((static_cast<double>(y) - cy) * inv_hy);
            for (int x = 0; x < padded_rect.width; ++x) {
                if (mp[x] <= 127) continue;
                RingSample s;
                s.nx = static_cast<float>((static_cast<double>(x) - cx) * inv_hx);
                s.ny = ny;
                s.v0 = lp[x][0];
                s.v1 = lp[x][1];
                s.v2 = lp[x][2];
                ana_samples.push_back(s);
            }
        }

        Plane3 lab_planes_fit[3];
        float grad_sigma = 0.0f;
        const bool plane_ok = has_good_spatial_spread(ana_samples) &&
            fit_irls_planes_3ch(ana_samples, lab_planes_fit, grad_sigma, 5);

        std::vector<cv::Vec3f> detrend_pts;
        std::vector<float> detrend_de;
        std::vector<float> detrend_chroma;
        detrend_pts.reserve(ana_samples.size());
        detrend_de.reserve(ana_samples.size());
        detrend_chroma.reserve(ana_samples.size());

        float plane_span_de = 0.0f;
        if (plane_ok) {
            std::vector<cv::Vec3f> preds;
            preds.reserve(ana_samples.size());
            cv::Vec3d mean_pred(0.0, 0.0, 0.0);

            for (const auto& s : ana_samples) {
                const double nx = static_cast<double>(s.nx);
                const double ny = static_cast<double>(s.ny);
                const float p0 = static_cast<float>(lab_planes_fit[0].eval(nx, ny));
                const float p1 = static_cast<float>(lab_planes_fit[1].eval(nx, ny));
                const float p2 = static_cast<float>(lab_planes_fit[2].eval(nx, ny));
                preds.emplace_back(p0, p1, p2);
                mean_pred[0] += static_cast<double>(p0);
                mean_pred[1] += static_cast<double>(p1);
                mean_pred[2] += static_cast<double>(p2);

                const float dL = s.v0 - p0;
                const float da = s.v1 - p1;
                const float db = s.v2 - p2;
                detrend_pts.emplace_back(dL, da, db);
                detrend_de.push_back(std::sqrt(dL * dL + da * da + db * db));
                detrend_chroma.push_back(std::sqrt(da * da + db * db));
            }

            const double inv_n = 1.0 / static_cast<double>(preds.size());
            const cv::Vec3f mp(
                static_cast<float>(mean_pred[0] * inv_n),
                static_cast<float>(mean_pred[1] * inv_n),
                static_cast<float>(mean_pred[2] * inv_n));
            std::vector<float> p_drift;
            p_drift.reserve(preds.size());
            for (const auto& pr : preds) {
                const float d0 = pr[0] - mp[0];
                const float d1 = pr[1] - mp[1];
                const float d2 = pr[2] - mp[2];
                p_drift.push_back(std::sqrt(d0 * d0 + d1 * d1 + d2 * d2));
            }
            plane_span_de = compute_percentile(p_drift, 0.95f) * 2.0f;
        }
        else {
            for (const auto& s : ana_samples) {
                const float dL = s.v0 - dom_lab[0];
                const float da = s.v1 - dom_lab[1];
                const float db = s.v2 - dom_lab[2];
                detrend_pts.emplace_back(dL, da, db);
                detrend_de.push_back(std::sqrt(dL * dL + da * da + db * db));
                detrend_chroma.push_back(std::sqrt(da * da + db * db));
            }
        }

        const float p80_detrend_de = compute_percentile(detrend_de, 0.80f);
        const float p85_detrend_chroma = compute_percentile(detrend_chroma, 0.85f);
        const int distinct_clusters = count_distinct_lab_clusters(detrend_pts, kClusterMergeRadiusDeltaE, 0.05f);

        const float detrend_score = std::clamp((p80_detrend_de - 4.0f) / 32.0f, 0.0f, 1.0f);
        const float cross_score =
            std::clamp((cross_edge_p94 - 3.0f) / 14.0f, 0.0f, 1.0f) * 0.55f +
            std::clamp((cross_edge_frac - 0.04f) / 0.22f, 0.0f, 1.0f) * 0.45f;
        const float cluster_score = std::clamp((static_cast<float>(distinct_clusters) - 1.0f) / 3.0f, 0.0f, 1.0f);
        const float chroma_score = std::clamp((p85_detrend_chroma - 3.0f) / 26.0f, 0.0f, 1.0f);
        const float art_complexity = std::clamp(
            0.32f * detrend_score +
            0.28f * cross_score +
            0.26f * cluster_score +
            0.14f * chroma_score,
            0.0f,
            1.0f);

        // --- Final 3-tier routing (CpuSolid -> Lama -> Moebius) ---
        bool is_solid = false;
        if (settings.cpu_solid_fill) {
            if (rc.borderless_hint) {
                is_solid = (dom_inlier_ratio >= 0.92f) &&
                           (p92_inner_de <= solid_de_limit * 0.85f) &&
                           (plane_span_de <= 2.8f) &&
                           (cross_edge_frac <= 0.04f) &&
                           (cross_edge_p94 <= 4.0f);
            }
            else {
                is_solid = (dom_inlier_ratio >= 0.86f) &&
                           (p85_inner_de <= solid_de_limit) &&
                           (plane_span_de <= 3.5f) &&
                           (cross_edge_frac <= 0.08f) &&
                           (cross_edge_p94 <= 5.5f);
            }
        }

        const int max_dim = std::max(rc.bbox.width, rc.bbox.height);
        if (is_solid) {
            plan.tier = RegionCleanTier::CpuSolid;
            plan.variance_score = std::clamp(p85_inner_de / 50.0f, 0.0f, 1.0f);
            ++solid_cnt;
        }
        else {
            plan.variance_score = art_complexity;
            if (mode == InpaintEngine::Fast) {
                plan.tier = RegionCleanTier::Lama;
                ++lama_cnt;
            }
            else if (mode == InpaintEngine::Heavy) {
                plan.tier = RegionCleanTier::Moebius;
                ++moebius_cnt;
            }
            else {
                // InpaintEngine::Auto — route strictly complex multi-color / lineart-crossing artwork to Moebius.
                const bool too_small_for_diffusion = (rc.masked_area < 600 || max_dim < 36);
                const bool enclosed_uniform_bubble = rc.enclosed_hint &&
                    (dom_inlier_ratio >= 0.55f || outer_dom_inlier >= 0.65f);
                const bool dominant_single_color =
                    (dom_inlier_ratio >= 0.65f &&
                     !(rc.borderless_hint && cross_edge_frac >= 0.25f && p80_detrend_de >= 18.0f)) ||
                    (!rc.borderless_hint && outer_dom_inlier >= 0.72f && dom_inlier_ratio < 0.35f);

                if (too_small_for_diffusion || enclosed_uniform_bubble || dominant_single_color) {
                    plan.tier = RegionCleanTier::Lama;
                    ++lama_cnt;
                }
                else {
                    const float heavy_thresh = rc.enclosed_hint
                        ? std::max(0.70f, base_heavy_thresh + 0.15f)
                        : base_heavy_thresh;
                    const bool multi_color_art =
                        (distinct_clusters >= 3) ||
                        (distinct_clusters >= 2 && p85_detrend_chroma >= 10.0f && cross_edge_frac >= 0.16f);
                    const bool needs_moebius =
                        (p80_detrend_de >= 13.0f) &&
                        (cross_edge_frac >= 0.06f) &&
                        (cross_edge_p94 >= 4.0f) &&
                        multi_color_art &&
                        (art_complexity >= heavy_thresh);

                    if (needs_moebius) {
                        plan.tier = RegionCleanTier::Moebius;
                        ++moebius_cnt;
                    }
                    else {
                        plan.tier = RegionCleanTier::Lama;
                        ++lama_cnt;
                    }
                }
            }
        }

        const float t_steps = std::clamp((plan.variance_score - 0.50f) / 0.40f, 0.0f, 1.0f);
        plan.moebius_steps = static_cast<int>(std::lround(
            static_cast<float>(lo_steps) + t_steps * static_cast<float>(hi_steps - lo_steps)));

        plans.push_back(std::move(plan));
    }

    LOG_INFO(QString("AdaptiveCleaner (3-tier) classified %1 regions -> CPU Solid: %2, LaMa: %3, Moebius: %4")
        .arg(plans.size())
        .arg(solid_cnt)
        .arg(lama_cnt)
        .arg(moebius_cnt));

    return plans;
}

bool apply_cpu_solid(
    cv::Mat& roi_rgb,
    const cv::Mat& roi_mask,
    const cv::Mat& exclude_mask,
    const cv::Scalar* hint_rgb)
{
    if (roi_rgb.empty() || roi_rgb.type() != CV_8UC3) return false;
    cv::Mat bin_mask;
    if (!normalize_binary_mask(roi_mask, roi_rgb.size(), bin_mask)) return false;
    if (cv::countNonZero(bin_mask) == 0) return true;

    cv::Mat excl;
    if (!exclude_mask.empty() && exclude_mask.size() == roi_rgb.size()) {
        normalize_binary_mask(exclude_mask, roi_rgb.size(), excl);
    }

    cv::Mat fill_rgb;
    if (!compute_solid_fill_image(roi_rgb, bin_mask, excl, hint_rgb, fill_rgb)) {
        return false;
    }

    cv::Mat alpha;
    compute_edge_aware_alpha(roi_rgb, fill_rgb, bin_mask, alpha, excl);
    blend_fill_onto_rgb(roi_rgb, fill_rgb, alpha);
    return true;
}

bool apply_cpu_gradient(
    cv::Mat& roi_rgb,
    const cv::Mat& roi_mask,
    const cv::Mat& exclude_mask)
{
    if (roi_rgb.empty() || roi_rgb.type() != CV_8UC3) return false;
    cv::Mat bin_mask;
    if (!normalize_binary_mask(roi_mask, roi_rgb.size(), bin_mask)) return false;
    if (cv::countNonZero(bin_mask) == 0) return true;

    cv::Mat excl;
    if (!exclude_mask.empty() && exclude_mask.size() == roi_rgb.size()) {
        normalize_binary_mask(exclude_mask, roi_rgb.size(), excl);
    }

    cv::Mat fill_rgb;
    if (!compute_gradient_fill_image(roi_rgb, bin_mask, excl, fill_rgb)) {
        return false;
    }

    cv::Mat alpha;
    compute_edge_aware_alpha(roi_rgb, fill_rgb, bin_mask, alpha, excl);
    blend_fill_onto_rgb(roi_rgb, fill_rgb, alpha);
    return true;
}

CpuCleanedPatch apply_cpu_tiers_to_patch(
    const cv::Mat& page_rgb,
    const cv::Mat& page_mask,
    const CleanRegionPlan& plan)
{
    CpuCleanedPatch out;
    out.region_id = plan.id;
    out.tier = plan.tier;

    if (plan.tier != RegionCleanTier::CpuSolid) {
        return out;
    }
    if (page_rgb.empty() || page_rgb.type() != CV_8UC3 || plan.local_mask.empty()) {
        return out;
    }
    if (plan.bbox.width <= 0 || plan.bbox.height <= 0) {
        return out;
    }

    const int W = page_rgb.cols;
    const int H = page_rgb.rows;
    const int x0 = std::max(0, plan.bbox.x - kPatchContextPadPx);
    const int y0 = std::max(0, plan.bbox.y - kPatchContextPadPx);
    const int x1 = std::min(W, plan.bbox.x + plan.bbox.width + kPatchContextPadPx);
    const int y1 = std::min(H, plan.bbox.y + plan.bbox.height + kPatchContextPadPx);
    const cv::Rect roi(x0, y0, x1 - x0, y1 - y0);
    if (roi.width <= 0 || roi.height <= 0) {
        return out;
    }

    cv::Mat roi_rgb = page_rgb(roi).clone();
    cv::Mat roi_target_mask = cv::Mat::zeros(roi.size(), CV_8UC1);
    const cv::Rect dst_sub(
        plan.bbox.x - roi.x,
        plan.bbox.y - roi.y,
        plan.bbox.width,
        plan.bbox.height);

    cv::Mat bin_local;
    if (!normalize_binary_mask(plan.local_mask, plan.bbox.size(), bin_local)) {
        return out;
    }
    bin_local.copyTo(roi_target_mask(dst_sub));

    cv::Mat roi_excl;
    if (!page_mask.empty() && page_mask.size() == page_rgb.size()) {
        normalize_binary_mask(page_mask(roi), roi.size(), roi_excl);
        // Exclude OTHER masked regions while leaving this region's own pixels in roi_target_mask.
        roi_excl &= (~roi_target_mask);
    }

    cv::Mat fill_rgb;
    const bool ok = compute_solid_fill_image(roi_rgb, roi_target_mask, roi_excl, &plan.solid_rgb, fill_rgb);
    if (!ok || fill_rgb.empty()) {
        return out;
    }

    cv::Mat alpha_f32;
    compute_edge_aware_alpha(roi_rgb, fill_rgb, roi_target_mask, alpha_f32, roi_excl);

    cv::Mat blend_u8(roi.size(), CV_8UC1);
    for (int y = 0; y < roi.height; ++y) {
        const float* ap = alpha_f32.ptr<float>(y);
        uint8_t* bp = blend_u8.ptr<uint8_t>(y);
        for (int x = 0; x < roi.width; ++x) {
            bp[x] = static_cast<uint8_t>(std::clamp(static_cast<int>(ap[x] * 255.0f + 0.5f), 0, 255));
        }
    }

    out.roi = roi;
    out.patch_rgb = std::move(fill_rgb);
    out.blend_mask = std::move(blend_u8);
    return out;
}

std::vector<IsolatedCpuSolidJob> prepare_cpu_solid_jobs(
    const cv::Mat& page_rgb,
    const cv::Mat& page_mask,
    const std::vector<CleanRegionPlan>& plans)
{
    std::vector<IsolatedCpuSolidJob> jobs;
    if (page_rgb.empty() || page_rgb.type() != CV_8UC3) {
        return jobs;
    }

    const int W = page_rgb.cols;
    const int H = page_rgb.rows;
    const bool has_page_mask = (!page_mask.empty() && page_mask.size() == page_rgb.size());

    for (const auto& plan : plans) {
        if (plan.tier != RegionCleanTier::CpuSolid) continue;
        if (plan.local_mask.empty() || plan.bbox.width <= 0 || plan.bbox.height <= 0) continue;

        const int x0 = std::max(0, plan.bbox.x - kPatchContextPadPx);
        const int y0 = std::max(0, plan.bbox.y - kPatchContextPadPx);
        const int x1 = std::min(W, plan.bbox.x + plan.bbox.width + kPatchContextPadPx);
        const int y1 = std::min(H, plan.bbox.y + plan.bbox.height + kPatchContextPadPx);
        const cv::Rect roi(x0, y0, x1 - x0, y1 - y0);
        if (roi.width <= 0 || roi.height <= 0) continue;

        cv::Mat bin_local;
        if (!normalize_binary_mask(plan.local_mask, plan.bbox.size(), bin_local)) continue;

        IsolatedCpuSolidJob job;
        job.roi = roi;
        job.region_id = plan.id;
        job.solid_rgb = plan.solid_rgb;
        job.roi_rgb = page_rgb(roi).clone();
        job.roi_target = cv::Mat::zeros(roi.size(), CV_8UC1);
        bin_local.copyTo(job.roi_target(cv::Rect(
            plan.bbox.x - roi.x,
            plan.bbox.y - roi.y,
            plan.bbox.width,
            plan.bbox.height)));

        if (has_page_mask) {
            normalize_binary_mask(page_mask(roi), roi.size(), job.roi_exclude);
            job.roi_exclude &= (~job.roi_target);
        }

        jobs.push_back(std::move(job));
    }
    return jobs;
}

std::vector<CpuCleanedPatch> run_isolated_cpu_solid_jobs(
    const std::vector<IsolatedCpuSolidJob>& jobs)
{
    std::vector<CpuCleanedPatch> patches;
    patches.reserve(jobs.size());

    for (const auto& job : jobs) {
        if (task_cancel_requested()) {
            break;
        }
        if (job.roi_rgb.empty() || job.roi_target.empty()) {
            continue;
        }

        cv::Mat fill_rgb;
        if (!compute_solid_fill_image(job.roi_rgb, job.roi_target, job.roi_exclude, &job.solid_rgb, fill_rgb) ||
            fill_rgb.empty()) {
            continue;
        }

        cv::Mat alpha_f32;
        compute_edge_aware_alpha(job.roi_rgb, fill_rgb, job.roi_target, alpha_f32, job.roi_exclude);

        cv::Mat blend_u8(job.roi.size(), CV_8UC1);
        for (int y = 0; y < job.roi.height; ++y) {
            const float* ap = alpha_f32.ptr<float>(y);
            uint8_t* bp = blend_u8.ptr<uint8_t>(y);
            for (int x = 0; x < job.roi.width; ++x) {
                bp[x] = static_cast<uint8_t>(std::clamp(static_cast<int>(ap[x] * 255.0f + 0.5f), 0, 255));
            }
        }

        CpuCleanedPatch out;
        out.roi = job.roi;
        out.patch_rgb = std::move(fill_rgb);
        out.blend_mask = std::move(blend_u8);
        out.region_id = job.region_id;
        out.tier = RegionCleanTier::CpuSolid;
        patches.push_back(std::move(out));
    }
    return patches;
}

std::vector<CpuCleanedPatch> run_cpu_tiers_patches(
    const cv::Mat& page_rgb,
    const cv::Mat& page_mask,
    const std::vector<CleanRegionPlan>& plans)
{
    std::vector<CpuCleanedPatch> patches;
    patches.reserve(plans.size());

    for (const auto& plan : plans) {
        if (task_cancel_requested()) {
            break;
        }
        if (plan.tier != RegionCleanTier::CpuSolid) {
            continue;
        }
        CpuCleanedPatch patch = apply_cpu_tiers_to_patch(page_rgb, page_mask, plan);
        if (!patch.patch_rgb.empty() && !patch.blend_mask.empty()) {
            patches.push_back(std::move(patch));
        }
    }
    return patches;
}

void composite_cpu_patches(
    cv::Mat& page_rgb,
    const std::vector<CpuCleanedPatch>& patches)
{
    if (page_rgb.empty() || page_rgb.type() != CV_8UC3) return;
    const cv::Rect page_bounds(0, 0, page_rgb.cols, page_rgb.rows);

    for (const auto& patch : patches) {
        if (patch.patch_rgb.empty() || patch.blend_mask.empty()) continue;
        const cv::Rect dst_rect = patch.roi & page_bounds;
        if (dst_rect.width <= 0 || dst_rect.height <= 0) continue;

        const int ox = dst_rect.x - patch.roi.x;
        const int oy = dst_rect.y - patch.roi.y;

        for (int y = 0; y < dst_rect.height; ++y) {
            cv::Vec3b* dp = page_rgb.ptr<cv::Vec3b>(dst_rect.y + y) + dst_rect.x;
            const cv::Vec3b* sp = patch.patch_rgb.ptr<cv::Vec3b>(oy + y) + ox;
            const uint8_t* mp = patch.blend_mask.ptr<uint8_t>(oy + y) + ox;

            for (int x = 0; x < dst_rect.width; ++x) {
                const uint8_t m = mp[x];
                if (m == 0) continue;
                if (m == 255) {
                    dp[x] = sp[x];
                    continue;
                }
                const float a = static_cast<float>(m) * (1.0f / 255.0f);
                const float inv_a = 1.0f - a;
                for (int c = 0; c < 3; ++c) {
                    const float v = static_cast<float>(sp[x][c]) * a + static_cast<float>(dp[x][c]) * inv_a;
                    dp[x][c] = static_cast<uint8_t>(std::clamp(static_cast<int>(v + 0.5f), 0, 255));
                }
            }
        }
    }
}

} // namespace axis_cleaner_ops
