#include "src/engine/models/hisam_runner.h"
#include "src/core/pipeline/task_queue.h"
#include "src/diagnostics/logger.h"

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <numeric>

namespace axis_engine {

namespace {

// Fast linear-interpolated sigmoid LUT over [-20, 20] (4096 intervals, max error < 1e-6).
inline float fast_sigmoid_clamped(float x) noexcept {
    static constexpr int kLutSteps = 4096;
    static constexpr float kMinX = -20.0f;
    static constexpr float kMaxX = 20.0f;
    static constexpr float kScale = static_cast<float>(kLutSteps) / (kMaxX - kMinX);

    static const std::array<float, kLutSteps + 1> kLut = []() {
        std::array<float, kLutSteps + 1> t{};
        for (int i = 0; i <= kLutSteps; ++i) {
            const double v = static_cast<double>(kMinX)
                           + (static_cast<double>(i) / static_cast<double>(kLutSteps)) * static_cast<double>(kMaxX - kMinX);
            t[static_cast<size_t>(i)] = static_cast<float>(1.0 / (1.0 + std::exp(-v)));
        }
        return t;
    }();

    if (x <= kMinX) return kLut[0];
    if (x >= kMaxX) return kLut[static_cast<size_t>(kLutSteps)];
    const float pos = (x - kMinX) * kScale;
    const int idx = static_cast<int>(pos);
    const float frac = pos - static_cast<float>(idx);
    const size_t ui = static_cast<size_t>(idx);
    return kLut[ui] + frac * (kLut[ui + 1u] - kLut[ui]);
}

inline cv::Rect clip_rect_to_page(const cv::Rect2f& r, int page_w, int page_h) noexcept {
    const int x1 = std::clamp(static_cast<int>(std::floor(r.x)), 0, page_w);
    const int y1 = std::clamp(static_cast<int>(std::floor(r.y)), 0, page_h);
    const int x2 = std::clamp(static_cast<int>(std::ceil(r.x + r.width)), 0, page_w);
    const int y2 = std::clamp(static_cast<int>(std::ceil(r.y + r.height)), 0, page_h);
    return cv::Rect(x1, y1, std::max(0, x2 - x1), std::max(0, y2 - y1));
}

inline bool rect_contained_in_window(const cv::Rect& roi, int wx0, int wy0, int win_size) noexcept {
    return roi.x >= wx0 &&
           roi.y >= wy0 &&
           (roi.x + roi.width) <= (wx0 + win_size) &&
           (roi.y + roi.height) <= (wy0 + win_size);
}

std::vector<cv::Rect> schedule_greedy_windows(
    const std::vector<RfDetrBox>& text_boxes,
    int page_w,
    int page_h)
{
    constexpr int kWin = HisamRunner::kWindowSize;
    constexpr int kMargin = HisamRunner::kMarginPx;
    constexpr int kStride = HisamRunner::kOversizedStride;

    std::vector<cv::Rect> rois;
    rois.reserve(text_boxes.size());
    for (const RfDetrBox& box : text_boxes) {
        if (box.is_watermark) {
            continue;
        }
        const cv::Rect2f src = (box.expanded_roi.width > 0.0f && box.expanded_roi.height > 0.0f)
                                   ? box.expanded_roi
                                   : box.tight_box;
        const cv::Rect r = clip_rect_to_page(src, page_w, page_h);
        if (r.width > 0 && r.height > 0) {
            rois.push_back(r);
        }
    }

    if (rois.empty()) {
        return {};
    }

    std::vector<size_t> order(rois.size());
    std::iota(order.begin(), order.end(), 0u);
    std::sort(order.begin(), order.end(), [&rois](size_t a, size_t b) {
        const float acy = static_cast<float>(rois[a].y) + 0.5f * static_cast<float>(rois[a].height);
        const float bcy = static_cast<float>(rois[b].y) + 0.5f * static_cast<float>(rois[b].height);
        if (std::fabs(acy - bcy) > 1e-3f) {
            return acy < bcy;
        }
        return rois[a].x < rois[b].x;
    });

    std::vector<uint8_t> covered(rois.size(), 0);
    std::vector<cv::Rect> windows;

    const int max_wx0 = std::max(0, page_w - kWin);
    const int max_wy0 = std::max(0, page_h - kWin);

    auto mark_enclosed = [&](int wx0, int wy0) {
        for (size_t j = 0; j < rois.size(); ++j) {
            if (!covered[j] && rect_contained_in_window(rois[j], wx0, wy0, kWin)) {
                covered[j] = 1;
            }
        }
    };

    for (const size_t idx : order) {
        if (covered[idx]) {
            continue;
        }

        const cv::Rect& r = rois[idx];
        const int rx1 = r.x;
        const int ry1 = r.y;
        const int rx2 = r.x + r.width;
        const int ry2 = r.y + r.height;

        if (r.width > kWin || r.height > kWin) {
            // Oversized ROI: tile across it with stride 768 px.
            std::vector<int> xs;
            if (page_w <= kWin) {
                xs.push_back(0);
            }
            else if (r.width <= kWin) {
                int wx0 = (r.width > (kWin - 2 * kMargin))
                              ? (rx1 - kMargin)
                              : static_cast<int>(0.5 * static_cast<double>(rx1 + rx2) - 512.0);
                wx0 = std::clamp(wx0, std::max(0, rx2 - kWin), std::min(max_wx0, rx1));
                xs.push_back(wx0);
            }
            else {
                const int x_start = std::clamp(rx1 - kMargin, 0, max_wx0);
                const int x_end = std::clamp(rx2 - kWin, 0, max_wx0);
                for (int x = x_start; x < x_end; x += kStride) {
                    xs.push_back(x);
                }
                if (xs.empty() || xs.back() < x_end) {
                    xs.push_back(x_end);
                }
            }

            std::vector<int> ys;
            if (page_h <= kWin) {
                ys.push_back(0);
            }
            else if (r.height <= kWin) {
                int wy0 = std::clamp(ry1 - kMargin, 0, max_wy0);
                wy0 = std::clamp(wy0, std::max(0, ry2 - kWin), std::min(max_wy0, ry1));
                ys.push_back(wy0);
            }
            else {
                const int y_start = std::clamp(ry1 - kMargin, 0, max_wy0);
                const int y_end = std::clamp(ry2 - kWin, 0, max_wy0);
                for (int y = y_start; y < y_end; y += kStride) {
                    ys.push_back(y);
                }
                if (ys.empty() || ys.back() < y_end) {
                    ys.push_back(y_end);
                }
            }

            for (const int wy0 : ys) {
                for (const int wx0 : xs) {
                    const int vw = std::min(kWin, page_w - wx0);
                    const int vh = std::min(kWin, page_h - wy0);
                    windows.emplace_back(wx0, wy0, vw, vh);
                    mark_enclosed(wx0, wy0);
                }
            }
            covered[idx] = 1;
        }
        else {
            int wx0 = 0;
            if (page_w > kWin) {
                const int raw_wx0 = (r.width > (kWin - 2 * kMargin))
                                        ? (rx1 - kMargin)
                                        : static_cast<int>(0.5 * static_cast<double>(rx1 + rx2) - 512.0);
                wx0 = std::clamp(raw_wx0, 0, max_wx0);
                // Guarantee the chosen ROI is completely enclosed even if width > 928 or near edge.
                wx0 = std::clamp(wx0, std::max(0, rx2 - kWin), std::min(max_wx0, rx1));
            }

            int wy0 = 0;
            if (page_h > kWin) {
                wy0 = std::clamp(ry1 - kMargin, 0, max_wy0);
                wy0 = std::clamp(wy0, std::max(0, ry2 - kWin), std::min(max_wy0, ry1));
            }

            const int vw = std::min(kWin, page_w - wx0);
            const int vh = std::min(kWin, page_h - wy0);
            windows.emplace_back(wx0, wy0, vw, vh);
            covered[idx] = 1;
            mark_enclosed(wx0, wy0);
        }
    }

    return windows;
}

} // namespace

bool HisamRunner::load(bool use_jit_cache, QString* err) {
    if (is_loaded()) {
        return true;
    }
    unload();

    const size_t img_elems = static_cast<size_t>(3) * kWindowSize * kWindowSize;
    const size_t mask_elems = static_cast<size_t>(kWindowSize) * kWindowSize;

    if (m_backend_kind == InferenceBackendKind::OpenVino) {
        m_ov_engine = OpenVinoRuntime::instance().load_engine(
            QStringLiteral("hisam"),
            QStringLiteral("hisam_fp16.xml"),
            OvModelRole::DefaultCNN,
            err);
        if (!m_ov_engine) {
            return false;
        }
        m_h_image.resize(img_elems);
        m_h_stroke_mask.resize(mask_elems);
        m_loaded.store(true, std::memory_order_release);
        return true;
    }

    m_engine = TrtRtxRuntime::instance().load_engine(
        QStringLiteral("hisam"),
        QStringLiteral("hisam_fp16.trt"),
        /*enable_cuda_graph=*/true,
        use_jit_cache,
        err);
    if (!m_engine) {
        return false;
    }

    if (!m_d_image.ensure(img_elems * sizeof(float)) ||
        !m_d_stroke_mask.ensure(mask_elems * sizeof(float))) {
        if (err) {
            *err = QStringLiteral("Hi-SAM: failed to allocate GPU I/O buffers");
        }
        unload();
        return false;
    }

    m_h_image.resize(img_elems);
    m_h_stroke_mask.resize(mask_elems);
    m_loaded.store(true, std::memory_order_release);
    return true;
}

void HisamRunner::unload() noexcept {
    m_loaded.store(false, std::memory_order_release);
    m_d_image.free();
    m_d_stroke_mask.free();
    m_h_image.clear();
    m_h_image.shrink_to_fit();
    m_h_stroke_mask.clear();
    m_h_stroke_mask.shrink_to_fit();
    if (m_ov_engine) {
        m_ov_engine->unload();
        m_ov_engine.reset();
    }
    if (m_engine) {
        m_engine->unload();
        m_engine.reset();
    }
}

bool HisamRunner::segment(
    const cv::Mat& page_rgb,
    const std::vector<RfDetrBox>& text_boxes,
    HisamPageOutput& out,
    QString* err)
{
    if (page_rgb.empty()) {
        if (err) {
            *err = QStringLiteral("Hi-SAM: input image is empty");
        }
        return false;
    }

    const int W = page_rgb.cols;
    const int H = page_rgb.rows;

    // Skip completely (0 GPU calls) when there are no text ROIs on the page.
    const std::vector<cv::Rect> windows = schedule_greedy_windows(text_boxes, W, H);
    if (windows.empty()) {
        out.avg_logit = cv::Mat(H, W, CV_32FC1, cv::Scalar(-20.0f));
        out.raw_prob = cv::Mat::zeros(H, W, CV_32FC1);
        out.gated_binary_mask = cv::Mat::zeros(H, W, CV_8UC1);
        return true;
    }

    if (!is_loaded()) {
        if (err) {
            *err = QStringLiteral("Hi-SAM: engine is not loaded");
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

    if (m_backend_kind == InferenceBackendKind::TensorRtRtx) {
        if (!m_engine->set_tensor_address("image", m_d_image.data()) ||
            !m_engine->set_tensor_address("stroke_mask", m_d_stroke_mask.data())) {
            if (err) {
                *err = QStringLiteral("Hi-SAM: failed to bind tensor addresses");
            }
            return false;
        }
    }

    cv::Mat logit_sum = cv::Mat::zeros(H, W, CV_32FC1);
    cv::Mat logit_count = cv::Mat::zeros(H, W, CV_32FC1);
    std::vector<uint8_t> row_covered(static_cast<size_t>(H), 0);

    const size_t plane_size = static_cast<size_t>(kWindowSize) * static_cast<size_t>(kWindowSize);
    const size_t img_bytes = m_h_image.size() * sizeof(float);
    const size_t mask_bytes = m_h_stroke_mask.size() * sizeof(float);

    for (const cv::Rect& win : windows) {
        if (task_cancel_requested()) {
            if (err) {
                *err = QStringLiteral("Cancelled");
            }
            return false;
        }

        // CRITICAL (docs/hisam.md): Raw RGB [0.0, 255.0] float32, zero-padded bottom/right.
        // DO NOT divide by 255.0 and DO NOT subtract mean/std (baked inside graph).
        std::memset(m_h_image.data(), 0, img_bytes);

        float* dst_r = m_h_image.data();
        float* dst_g = dst_r + plane_size;
        float* dst_b = dst_g + plane_size;

        const int vh = win.height;
        const int vw = win.width;
        for (int y = 0; y < vh; ++y) {
            const uint8_t* src_row = rgb_u8.ptr<uint8_t>(win.y + y) + static_cast<size_t>(win.x) * 3u;
            const size_t dst_row_off = static_cast<size_t>(y) * static_cast<size_t>(kWindowSize);
            for (int x = 0; x < vw; ++x) {
                const uint8_t* px = src_row + static_cast<size_t>(x) * 3u;
                dst_r[dst_row_off + static_cast<size_t>(x)] = static_cast<float>(px[0]);
                dst_g[dst_row_off + static_cast<size_t>(x)] = static_cast<float>(px[1]);
                dst_b[dst_row_off + static_cast<size_t>(x)] = static_cast<float>(px[2]);
            }
        }

        if (m_backend_kind == InferenceBackendKind::OpenVino) {
            if (!m_ov_engine->set_input_host_ptr(
                    "image",
                    ov_element_type_e::F32,
                    { 1, 3, kWindowSize, kWindowSize },
                    m_h_image.data(),
                    err) ||
                !m_ov_engine->infer(err)) {
                return false;
            }
            OvTensorHandle mask_t = m_ov_engine->get_output_tensor("stroke_mask", err);
            if (!mask_t || !mask_t.data<const float>() || mask_t.byte_size() < mask_bytes) {
                if (err && err->isEmpty()) {
                    *err = QStringLiteral("Hi-SAM (OpenVINO): invalid stroke_mask output tensor");
                }
                return false;
            }
            std::memcpy(m_h_stroke_mask.data(), mask_t.data<const float>(), mask_bytes);
        }
        else {
            const cudaStream_t stream = m_engine->stream();
            if (!m_d_image.upload_async(m_h_image.data(), img_bytes, stream) ||
                !m_engine->enqueue() ||
                !m_d_stroke_mask.download_async(m_h_stroke_mask.data(), mask_bytes, stream) ||
                !m_engine->sync()) {
                if (err) {
                    *err = QStringLiteral("Hi-SAM: inference execution failed");
                }
                return false;
            }
        }

        for (int y = 0; y < vh; ++y) {
            row_covered[static_cast<size_t>(win.y + y)] = 1;
            const float* src = m_h_stroke_mask.data() + static_cast<size_t>(y) * static_cast<size_t>(kWindowSize);
            float* sum_row = logit_sum.ptr<float>(win.y + y) + win.x;
            float* cnt_row = logit_count.ptr<float>(win.y + y) + win.x;
            for (int x = 0; x < vw; ++x) {
                const float val = src[x];
                if (std::isfinite(val)) {
                    sum_row[x] += val;
                    cnt_row[x] += 1.0f;
                }
            }
        }
    }

    // Compute averaged logits & raw pre-dilation probabilities (fast LUT sigmoid + uncovered-row skip).
    out.avg_logit.create(H, W, CV_32FC1);
    out.raw_prob.create(H, W, CV_32FC1);
    for (int y = 0; y < H; ++y) {
        float* avg_row = out.avg_logit.ptr<float>(y);
        float* prob_row = out.raw_prob.ptr<float>(y);
        if (!row_covered[static_cast<size_t>(y)]) {
            std::fill(avg_row, avg_row + W, -20.0f);
            std::memset(prob_row, 0, static_cast<size_t>(W) * sizeof(float));
            continue;
        }
        const float* sum_row = logit_sum.ptr<float>(y);
        const float* cnt_row = logit_count.ptr<float>(y);
        for (int x = 0; x < W; ++x) {
            const float cnt = cnt_row[x];
            if (cnt > 0.0f) {
                const float avg = (cnt == 1.0f) ? sum_row[x] : (sum_row[x] / cnt);
                avg_row[x] = avg;
                prob_row[x] = fast_sigmoid_clamped(avg);
            }
            else {
                avg_row[x] = -20.0f;
                prob_row[x] = 0.0f;
            }
        }
    }

    // ROI-gated pre-dilation binary mask:
    //   avg_logit >  0.0f inside standard bubble ROIs
    //   avg_logit > -1.0f inside borderless / SFX ROIs
    out.gated_binary_mask = cv::Mat::zeros(H, W, CV_8UC1);
    for (const RfDetrBox& box : text_boxes) {
        if (box.is_watermark) {
            continue;
        }
        const cv::Rect2f src = (box.expanded_roi.width > 0.0f && box.expanded_roi.height > 0.0f)
                                   ? box.expanded_roi
                                   : box.tight_box;
        const cv::Rect roi = clip_rect_to_page(src, W, H);
        if (roi.width <= 0 || roi.height <= 0) {
            continue;
        }
        const float thresh = (box.is_borderless || box.is_sfx) ? -1.0f : 0.0f;
        for (int y = roi.y; y < roi.y + roi.height; ++y) {
            const float* logit_row = out.avg_logit.ptr<float>(y);
            uint8_t* mask_row = out.gated_binary_mask.ptr<uint8_t>(y);
            for (int x = roi.x; x < roi.x + roi.width; ++x) {
                if (logit_row[x] > thresh) {
                    mask_row[x] = 255;
                }
            }
        }
    }

    return true;
}

cv::Mat HisamRunner::dilate_mask_for_bubbles(
    const cv::Mat& avg_logit,
    const std::vector<RfDetrBox>& text_boxes,
    const std::vector<int>& ocr_btype_ids,
    int base_dilate_px,
    int sfx_extra_px)
{
    if (avg_logit.empty() || avg_logit.type() != CV_32FC1) {
        return {};
    }

    const int W = avg_logit.cols;
    const int H = avg_logit.rows;
    cv::Mat combined = cv::Mat::zeros(H, W, CV_8UC1);
    if (text_boxes.empty()) {
        return combined;
    }

    const int norm_px = std::max(0, base_dilate_px);
    const int heavy_px = norm_px + std::max(0, sfx_extra_px);
    const cv::Mat norm_kernel = (norm_px > 0)
        ? cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(norm_px * 2 + 1, norm_px * 2 + 1))
        : cv::Mat();
    const cv::Mat heavy_kernel = (heavy_px > 0)
        ? cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(heavy_px * 2 + 1, heavy_px * 2 + 1))
        : cv::Mat();

    // Since morphological dilation distributes exactly over union:
    //   dilate(A | B, K) == dilate(A, K) | dilate(B, K),
    // dilating each box strictly within its padded ROI is 100% bit-identical to full-page
    // dilation while skipping >90% of empty pixels on 15,000 px webtoon strips.
    const cv::Rect page_bounds(0, 0, W, H);
    for (size_t i = 0; i < text_boxes.size(); ++i) {
        const RfDetrBox& box = text_boxes[i];
        if (box.is_watermark) {
            continue;
        }
        const cv::Rect2f src = (box.expanded_roi.width > 0.0f && box.expanded_roi.height > 0.0f)
                                   ? box.expanded_roi
                                   : box.tight_box;
        const cv::Rect roi = clip_rect_to_page(src, W, H);
        if (roi.width <= 0 || roi.height <= 0) {
            continue;
        }

        // Coupling with Unified OCR btype_id:
        //   slot 8 (SFX) or slot 16 (free_text) -> +(base + sfx_extra) px (+7px default)
        //   fallback if OCR unavailable         -> RF-DETR classes 7/8 (free_text/sfx)
        bool is_heavy = false;
        if (i < ocr_btype_ids.size() && ocr_btype_ids[i] >= 0) {
            const int btype = ocr_btype_ids[i];
            is_heavy = (btype == 8 || btype == 16);
        }
        else {
            is_heavy = (box.class_id == 7 || box.class_id == 8 || box.is_sfx);
        }

        const float outer_thresh = (box.is_borderless || box.is_sfx || is_heavy) ? -1.0f : 0.0f;
        const float inner_thresh = (box.is_borderless || box.is_sfx || is_heavy) ? -1.0f : -0.75f;
        const int tx1 = std::clamp(static_cast<int>(std::floor(box.tight_box.x)) - roi.x, 0, roi.width);
        const int ty1 = std::clamp(static_cast<int>(std::floor(box.tight_box.y)) - roi.y, 0, roi.height);
        const int tx2 = std::clamp(static_cast<int>(std::ceil(box.tight_box.x + box.tight_box.width)) - roi.x, tx1, roi.width);
        const int ty2 = std::clamp(static_cast<int>(std::ceil(box.tight_box.y + box.tight_box.height)) - roi.y, ty1, roi.height);
        const int r = is_heavy ? heavy_px : norm_px;

        cv::Mat local = cv::Mat::zeros(roi.height + 2 * r, roi.width + 2 * r, CV_8UC1);
        bool any_px = false;
        for (int y = 0; y < roi.height; ++y) {
            const float* logit_row = avg_logit.ptr<float>(roi.y + y) + roi.x;
            uint8_t* dst_row = local.ptr<uint8_t>(y + r) + r;
            const bool in_ty = (y >= ty1 && y < ty2);
            for (int x = 0; x < roi.width; ++x) {
                const float th = (in_ty && x >= tx1 && x < tx2) ? inner_thresh : outer_thresh;
                if (logit_row[x] > th) {
                    dst_row[x] = 255;
                    any_px = true;
                }
            }
        }
        if (!any_px) {
            continue;
        }

        if (r > 0) {
            cv::dilate(local, local, is_heavy ? heavy_kernel : norm_kernel);
        }

        const cv::Rect padded_page(roi.x - r, roi.y - r, roi.width + 2 * r, roi.height + 2 * r);
        const cv::Rect dst_rect = padded_page & page_bounds;
        if (dst_rect.width > 0 && dst_rect.height > 0) {
            const cv::Rect src_rect(
                dst_rect.x - padded_page.x,
                dst_rect.y - padded_page.y,
                dst_rect.width,
                dst_rect.height);
            cv::bitwise_or(combined(dst_rect), local(src_rect), combined(dst_rect));
        }
    }

    return combined;
}

} // namespace axis_engine
