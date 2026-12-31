#include "src/engine/models/rfdetr_runner.h"
#include "src/core/pipeline/task_queue.h"
#include "src/diagnostics/logger.h"

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>

namespace axis_engine {

namespace {

constexpr float kMeanR = 0.485f;
constexpr float kMeanG = 0.456f;
constexpr float kMeanB = 0.406f;
constexpr float kStdR  = 0.229f;
constexpr float kStdG  = 0.224f;
constexpr float kStdB  = 0.225f;

struct RawDetection {
    float x1 = 0.0f;
    float y1 = 0.0f;
    float x2 = 0.0f;
    float y2 = 0.0f;
    int class_id = 0;
    float confidence = 0.0f;
    double area = 1.0;
    double rank_score = 0.0;
};

inline float threshold_for_class(int c) noexcept {
    if (c == 13) {
        return 0.25f;
    }
    if (c == 6 || c == 7 || c == 8) {
        return 0.30f;
    }
    return 0.45f;
}

inline double rect_intersection_area(const RawDetection& a, const RawDetection& b) noexcept {
    const float ix1 = std::max(a.x1, b.x1);
    const float iy1 = std::max(a.y1, b.y1);
    const float ix2 = std::min(a.x2, b.x2);
    const float iy2 = std::min(a.y2, b.y2);
    const float iw = ix2 - ix1;
    const float ih = iy2 - iy1;
    if (iw <= 0.0f || ih <= 0.0f) {
        return 0.0;
    }
    return static_cast<double>(iw) * static_cast<double>(ih);
}

inline double rect_iou(const RawDetection& a, const RawDetection& b) noexcept {
    const double inter = rect_intersection_area(a, b);
    if (inter <= 0.0) {
        return 0.0;
    }
    const double uni = a.area + b.area - inter;
    return uni > 0.0 ? (inter / uni) : 0.0;
}

// Fragment-aware deduplication (exact spec from docs/rfdetr.md) + duplicate-bubble merge pass:
// 1. rank_score = conf * pow(max(1.0, area), 0.25)
// 2. Class-agnostic NMS at IoU >= 0.50
// 3. Fragment-containment suppression: inter / area_small >= 0.60 && area_small < 0.85 * area_large
// 4. Optional iterative duplicate-bubble merge (text group): IoU >= 0.35 || inter / min(areaA, areaB) >= 0.65
std::vector<RawDetection> deduplicate_group(std::vector<RawDetection>& cands, bool merge_overlapping) {
    if (cands.empty()) {
        return {};
    }
    for (RawDetection& d : cands) {
        const double w = std::max(0.0, static_cast<double>(d.x2 - d.x1));
        const double h = std::max(0.0, static_cast<double>(d.y2 - d.y1));
        d.area = std::max(1.0, w * h);
        d.rank_score = static_cast<double>(d.confidence) * std::pow(d.area, 0.25);
    }

    std::sort(cands.begin(), cands.end(), [](const RawDetection& a, const RawDetection& b) {
        if (a.rank_score != b.rank_score) {
            return a.rank_score > b.rank_score;
        }
        return a.confidence > b.confidence;
    });

    // Step 1: Class-agnostic NMS (IoU >= 0.50)
    std::vector<RawDetection> nms_kept;
    nms_kept.reserve(cands.size());
    for (const RawDetection& cand : cands) {
        bool suppressed = false;
        for (const RawDetection& kept : nms_kept) {
            if (rect_iou(cand, kept) >= 0.50) {
                suppressed = true;
                break;
            }
        }
        if (!suppressed) {
            nms_kept.push_back(cand);
        }
    }

    // Step 2: Fragment-containment suppression over NMS survivors
    std::vector<RawDetection> final_kept;
    final_kept.reserve(nms_kept.size());
    for (const RawDetection& cand : nms_kept) {
        bool is_fragment = false;
        for (const RawDetection& kept : final_kept) {
            if (cand.area < 0.85 * kept.area) {
                const double inter = rect_intersection_area(cand, kept);
                if (inter / cand.area >= 0.60) {
                    is_fragment = true;
                    break;
                }
            }
        }
        if (!is_fragment) {
            final_kept.push_back(cand);
        }
    }

    // Step 3: Iterative duplicate-bubble merge pass so RF-DETR never emits
    // two overlapping boxes for one speech bubble.
    if (merge_overlapping && final_kept.size() > 1) {
        bool merged_any = true;
        while (merged_any) {
            merged_any = false;
            std::sort(final_kept.begin(), final_kept.end(), [](const RawDetection& a, const RawDetection& b) {
                if (a.rank_score != b.rank_score) {
                    return a.rank_score > b.rank_score;
                }
                return a.confidence > b.confidence;
            });

            for (size_t i = 0; i < final_kept.size() && !merged_any; ++i) {
                for (size_t j = i + 1; j < final_kept.size(); ++j) {
                    const double inter = rect_intersection_area(final_kept[i], final_kept[j]);
                    if (inter <= 0.0) {
                        continue;
                    }
                    const double min_area = std::max(1.0, std::min(final_kept[i].area, final_kept[j].area));
                    const double iou = rect_iou(final_kept[i], final_kept[j]);
                    if (iou >= 0.35 || (inter / min_area) >= 0.65) {
                        RawDetection& dst = final_kept[i];
                        const RawDetection& src = final_kept[j];
                        dst.x1 = std::min(dst.x1, src.x1);
                        dst.y1 = std::min(dst.y1, src.y1);
                        dst.x2 = std::max(dst.x2, src.x2);
                        dst.y2 = std::max(dst.y2, src.y2);
                        dst.confidence = std::max(dst.confidence, src.confidence);
                        // Keep dst.class_id (the higher-ranked box's class).
                        const double w = std::max(0.0, static_cast<double>(dst.x2 - dst.x1));
                        const double h = std::max(0.0, static_cast<double>(dst.y2 - dst.y1));
                        dst.area = std::max(1.0, w * h);
                        dst.rank_score = static_cast<double>(dst.confidence) * std::pow(dst.area, 0.25);
                        final_kept.erase(final_kept.begin() + static_cast<std::ptrdiff_t>(j));
                        merged_any = true;
                        break;
                    }
                }
            }
        }
    }

    return final_kept;
}

// Conservative horizontal banner / adjacent-logo stretch for RF-DETR "others" (watermark) boxes.
// Scanlation watermarks frequently pair a URL banner with a small team crest/emblem right next
// to its left or right edge (same horizontal band). To avoid ever stretching across busy manga
// artwork, horizontal panel borders, or neighboring speech bubbles, this evaluates the reference
// rows ABOVE and BELOW the band separately, requires both surrounding bands to be locally smooth
// and mutually consistent, and stops before overlapping any detected text box.
void expand_watermark_for_adjacent_logo(
    const cv::Mat& rgb_u8,
    RawDetection& wm,
    const std::vector<RawDetection>& kept_text)
{
    if (rgb_u8.empty() || rgb_u8.type() != CV_8UC3) return;
    const int W = rgb_u8.cols;
    const int H = rgb_u8.rows;
    const float bw = wm.x2 - wm.x1;
    const float bh = wm.y2 - wm.y1;
    if (bw < 24.0f || bh < 14.0f) return;
    if (bw < 1.25f * bh) return;            // Only stretch horizontal banner/URL watermarks
    if (bh > 0.20f * static_cast<float>(H)) return;

    const int y0 = std::clamp(static_cast<int>(std::floor(wm.y1)), 0, H - 1);
    const int y1 = std::clamp(static_cast<int>(std::ceil(wm.y2)), y0 + 1, H);
    const int band_h = y1 - y0;
    if (band_h < 10) return;

    const int orig_x1 = std::clamp(static_cast<int>(std::floor(wm.x1)), 0, W - 1);
    const int orig_x2 = std::clamp(static_cast<int>(std::ceil(wm.x2)), orig_x1 + 1, W);

    const int max_ext = std::clamp(
        static_cast<int>(std::round(bh * 1.45f)),
        24,
        std::min(150, std::max(24, static_cast<int>(std::round(W * 0.35f)))));
    const int max_gap = std::clamp(static_cast<int>(std::round(bh * 0.40f)), 8, 40);

    // Measure reference rows just outside the banner band (above and below separately) so a
    // horizontal panel border or horizon line never averages light+dark into a false gray ref.
    const int ref_above_y0 = std::max(0, y0 - 8);
    const int ref_above_y1 = std::max(0, y0 - 2);
    const int ref_below_y0 = std::min(H, y1 + 2);
    const int ref_below_y1 = std::min(H, y1 + 8);

    auto col_hits_text_box = [&](int x) -> bool {
        const float fx = static_cast<float>(x);
        for (const RawDetection& tb : kept_text) {
            if (tb.y2 <= wm.y1 || tb.y1 >= wm.y2) continue;
            // Ignore text boxes already inside the original watermark box (they will be suppressed anyway).
            if (tb.x1 < static_cast<float>(orig_x2) && tb.x2 > static_cast<float>(orig_x1)) continue;
            if (fx >= tb.x1 - 2.0f && fx <= tb.x2 + 2.0f) {
                return true;
            }
        }
        return false;
    };

    auto measure_ref_strip = [&](int x, int ry0, int ry1, double& mr, double& mg, double& mb, double& mad) -> int {
        const int n = ry1 - ry0;
        if (n <= 0) {
            mr = mg = mb = mad = 0.0;
            return 0;
        }
        double sr = 0.0, sg = 0.0, sb = 0.0;
        for (int ry = ry0; ry < ry1; ++ry) {
            const cv::Vec3b& px = rgb_u8.at<cv::Vec3b>(ry, x);
            sr += px[0]; sg += px[1]; sb += px[2];
        }
        mr = sr / n; mg = sg / n; mb = sb / n;
        double dev = 0.0;
        for (int ry = ry0; ry < ry1; ++ry) {
            const cv::Vec3b& px = rgb_u8.at<cv::Vec3b>(ry, x);
            dev += std::abs(static_cast<double>(px[0]) - mr)
                 + std::abs(static_cast<double>(px[1]) - mg)
                 + std::abs(static_cast<double>(px[2]) - mb);
        }
        mad = dev / (3.0 * static_cast<double>(n));
        return n;
    };

    auto col_is_banner_or_logo = [&](int x) -> bool {
        if (x < 0 || x >= W) return false;

        double ar = 0.0, ag = 0.0, ab = 0.0, a_mad = 0.0;
        double br = 0.0, bg = 0.0, bb = 0.0, b_mad = 0.0;
        const int an = measure_ref_strip(x, ref_above_y0, ref_above_y1, ar, ag, ab, a_mad);
        const int bn = measure_ref_strip(x, ref_below_y0, ref_below_y1, br, bg, bb, b_mad);
        if (an == 0 && bn == 0) return false;

        // Reject columns sitting over busy manga artwork or horizontal panel borders.
        if (an > 0 && a_mad > 24.0) return false;
        if (bn > 0 && b_mad > 24.0) return false;
        if (an > 0 && bn > 0) {
            const double side_diff = std::abs(ar - br) + std::abs(ag - bg) + std::abs(ab - bb);
            if (side_diff > 55.0) return false;
        }
        const double max_mad = std::max(an > 0 ? a_mad : 0.0, bn > 0 ? b_mad : 0.0);
        const bool very_clean_bg = (max_mad <= 10.0);
        const double distinct_thresh = very_clean_bg ? 42.0 : 85.0;

        int distinct_px = 0;
        int sat_or_dark_px = 0;
        int high_grad_px = 0;
        const int inner_y0 = y0 + std::max(1, band_h / 10);
        const int inner_y1 = std::max(inner_y0 + 1, y1 - std::max(1, band_h / 10));
        const int inner_h = inner_y1 - inner_y0;

        for (int y = inner_y0; y < inner_y1; ++y) {
            const cv::Vec3b& px = rgb_u8.at<cv::Vec3b>(y, x);
            const int max_c = std::max({ static_cast<int>(px[0]), static_cast<int>(px[1]), static_cast<int>(px[2]) });
            const int min_c = std::min({ static_cast<int>(px[0]), static_cast<int>(px[1]), static_cast<int>(px[2]) });
            const int chroma = max_c - min_c;
            const int luma = (static_cast<int>(px[0]) * 77 + static_cast<int>(px[1]) * 150 + static_cast<int>(px[2]) * 29) >> 8;

            if (chroma >= 32 || luma <= 56) {
                ++sat_or_dark_px;
            }

            double min_side_dist = 1e9;
            if (an > 0) {
                min_side_dist = std::min(min_side_dist,
                    std::abs(static_cast<double>(px[0]) - ar) +
                    std::abs(static_cast<double>(px[1]) - ag) +
                    std::abs(static_cast<double>(px[2]) - ab));
            }
            if (bn > 0) {
                min_side_dist = std::min(min_side_dist,
                    std::abs(static_cast<double>(px[0]) - br) +
                    std::abs(static_cast<double>(px[1]) - bg) +
                    std::abs(static_cast<double>(px[2]) - bb));
            }
            if (min_side_dist >= distinct_thresh) {
                ++distinct_px;
            }

            if (y > inner_y0) {
                const cv::Vec3b& prev = rgb_u8.at<cv::Vec3b>(y - 1, x);
                const int gd = std::abs(static_cast<int>(px[0]) - static_cast<int>(prev[0]))
                             + std::abs(static_cast<int>(px[1]) - static_cast<int>(prev[1]))
                             + std::abs(static_cast<int>(px[2]) - static_cast<int>(prev[2]));
                if (gd >= (very_clean_bg ? 40 : 85)) {
                    ++high_grad_px;
                }
            }
        }

        const double distinct_ratio = static_cast<double>(distinct_px) / static_cast<double>(inner_h);
        const double banner_ratio   = static_cast<double>(sat_or_dark_px) / static_cast<double>(inner_h);
        const double grad_ratio     = static_cast<double>(high_grad_px) / static_cast<double>(inner_h);

        // Opaque banner continuation, high-contrast emblem strokes, or semi-transparent logo on clean margin.
        return (distinct_ratio >= 0.45 && banner_ratio >= 0.40)
            || (distinct_ratio >= 0.35 && grad_ratio >= 0.14)
            || (very_clean_bg && distinct_ratio >= 0.30);
    };

    // Walk left from x1
    int best_left = orig_x1;
    int gap = 0;
    const int min_x = std::max(0, orig_x1 - max_ext);
    for (int x = orig_x1 - 1; x >= min_x; --x) {
        if (col_hits_text_box(x)) {
            break;
        }
        if (col_is_banner_or_logo(x)) {
            best_left = x;
            gap = 0;
        }
        else if (++gap > max_gap) {
            break;
        }
    }

    // Walk right from x2
    int best_right = orig_x2;
    gap = 0;
    const int max_x = std::min(W - 1, orig_x2 + max_ext);
    for (int x = orig_x2; x <= max_x; ++x) {
        if (col_hits_text_box(x)) {
            break;
        }
        if (col_is_banner_or_logo(x)) {
            best_right = x + 1;
            gap = 0;
        }
        else if (++gap > max_gap) {
            break;
        }
    }

    if (best_left < orig_x1 - 4 || best_right > orig_x2 + 4) {
        const float new_x1 = static_cast<float>(std::max(0, best_left - 4));
        const float new_x2 = static_cast<float>(std::min(W, best_right + 4));
        LOG_INFO(QStringLiteral("[RF-DETR] Expanded watermark box horizontally for adjacent logo/banner: [%1..%2] -> [%3..%4]")
                     .arg(static_cast<int>(wm.x1))
                     .arg(static_cast<int>(wm.x2))
                     .arg(static_cast<int>(new_x1))
                     .arg(static_cast<int>(new_x2)));
        wm.x1 = new_x1;
        wm.x2 = new_x2;
        const double nw = std::max(1.0, static_cast<double>(wm.x2 - wm.x1));
        const double nh = std::max(1.0, static_cast<double>(wm.y2 - wm.y1));
        wm.area = nw * nh;
    }
}

RfDetrBox to_rfdetr_box(const RawDetection& d, int page_w, int page_h) {
    RfDetrBox box;
    box.tight_box = cv::Rect2f(d.x1, d.y1, std::max(0.0f, d.x2 - d.x1), std::max(0.0f, d.y2 - d.y1));
    box.class_id = d.class_id;
    box.confidence = d.confidence;
    box.is_watermark = (d.class_id == 13);
    box.is_sfx = (d.class_id == 8);
    box.is_borderless = (d.class_id == 6 || d.class_id == 7 || d.class_id == 8);

    float scale = 1.15f;
    float min_pad = 8.0f;
    if (box.is_watermark) {
        scale = 1.25f;
        min_pad = 16.0f;
    }
    else if (box.is_borderless) {
        scale = 1.50f;
        min_pad = 20.0f;
    }

    box.expanded_roi = RfDetrRunner::expand_roi(box.tight_box, scale, min_pad, page_w, page_h);
    return box;
}

} // namespace

cv::Rect2f RfDetrRunner::expand_roi(
    const cv::Rect2f& tight,
    float scale,
    float min_pad_px,
    int page_w,
    int page_h)
{
    const float x1 = tight.x;
    const float y1 = tight.y;
    const float x2 = tight.x + tight.width;
    const float y2 = tight.y + tight.height;

    const float dx = std::max(min_pad_px, 0.5f * (scale - 1.0f) * std::max(1.0f, x2 - x1));
    const float dy = std::max(min_pad_px, 0.5f * (scale - 1.0f) * std::max(1.0f, y2 - y1));

    const float rx1 = std::max(0.0f, x1 - dx);
    const float ry1 = std::max(0.0f, y1 - dy);
    const float rx2 = std::min(static_cast<float>(page_w), x2 + dx);
    const float ry2 = std::min(static_cast<float>(page_h), y2 + dy);
    return cv::Rect2f(rx1, ry1, std::max(0.0f, rx2 - rx1), std::max(0.0f, ry2 - ry1));
}

bool RfDetrRunner::load(bool use_jit_cache, QString* err) {
    if (is_loaded()) {
        return true;
    }
    unload();

    if (m_backend_kind == InferenceBackendKind::OpenVino) {
        m_ov_engine = OpenVinoRuntime::instance().load_engine(
            QStringLiteral("rfdetr"),
            QStringLiteral("rfdetr_bubble_14cls_fp16.xml"),
            OvModelRole::DefaultCNN,
            err);
        if (!m_ov_engine) {
            return false;
        }

        const std::vector<int64_t> det_dims = m_ov_engine->output_static_shape("dets");
        const std::vector<int64_t> lbl_dims = m_ov_engine->output_static_shape("labels");
        m_num_queries = (det_dims.size() == 3 && det_dims[1] > 0) ? static_cast<int>(det_dims[1]) : 300;
        m_num_label_cols = (lbl_dims.size() == 3 && lbl_dims[2] > 0) ? static_cast<int>(lbl_dims[2]) : 15;

        const size_t in_elems = static_cast<size_t>(3) * kInputSize * kInputSize;
        const size_t det_elems = static_cast<size_t>(m_num_queries) * 4u;
        const size_t lbl_elems = static_cast<size_t>(m_num_queries) * static_cast<size_t>(m_num_label_cols);

        m_h_input.resize(in_elems);
        m_h_dets.resize(det_elems);
        m_h_labels.resize(lbl_elems);
        m_loaded.store(true, std::memory_order_release);
        return true;
    }

    m_engine = TrtRtxRuntime::instance().load_engine(
        QStringLiteral("rfdetr"),
        QStringLiteral("rfdetr_bubble_14cls_fp16.trt"),
        /*enable_cuda_graph=*/true,
        use_jit_cache,
        err);
    if (!m_engine) {
        return false;
    }

    nvinfer1::Dims in_dims{};
    in_dims.nbDims = 4;
    in_dims.d[0] = 1;
    in_dims.d[1] = 3;
    in_dims.d[2] = kInputSize;
    in_dims.d[3] = kInputSize;
    if (!m_engine->set_input_shape("input", in_dims)) {
        if (err) {
            *err = QStringLiteral("RF-DETR: set_input_shape('input') failed");
        }
        unload();
        return false;
    }

    const nvinfer1::Dims det_dims = m_engine->get_tensor_shape("dets");
    const nvinfer1::Dims lbl_dims = m_engine->get_tensor_shape("labels");
    m_num_queries = (det_dims.nbDims == 3 && det_dims.d[1] > 0) ? static_cast<int>(det_dims.d[1]) : 300;
    m_num_label_cols = (lbl_dims.nbDims == 3 && lbl_dims.d[2] > 0) ? static_cast<int>(lbl_dims.d[2]) : 15;

    const size_t in_elems = static_cast<size_t>(3) * kInputSize * kInputSize;
    const size_t det_elems = static_cast<size_t>(m_num_queries) * 4u;
    const size_t lbl_elems = static_cast<size_t>(m_num_queries) * static_cast<size_t>(m_num_label_cols);

    if (!m_d_input.ensure(in_elems * sizeof(float)) ||
        !m_d_dets.ensure(det_elems * sizeof(float)) ||
        !m_d_labels.ensure(lbl_elems * sizeof(float))) {
        if (err) {
            *err = QStringLiteral("RF-DETR: failed to allocate GPU I/O buffers");
        }
        unload();
        return false;
    }

    m_h_input.resize(in_elems);
    m_h_dets.resize(det_elems);
    m_h_labels.resize(lbl_elems);
    m_loaded.store(true, std::memory_order_release);
    return true;
}

void RfDetrRunner::unload() noexcept {
    m_loaded.store(false, std::memory_order_release);
    m_d_input.free();
    m_d_dets.free();
    m_d_labels.free();
    m_h_input.clear();
    m_h_input.shrink_to_fit();
    m_h_dets.clear();
    m_h_dets.shrink_to_fit();
    m_h_labels.clear();
    m_h_labels.shrink_to_fit();
    if (m_ov_engine) {
        m_ov_engine->unload();
        m_ov_engine.reset();
    }
    if (m_engine) {
        m_engine->unload();
        m_engine.reset();
    }
}

bool RfDetrRunner::detect(
    const cv::Mat& page_rgb,
    bool include_sfx,
    bool include_watermarks,
    RfDetrResult& out,
    QString* err)
{
    out.text_boxes.clear();
    out.watermark_boxes.clear();

    if (page_rgb.empty()) {
        if (err) {
            *err = QStringLiteral("RF-DETR: input image is empty");
        }
        return false;
    }
    if (!is_loaded()) {
        if (err) {
            *err = QStringLiteral("RF-DETR: engine is not loaded");
        }
        return false;
    }

    cv::Mat rgb_u8;
    if (page_rgb.type() == CV_8UC3) {
        rgb_u8 = page_rgb;
    }
    else if (page_rgb.type() == CV_8UC4) {
        cv::cvtColor(page_rgb, rgb_u8, cv::COLOR_RGBA2RGB);
    }
    else if (page_rgb.type() == CV_8UC1) {
        cv::cvtColor(page_rgb, rgb_u8, cv::COLOR_GRAY2RGB);
    }
    else {
        page_rgb.convertTo(rgb_u8, CV_8U);
        if (rgb_u8.channels() == 1) {
            cv::cvtColor(rgb_u8, rgb_u8, cv::COLOR_GRAY2RGB);
        }
        else if (rgb_u8.channels() == 4) {
            cv::cvtColor(rgb_u8, rgb_u8, cv::COLOR_RGBA2RGB);
        }
    }

    const int W = rgb_u8.cols;
    const int H = rgb_u8.rows;

    // Exact vertical tiling for tall manhwa / webtoon strips (docs/rfdetr.md 3.1).
    std::vector<cv::Rect> tiles;
    if (H <= static_cast<int>(1.75 * static_cast<double>(W))) {
        tiles.emplace_back(0, 0, W, H);
    }
    else {
        const int tile_h = std::min(H, std::max(W, static_cast<int>(1.35 * static_cast<double>(W))));
        const int stride = std::max(1, static_cast<int>(static_cast<double>(tile_h) * 0.75));
        int last_y0 = 0;
        for (int y0 = 0; y0 <= H - tile_h; y0 += stride) {
            tiles.emplace_back(0, y0, W, tile_h);
            last_y0 = y0;
        }
        if (tiles.empty() || last_y0 + tile_h < H) {
            tiles.emplace_back(0, H - tile_h, W, tile_h);
        }
    }

    // Precompute ImageNet normalization LUTs for uint8 -> float32.
    std::array<float, 256> lut_r{};
    std::array<float, 256> lut_g{};
    std::array<float, 256> lut_b{};
    for (int i = 0; i < 256; ++i) {
        const float v = static_cast<float>(i) / 255.0f;
        lut_r[static_cast<size_t>(i)] = (v - kMeanR) / kStdR;
        lut_g[static_cast<size_t>(i)] = (v - kMeanG) / kStdG;
        lut_b[static_cast<size_t>(i)] = (v - kMeanB) / kStdB;
    }

    const int fg_classes = std::min(kNumFgClasses, m_num_label_cols);
    const size_t plane_size = static_cast<size_t>(kInputSize) * static_cast<size_t>(kInputSize);
    const size_t in_bytes = m_h_input.size() * sizeof(float);
    const size_t det_bytes = m_h_dets.size() * sizeof(float);
    const size_t lbl_bytes = m_h_labels.size() * sizeof(float);

    if (m_backend_kind == InferenceBackendKind::TensorRtRtx) {
        if (!m_engine->set_tensor_address("input", m_d_input.data()) ||
            !m_engine->set_tensor_address("dets", m_d_dets.data()) ||
            !m_engine->set_tensor_address("labels", m_d_labels.data())) {
            if (err) {
                *err = QStringLiteral("RF-DETR: failed to bind tensor addresses");
            }
            return false;
        }
    }

    std::vector<RawDetection> raw_text;
    std::vector<RawDetection> raw_watermarks;
    std::vector<std::pair<float, int>> scored;
    scored.reserve(static_cast<size_t>(kTopKGlobal) * 2u);

    cv::Mat resized;
    for (const cv::Rect& tile : tiles) {
        if (task_cancel_requested()) {
            if (err) {
                *err = QStringLiteral("Cancelled");
            }
            return false;
        }

        const cv::Mat tile_view = rgb_u8(tile);
        // Exact bilinear resize without antialiasing (cv::INTER_LINEAR).
        cv::resize(tile_view, resized, cv::Size(kInputSize, kInputSize), 0.0, 0.0, cv::INTER_LINEAR);

        float* dst_r = m_h_input.data();
        float* dst_g = dst_r + plane_size;
        float* dst_b = dst_g + plane_size;

        for (int y = 0; y < kInputSize; ++y) {
            const uint8_t* row = resized.ptr<uint8_t>(y);
            const size_t row_off = static_cast<size_t>(y) * static_cast<size_t>(kInputSize);
            for (int x = 0; x < kInputSize; ++x) {
                const uint8_t* px = row + static_cast<size_t>(x) * 3u;
                dst_r[row_off + static_cast<size_t>(x)] = lut_r[px[0]];
                dst_g[row_off + static_cast<size_t>(x)] = lut_g[px[1]];
                dst_b[row_off + static_cast<size_t>(x)] = lut_b[px[2]];
            }
        }

        if (m_backend_kind == InferenceBackendKind::OpenVino) {
            if (!m_ov_engine->set_input_host_ptr(
                    "input",
                    ov_element_type_e::F32,
                    { 1, 3, kInputSize, kInputSize },
                    m_h_input.data(),
                    err) ||
                !m_ov_engine->infer(err)) {
                return false;
            }
            OvTensorHandle dets_t = m_ov_engine->get_output_tensor("dets", err);
            OvTensorHandle labels_t = m_ov_engine->get_output_tensor("labels", err);
            if (!dets_t || !labels_t ||
                !dets_t.data<const float>() || !labels_t.data<const float>() ||
                dets_t.byte_size() < det_bytes || labels_t.byte_size() < lbl_bytes) {
                if (err && err->isEmpty()) {
                    *err = QStringLiteral("RF-DETR (OpenVINO): invalid output tensor shape or buffer");
                }
                return false;
            }
            std::memcpy(m_h_dets.data(), dets_t.data<const float>(), det_bytes);
            std::memcpy(m_h_labels.data(), labels_t.data<const float>(), lbl_bytes);
        }
        else {
            const cudaStream_t stream = m_engine->stream();
            if (!m_d_input.upload_async(m_h_input.data(), in_bytes, stream) ||
                !m_engine->enqueue() ||
                !m_d_dets.download_async(m_h_dets.data(), det_bytes, stream) ||
                !m_d_labels.download_async(m_h_labels.data(), lbl_bytes, stream) ||
                !m_engine->sync()) {
                if (err) {
                    *err = QStringLiteral("RF-DETR: inference execution failed");
                }
                return false;
            }
        }

        // Exact Top-300 global per-class sigmoid on labels[:, :14] (docs/rfdetr.md 4.1).
        // Because sigmoid(x) is strictly monotonic and min class threshold is 0.25
        // (logit -1.0986), pre-filtering raw_l >= -1.105f yields 100% identical Top-300
        // survivors while skipping >98% of exp() evaluations.
        constexpr float kMinKeepLogit = -1.105f;
        scored.clear();
        for (int q = 0; q < m_num_queries; ++q) {
            const float* q_logits = m_h_labels.data() + static_cast<size_t>(q) * static_cast<size_t>(m_num_label_cols);
            for (int c = 0; c < fg_classes; ++c) {
                const float raw_l = q_logits[c];
                if (std::isfinite(raw_l) && raw_l >= kMinKeepLogit) {
                    scored.emplace_back(std::min(raw_l, 88.0f), q * fg_classes + c);
                }
            }
        }

        const size_t keep_k = std::min(static_cast<size_t>(kTopKGlobal), scored.size());
        if (scored.size() > keep_k) {
            std::nth_element(
                scored.begin(),
                scored.begin() + static_cast<std::ptrdiff_t>(keep_k),
                scored.end(),
                [](const std::pair<float, int>& a, const std::pair<float, int>& b) {
                    return a.first > b.first;
                });
        }

        const float tile_w = static_cast<float>(tile.width);
        const float tile_h = static_cast<float>(tile.height);
        const float off_x = static_cast<float>(tile.x);
        const float off_y = static_cast<float>(tile.y);

        for (size_t i = 0; i < keep_k; ++i) {
            const float prob = 1.0f / (1.0f + std::exp(-scored[i].first));
            const int flat_idx = scored[i].second;
            const int q = flat_idx / fg_classes;
            const int c = flat_idx % fg_classes;

            if (c == 13 && !include_watermarks) {
                continue;
            }
            if (c == 8 && !include_sfx) {
                continue;
            }
            if (prob < threshold_for_class(c)) {
                continue;
            }

            const float* det = m_h_dets.data() + static_cast<size_t>(q) * 4u;
            const float cx = det[0];
            const float cy = det[1];
            const float bw = det[2];
            const float bh = det[3];
            if (!std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(bw) || !std::isfinite(bh)) {
                continue;
            }

            const float x1 = std::clamp((cx - 0.5f * bw) * tile_w, 0.0f, tile_w) + off_x;
            const float y1 = std::clamp((cy - 0.5f * bh) * tile_h, 0.0f, tile_h) + off_y;
            const float x2 = std::clamp((cx + 0.5f * bw) * tile_w, 0.0f, tile_w) + off_x;
            const float y2 = std::clamp((cy + 0.5f * bh) * tile_h, 0.0f, tile_h) + off_y;
            if (x2 <= x1 + 0.5f || y2 <= y1 + 0.5f) {
                continue;
            }

            RawDetection d;
            d.x1 = x1;
            d.y1 = y1;
            d.x2 = x2;
            d.y2 = y2;
            d.class_id = c;
            d.confidence = prob;

            if (c == 13) {
                raw_watermarks.push_back(d);
            }
            else {
                raw_text.push_back(d);
            }
        }
    }

    // Separate-group fragment-aware deduplication (with duplicate-bubble merge on text group).
    std::vector<RawDetection> kept_text = deduplicate_group(raw_text, /*merge_overlapping=*/true);
    std::vector<RawDetection> kept_wm = deduplicate_group(raw_watermarks, /*merge_overlapping=*/false);

    // Stretch horizontal watermark banners to absorb adjacent logos/emblems safely without
    // intruding into busy manga art, panel borders, or detected text bubbles.
    for (RawDetection& wm : kept_wm) {
        expand_watermark_for_adjacent_logo(rgb_u8, wm, kept_text);
    }

    // Suppress any text box that overlaps a watermark box (class 13) by >= 50% of the text box's area,
    // ensuring watermarks route strictly to PatchWiper and never leak into Hi-SAM / LaMa / Moebius.
    if (!kept_wm.empty() && !kept_text.empty()) {
        std::vector<RawDetection> filtered_text;
        filtered_text.reserve(kept_text.size());
        int suppressed = 0;
        for (const RawDetection& tb : kept_text) {
            bool overlaps_wm = false;
            const double tb_area = std::max(1.0, tb.area);
            for (const RawDetection& wm : kept_wm) {
                if (rect_intersection_area(tb, wm) / tb_area >= 0.50) {
                    overlaps_wm = true;
                    break;
                }
            }
            if (overlaps_wm) {
                ++suppressed;
            }
            else {
                filtered_text.push_back(tb);
            }
        }
        if (suppressed > 0) {
            LOG_INFO(QStringLiteral("[RF-DETR] Suppressed %1 text candidate(s) overlapping watermark boxes (>= 50% area).")
                         .arg(suppressed));
            kept_text = std::move(filtered_text);
        }
    }

    out.text_boxes.reserve(kept_text.size());
    for (const RawDetection& d : kept_text) {
        out.text_boxes.push_back(to_rfdetr_box(d, W, H));
    }

    out.watermark_boxes.reserve(kept_wm.size());
    for (const RawDetection& d : kept_wm) {
        out.watermark_boxes.push_back(to_rfdetr_box(d, W, H));
    }

    // Deterministic top-to-bottom ordering for clean reading & UI indexing.
    auto sort_top_down = [](const RfDetrBox& a, const RfDetrBox& b) {
        const float acy = a.tight_box.y + 0.5f * a.tight_box.height;
        const float bcy = b.tight_box.y + 0.5f * b.tight_box.height;
        if (std::fabs(acy - bcy) > 1e-3f) {
            return acy < bcy;
        }
        return a.tight_box.x < b.tight_box.x;
    };
    std::sort(out.text_boxes.begin(), out.text_boxes.end(), sort_top_down);
    std::sort(out.watermark_boxes.begin(), out.watermark_boxes.end(), sort_top_down);

    return true;
}

} // namespace axis_engine
