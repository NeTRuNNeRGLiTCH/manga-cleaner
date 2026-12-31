#include "trt_rtx_backend.h"

#include "src/core/image_ops/adaptive_cleaner.h"
#include "src/core/image_ops/bubble_geometry.h"
#include "src/core/pipeline/task_queue.h"
#include "src/core/translation/google_translator.h"
#include "src/diagnostics/logger.h"
#include "src/storage/config_mgr.h"

#include <QFile>
#include <QFileInfo>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <future>
#include <thread>

namespace axis_engine {

namespace {

constexpr size_t kIdleVramLimitBytes      = 1024ull * 1024ull * 1024ull; // 1.0 GiB max idle process VRAM
constexpr size_t kKeepLamaMinTotalBytes   = 3584ull * 1024ull * 1024ull; // 3.5 GiB min GPU VRAM to keep LaMa idle
constexpr size_t kKeepLamaHeavyTotalBytes = 5632ull * 1024ull * 1024ull; // 5.5 GiB min GPU VRAM to keep LaMa across heavy stages
constexpr size_t kKeepLamaHeavyFreeBytes  = 2048ull * 1024ull * 1024ull; // 2.0 GiB min free VRAM to keep LaMa across heavy stages

inline bool sfx_clean_enabled(const AppSettings& cfg) noexcept {
    return cfg.clean_sfx && cfg.sfx_mode >= 1;
}

inline bool sfx_typeset_enabled(const AppSettings& cfg) noexcept {
    return cfg.clean_sfx && cfg.typeset_sfx && cfg.sfx_mode == 2;
}

inline bool is_ocr_confirmed_sfx(const RfDetrBox& box, const OcrStyleResult* ocr_opt) noexcept {
    if (ocr_opt && ocr_opt->valid) {
        return ocr_opt->btype_id == 8;
    }
    return box.is_sfx;
}

inline bool is_bubble_meta_sfx(const DetectedBubbleMeta& b) noexcept {
    return b.ocr_valid ? (b.ocr_btype_id == 8) : (b.is_sfx || b.ocr_btype_id == 8);
}

struct CompactBoxHisam {
    cv::Rect roi;
    cv::Mat mask_gt_0;  // CV_8UC1 (0 or 255): avg_logit >  0.0f inside roi
    cv::Mat mask_gt_m1; // CV_8UC1 (0 or 255): avg_logit > -1.0f inside roi
};

std::vector<CompactBoxHisam> extract_compact_hisam_boxes(
    const cv::Mat& avg_logit,
    const std::vector<RfDetrBox>& text_boxes)
{
    std::vector<CompactBoxHisam> out;
    if (avg_logit.empty() || avg_logit.type() != CV_32FC1) {
        return out;
    }
    const int W = avg_logit.cols;
    const int H = avg_logit.rows;
    out.resize(text_boxes.size());

    for (size_t i = 0; i < text_boxes.size(); ++i) {
        const RfDetrBox& box = text_boxes[i];
        if (box.is_watermark) continue;
        const cv::Rect2f src = (box.expanded_roi.width > 0.0f && box.expanded_roi.height > 0.0f)
                                   ? box.expanded_roi
                                   : box.tight_box;
        const int x1 = std::clamp(static_cast<int>(std::floor(src.x)), 0, W);
        const int y1 = std::clamp(static_cast<int>(std::floor(src.y)), 0, H);
        const int x2 = std::clamp(static_cast<int>(std::ceil(src.x + src.width)), 0, W);
        const int y2 = std::clamp(static_cast<int>(std::ceil(src.y + src.height)), 0, H);
        const cv::Rect roi(x1, y1, std::max(0, x2 - x1), std::max(0, y2 - y1));
        if (roi.width <= 0 || roi.height <= 0) continue;

        CompactBoxHisam bm;
        bm.roi = roi;
        bm.mask_gt_0 = cv::Mat::zeros(roi.size(), CV_8UC1);
        bm.mask_gt_m1 = cv::Mat::zeros(roi.size(), CV_8UC1);

        // Tight box coordinates relative to roi: inside the confirmed text tight_box
        // (safely inset from bubble borders), use -0.75 logit sensitivity so tiny
        // punctuation dots ('.', '...', ',') never survive unmasked.
        const int tx1 = std::clamp(static_cast<int>(std::floor(box.tight_box.x)) - roi.x, 0, roi.width);
        const int ty1 = std::clamp(static_cast<int>(std::floor(box.tight_box.y)) - roi.y, 0, roi.height);
        const int tx2 = std::clamp(static_cast<int>(std::ceil(box.tight_box.x + box.tight_box.width)) - roi.x, tx1, roi.width);
        const int ty2 = std::clamp(static_cast<int>(std::ceil(box.tight_box.y + box.tight_box.height)) - roi.y, ty1, roi.height);

        for (int y = 0; y < roi.height; ++y) {
            const float* lp = avg_logit.ptr<float>(roi.y + y) + roi.x;
            uint8_t* m0 = bm.mask_gt_0.ptr<uint8_t>(y);
            uint8_t* m1 = bm.mask_gt_m1.ptr<uint8_t>(y);
            const bool in_ty = (y >= ty1 && y < ty2);
            for (int x = 0; x < roi.width; ++x) {
                const float v = lp[x];
                if (v > -1.0f) {
                    m1[x] = 255;
                    const float inner_thresh = (in_ty && x >= tx1 && x < tx2) ? -0.75f : 0.0f;
                    if (v > inner_thresh) {
                        m0[x] = 255;
                    }
                }
            }
        }
        out[i] = std::move(bm);
    }
    return out;
}

void build_masks_from_compact_hisam(
    const cv::Size& image_size,
    const std::vector<RfDetrBox>& text_boxes,
    const std::vector<CompactBoxHisam>& box_masks,
    const std::vector<int>& ocr_btypes,
    const std::vector<OcrStyleResult>& ocr_results,
    int base_dilate_px,
    int sfx_extra_px,
    cv::Mat& out_gated,
    cv::Mat& out_dilated)
{
    out_gated = cv::Mat::zeros(image_size, CV_8UC1);
    out_dilated = cv::Mat::zeros(image_size, CV_8UC1);
    if (text_boxes.empty() || box_masks.empty()) {
        return;
    }

    const int norm_px = std::max(0, base_dilate_px);
    const int heavy_px = norm_px + std::max(0, sfx_extra_px);
    const cv::Rect page_bounds(0, 0, image_size.width, image_size.height);

    // Cache ellipse dilation kernels by radius (0..22 px) for instant reuse across boxes.
    std::array<cv::Mat, 24> kernel_cache;
    auto get_kernel = [&](int radius) -> const cv::Mat& {
        const int cr = std::clamp(radius, 0, 23);
        if (cr > 0 && kernel_cache[static_cast<size_t>(cr)].empty()) {
            kernel_cache[static_cast<size_t>(cr)] = cv::getStructuringElement(
                cv::MORPH_ELLIPSE, cv::Size(cr * 2 + 1, cr * 2 + 1));
        }
        return kernel_cache[static_cast<size_t>(cr)];
    };

    const size_t n = std::min(text_boxes.size(), box_masks.size());
    for (size_t i = 0; i < n; ++i) {
        const RfDetrBox& box = text_boxes[i];
        const CompactBoxHisam& bm = box_masks[i];
        if (box.is_watermark || bm.roi.width <= 0 || bm.roi.height <= 0 || bm.mask_gt_0.empty()) {
            continue;
        }

        const bool use_m1_gated = (box.is_borderless || box.is_sfx);
        const cv::Mat& gated_src = use_m1_gated ? bm.mask_gt_m1 : bm.mask_gt_0;
        cv::bitwise_or(out_gated(bm.roi), gated_src, out_gated(bm.roi));

        bool is_heavy = false;
        if (i < ocr_btypes.size() && ocr_btypes[i] >= 0) {
            is_heavy = (ocr_btypes[i] == 8 || ocr_btypes[i] == 16);
        }
        else {
            is_heavy = (box.class_id == 7 || box.class_id == 8 || box.is_sfx);
        }

        const cv::Mat& dil_src = (box.is_borderless || box.is_sfx || is_heavy) ? bm.mask_gt_m1 : bm.mask_gt_0;
        if (cv::countNonZero(dil_src) == 0) {
            continue;
        }

        // Expand glowing or thick-outlined SFX/borderless masks using OCR style metadata
        // so outer glow halos and 3D SFX drop shadows are erased cleanly with zero ghosting.
        int fx_extra = 0;
        if ((is_heavy || box.is_borderless || box.is_sfx) && i < ocr_results.size() && ocr_results[i].valid) {
            const OcrStyleResult& st = ocr_results[i];
            if (st.glow_on && st.glow_px > 0.5f) {
                fx_extra += static_cast<int>(std::lround(std::clamp(st.glow_px * 0.9f, 1.0f, 10.0f)));
            }
            if (st.stroke_mode > 0 && st.stroke_px > 1.5f) {
                fx_extra += static_cast<int>(std::lround(std::clamp(st.stroke_px * 0.7f, 1.0f, 8.0f)));
            }
            if (st.shadow_on && st.shadow_opacity > 0.15f) {
                const float sh = std::hypot(st.shadow_dx, st.shadow_dy) + st.shadow_blur * 0.5f;
                fx_extra += static_cast<int>(std::lround(std::clamp(sh * 0.5f, 0.0f, 6.0f)));
            }
            fx_extra = std::clamp(fx_extra, 0, 12);
        }

        const int r = std::clamp((is_heavy ? heavy_px : norm_px) + fx_extra, 0, 22);
        if (r <= 0) {
            cv::bitwise_or(out_dilated(bm.roi), dil_src, out_dilated(bm.roi));
            continue;
        }

        cv::Mat padded;
        cv::copyMakeBorder(dil_src, padded, r, r, r, r, cv::BORDER_CONSTANT, cv::Scalar(0));
        cv::dilate(padded, padded, get_kernel(r));

        const cv::Rect padded_page(bm.roi.x - r, bm.roi.y - r, bm.roi.width + 2 * r, bm.roi.height + 2 * r);
        const cv::Rect dst_rect = padded_page & page_bounds;
        if (dst_rect.width > 0 && dst_rect.height > 0) {
            const cv::Rect src_rect(
                dst_rect.x - padded_page.x,
                dst_rect.y - padded_page.y,
                dst_rect.width,
                dst_rect.height);
            cv::bitwise_or(out_dilated(dst_rect), padded(src_rect), out_dilated(dst_rect));
        }
    }
}

inline int clean_tier_to_int(axis_cleaner_ops::RegionCleanTier t) noexcept {
    switch (t) {
    case axis_cleaner_ops::RegionCleanTier::CpuSolid:    return 1; // CleanTier::CpuSolid
    case axis_cleaner_ops::RegionCleanTier::CpuGradient: return 3; // Deprecated -> mapped to LaMa
    case axis_cleaner_ops::RegionCleanTier::Lama:        return 3; // CleanTier::Lama
    case axis_cleaner_ops::RegionCleanTier::Moebius:     return 4; // CleanTier::Moebius
    }
    return 0;
}

inline cv::Rect clamp_rect_to_image(const QRectF& r, int w, int h) noexcept {
    const int x0 = std::clamp(static_cast<int>(std::floor(r.left())), 0, std::max(0, w - 1));
    const int y0 = std::clamp(static_cast<int>(std::floor(r.top())), 0, std::max(0, h - 1));
    const int x1 = std::clamp(static_cast<int>(std::ceil(r.right())), x0 + 1, w);
    const int y1 = std::clamp(static_cast<int>(std::ceil(r.bottom())), y0 + 1, h);
    return cv::Rect(x0, y0, std::max(1, x1 - x0), std::max(1, y1 - y0));
}

inline cv::Rect clip_rect2f_to_bounds(const cv::Rect2f& r, int w, int h) noexcept {
    const int x1 = std::clamp(static_cast<int>(std::floor(r.x)), 0, w);
    const int y1 = std::clamp(static_cast<int>(std::floor(r.y)), 0, h);
    const int x2 = std::clamp(static_cast<int>(std::ceil(r.x + r.width)), 0, w);
    const int y2 = std::clamp(static_cast<int>(std::ceil(r.y + r.height)), 0, h);
    return cv::Rect(x1, y1, std::max(0, x2 - x1), std::max(0, y2 - y1));
}

inline bool is_free_btype_slot(int btype_id, bool rfdetr_borderless, bool rfdetr_sfx) noexcept {
    if (btype_id == 4 || btype_id == 8 || btype_id == 16) return true; // side_dia, SFX, free_text
    if (btype_id < 0 && (rfdetr_borderless || rfdetr_sfx)) return true;
    return false;
}

inline double box_rank_score(const RfDetrBox& box) noexcept {
    const double area = std::max(1.0, static_cast<double>(box.tight_box.width) * static_cast<double>(box.tight_box.height));
    return static_cast<double>(box.confidence) * std::pow(area, 0.25);
}

inline int count_hisam_active_pixels(const cv::Mat& raw_prob, const cv::Rect& rect, float* out_max_prob = nullptr) noexcept {
    int active = 0;
    float max_p = 0.0f;
    if (rect.width <= 0 || rect.height <= 0) {
        if (out_max_prob) *out_max_prob = 0.0f;
        return 0;
    }
    for (int y = rect.y; y < rect.y + rect.height; ++y) {
        const float* row = raw_prob.ptr<float>(y);
        for (int x = rect.x; x < rect.x + rect.width; ++x) {
            const float p = row[x];
            if (p > max_p) max_p = p;
            if (p > 0.35f) ++active;
        }
    }
    if (out_max_prob) *out_max_prob = max_p;
    return active;
}

// Universal Hi-SAM False-Positive Pruning & Mask-Overlap Box Merging:
// 1. Drops EVERY text box (bubbles AND borderless) with no real Hi-SAM stroke support:
//    active_px < 16 || (active_px < 36 && max_prob < 0.45f) at raw_prob > 0.35f.
// 2. Iteratively merges any two remaining text boxes sharing >= 55% of the smaller box's
//    active Hi-SAM foreground pixels (raw_prob > 0.35f) into ONE single box.
void filter_and_merge_boxes_with_hisam(
    std::vector<RfDetrBox>& text_boxes,
    const cv::Mat& raw_prob)
{
    if (text_boxes.empty() || raw_prob.empty() || raw_prob.type() != CV_32FC1) return;

    const int W = raw_prob.cols;
    const int H = raw_prob.rows;

    // Step 1: Universal false-positive pruning across ALL RF-DETR text boxes.
    std::vector<RfDetrBox> kept;
    kept.reserve(text_boxes.size());
    int dropped = 0;

    for (const RfDetrBox& box : text_boxes) {
        if (box.is_watermark) continue;
        const cv::Rect rect = clip_rect2f_to_bounds(box.tight_box, W, H);
        float max_p = 0.0f;
        const int active_px = count_hisam_active_pixels(raw_prob, rect, &max_p);
        if (active_px < 16 || (active_px < 36 && max_p < 0.45f)) {
            ++dropped;
            continue;
        }
        kept.push_back(box);
    }

    // Step 2: Iterative pairwise Hi-SAM foreground mask-overlap merging (>= 55% of smaller box's active px).
    int merged_count = 0;
    if (kept.size() > 1) {
        bool merged_any = true;
        while (merged_any) {
            merged_any = false;
            std::sort(kept.begin(), kept.end(), [](const RfDetrBox& a, const RfDetrBox& b) {
                const double ra = box_rank_score(a);
                const double rb = box_rank_score(b);
                if (ra != rb) return ra > rb;
                return a.confidence > b.confidence;
            });

            std::vector<cv::Rect> rects(kept.size());
            std::vector<int> actives(kept.size(), 0);
            for (size_t i = 0; i < kept.size(); ++i) {
                rects[i] = clip_rect2f_to_bounds(kept[i].tight_box, W, H);
                actives[i] = count_hisam_active_pixels(raw_prob, rects[i]);
            }

            for (size_t i = 0; i < kept.size() && !merged_any; ++i) {
                for (size_t j = i + 1; j < kept.size(); ++j) {
                    const cv::Rect inter = rects[i] & rects[j];
                    if (inter.width <= 0 || inter.height <= 0) continue;

                    const int shared = count_hisam_active_pixels(raw_prob, inter);
                    const int min_active = std::max(1, std::min(actives[i], actives[j]));
                    if (static_cast<double>(shared) / static_cast<double>(min_active) >= 0.55) {
                        RfDetrBox& dst = kept[i];
                        const RfDetrBox& src = kept[j];
                        const float x1 = std::min(dst.tight_box.x, src.tight_box.x);
                        const float y1 = std::min(dst.tight_box.y, src.tight_box.y);
                        const float x2 = std::max(dst.tight_box.x + dst.tight_box.width,
                                                  src.tight_box.x + src.tight_box.width);
                        const float y2 = std::max(dst.tight_box.y + dst.tight_box.height,
                                                  src.tight_box.y + src.tight_box.height);
                        dst.tight_box = cv::Rect2f(x1, y1, std::max(0.0f, x2 - x1), std::max(0.0f, y2 - y1));
                        dst.confidence = std::max(dst.confidence, src.confidence);
                        // Preserve higher-ranked box's class_id / borderless / sfx flags & recompute expanded_roi.
                        const float scale = (dst.is_borderless || dst.is_sfx) ? 1.50f : 1.15f;
                        const float min_pad = (dst.is_borderless || dst.is_sfx) ? 20.0f : 8.0f;
                        dst.expanded_roi = RfDetrRunner::expand_roi(dst.tight_box, scale, min_pad, W, H);

                        kept.erase(kept.begin() + static_cast<std::ptrdiff_t>(j));
                        ++merged_count;
                        merged_any = true;
                        break;
                    }
                }
            }
        }

        // Restore deterministic top-to-bottom reading order.
        std::sort(kept.begin(), kept.end(), [](const RfDetrBox& a, const RfDetrBox& b) {
            const float acy = a.tight_box.y + 0.5f * a.tight_box.height;
            const float bcy = b.tight_box.y + 0.5f * b.tight_box.height;
            if (std::fabs(acy - bcy) > 1e-3f) return acy < bcy;
            return a.tight_box.x < b.tight_box.x;
        });
    }

    if (dropped > 0 || merged_count > 0) {
        LOG_INFO(QString("Hi-SAM verification pruned %1 false positive(s) and merged %2 overlapping text box(es).")
                     .arg(dropped)
                     .arg(merged_count));
    }
    text_boxes = std::move(kept);
}

// Rebuilds the ROI-gated pre-dilation binary stroke mask strictly over surviving boxes.
cv::Mat rebuild_gated_hisam_mask(const cv::Mat& avg_logit, const std::vector<RfDetrBox>& text_boxes) {
    if (avg_logit.empty() || avg_logit.type() != CV_32FC1) return cv::Mat();
    const int W = avg_logit.cols;
    const int H = avg_logit.rows;
    cv::Mat mask = cv::Mat::zeros(H, W, CV_8UC1);
    for (const RfDetrBox& box : text_boxes) {
        if (box.is_watermark) continue;
        const cv::Rect2f src = (box.expanded_roi.width > 0.0f && box.expanded_roi.height > 0.0f)
                                   ? box.expanded_roi
                                   : box.tight_box;
        const cv::Rect roi = clip_rect2f_to_bounds(src, W, H);
        if (roi.width <= 0 || roi.height <= 0) continue;
        const float thresh = (box.is_borderless || box.is_sfx) ? -1.0f : 0.0f;
        for (int y = roi.y; y < roi.y + roi.height; ++y) {
            const float* logit_row = avg_logit.ptr<float>(y);
            uint8_t* mask_row = mask.ptr<uint8_t>(y);
            for (int x = roi.x; x < roi.x + roi.width; ++x) {
                if (logit_row[x] > thresh) mask_row[x] = 255;
            }
        }
    }
    return mask;
}

cv::Mat normalize_binary_mask_or_zeros(const cv::Mat& mask, const cv::Size& expected) {
    if (mask.empty() || mask.size() != expected) {
        return cv::Mat::zeros(expected, CV_8UC1);
    }
    cv::Mat gray;
    if (mask.type() == CV_8UC1) {
        gray = mask;
    }
    else if (mask.channels() == 3) {
        cv::cvtColor(mask, gray, cv::COLOR_RGB2GRAY);
    }
    else if (mask.channels() == 4) {
        cv::cvtColor(mask, gray, cv::COLOR_RGBA2GRAY);
    }
    else {
        return cv::Mat::zeros(expected, CV_8UC1);
    }
    cv::Mat bin;
    cv::threshold(gray, bin, 127.0, 255.0, cv::THRESH_BINARY);
    return bin;
}

} // namespace

TrtRtxBackend::TrtRtxBackend(const QString& app_dir)
    : m_app_dir(app_dir)
{
    m_moebius.set_staged_vram_mode(true);
    apply_hardware_settings();
    const BackendStatus st = status();
    LOG_INFO(QString("TrtRtxBackend initialized: connected=%1 | %2")
                 .arg(st.connected ? "true" : "false", st.summary));
}

TrtRtxBackend::~TrtRtxBackend() {
    free_vram();
}

void TrtRtxBackend::apply_hardware_settings() {
    std::lock_guard<std::mutex> lock(m_state_mutex);
    apply_hardware_settings_locked(/*force_init=*/false);
}

void TrtRtxBackend::set_runtime_override(int gpu_vendor, int intel_device) {
    std::lock_guard<std::mutex> lock(m_state_mutex);
    m_has_override = true;
    m_override_vendor = gpu_vendor;
    m_override_intel_device = intel_device;
    apply_hardware_settings_locked(/*force_init=*/false);
}

void TrtRtxBackend::clear_runtime_override() {
    std::lock_guard<std::mutex> lock(m_state_mutex);
    if (!m_has_override) {
        return;
    }
    m_has_override = false;
    m_override_vendor = 0;
    m_override_intel_device = 0;
    apply_hardware_settings_locked(/*force_init=*/false);
}

void TrtRtxBackend::apply_hardware_settings_locked(bool force_init) {
    int vendor = 0;
    int intel_dev = 0;
    if (m_has_override) {
        vendor = m_override_vendor;
        intel_dev = m_override_intel_device;
    }
    else {
        const AppSettings cfg = config_mgr::instance().get_settings();
        vendor = cfg.gpu_vendor;
        intel_dev = cfg.intel_device;
    }

    auto set_all_runner_backends = [this](InferenceBackendKind kind) {
        m_rfdetr.set_backend(kind);
        m_hisam.set_backend(kind);
        m_patchwiper.set_backend(kind);
        m_ocr.set_backend(kind);
        m_lama.set_backend(kind);
        m_moebius.set_backend(kind);
    };

    if (vendor == 1) {
        // AMD GPU backend (Coming Soon): unload all engines and report disconnected status.
        unload_all_engines_locked();
        m_amd_selected = true;
        LOG_INFO(QStringLiteral("Backend hardware selection: AMD GPU (coming soon); engines unloaded."));
        return;
    }

    if (vendor == 2) {
        const OvDevicePref new_pref = static_cast<OvDevicePref>(std::clamp(intel_dev, 0, 2));
        const bool kind_changed = (m_active_kind != InferenceBackendKind::OpenVino) || m_amd_selected;
        const bool pref_changed = (m_ov_pref != new_pref);
        if (kind_changed || pref_changed) {
            unload_all_engines_locked();
        }
        m_amd_selected = false;
        m_active_kind = InferenceBackendKind::OpenVino;
        m_ov_pref = new_pref;
        set_all_runner_backends(m_active_kind);

        auto& ov = OpenVinoRuntime::instance();
        if (!ov.is_runtime_ready() || force_init) {
            ov.init(m_app_dir);
        }
        ov.set_device_pref(m_ov_pref);
        return;
    }

    // Default (vendor == 0): NVIDIA TensorRT-RTX 1.8.2
    const bool kind_changed = (m_active_kind != InferenceBackendKind::TensorRtRtx) || m_amd_selected;
    if (kind_changed) {
        unload_all_engines_locked();
    }
    m_amd_selected = false;
    m_active_kind = InferenceBackendKind::TensorRtRtx;
    set_all_runner_backends(m_active_kind);

    auto& trt = TrtRtxRuntime::instance();
    if (!trt.is_runtime_ready() || force_init) {
        trt.init(m_app_dir);
    }
}

bool TrtRtxBackend::is_active_runtime_ready() const noexcept {
    InferenceBackendKind kind = InferenceBackendKind::TensorRtRtx;
    bool amd = false;
    {
        std::lock_guard<std::mutex> lock(m_state_mutex);
        kind = m_active_kind;
        amd = m_amd_selected;
    }
    if (amd) {
        return false;
    }
    if (kind == InferenceBackendKind::OpenVino) {
        return OpenVinoRuntime::instance().is_runtime_ready();
    }
    return TrtRtxRuntime::instance().is_runtime_ready();
}

bool TrtRtxBackend::has_model_key(const QString& key) const {
    InferenceBackendKind kind = InferenceBackendKind::TensorRtRtx;
    bool amd = false;
    {
        std::lock_guard<std::mutex> lock(m_state_mutex);
        kind = m_active_kind;
        amd = m_amd_selected;
    }
    if (amd) {
        return false;
    }

    if (kind == InferenceBackendKind::OpenVino) {
        const auto& ov = OpenVinoRuntime::instance();
        if (key == QStringLiteral("rfdetr"))              return ov.has_model_pair(QStringLiteral("rfdetr_bubble_14cls_fp16.xml"));
        if (key == QStringLiteral("hisam"))               return ov.has_model_pair(QStringLiteral("hisam_fp16.xml"));
        if (key == QStringLiteral("lama"))                return ov.has_model_pair(QStringLiteral("lama_fp16.xml"));
        if (key == QStringLiteral("moebius_vae_encoder")) return ov.has_model_pair(QStringLiteral("vae_encoder.xml"));
        if (key == QStringLiteral("moebius_unet"))        return ov.has_model_pair(QStringLiteral("moebius_unet.xml"));
        if (key == QStringLiteral("moebius_vae_decoder")) return ov.has_model_pair(QStringLiteral("vae_decoder.xml"));
        if (key == QStringLiteral("patchwiper_wln"))      return ov.has_model_pair(QStringLiteral("patchwiper_wln.xml"));
        if (key == QStringLiteral("patchwiper_rgn"))      return ov.has_model_pair(QStringLiteral("patchwiper_rgn.xml"));
        if (key == QStringLiteral("ocr_encoder"))         return ov.has_model_pair(QStringLiteral("ocr_encoder.xml"));
        if (key == QStringLiteral("ocr_decoder"))         return ov.has_model_pair(QStringLiteral("ocr_decoder.xml"));
        if (key == QStringLiteral("ocr_vocab"))           return ov.has_file(QStringLiteral("ocr_vocab_16384.json"));
        return false;
    }

    const auto& rt = TrtRtxRuntime::instance();
    if (key == QStringLiteral("rfdetr"))              return rt.has_model_file(QStringLiteral("rfdetr_bubble_14cls_fp16.trt"));
    if (key == QStringLiteral("hisam"))               return rt.has_model_file(QStringLiteral("hisam_fp16.trt"));
    if (key == QStringLiteral("lama"))                return rt.has_model_file(QStringLiteral("lama_fp16.trt"));
    if (key == QStringLiteral("moebius_vae_encoder")) return rt.has_model_file(QStringLiteral("vae_encoder.trt"));
    if (key == QStringLiteral("moebius_unet"))        return rt.has_model_file(QStringLiteral("moebius_unet.trt"));
    if (key == QStringLiteral("moebius_vae_decoder")) return rt.has_model_file(QStringLiteral("vae_decoder.trt"));
    if (key == QStringLiteral("patchwiper_wln"))      return rt.has_model_file(QStringLiteral("patchwiper_wln.trt"));
    if (key == QStringLiteral("patchwiper_rgn"))      return rt.has_model_file(QStringLiteral("patchwiper_rgn.trt"));
    if (key == QStringLiteral("ocr_encoder"))         return rt.has_model_file(QStringLiteral("ocr_encoder.trt"));
    if (key == QStringLiteral("ocr_decoder"))         return rt.has_model_file(QStringLiteral("ocr_decoder.trt"));
    if (key == QStringLiteral("ocr_vocab"))           return rt.has_model_file(QStringLiteral("ocr_vocab_16384.json"));
    return false;
}

bool TrtRtxBackend::has_ocr_models() const {
    return has_model_key(QStringLiteral("ocr_encoder"))
        && has_model_key(QStringLiteral("ocr_decoder"))
        && has_model_key(QStringLiteral("ocr_vocab"));
}

bool TrtRtxBackend::has_moebius_models() const {
    return has_model_key(QStringLiteral("moebius_vae_encoder"))
        && has_model_key(QStringLiteral("moebius_unet"))
        && has_model_key(QStringLiteral("moebius_vae_decoder"));
}

bool TrtRtxBackend::has_patchwiper_models() const {
    return has_model_key(QStringLiteral("patchwiper_wln"))
        && has_model_key(QStringLiteral("patchwiper_rgn"));
}

void TrtRtxBackend::unload_heavy_engines_locked() noexcept {
    m_rfdetr.unload();
    m_hisam.unload();
    m_patchwiper.unload();
    m_ocr.unload();
    m_moebius.unload();
}

void TrtRtxBackend::prepare_for_heavy_stage_locked() noexcept {
    unload_heavy_engines_locked();

    // OpenVINO low-RAM lifecycle (docs/openvino.md §3.6): unload ALL engines including LaMa
    // before loading a heavy stage so peak RAM / shared iGPU memory stays ~1.5-2.0 GB.
    if (m_active_kind == InferenceBackendKind::OpenVino) {
        m_lama.unload();
        return;
    }

    if (m_lama.is_loaded()) {
        size_t free_b = 0;
        size_t total_b = 0;
        const bool ok = TrtRtxRuntime::query_vram(free_b, total_b);
        // On 4 GB cards (< 5.5 GiB total) or whenever free VRAM is tight (< 2.0 GiB),
        // unload LaMa before loading a heavy stage so peak VRAM stays strictly < 4 GB.
        // On 6/8+ GB cards with >= 2.0 GiB free, LaMa (~238 MiB) + any heavy stage is < 1.4 GiB!
        if (!ok || total_b < kKeepLamaHeavyTotalBytes || free_b < kKeepLamaHeavyFreeBytes) {
            m_lama.unload();
        }
    }
}

void TrtRtxBackend::enforce_idle_vram_budget_locked() noexcept {
    unload_heavy_engines_locked();

    // OpenVINO skips CUDA query_vram / DXGI checks entirely.
    if (m_active_kind == InferenceBackendKind::OpenVino) {
        return;
    }

    if (m_lama.is_loaded()) {
        size_t free_b = 0;
        size_t total_b = 0;
        const bool vram_ok = TrtRtxRuntime::query_vram(free_b, total_b);
        size_t proc_used_b = 0;
        const bool dxgi_ok = TrtRtxRuntime::query_process_vram_bytes(proc_used_b);

        const bool gpu_too_small = (vram_ok && total_b > 0 && total_b < kKeepLamaMinTotalBytes);
        const bool idle_over_budget = (dxgi_ok && proc_used_b > kIdleVramLimitBytes);
        if (gpu_too_small || idle_over_budget) {
            LOG_INFO(QString("Idle VRAM (%1 MiB) over 1.0 GiB budget or tight card; unloading LaMa.")
                         .arg(static_cast<double>(proc_used_b) / (1024.0 * 1024.0), 0, 'f', 1));
            m_lama.unload();
        }
    }
}

void TrtRtxBackend::unload_all_engines_locked() noexcept {
    m_rfdetr.unload();
    m_hisam.unload();
    m_patchwiper.unload();
    m_ocr.unload();
    m_lama.unload();
    m_moebius.unload();
    if (m_active_kind == InferenceBackendKind::TensorRtRtx && TrtRtxRuntime::instance().is_runtime_ready()) {
        TrtRtxRuntime::trim_vram_pool();
    }
}

bool TrtRtxBackend::is_connected() const {
    if (!is_active_runtime_ready()) {
        return false;
    }
    // Connected as soon as the active runtime is ready AND at least the Cleaning pack (LaMa) exists.
    return has_model_key(QStringLiteral("lama"));
}

BackendStatus TrtRtxBackend::status() const {
    InferenceBackendKind kind = InferenceBackendKind::TensorRtRtx;
    bool amd = false;
    {
        std::lock_guard<std::mutex> lock(m_state_mutex);
        kind = m_active_kind;
        amd = m_amd_selected;
    }

    BackendStatus st;

    if (amd) {
        st.runtime_name = QStringLiteral("AMD GPU (Coming Soon)");
        st.connected = false;
        st.is_openvino = false;
        st.active_model_folder.clear();
        st.active_device_name = QStringLiteral("AMD GPU");
        st.models_dir.clear();
        st.summary = QStringLiteral("AMD GPU backend coming soon. Select Intel / CPU (OpenVINO) for AVX2 CPU inference.");
        st.models = {
            { "rfdetr",              "Detector",                    "Locates speech bubbles, free text, SFX, and watermarks",       false, false, 2, QString() },
            { "hisam",               "Mask Generator",              "Segments pixel-accurate text strokes inside detected regions", false, false, 2, QString() },
            { "lama",                "Fast Cleaner",                "Fast inpainting for gradients, screentones, and moderate art", false, false, 1, QString() },
            { "moebius_vae_encoder", "Heavy Cleaner — Encoder",     "Encodes complex artwork crops into diffusion latent space",    false, false, 1, QString() },
            { "moebius_unet",        "Heavy Cleaner — Denoiser",    "Diffusion denoiser for complex multi-color artwork redrawing", false, false, 1, QString() },
            { "moebius_vae_decoder", "Heavy Cleaner — Decoder",     "Decodes denoised latents back to full-resolution pixels",      false, false, 1, QString() },
            { "patchwiper_wln",      "Watermark Detector",          "Localizes pixel-exact watermark masks inside candidate crops", false, false, 2, QString() },
            { "patchwiper_rgn",      "Watermark Remover",           "2-pass sparse residual watermark cleaner",                     false, false, 2, QString() },
            { "ocr_encoder",         "Typesetter — Vision Encoder", "Encodes bubble RGB + stroke probability map for unified OCR",  false, false, 3, QString() },
            { "ocr_decoder",         "Typesetter — Text Decoder",   "Decodes multilingual text, bubble class, and typography",      false, false, 3, QString() }
        };
        return st;
    }

    if (kind == InferenceBackendKind::OpenVino) {
        const auto& ov = OpenVinoRuntime::instance();
        const OvDeviceChoice dev = ov.active_device();
        const QString ver_short = ov.version_short();

        st.runtime_name = ver_short.isEmpty()
                              ? QStringLiteral("OpenVINO 2026.5.1")
                              : (QStringLiteral("OpenVINO ") + ver_short);
        st.is_openvino = true;
        st.active_model_folder = QStringLiteral("openvino");
        st.active_device_name = dev.full_name.isEmpty() ? dev.device_id : dev.full_name;
        st.models_dir = ov.model_pack_dir();

        const bool has_rfdetr      = ov.has_model_pair(QStringLiteral("rfdetr_bubble_14cls_fp16.xml"));
        const bool has_hisam       = ov.has_model_pair(QStringLiteral("hisam_fp16.xml"));
        const bool has_lama        = ov.has_model_pair(QStringLiteral("lama_fp16.xml"));
        const bool has_vae_enc     = ov.has_model_pair(QStringLiteral("vae_encoder.xml"));
        const bool has_unet        = ov.has_model_pair(QStringLiteral("moebius_unet.xml"));
        const bool has_vae_dec     = ov.has_model_pair(QStringLiteral("vae_decoder.xml"));
        const bool has_pw_wln      = ov.has_model_pair(QStringLiteral("patchwiper_wln.xml"));
        const bool has_pw_rgn      = ov.has_model_pair(QStringLiteral("patchwiper_rgn.xml"));
        const bool has_ocr_enc     = ov.has_model_pair(QStringLiteral("ocr_encoder.xml"));
        const bool has_ocr_dec     = ov.has_model_pair(QStringLiteral("ocr_decoder.xml"))
                                  && ov.has_file(QStringLiteral("ocr_vocab_16384.json"));

        st.models = {
            { "rfdetr",              "Detector",                    "Locates speech bubbles, free text, SFX, and watermarks",       has_rfdetr,  m_rfdetr.is_loaded(),              2, "rfdetr_bubble_14cls_fp16.xml" },
            { "hisam",               "Mask Generator",              "Segments pixel-accurate text strokes inside detected regions", has_hisam,   m_hisam.is_loaded(),               2, "hisam_fp16.xml" },
            { "lama",                "Fast Cleaner",                "Fast inpainting for gradients, screentones, and moderate art", has_lama,    m_lama.is_loaded(),                1, "lama_fp16.xml" },
            { "moebius_vae_encoder", "Heavy Cleaner — Encoder",     "Encodes complex artwork crops into diffusion latent space",    has_vae_enc, m_moebius.is_vae_encoder_loaded(), 1, "vae_encoder.xml" },
            { "moebius_unet",        "Heavy Cleaner — Denoiser",    "Diffusion denoiser for complex multi-color artwork redrawing", has_unet,    m_moebius.is_unet_loaded(),        1, "moebius_unet.xml" },
            { "moebius_vae_decoder", "Heavy Cleaner — Decoder",     "Decodes denoised latents back to full-resolution pixels",      has_vae_dec, m_moebius.is_vae_decoder_loaded(), 1, "vae_decoder.xml" },
            { "patchwiper_wln",      "Watermark Detector",          "Localizes pixel-exact watermark masks inside candidate crops", has_pw_wln,  m_patchwiper.is_wln_loaded(),      2, "patchwiper_wln.xml" },
            { "patchwiper_rgn",      "Watermark Remover",           "2-pass sparse residual watermark cleaner",                     has_pw_rgn,  m_patchwiper.is_rgn_loaded(),      2, "patchwiper_rgn.xml" },
            { "ocr_encoder",         "Typesetter — Vision Encoder", "Encodes bubble RGB + stroke probability map for unified OCR",  has_ocr_enc, m_ocr.is_loaded(),                 3, "ocr_encoder.xml" },
            { "ocr_decoder",         "Typesetter — Text Decoder",   "Decodes multilingual text, bubble class, and typography",      has_ocr_dec, m_ocr.is_loaded(),                 3, "ocr_decoder.xml" }
        };

        st.connected = ov.is_runtime_ready() && has_lama;

        if (!ov.is_runtime_ready()) {
            st.summary = ov.last_error().isEmpty()
                ? QStringLiteral("OpenVINO runtime not loaded.")
                : ov.last_error();
        }
        else if (!st.connected) {
            st.summary = QStringLiteral("Missing OpenVINO model pack for %1 (%2).")
                             .arg(st.active_device_name, dev.device_id);
        }
        else {
            int found = 0;
            for (const auto& m : st.models) if (m.available) ++found;
            st.summary = QStringLiteral("%1 ready on %2 (%3) — %4/%5 models found.")
                             .arg(st.runtime_name, st.active_device_name, dev.device_id)
                             .arg(found).arg(st.models.size());
        }
        return st;
    }

    const auto& rt = TrtRtxRuntime::instance();
    const GpuSmInfo gpu = rt.gpu_info();

    const int ver = rt.runtime_version();
    if (ver > 0) {
        st.runtime_name = QString("TensorRT-RTX %1.%2.%3")
                              .arg(ver / 10000)
                              .arg((ver / 100) % 100)
                              .arg(ver % 100);
    }
    else {
        st.runtime_name = "TensorRT-RTX";
    }
    st.is_openvino = false;
    st.active_model_folder = gpu.folder_name;
    st.active_device_name = gpu.gpu_name;
    st.models_dir = rt.model_pack_dir();

    const bool has_rfdetr      = rt.has_model_file("rfdetr_bubble_14cls_fp16.trt");
    const bool has_hisam       = rt.has_model_file("hisam_fp16.trt");
    const bool has_lama        = rt.has_model_file("lama_fp16.trt");
    const bool has_vae_enc     = rt.has_model_file("vae_encoder.trt");
    const bool has_unet        = rt.has_model_file("moebius_unet.trt");
    const bool has_vae_dec     = rt.has_model_file("vae_decoder.trt");
    const bool has_pw_wln      = rt.has_model_file("patchwiper_wln.trt");
    const bool has_pw_rgn      = rt.has_model_file("patchwiper_rgn.trt");
    const bool has_ocr_enc     = rt.has_model_file("ocr_encoder.trt");
    const bool has_ocr_dec     = rt.has_model_file("ocr_decoder.trt")
                              && rt.has_model_file("ocr_vocab_16384.json");

    st.models = {
        { "rfdetr",              "Detector",                    "Locates speech bubbles, free text, SFX, and watermarks",       has_rfdetr,  m_rfdetr.is_loaded(),              2, "rfdetr_bubble_14cls_fp16.trt" },
        { "hisam",               "Mask Generator",              "Segments pixel-accurate text strokes inside detected regions", has_hisam,   m_hisam.is_loaded(),               2, "hisam_fp16.trt" },
        { "lama",                "Fast Cleaner",                "Fast inpainting for gradients, screentones, and moderate art", has_lama,    m_lama.is_loaded(),                1, "lama_fp16.trt" },
        { "moebius_vae_encoder", "Heavy Cleaner — Encoder",     "Encodes complex artwork crops into diffusion latent space",    has_vae_enc, m_moebius.is_vae_encoder_loaded(), 1, "vae_encoder.trt" },
        { "moebius_unet",        "Heavy Cleaner — Denoiser",    "Diffusion denoiser for complex multi-color artwork redrawing", has_unet,    m_moebius.is_unet_loaded(),        1, "moebius_unet.trt" },
        { "moebius_vae_decoder", "Heavy Cleaner — Decoder",     "Decodes denoised latents back to full-resolution pixels",      has_vae_dec, m_moebius.is_vae_decoder_loaded(), 1, "vae_decoder.trt" },
        { "patchwiper_wln",      "Watermark Detector",          "Localizes pixel-exact watermark masks inside candidate crops", has_pw_wln,  m_patchwiper.is_wln_loaded(),      2, "patchwiper_wln.trt" },
        { "patchwiper_rgn",      "Watermark Remover",           "2-pass sparse residual watermark cleaner",                     has_pw_rgn,  m_patchwiper.is_rgn_loaded(),      2, "patchwiper_rgn.trt" },
        { "ocr_encoder",         "Typesetter — Vision Encoder", "Encodes bubble RGB + stroke probability map for unified OCR",  has_ocr_enc, m_ocr.is_loaded(),                 3, "ocr_encoder.trt" },
        { "ocr_decoder",         "Typesetter — Text Decoder",   "Decodes multilingual text, bubble class, and typography",      has_ocr_dec, m_ocr.is_loaded(),                 3, "ocr_decoder.trt" }
    };

    st.connected = rt.is_runtime_ready() && has_lama;

    if (!rt.is_runtime_ready()) {
        st.summary = rt.last_error().isEmpty()
            ? QString("TensorRT-RTX runtime not loaded.")
            : rt.last_error();
    }
    else if (!st.connected) {
        st.summary = QString("Missing model pack for %1 (%2).")
                         .arg(gpu.folder_name.isEmpty() ? QString("GPU") : gpu.folder_name,
                              gpu.gpu_name);
    }
    else {
        int found = 0;
        for (const auto& m : st.models) if (m.available) ++found;
        st.summary = QString("%1 ready on %2 (%3) — %4/%5 models found.")
                         .arg(st.runtime_name, gpu.gpu_name, gpu.folder_name)
                         .arg(found).arg(st.models.size());
    }
    return st;
}

BackendStatus TrtRtxBackend::refresh_models() {
    InferenceBackendKind kind = InferenceBackendKind::TensorRtRtx;
    OvDevicePref ov_pref = OvDevicePref::AutoGpu;
    bool amd = false;
    {
        std::lock_guard<std::mutex> lock(m_state_mutex);
        kind = m_active_kind;
        ov_pref = m_ov_pref;
        amd = m_amd_selected;
    }

    if (amd) {
        return status();
    }

    if (kind == InferenceBackendKind::OpenVino) {
        auto& ov = OpenVinoRuntime::instance();
        if (!ov.is_runtime_ready()) {
            ov.init(m_app_dir);
            ov.set_device_pref(ov_pref);
        }
        else {
            ov.rescan_models();
        }
        return status();
    }

    auto& rt = TrtRtxRuntime::instance();
    if (!rt.is_runtime_ready()) {
        rt.init(m_app_dir);
    }
    else {
        rt.rescan_models();
    }
    return status();
}

QString TrtRtxBackend::status_bar_text() const {
    if (!is_connected()) return "Standby";
    QStringList resident;
    if (m_rfdetr.is_loaded()) resident << "Detector";
    if (m_hisam.is_loaded()) resident << "Mask";
    if (m_ocr.is_loaded()) resident << "OCR";
    if (m_patchwiper.is_loaded()) resident << "Watermark";
    if (m_lama.is_loaded()) resident << "LaMa";
    if (m_moebius.has_resident_engine()) resident << "Moebius";
    if (resident.isEmpty()) return "Ready";
    return "Loaded: " + resident.join(", ");
}

void TrtRtxBackend::cache_page_context(CachedPageContext ctx) {
    std::lock_guard<std::mutex> lock(m_state_mutex);
    for (auto it = m_page_cache.begin(); it != m_page_cache.end(); ++it) {
        if (it->page_key == ctx.page_key) {
            m_page_cache.erase(it);
            break;
        }
    }
    m_page_cache.push_back(std::move(ctx));
    while (m_page_cache.size() > kMaxCachedPages) {
        m_page_cache.pop_front();
    }
}

bool TrtRtxBackend::find_cached_context(
    const QString& page_key,
    const cv::Size& size,
    CachedPageContext& out) const
{
    if (page_key.isEmpty()) return false;
    std::lock_guard<std::mutex> lock(m_state_mutex);
    for (const auto& c : m_page_cache) {
        if (c.page_key == page_key && c.image_size == size) {
            out = c;
            return true;
        }
    }
    return false;
}

void TrtRtxBackend::update_cached_bubbles(
    const QString& page_key,
    const std::vector<DetectedBubbleMeta>& bubbles)
{
    if (page_key.isEmpty()) return;
    std::lock_guard<std::mutex> lock(m_state_mutex);
    for (auto& c : m_page_cache) {
        if (c.page_key == page_key) {
            c.bubbles = bubbles;
            return;
        }
    }
}

void TrtRtxBackend::update_cached_after_ocr_prune(
    const QString& page_key,
    const RfDetrResult& dets,
    const cv::Mat& raw_hisam_mask,
    const std::vector<DetectedBubbleMeta>& bubbles)
{
    if (page_key.isEmpty()) return;
    std::lock_guard<std::mutex> lock(m_state_mutex);
    for (auto& c : m_page_cache) {
        if (c.page_key == page_key) {
            c.dets = dets;
            c.raw_hisam_mask = raw_hisam_mask.clone();
            c.bubbles = bubbles;
            return;
        }
    }
}

void TrtRtxBackend::clear_page_cache() {
    std::lock_guard<std::mutex> lock(m_state_mutex);
    m_page_cache.clear();
}

void TrtRtxBackend::mark_watermarks_cleaned(const QString& page_key) {
    if (page_key.isEmpty()) return;
    std::lock_guard<std::mutex> lock(m_state_mutex);
    for (auto& c : m_page_cache) {
        if (c.page_key == page_key) {
            c.watermarks_cleaned = true;
            return;
        }
    }
}

bool TrtRtxBackend::has_detected_page(const QString& page_key) const {
    if (page_key.isEmpty()) return false;
    std::lock_guard<std::mutex> lock(m_state_mutex);
    for (const auto& c : m_page_cache) {
        if (c.page_key == page_key && c.has_detected) {
            return true;
        }
    }
    return false;
}

DetectedBubbleMeta TrtRtxBackend::build_bubble_meta(
    const RfDetrBox& box,
    const OcrStyleResult* ocr_opt)
{
    DetectedBubbleMeta m;
    m.tight_rect = QRectF(box.tight_box.x, box.tight_box.y, box.tight_box.width, box.tight_box.height);
    m.placement_rect = m.tight_rect;
    m.rfdetr_class_id = box.class_id;
    m.confidence = box.confidence;
    m.is_sfx = box.is_sfx;
    m.is_borderless = box.is_borderless;
    m.is_watermark = box.is_watermark;

    if (ocr_opt && ocr_opt->valid) {
        m.ocr_valid = true;
        m.ocr_text = ocr_opt->text;
        m.ocr_btype_id = ocr_opt->btype_id;
        m.ocr_btype_name = ocr_opt->btype_name;
        m.vault_class_id = ocr_opt->vault_class_id;
        m.is_vertical = ocr_opt->is_vertical;
        m.tilt_deg = ocr_opt->tilt_deg;

        m.fill_gradient = ocr_opt->fill_gradient;
        m.fill_c1 = ocr_opt->fill_c1;
        m.fill_c2 = ocr_opt->fill_c2;
        m.fill_grad_angle = ocr_opt->fill_grad_angle;

        m.stroke_mode = ocr_opt->stroke_mode;
        m.stroke_px = ocr_opt->stroke_px;
        m.stroke_c1 = ocr_opt->stroke_c1;
        m.stroke_c2 = ocr_opt->stroke_c2;
        m.stroke_grad_angle = ocr_opt->stroke_grad_angle;

        m.glow_on = ocr_opt->glow_on;
        m.glow_px = ocr_opt->glow_px;
        m.glow_color = ocr_opt->glow_color;

        m.shadow_on = ocr_opt->shadow_on;
        m.shadow_dx = ocr_opt->shadow_dx;
        m.shadow_dy = ocr_opt->shadow_dy;
        m.shadow_blur = ocr_opt->shadow_blur;
        m.shadow_opacity = ocr_opt->shadow_opacity;
        m.shadow_color = ocr_opt->shadow_color;

        // Unified OCR is authoritative for bubble class: override RF-DETR's initial
        // SFX / borderless flag so misclassified regular bubbles aren't stuck as SFX.
        m.is_sfx = (ocr_opt->btype_id == 8);
        m.is_borderless = (ocr_opt->btype_id == 16 || ocr_opt->btype_id == 4);
    }
    else {
        m.ocr_valid = false;
        m.ocr_btype_id = box.is_sfx ? 8 : (box.is_borderless ? 16 : 0);
        m.ocr_btype_name = box.is_sfx ? "SFX" : (box.is_borderless ? "free_text" : "regular");
        m.vault_class_id = box.is_sfx ? "sfx" : (box.is_borderless ? "free_text" : "speech");
    }
    return m;
}

cv::Mat TrtRtxBackend::decode_rgb_file(const QString& filepath) {
    QFile f(filepath);
    if (!f.open(QIODevice::ReadOnly)) return cv::Mat();
    const QByteArray bytes = f.readAll();
    f.close();
    if (bytes.isEmpty()) return cv::Mat();
    const std::vector<uchar> buf(bytes.begin(), bytes.end());
    cv::Mat raw = cv::imdecode(buf, cv::IMREAD_UNCHANGED);
    if (raw.empty()) return cv::Mat();
    cv::Mat rgb;
    if (raw.channels() == 4) cv::cvtColor(raw, rgb, cv::COLOR_BGRA2RGB);
    else if (raw.channels() == 3) cv::cvtColor(raw, rgb, cv::COLOR_BGR2RGB);
    else cv::cvtColor(raw, rgb, cv::COLOR_GRAY2RGB);
    return rgb;
}

// ==========================================================
// Stage 1: Legacy mask-only detect entry point
// ==========================================================
BackendCallResult TrtRtxBackend::detect_text(
    const cv::Mat& page_rgb,
    cv::Mat& out_mask,
    const BackendProgressFn& progress)
{
    PageAnalysisResult analysis;
    const BackendCallResult res = detect_masks_only(page_rgb, QString(), analysis, progress);
    if (res.ok) {
        out_mask = analysis.dilated_mask;
    }
    return res;
}

// ==========================================================
// Internal helper: RF-DETR -> Hi-SAM -> Universal FP prune & mask-merge -> dilation (NO OCR)
// ==========================================================
BackendCallResult TrtRtxBackend::detect_masks_internal(
    const cv::Mat& page_rgb,
    const QString& page_key,
    PageAnalysisResult& out,
    cv::Mat* out_avg_logit,
    cv::Mat* out_raw_prob,
    RfDetrResult* out_dets,
    const BackendProgressFn& progress,
    bool force_include_rfdetr_sfx,
    bool compute_initial_dilation)
{
    out = PageAnalysisResult{};
    if (out_avg_logit) out_avg_logit->release();
    if (out_raw_prob) out_raw_prob->release();
    if (out_dets) *out_dets = RfDetrResult{};

    if (!is_active_runtime_ready()) {
        return BackendCallResult{ false, false, status().summary };
    }
    if (!has_model_key(QStringLiteral("rfdetr")) || !has_model_key(QStringLiteral("hisam"))) {
        const QStringList missing = missing_models_for_pack(ModelPackTier::DetectAndClean);
        return BackendCallResult{
            false,
            false,
            QString("Detect Masks requires the Detect & Clean model pack. Missing: %1").arg(missing.join(", "))
        };
    }
    if (page_rgb.empty() || page_rgb.type() != CV_8UC3) {
        return BackendCallResult{ false, false, "Expected non-empty 8-bit RGB image." };
    }

    const AppSettings cfg = config_mgr::instance().get_settings();
    const bool use_cache = cfg.trt_rtx_jit_cache;
    // Manual per-stage Detect Masks filters RF-DETR class 8 directly when SFX is Off;
    // Automatic / Chapter pipelines force include_sfx=true and prune via OCR btype_id == 8.
    const bool include_sfx = force_include_rfdetr_sfx ? true : sfx_clean_enabled(cfg);
    const bool include_wm = cfg.remove_watermarks;

    auto report = [&](int pct, const QString& msg) {
        if (progress) progress(pct, msg);
    };

    // Release any heavy engine; keep LaMa warm if GPU has ample VRAM.
    prepare_for_heavy_stage_locked();

    // --- 1. RF-DETR ---
    report(8, "Detecting bubbles & regions...");
    QString err;
    if (!m_rfdetr.load(use_cache, &err)) {
        return BackendCallResult{ false, false, err };
    }
    RfDetrResult dets;
    const bool det_ok = m_rfdetr.detect(page_rgb, include_sfx, include_wm, dets, &err);
    m_rfdetr.unload();

    if (is_cancelled() || task_cancel_requested()) {
        enforce_idle_vram_budget_locked();
        return BackendCallResult{ false, true, "Cancelled." };
    }
    if (!det_ok) {
        enforce_idle_vram_budget_locked();
        return BackendCallResult{ false, false, err };
    }

    out.watermarks_detected = static_cast<int>(dets.watermark_boxes.size());
    for (const auto& wb : dets.watermark_boxes) {
        out.watermark_boxes.emplace_back(wb.tight_box.x, wb.tight_box.y, wb.tight_box.width, wb.tight_box.height);
    }

    if (dets.text_boxes.empty()) {
        out.dilated_mask = cv::Mat::zeros(page_rgb.size(), CV_8UC1);
        out.raw_hisam_mask = cv::Mat::zeros(page_rgb.size(), CV_8UC1);
        if (!page_key.isEmpty()) {
            CachedPageContext ctx;
            ctx.page_key = page_key;
            ctx.image_size = page_rgb.size();
            ctx.dets = dets;
            ctx.raw_prob_u8 = cv::Mat::zeros(page_rgb.size(), CV_8UC1);
            ctx.raw_hisam_mask = out.raw_hisam_mask.clone();
            ctx.has_detected = true;
            ctx.watermarks_cleaned = false;
            cache_page_context(std::move(ctx));
        }
        if (out_dets) *out_dets = std::move(dets);
        enforce_idle_vram_budget_locked();
        report(100, "No text regions detected.");
        return BackendCallResult{ true, false, "No text regions detected." };
    }

    // --- 2. Hi-SAM ---
    prepare_for_heavy_stage_locked();
    report(35, "Generating pixel-level stroke mask...");
    if (!m_hisam.load(use_cache, &err)) {
        enforce_idle_vram_budget_locked();
        return BackendCallResult{ false, false, err };
    }
    HisamPageOutput hisam_out;
    const bool hisam_ok = m_hisam.segment(page_rgb, dets.text_boxes, hisam_out, &err);
    m_hisam.unload();

    if (is_cancelled() || task_cancel_requested()) {
        enforce_idle_vram_budget_locked();
        return BackendCallResult{ false, true, "Cancelled." };
    }
    if (!hisam_ok) {
        enforce_idle_vram_budget_locked();
        return BackendCallResult{ false, false, err };
    }

    // --- 3. Universal Hi-SAM FP pruning & pairwise foreground mask-overlap merging ---
    report(80, "Verifying & merging text detections...");
    filter_and_merge_boxes_with_hisam(dets.text_boxes, hisam_out.raw_prob);
    out.raw_hisam_mask = rebuild_gated_hisam_mask(hisam_out.avg_logit, dets.text_boxes);

    // Compact CV_8UC1 quantization of raw_prob (4x less RAM for 12-page cache).
    cv::Mat prob_u8;
    hisam_out.raw_prob.convertTo(prob_u8, CV_8UC1, 255.0);

    if (dets.text_boxes.empty()) {
        out.dilated_mask = cv::Mat::zeros(page_rgb.size(), CV_8UC1);
        if (!page_key.isEmpty()) {
            CachedPageContext ctx;
            ctx.page_key = page_key;
            ctx.image_size = page_rgb.size();
            ctx.dets = dets;
            ctx.raw_prob_u8 = prob_u8;
            ctx.raw_hisam_mask = out.raw_hisam_mask.clone();
            ctx.has_detected = true;
            ctx.watermarks_cleaned = false;
            cache_page_context(std::move(ctx));
        }
        if (out_dets) *out_dets = std::move(dets);
        enforce_idle_vram_budget_locked();
        report(100, "No text regions detected.");
        return BackendCallResult{ true, false, "No text regions detected." };
    }

    // --- 4. Mask dilation (skipped when detect_and_ocr is about to run OCR + coupled dilation) ---
    if (compute_initial_dilation) {
        report(92, "Refining text stroke dilation...");
        const int base_dil = std::clamp(cfg.mask_dilation_px, 0, 24);
        out.dilated_mask = HisamRunner::dilate_mask_for_bubbles(
            hisam_out.avg_logit,
            dets.text_boxes,
            /*ocr_btype_ids=*/{},
            base_dil,
            /*sfx_extra_px=*/3);
    }
    else {
        out.dilated_mask = cv::Mat::zeros(page_rgb.size(), CV_8UC1);
    }

    out.bubbles.reserve(dets.text_boxes.size());
    for (const RfDetrBox& box : dets.text_boxes) {
        out.bubbles.push_back(build_bubble_meta(box, nullptr));
    }

    // Snap RF-DETR boxes directly to true bubble outlines & measure reference original text size
    // right at Detect Masks time (masking out Hi-SAM text strokes inside the uncleaned page).
    if (compute_initial_dilation && !out.bubbles.empty()) {
        report(96, "Snapping bubble boxes to bubble outlines...");
        std::vector<bubble_geometry::RegionGeoInput> geo_inputs;
        geo_inputs.reserve(out.bubbles.size());
        for (size_t i = 0; i < out.bubbles.size(); ++i) {
            const auto& b = out.bubbles[i];
            bubble_geometry::RegionGeoInput gi;
            gi.id = static_cast<int>(i);
            gi.rfdetr_box = clamp_rect_to_image(b.tight_rect, page_rgb.cols, page_rgb.rows);
            gi.ocr_btype_id = b.ocr_btype_id;
            gi.tilt_deg = b.tilt_deg;
            gi.is_free_class = is_free_btype_slot(b.ocr_btype_id, b.is_borderless, b.is_sfx);
            gi.is_vertical_source = b.is_vertical;
            geo_inputs.push_back(std::move(gi));
        }

        const auto placements = bubble_geometry::compute_page_placements(
            page_rgb, out.raw_hisam_mask, geo_inputs, /*mask_out_hisam_text=*/true);
        for (const auto& p : placements) {
            if (p.id >= 0 && static_cast<size_t>(p.id) < out.bubbles.size()) {
                auto& dst = out.bubbles[static_cast<size_t>(p.id)];
                dst.placement_rect = p.placement_rect;
                dst.split_merged_bubble = p.split_merged_bubble;
                if (p.ref_font_px > 0.0f) {
                    dst.ref_font_px = p.ref_font_px;
                }
            }
        }
    }

    if (!page_key.isEmpty()) {
        CachedPageContext ctx;
        ctx.page_key = page_key;
        ctx.image_size = page_rgb.size();
        ctx.dets = dets;
        ctx.raw_prob_u8 = std::move(prob_u8);
        ctx.raw_hisam_mask = out.raw_hisam_mask.clone();
        ctx.bubbles = out.bubbles;
        ctx.has_detected = true;
        ctx.watermarks_cleaned = false;
        cache_page_context(std::move(ctx));
    }

    if (out_avg_logit) *out_avg_logit = std::move(hisam_out.avg_logit);
    if (out_raw_prob) *out_raw_prob = std::move(hisam_out.raw_prob);
    if (out_dets) *out_dets = std::move(dets);

    enforce_idle_vram_budget_locked();
    report(100, QString("Detected %1 text region(s).").arg(out.bubbles.size()));
    return BackendCallResult{
        true,
        false,
        QString("Detected %1 text region(s), %2 watermark candidate(s).")
            .arg(out.bubbles.size())
            .arg(out.watermarks_detected)
    };
}

// ==========================================================
// Stage 1 (Decoupled): Detect Masks ONLY (RF-DETR -> Hi-SAM -> FP prune -> Dilation, NO OCR)
// ==========================================================
BackendCallResult TrtRtxBackend::detect_masks_only(
    const cv::Mat& page_rgb,
    const QString& page_key,
    PageAnalysisResult& out,
    const BackendProgressFn& progress)
{
    return detect_masks_internal(
        page_rgb, page_key, out, nullptr, nullptr, nullptr, progress,
        /*force_include_rfdetr_sfx=*/false,
        /*compute_initial_dilation=*/true);
}

// ==========================================================
// Stage 1b (Decoupled): Unified OCR on orig_rgb + cached pre-dilation Hi-SAM prob,
// followed by Merged-Bubble-Proof Geometry on cleaned_rgb (or orig_rgb if empty).
// ==========================================================
BackendCallResult TrtRtxBackend::run_ocr_and_geometry(
    const cv::Mat& orig_rgb,
    const cv::Mat& cleaned_rgb,
    const QString& page_key,
    std::vector<DetectedBubbleMeta>& out_bubbles,
    const BackendProgressFn& progress)
{
    out_bubbles.clear();
    if (orig_rgb.empty() || orig_rgb.type() != CV_8UC3) {
        return BackendCallResult{ false, false, "Expected non-empty 8-bit RGB image." };
    }

    CachedPageContext cached;
    if (!find_cached_context(page_key, orig_rgb.size(), cached) || !cached.has_detected) {
        return BackendCallResult{ false, false, "Please run Detect Masks on this page first." };
    }

    if (cached.dets.text_boxes.empty()) {
        if (progress) progress(100, "No text regions detected on this page.");
        return BackendCallResult{ true, false, "No text regions detected on this page." };
    }

    const bool ocr_available = is_active_runtime_ready() && has_ocr_models();
    if (!ocr_available) {
        const QStringList missing = missing_models_for_pack(ModelPackTier::FullScanlation);
        return BackendCallResult{
            false,
            false,
            QString("OCR & Typeset requires the Full Scanlation model pack. Missing: %1").arg(missing.join(", "))
        };
    }

    const AppSettings cfg = config_mgr::instance().get_settings();
    const bool use_cache = cfg.trt_rtx_jit_cache;
    const bool allow_typeset_sfx = sfx_typeset_enabled(cfg);
    auto report = [&](int pct, const QString& msg) {
        if (progress) progress(pct, msg);
    };

    // OcrRunner accepts CV_8UC1 raw_prob_u8 directly (converts only each 512x512 crop!).
    const cv::Mat prob_ref = (!cached.raw_prob_u8.empty() && cached.raw_prob_u8.size() == orig_rgb.size())
                                 ? cached.raw_prob_u8
                                 : cv::Mat();

    prepare_for_heavy_stage_locked();
    report(5, "Loading Unified OCR...");

    QString err;
    if (!m_ocr.load(use_cache, &err)) {
        enforce_idle_vram_budget_locked();
        return BackendCallResult{ false, false, err };
    }

    std::vector<OcrStyleResult> ocr_results;
    const bool ocr_ok = m_ocr.recognize_page(
        orig_rgb,
        prob_ref,
        cached.dets.text_boxes,
        ocr_results,
        [&](int done, int total) {
            const int pct = 10 + (total > 0 ? (done * 78) / total : 0);
            report(pct, QString("Reading bubble %1 / %2...").arg(done).arg(total));
        },
        &err);
    m_ocr.unload();
    enforce_idle_vram_budget_locked();

    if (is_cancelled() || task_cancel_requested()) {
        return BackendCallResult{ false, true, "Cancelled." };
    }
    if (!ocr_ok) {
        return BackendCallResult{ false, false, err.isEmpty() ? QString("Unified OCR failed.") : err };
    }

    out_bubbles.reserve(cached.dets.text_boxes.size());
    int skipped_sfx = 0;
    for (size_t i = 0; i < cached.dets.text_boxes.size(); ++i) {
        const OcrStyleResult* ocr_ptr = (i < ocr_results.size()) ? &ocr_results[i] : nullptr;
        if (!allow_typeset_sfx && is_ocr_confirmed_sfx(cached.dets.text_boxes[i], ocr_ptr)) {
            ++skipped_sfx;
            continue;
        }
        out_bubbles.push_back(build_bubble_meta(cached.dets.text_boxes[i], ocr_ptr));
    }
    if (skipped_sfx > 0) {
        LOG_INFO(QString("Excluded %1 OCR-confirmed SFX region(s) from typesetting (sfx_mode=%2).")
                     .arg(skipped_sfx).arg(cfg.sfx_mode));
    }

    // Run Merged-Bubble-Proof Geometry on cleaned_rgb (falling back to orig_rgb with text masking if uncleaned).
    report(92, "Computing optimal bubble placement geometry...");
    const bool using_cleaned = (!cleaned_rgb.empty() && cleaned_rgb.type() == CV_8UC3 && cleaned_rgb.size() == orig_rgb.size());
    const cv::Mat& geo_rgb = using_cleaned ? cleaned_rgb : orig_rgb;
    const bool has_raw_hisam = !cached.raw_hisam_mask.empty();
    const cv::Mat hisam_ref = has_raw_hisam
                                  ? cached.raw_hisam_mask
                                  : cv::Mat::zeros(orig_rgb.size(), CV_8UC1);

    std::vector<bubble_geometry::RegionGeoInput> geo_inputs;
    geo_inputs.reserve(out_bubbles.size());
    for (size_t i = 0; i < out_bubbles.size(); ++i) {
        const auto& b = out_bubbles[i];
        bubble_geometry::RegionGeoInput gi;
        gi.id = static_cast<int>(i);
        gi.rfdetr_box = clamp_rect_to_image(b.tight_rect, geo_rgb.cols, geo_rgb.rows);
        gi.ocr_btype_id = b.ocr_btype_id;
        gi.tilt_deg = b.tilt_deg;
        gi.is_free_class = is_free_btype_slot(b.ocr_btype_id, b.is_borderless, b.is_sfx);
        gi.is_vertical_source = b.is_vertical;
        geo_inputs.push_back(std::move(gi));
    }

    const auto placements = bubble_geometry::compute_page_placements(
        geo_rgb, hisam_ref, geo_inputs, /*mask_out_hisam_text=*/!using_cleaned);
    for (const auto& p : placements) {
        if (p.id >= 0 && static_cast<size_t>(p.id) < out_bubbles.size()) {
            auto& dst = out_bubbles[static_cast<size_t>(p.id)];
            dst.placement_rect = p.placement_rect;
            dst.split_merged_bubble = p.split_merged_bubble;
            if (has_raw_hisam && p.ref_font_px > 0.0f) {
                dst.ref_font_px = p.ref_font_px;
            }
            else if (dst.ref_font_px <= 0.0f) {
                // Recover cached reference font size if raw_hisam_mask was unavailable
                for (const auto& cb : cached.bubbles) {
                    if (cb.ref_font_px > 0.0f && cb.tight_rect == dst.tight_rect) {
                        dst.ref_font_px = cb.ref_font_px;
                        break;
                    }
                }
            }
        }
    }

    update_cached_bubbles(page_key, out_bubbles);

    report(100, QString("Read %1 text region(s).").arg(out_bubbles.size()));
    return BackendCallResult{
        true,
        false,
        QString("Read %1 text region(s) with styling & placement geometry.").arg(out_bubbles.size())
    };
}

// ==========================================================
// Stage 1 + 2 + 3: RF-DETR (always incl. SFX) -> Hi-SAM -> Unified OCR ->
// Post-OCR SFX Pruning (when SFX=Off) -> Coupled Dilation
// Used by --e2e-test and combined automatic workflows.
// ==========================================================
BackendCallResult TrtRtxBackend::detect_and_ocr(
    const cv::Mat& page_rgb,
    const QString& page_key,
    PageAnalysisResult& out,
    const BackendProgressFn& progress)
{
    auto report = [&](int pct, const QString& msg) {
        if (progress) progress(pct, msg);
    };

    cv::Mat avg_logit;
    cv::Mat raw_prob;
    RfDetrResult dets;

    // Automatic mode ALWAYS passes include_sfx=true to RF-DETR so misclassified text
    // is never dropped prematurely; OCR btype_id == 8 filters SFX afterward if SFX=Off.
    const BackendCallResult det_res = detect_masks_internal(
        page_rgb,
        page_key,
        out,
        &avg_logit,
        &raw_prob,
        &dets,
        [&](int pct, const QString& msg) {
            report(std::clamp((pct * 45) / 100, 0, 45), msg);
        },
        /*force_include_rfdetr_sfx=*/true,
        /*compute_initial_dilation=*/false);
    if (!det_res.ok || det_res.cancelled || dets.text_boxes.empty()) {
        return det_res;
    }

    const AppSettings cfg = config_mgr::instance().get_settings();
    const bool use_cache = cfg.trt_rtx_jit_cache;
    const bool allow_clean_sfx = sfx_clean_enabled(cfg);
    const bool ocr_available = has_ocr_models();

    std::vector<OcrStyleResult> ocr_results;
    std::vector<int> ocr_btypes(dets.text_boxes.size(), -1);

    if (ocr_available) {
        prepare_for_heavy_stage_locked();
        report(48, "Reading text & styling metadata...");
        QString err;
        if (m_ocr.load(use_cache, &err)) {
            const bool ocr_ok = m_ocr.recognize_page(
                page_rgb,
                raw_prob,
                dets.text_boxes,
                ocr_results,
                [&](int done, int total) {
                    const int pct = 48 + (total > 0 ? (done * 42) / total : 0);
                    report(pct, QString("Reading bubble %1 / %2...").arg(done).arg(total));
                },
                &err);
            m_ocr.unload();
            enforce_idle_vram_budget_locked();

            if (is_cancelled() || task_cancel_requested()) {
                return BackendCallResult{ false, true, "Cancelled." };
            }
            if (!ocr_ok) {
                LOG_WARN("Unified OCR warning (continuing with masks): " + err);
            }
            else {
                for (size_t i = 0; i < ocr_results.size() && i < ocr_btypes.size(); ++i) {
                    if (ocr_results[i].valid) {
                        ocr_btypes[i] = ocr_results[i].btype_id;
                    }
                }
            }
        }
        else {
            LOG_WARN("Unified OCR load skipped: " + err);
            enforce_idle_vram_budget_locked();
        }
    }

    // Automatic Post-OCR SFX Pruning when Include SFX is OFF (sfx_mode == 0 / !clean_sfx):
    // Remove every region where OCR predicts btype_id == 8 (falling back to box.is_sfx ONLY
    // when !ocr_valid) BEFORE rebuilding raw_hisam_mask & dilated_mask!
    if (!allow_clean_sfx && !dets.text_boxes.empty()) {
        std::vector<RfDetrBox> kept_boxes;
        std::vector<OcrStyleResult> kept_ocr;
        std::vector<int> kept_btypes;
        kept_boxes.reserve(dets.text_boxes.size());
        kept_ocr.reserve(ocr_results.size());
        kept_btypes.reserve(ocr_btypes.size());

        int pruned_sfx = 0;
        for (size_t i = 0; i < dets.text_boxes.size(); ++i) {
            const OcrStyleResult* ocr_ptr = (i < ocr_results.size()) ? &ocr_results[i] : nullptr;
            if (is_ocr_confirmed_sfx(dets.text_boxes[i], ocr_ptr)) {
                ++pruned_sfx;
                continue;
            }
            kept_boxes.push_back(dets.text_boxes[i]);
            if (i < ocr_results.size()) kept_ocr.push_back(ocr_results[i]);
            if (i < ocr_btypes.size()) kept_btypes.push_back(ocr_btypes[i]);
        }

        if (pruned_sfx > 0) {
            LOG_INFO(QString("Auto SFX=Off pruned %1 OCR-confirmed SFX region(s) prior to mask dilation.")
                         .arg(pruned_sfx));
            dets.text_boxes = std::move(kept_boxes);
            ocr_results = std::move(kept_ocr);
            ocr_btypes = std::move(kept_btypes);
            out.raw_hisam_mask = avg_logit.empty()
                ? cv::Mat::zeros(page_rgb.size(), CV_8UC1)
                : rebuild_gated_hisam_mask(avg_logit, dets.text_boxes);
        }
    }

    // Coupled Hi-SAM Dilation (+4px normal bubbles, +7px SFX / free_text from OCR btype)
    report(93, "Refining text stroke dilation...");
    const int base_dil = std::clamp(cfg.mask_dilation_px, 0, 24);
    if (!avg_logit.empty() && !dets.text_boxes.empty()) {
        out.dilated_mask = HisamRunner::dilate_mask_for_bubbles(
            avg_logit,
            dets.text_boxes,
            ocr_btypes,
            base_dil,
            /*sfx_extra_px=*/3);
    }
    else {
        out.dilated_mask = cv::Mat::zeros(page_rgb.size(), CV_8UC1);
    }

    out.bubbles.clear();
    out.bubbles.reserve(dets.text_boxes.size());
    for (size_t i = 0; i < dets.text_boxes.size(); ++i) {
        const OcrStyleResult* ocr_ptr = (i < ocr_results.size()) ? &ocr_results[i] : nullptr;
        out.bubbles.push_back(build_bubble_meta(dets.text_boxes[i], ocr_ptr));
    }

    if (!out.bubbles.empty()) {
        std::vector<bubble_geometry::RegionGeoInput> geo_inputs;
        geo_inputs.reserve(out.bubbles.size());
        for (size_t i = 0; i < out.bubbles.size(); ++i) {
            const auto& b = out.bubbles[i];
            bubble_geometry::RegionGeoInput gi;
            gi.id = static_cast<int>(i);
            gi.rfdetr_box = clamp_rect_to_image(b.tight_rect, page_rgb.cols, page_rgb.rows);
            gi.ocr_btype_id = b.ocr_btype_id;
            gi.tilt_deg = b.tilt_deg;
            gi.is_free_class = is_free_btype_slot(b.ocr_btype_id, b.is_borderless, b.is_sfx);
            gi.is_vertical_source = b.is_vertical;
            geo_inputs.push_back(std::move(gi));
        }
        const auto placements = bubble_geometry::compute_page_placements(
            page_rgb, out.raw_hisam_mask, geo_inputs, /*mask_out_hisam_text=*/true);
        for (const auto& p : placements) {
            if (p.id >= 0 && static_cast<size_t>(p.id) < out.bubbles.size()) {
                auto& dst = out.bubbles[static_cast<size_t>(p.id)];
                dst.placement_rect = p.placement_rect;
                dst.split_merged_bubble = p.split_merged_bubble;
                if (p.ref_font_px > 0.0f) {
                    dst.ref_font_px = p.ref_font_px;
                }
            }
        }
    }

    if (!page_key.isEmpty()) {
        update_cached_after_ocr_prune(page_key, dets, out.raw_hisam_mask, out.bubbles);
    }

    report(100, QString("Detected %1 text region(s).").arg(out.bubbles.size()));
    return BackendCallResult{
        true,
        false,
        QString("Detected %1 text region(s), %2 watermark candidate(s).")
            .arg(out.bubbles.size())
            .arg(out.watermarks_detected)
    };
}

// ==========================================================
// Stage 2: Legacy inpaint entry point
// ==========================================================
BackendCallResult TrtRtxBackend::inpaint_page(
    cv::Mat& page_rgb,
    const cv::Mat& mask,
    InpaintEngine mode,
    const BackendProgressFn& progress)
{
    std::vector<DetectedBubbleMeta> dummy_bubbles;
    return clean_page_full(page_rgb, mask, QString(), mode, dummy_bubbles, progress, nullptr);
}

// ==========================================================
// Stage 2 (Full): PatchWiper + Parallel CPU Solid / GPU LaMa -> Staged Moebius + Bubble Geometry
// Leaves LaMa warmly resident when idle (<= 1.0 GB) so subsequent clean passes run in ~35 ms.
// ==========================================================
BackendCallResult TrtRtxBackend::clean_page_full(
    cv::Mat& page_rgb,
    const cv::Mat& mask,
    const QString& page_key,
    InpaintEngine mode,
    std::vector<DetectedBubbleMeta>& inout_bubbles,
    const BackendProgressFn& progress,
    cv::Mat* out_applied_mask)
{
    if (!is_connected()) {
        return BackendCallResult{ false, false, status().summary };
    }
    if (page_rgb.empty() || page_rgb.type() != CV_8UC3) {
        return BackendCallResult{ false, false, "Expected non-empty 8-bit RGB image." };
    }

    const cv::Mat bin_mask = normalize_binary_mask_or_zeros(mask, page_rgb.size());
    if (out_applied_mask) {
        *out_applied_mask = bin_mask.clone();
    }

    const AppSettings cfg = config_mgr::instance().get_settings();
    const bool use_cache = cfg.trt_rtx_jit_cache;
    auto report = [&](int pct, const QString& msg) {
        if (progress) progress(pct, msg);
    };

    // Keep LaMa resident if already loaded; clear any heavy stage.
    unload_heavy_engines_locked();

    // Retrieve cached page context (RF-DETR watermarks + raw Hi-SAM mask) if available.
    CachedPageContext cached;
    const bool has_cached = find_cached_context(page_key, page_rgb.size(), cached);

    QString err;

    // --- 1. Watermark Removal via PatchWiper (RF-DETR "others" only, bypasses Hi-SAM) ---
    if (cfg.remove_watermarks && has_cached && !cached.watermarks_cleaned && !cached.dets.watermark_boxes.empty()) {
        if (has_patchwiper_models()) {
            prepare_for_heavy_stage_locked();
            report(8, "Removing watermarks...");
            int cleaned_wm = 0;
            cv::Mat pw_applied_mask;
            const bool pw_ok = m_patchwiper.clean_watermarks(
                page_rgb,
                cached.dets.watermark_boxes,
                use_cache,
                &cleaned_wm,
                &err,
                out_applied_mask ? &pw_applied_mask : nullptr);
            m_patchwiper.unload();
            if (is_cancelled() || task_cancel_requested()) {
                enforce_idle_vram_budget_locked();
                return BackendCallResult{ false, true, "Cancelled." };
            }
            if (!pw_ok) {
                LOG_WARN("PatchWiper warning: " + err);
            }
            else {
                mark_watermarks_cleaned(page_key);
                if (out_applied_mask && !pw_applied_mask.empty() && pw_applied_mask.size() == out_applied_mask->size()) {
                    cv::bitwise_or(*out_applied_mask, pw_applied_mask, *out_applied_mask);
                }
                LOG_INFO(QString("PatchWiper cleaned %1 watermark(s).").arg(cleaned_wm));
            }
        }
    }

    // --- 2. Classify Masked Text Regions into 3 Adaptive Tiers (CpuSolid / LaMa / Moebius) ---
    const bool has_mask = !bin_mask.empty() && bin_mask.size() == page_rgb.size() && cv::countNonZero(bin_mask) > 0;
    if (has_mask) {
        report(16, "Classifying regions across CPU Solid & GPU tiers...");
        std::vector<cv::Rect> hint_boxes;
        std::vector<axis_cleaner_ops::RegionHint> region_hints;
        hint_boxes.reserve(inout_bubbles.size());
        region_hints.reserve(inout_bubbles.size());
        for (const auto& b : inout_bubbles) {
            const cv::Rect br = clamp_rect_to_image(b.tight_rect, page_rgb.cols, page_rgb.rows);
            hint_boxes.push_back(br);
            axis_cleaner_ops::RegionHint rh;
            rh.bbox = br;
            rh.ocr_btype_id = b.ocr_valid ? b.ocr_btype_id : -1;
            rh.is_sfx = b.is_sfx;
            rh.is_borderless = b.is_borderless;
            region_hints.push_back(rh);
        }

        const std::vector<axis_cleaner_ops::CleanRegionPlan> plans =
            axis_cleaner_ops::classify_regions(page_rgb, bin_mask, mode, cfg, hint_boxes, region_hints);

        const bool moebius_available = has_moebius_models();

        std::vector<cv::Rect> lama_bboxes;
        std::vector<MoebiusRegion> moebius_regions;
        int cpu_count = 0;

        for (const auto& plan : plans) {
            axis_cleaner_ops::RegionCleanTier effective_tier = plan.tier;
            if (effective_tier == axis_cleaner_ops::RegionCleanTier::CpuSolid) {
                ++cpu_count;
            }
            else if (effective_tier == axis_cleaner_ops::RegionCleanTier::Moebius && !moebius_available && mode == InpaintEngine::Auto) {
                // Graceful fallback to LaMa if user only downloaded lama_fp16.trt in Auto mode.
                effective_tier = axis_cleaner_ops::RegionCleanTier::Lama;
                lama_bboxes.push_back(plan.bbox);
            }
            else if (effective_tier == axis_cleaner_ops::RegionCleanTier::Moebius) {
                moebius_regions.push_back(MoebiusRegion{ plan.bbox, plan.moebius_steps });
            }
            else {
                effective_tier = axis_cleaner_ops::RegionCleanTier::Lama;
                lama_bboxes.push_back(plan.bbox);
            }

            for (auto& b : inout_bubbles) {
                const cv::Rect br = clamp_rect_to_image(b.tight_rect, page_rgb.cols, page_rgb.rows);
                if ((br & plan.bbox).area() > 0) {
                    b.clean_tier = clean_tier_to_int(effective_tier);
                    b.variance_score = plan.variance_score;
                }
            }
        }

        LOG_INFO(QString("Adaptive 3-Tier Cleaner plan: %1 CPU Solid, %2 LaMa, %3 Moebius")
                     .arg(cpu_count).arg(lama_bboxes.size()).arg(moebius_regions.size()));

        // --- 3. Launch CPU Solid ASYNCHRONOUSLY IN PARALLEL WITH GPU (compact ROI jobs, zero full-page clone!) ---
        std::future<std::vector<axis_cleaner_ops::CpuCleanedPatch>> cpu_future;
        if (cpu_count > 0) {
            auto isolated_jobs = axis_cleaner_ops::prepare_cpu_solid_jobs(page_rgb, bin_mask, plans);
            if (!isolated_jobs.empty()) {
                cpu_future = std::async(
                    std::launch::async,
                    [jobs = std::move(isolated_jobs)]() {
                        return axis_cleaner_ops::run_isolated_cpu_solid_jobs(jobs);
                    });
            }
        }

        // --- 4a. GPU Tier 1: LaMa (reuses resident engine if loaded; kept loaded after finish!) ---
        if (!lama_bboxes.empty()) {
            unload_heavy_engines_locked();
            report(25, QString("Cleaning %1 region(s) with fast GPU cleaner...").arg(lama_bboxes.size()));
            if (m_lama.load(use_cache, &err)) {
                const bool lama_ok = m_lama.clean_regions(
                    page_rgb,
                    bin_mask,
                    lama_bboxes,
                    [&](int done, int total) {
                        const int pct = 25 + (total > 0 ? (done * 30) / total : 0);
                        report(pct, QString("Fast GPU clean %1 / %2...").arg(done).arg(total));
                    },
                    &err);
                if (is_cancelled() || task_cancel_requested()) {
                    if (cpu_future.valid()) cpu_future.wait();
                    enforce_idle_vram_budget_locked();
                    return BackendCallResult{ false, true, "Cancelled." };
                }
                if (!lama_ok) {
                    if (cpu_future.valid()) cpu_future.wait();
                    enforce_idle_vram_budget_locked();
                    return BackendCallResult{ false, false, err };
                }
            }
            else {
                if (cpu_future.valid()) cpu_future.wait();
                enforce_idle_vram_budget_locked();
                return BackendCallResult{ false, false, err };
            }
        }

        // --- 4b. GPU Tier 2: Staged Moebius (loads/unloads each sub-engine one at a time) ---
        if (!moebius_regions.empty()) {
            prepare_for_heavy_stage_locked();
            report(58, QString("Redrawing %1 complex region(s) with heavy GPU cleaner...").arg(moebius_regions.size()));
            m_moebius.set_staged_vram_mode(true);
            if (m_moebius.load(use_cache, &err)) {
                const bool moeb_ok = m_moebius.clean_regions(
                    page_rgb,
                    bin_mask,
                    moebius_regions,
                    cfg.random_seed,
                    [&](int done, int total) {
                        const int pct = 58 + (total > 0 ? (done * 32) / total : 0);
                        report(pct, QString("Heavy GPU redraw %1 / %2...").arg(done).arg(total));
                    },
                    &err);
                m_moebius.unload();
                if (is_cancelled() || task_cancel_requested()) {
                    if (cpu_future.valid()) cpu_future.wait();
                    enforce_idle_vram_budget_locked();
                    return BackendCallResult{ false, true, "Cancelled." };
                }
                if (!moeb_ok) {
                    if (cpu_future.valid()) cpu_future.wait();
                    enforce_idle_vram_budget_locked();
                    return BackendCallResult{ false, false, err };
                }
            }
            else {
                if (cpu_future.valid()) cpu_future.wait();
                enforce_idle_vram_budget_locked();
                return BackendCallResult{ false, false, err };
            }
        }

        // --- 5. Join Parallel CPU Solid & Composite Cleanly ---
        if (cpu_future.valid()) {
            report(92, "Compositing CPU solid fills...");
            const auto patches = cpu_future.get();
            if (is_cancelled() || task_cancel_requested()) {
                enforce_idle_vram_budget_locked();
                return BackendCallResult{ false, true, "Cancelled." };
            }
            axis_cleaner_ops::composite_cpu_patches(page_rgb, patches);
        }
    }

    // --- 6. Merged-Bubble-Proof Bubble Interior & Placement Geometry on CLEANED Page ---
    if (!inout_bubbles.empty()) {
        report(96, "Computing optimal bubble placement geometry...");
        const bool has_raw_hisam = (has_cached && !cached.raw_hisam_mask.empty());
        const cv::Mat& hisam_ref = has_raw_hisam ? cached.raw_hisam_mask : bin_mask;

        std::vector<bubble_geometry::RegionGeoInput> geo_inputs;
        geo_inputs.reserve(inout_bubbles.size());
        const bool use_cached_tight = (has_cached && cached.dets.text_boxes.size() == inout_bubbles.size());
        for (size_t i = 0; i < inout_bubbles.size(); ++i) {
            const auto& b = inout_bubbles[i];
            bubble_geometry::RegionGeoInput gi;
            gi.id = static_cast<int>(i);
            QRectF tight_src = b.tight_rect;
            if (use_cached_tight) {
                const cv::Rect2f& ct = cached.dets.text_boxes[i].tight_box;
                const QRectF cq(ct.x, ct.y, ct.width, ct.height);
                if (cq.isValid() && !cq.intersected(b.tight_rect).isEmpty()) {
                    tight_src = cq;
                }
            }
            gi.rfdetr_box = clamp_rect_to_image(tight_src, page_rgb.cols, page_rgb.rows);
            gi.ocr_btype_id = b.ocr_btype_id;
            gi.tilt_deg = b.tilt_deg;
            gi.is_free_class = is_free_btype_slot(b.ocr_btype_id, b.is_borderless, b.is_sfx);
            gi.is_vertical_source = b.is_vertical;
            geo_inputs.push_back(std::move(gi));
        }

        const auto placements = bubble_geometry::compute_page_placements(page_rgb, hisam_ref, geo_inputs);
        for (const auto& p : placements) {
            if (p.id >= 0 && static_cast<size_t>(p.id) < inout_bubbles.size()) {
                auto& dst = inout_bubbles[static_cast<size_t>(p.id)];
                dst.placement_rect = p.placement_rect;
                dst.split_merged_bubble = p.split_merged_bubble;
                if (has_raw_hisam && p.ref_font_px > 0.0f) {
                    dst.ref_font_px = p.ref_font_px;
                }
                else if (dst.ref_font_px <= 0.0f && has_cached
                         && static_cast<size_t>(p.id) < cached.bubbles.size()
                         && cached.bubbles[static_cast<size_t>(p.id)].ref_font_px > 0.0f) {
                    dst.ref_font_px = cached.bubbles[static_cast<size_t>(p.id)].ref_font_px;
                }
            }
        }
    }

    // Keep LaMa warmly loaded if total GPU VRAM >= 3.5 GiB and idle usage <= 1.0 GiB!
    enforce_idle_vram_budget_locked();

    report(100, "Page cleaned.");
    return BackendCallResult{ true, false, "Page cleaned successfully." };
}

// ==========================================================
// Stage-Batched Multi-Page Chapter Pipeline (Strict < 4 GB VRAM & Bounded RAM)
//
// Processes pages in adaptive pixel-budget chunks (<= 180M px / 16 pages, so an entire
// 13-page 150k-px manhwa chapter runs in ONE single chunk with ~600-800 MB peak RAM!),
// loading EVERY TensorRT-RTX engine ONLY ONCE per chunk:
//   Parallel WebP decode (up to 4 threads, zero orig/work duplication)
//   RF-DETR all (always include_sfx=true) -> unload
//   Hi-SAM all  -> unload (compact CV_8UC1 prob + sparse per-box masks; frees float32 immediately!)
//   OCR all     -> unload (on original uncleaned RGB + CV_8UC1 prob)
//   Post-OCR SFX pruning (when sfx_mode == 0) BEFORE building gated & dilated masks!
//   Chunk-Batched PatchWiper (1x WLN -> unload -> 1x RGN -> unload)
//   Parallel classify_regions -> Compact ROI CPU Solid || GPU LaMa all -> Chunk-Batched Staged Moebius all
//   SFX typeset exclusion (when sfx_mode == 1) -> Parallel Merged-Bubble Geometry all
//   Chunk-Wide Batched Translation (1 reused WinHTTP session across the whole chunk)
// ==========================================================
BackendCallResult TrtRtxBackend::process_chapter_staged(
    const QStringList& filepaths,
    const QHash<QString, QStringList>& existing_translations_by_page,
    bool run_clean,
    bool run_translate,
    bool run_typeset,
    InpaintEngine mode,
    std::vector<ChapterPageOutput>& out_pages,
    const BackendProgressFn& progress)
{
    out_pages.clear();
    if (!is_connected()) {
        return BackendCallResult{ false, false, status().summary };
    }
    if (!has_model_key(QStringLiteral("rfdetr")) || !has_model_key(QStringLiteral("hisam"))) {
        const QStringList missing = missing_models_for_pack(ModelPackTier::DetectAndClean);
        return BackendCallResult{
            false,
            false,
            QString("Chapter pipeline requires the Detect & Clean model pack. Missing: %1").arg(missing.join(", "))
        };
    }
    if (filepaths.isEmpty()) {
        return BackendCallResult{ false, false, "No pages in chapter." };
    }

    const AppSettings cfg = config_mgr::instance().get_settings();
    const bool use_cache = cfg.trt_rtx_jit_cache;
    const bool allow_clean_sfx = sfx_clean_enabled(cfg);
    const bool allow_typeset_sfx = sfx_typeset_enabled(cfg);
    const bool include_wm = cfg.remove_watermarks && run_clean;
    const int base_dil = std::clamp(cfg.mask_dilation_px, 0, 24);
    const bool ocr_available = has_ocr_models();
    const bool moebius_available = has_moebius_models();

    const int total_pages = static_cast<int>(filepaths.size());
    out_pages.resize(static_cast<size_t>(total_pages));

    // Adaptive pixel-budget chunking: fits an entire 13-page 800x14500 chapter (~145M px)
    // in ONE chunk (zero second engine reload cycle!) while capping huge chapters at ~180M px.
    constexpr uint64_t kMaxChunkPixels = 180000000ull;
    constexpr int kMaxChunkPages = 16;
    const unsigned int hw_threads = std::max(1u, std::min(4u, std::thread::hardware_concurrency()));

    auto report_chunk = [&](int c_start, int c_len, double local_frac, const QString& msg) {
        if (!progress) return;
        const double global_frac = (static_cast<double>(c_start) + local_frac * static_cast<double>(c_len))
                                 / static_cast<double>(std::max(1, total_pages));
        progress(std::clamp(static_cast<int>(std::round(global_frac * 100.0)), 0, 100), msg);
    };

    struct DecodedCarry {
        int global_idx = 0;
        QString filepath;
        cv::Mat rgb;
    };
    std::deque<DecodedCarry> prefetched;
    int next_decode_idx = 0;

    auto ensure_prefetched = [&](int desired_max) {
        while (prefetched.empty() && next_decode_idx < total_pages) {
            const int batch_n = std::min(static_cast<int>(hw_threads),
                                         std::min(total_pages - next_decode_idx, std::max(1, desired_max)));
            std::vector<std::future<cv::Mat>> futs;
            futs.reserve(static_cast<size_t>(batch_n));
            for (int k = 0; k < batch_n; ++k) {
                const QString path = filepaths.at(next_decode_idx + k);
                futs.push_back(std::async(std::launch::async, [path]() {
                    return decode_rgb_file(path);
                }));
            }
            for (int k = 0; k < batch_n; ++k) {
                DecodedCarry dc;
                dc.global_idx = next_decode_idx + k;
                dc.filepath = filepaths.at(dc.global_idx);
                dc.rgb = futs[static_cast<size_t>(k)].get();
                prefetched.push_back(std::move(dc));
            }
            next_decode_idx += batch_n;
        }
    };

    prepare_for_heavy_stage_locked();

    int processed_pages = 0;
    while (processed_pages < total_pages) {
        if (is_cancelled() || task_cancel_requested()) {
            enforce_idle_vram_budget_locked();
            return BackendCallResult{ false, true, "Chapter job cancelled." };
        }

        struct PageWork {
            int global_idx = 0;
            QString filepath;
            cv::Mat orig_rgb;
            cv::Mat work_rgb;
            RfDetrResult dets;
            cv::Mat raw_prob_u8;                   // Compact CV_8UC1 (4x less RAM, freed right after OCR!)
            std::vector<CompactBoxHisam> box_masks;// Sparse per-box binary masks (freed right after dilation!)
            cv::Mat gated_hisam_mask;
            std::vector<OcrStyleResult> ocr;
            std::vector<DetectedBubbleMeta> bubbles;
            cv::Mat dilated_mask;
            cv::Mat applied_clean_mask;
            std::vector<axis_cleaner_ops::CleanRegionPlan> clean_plans;
            bool ok = false;
            QString err;
        };

        std::vector<PageWork> chunk;
        chunk.reserve(static_cast<size_t>(std::min(kMaxChunkPages, total_pages - processed_pages)));
        uint64_t chunk_pixels = 0;

        // 0. Parallel decode into adaptive pixel-budget chunk (never decodes any file twice!)
        const int chunk_start = processed_pages;
        report_chunk(chunk_start, 1, 0.02,
                     QString("Decoding chapter pages (%1 / %2)...").arg(chunk_start + 1).arg(total_pages));

        while (static_cast<int>(chunk.size()) < kMaxChunkPages &&
               (processed_pages + static_cast<int>(chunk.size())) < total_pages) {
            if (is_cancelled() || task_cancel_requested()) {
                enforce_idle_vram_budget_locked();
                return BackendCallResult{ false, true, "Chapter job cancelled." };
            }
            const int remaining_slots = kMaxChunkPages - static_cast<int>(chunk.size());
            ensure_prefetched(remaining_slots);
            if (prefetched.empty()) break;

            const uint64_t px = prefetched.front().rgb.empty()
                ? 0ull
                : static_cast<uint64_t>(prefetched.front().rgb.cols) * static_cast<uint64_t>(prefetched.front().rgb.rows);
            if (!chunk.empty() && (chunk_pixels + px > kMaxChunkPixels)) {
                break; // Carry over front into the next chunk cleanly.
            }

            DecodedCarry dc = std::move(prefetched.front());
            prefetched.pop_front();

            PageWork pw;
            pw.global_idx = dc.global_idx;
            pw.filepath = std::move(dc.filepath);
            pw.orig_rgb = std::move(dc.rgb);

            if (pw.orig_rgb.empty()) {
                pw.err = "Failed to decode image.";
                pw.ok = false;
            }
            else {
                pw.ok = true;
                chunk_pixels += px;
            }
            chunk.push_back(std::move(pw));
        }

        const int chunk_len = static_cast<int>(chunk.size());
        if (chunk_len == 0) break;
        const int chunk_end = chunk_start + chunk_len;
        processed_pages = chunk_end;

        LOG_INFO(QString("Chapter chunk pages %1–%2 of %3 (%4 Mpx)")
                     .arg(chunk_start + 1).arg(chunk_end).arg(total_pages)
                     .arg(static_cast<double>(chunk_pixels) / 1e6, 0, 'f', 1));

        QString err;

        // --- STAGE 1: RF-DETR across entire chunk (ALWAYS include_sfx=true in automatic mode!) ---
        prepare_for_heavy_stage_locked();
        report_chunk(chunk_start, chunk_len, 0.06,
                     QString("Detecting pages %1–%2 of %3...").arg(chunk_start + 1).arg(chunk_end).arg(total_pages));
        if (!m_rfdetr.load(use_cache, &err)) {
            enforce_idle_vram_budget_locked();
            return BackendCallResult{ false, false, err };
        }
        for (int i = 0; i < chunk_len; ++i) {
            if (is_cancelled() || task_cancel_requested()) {
                m_rfdetr.unload();
                enforce_idle_vram_budget_locked();
                return BackendCallResult{ false, true, "Cancelled." };
            }
            auto& pw = chunk[static_cast<size_t>(i)];
            if (!pw.ok) continue;
            if (!m_rfdetr.detect(pw.orig_rgb, /*include_sfx=*/true, include_wm, pw.dets, &err)) {
                pw.ok = false;
                pw.err = err;
            }
        }
        m_rfdetr.unload();

        // --- STAGE 2: Hi-SAM across entire chunk (stores compact CV_8UC1 prob + sparse per-box masks!) ---
        bool any_text = false;
        for (const auto& pw : chunk) if (pw.ok && !pw.dets.text_boxes.empty()) { any_text = true; break; }
        if (any_text) {
            prepare_for_heavy_stage_locked();
            report_chunk(chunk_start, chunk_len, 0.18,
                         QString("Masking text strokes (pages %1–%2)...").arg(chunk_start + 1).arg(chunk_end));
            if (!m_hisam.load(use_cache, &err)) {
                enforce_idle_vram_budget_locked();
                return BackendCallResult{ false, false, err };
            }
            for (int i = 0; i < chunk_len; ++i) {
                if (is_cancelled() || task_cancel_requested()) {
                    m_hisam.unload();
                    enforce_idle_vram_budget_locked();
                    return BackendCallResult{ false, true, "Cancelled." };
                }
                auto& pw = chunk[static_cast<size_t>(i)];
                if (!pw.ok || pw.dets.text_boxes.empty()) continue;

                HisamPageOutput hisam_out;
                if (!m_hisam.segment(pw.orig_rgb, pw.dets.text_boxes, hisam_out, &err)) {
                    pw.ok = false;
                    pw.err = err;
                }
                else {
                    filter_and_merge_boxes_with_hisam(pw.dets.text_boxes, hisam_out.raw_prob);
                    if (!pw.dets.text_boxes.empty()) {
                        hisam_out.raw_prob.convertTo(pw.raw_prob_u8, CV_8UC1, 255.0);
                        pw.box_masks = extract_compact_hisam_boxes(hisam_out.avg_logit, pw.dets.text_boxes);
                    }
                }
                // hisam_out (92 MB of float32 per strip!) is destroyed immediately at end of iteration.
            }
            m_hisam.unload();
        }

        // --- STAGE 3: Unified OCR across entire chunk (strictly on original uncleaned RGB + CV_8UC1 prob!) ---
        any_text = false;
        for (const auto& pw : chunk) if (pw.ok && !pw.dets.text_boxes.empty()) { any_text = true; break; }
        if (any_text && ocr_available) {
            prepare_for_heavy_stage_locked();
            report_chunk(chunk_start, chunk_len, 0.35,
                         QString("Running OCR & styling (pages %1–%2)...").arg(chunk_start + 1).arg(chunk_end));
            if (m_ocr.load(use_cache, &err)) {
                for (int i = 0; i < chunk_len; ++i) {
                    if (is_cancelled() || task_cancel_requested()) {
                        m_ocr.unload();
                        enforce_idle_vram_budget_locked();
                        return BackendCallResult{ false, true, "Cancelled." };
                    }
                    auto& pw = chunk[static_cast<size_t>(i)];
                    if (!pw.ok || pw.dets.text_boxes.empty()) continue;
                    m_ocr.recognize_page(pw.orig_rgb, pw.raw_prob_u8, pw.dets.text_boxes, pw.ocr, nullptr, &err);
                    // Free compact prob map immediately after this page's OCR!
                    pw.raw_prob_u8.release();
                }
                m_ocr.unload();
            }
        }

        // Post-OCR SFX pruning (when sfx_mode == 0) + exact mask dilation + move orig_rgb -> work_rgb (zero copy!)
        for (auto& pw : chunk) {
            pw.raw_prob_u8.release();
            if (!pw.ok) {
                pw.box_masks.clear();
                continue;
            }

            // Move orig_rgb into work_rgb without cloning (~434 MB saved!).
            pw.work_rgb = std::move(pw.orig_rgb);

            // Automatic SFX=Off filtering: prune OCR-confirmed SFX (btype_id == 8; fallback box.is_sfx
            // ONLY when !ocr_valid) BEFORE building gated_hisam_mask & dilated_mask!
            if (!allow_clean_sfx && !pw.dets.text_boxes.empty()) {
                std::vector<RfDetrBox> kept_boxes;
                std::vector<OcrStyleResult> kept_ocr;
                std::vector<CompactBoxHisam> kept_bm;
                kept_boxes.reserve(pw.dets.text_boxes.size());
                kept_ocr.reserve(pw.ocr.size());
                kept_bm.reserve(pw.box_masks.size());

                int pruned_sfx = 0;
                for (size_t k = 0; k < pw.dets.text_boxes.size(); ++k) {
                    const OcrStyleResult* op = (k < pw.ocr.size()) ? &pw.ocr[k] : nullptr;
                    if (is_ocr_confirmed_sfx(pw.dets.text_boxes[k], op)) {
                        ++pruned_sfx;
                        continue;
                    }
                    kept_boxes.push_back(pw.dets.text_boxes[k]);
                    if (k < pw.ocr.size()) kept_ocr.push_back(pw.ocr[k]);
                    if (k < pw.box_masks.size()) kept_bm.push_back(std::move(pw.box_masks[k]));
                }
                if (pruned_sfx > 0) {
                    LOG_INFO(QString("Chapter page %1: SFX=Off pruned %2 OCR-confirmed SFX region(s) before masking.")
                                 .arg(pw.global_idx + 1).arg(pruned_sfx));
                    pw.dets.text_boxes = std::move(kept_boxes);
                    pw.ocr = std::move(kept_ocr);
                    pw.box_masks = std::move(kept_bm);
                }
            }

            if (pw.dets.text_boxes.empty()) {
                pw.gated_hisam_mask = cv::Mat::zeros(pw.work_rgb.size(), CV_8UC1);
                pw.dilated_mask = cv::Mat::zeros(pw.work_rgb.size(), CV_8UC1);
            }
            else {
                std::vector<int> btypes(pw.dets.text_boxes.size(), -1);
                for (size_t k = 0; k < pw.ocr.size() && k < btypes.size(); ++k) {
                    if (pw.ocr[k].valid) btypes[k] = pw.ocr[k].btype_id;
                }
                build_masks_from_compact_hisam(
                    pw.work_rgb.size(),
                    pw.dets.text_boxes,
                    pw.box_masks,
                    btypes,
                    pw.ocr,
                    base_dil,
                    /*sfx_extra_px=*/3,
                    pw.gated_hisam_mask,
                    pw.dilated_mask);

                pw.bubbles.reserve(pw.dets.text_boxes.size());
                for (size_t k = 0; k < pw.dets.text_boxes.size(); ++k) {
                    const OcrStyleResult* op = (k < pw.ocr.size()) ? &pw.ocr[k] : nullptr;
                    pw.bubbles.push_back(build_bubble_meta(pw.dets.text_boxes[k], op));
                }
            }

            pw.box_masks.clear();
            pw.box_masks.shrink_to_fit();
            pw.applied_clean_mask = pw.dilated_mask.clone();
        }

        // --- STAGE 4: Chunk-Batched PatchWiper (1x WLN across chunk -> unload -> 1x RGN -> unload!) ---
        if (run_clean && include_wm) {
            std::vector<PatchWiperPageJob> pw_jobs;
            std::vector<size_t> pw_chunk_indices;
            std::vector<cv::Mat> pw_masks;
            for (size_t i = 0; i < chunk.size(); ++i) {
                auto& pw = chunk[i];
                if (pw.ok && !pw.dets.watermark_boxes.empty()) {
                    pw_chunk_indices.push_back(i);
                }
            }

            if (!pw_chunk_indices.empty() && has_patchwiper_models()) {
                prepare_for_heavy_stage_locked();
                report_chunk(chunk_start, chunk_len, 0.52,
                             QString("Removing watermarks (pages %1–%2)...").arg(chunk_start + 1).arg(chunk_end));
                pw_masks.resize(pw_chunk_indices.size());
                pw_jobs.resize(pw_chunk_indices.size());
                for (size_t j = 0; j < pw_chunk_indices.size(); ++j) {
                    auto& pw = chunk[pw_chunk_indices[j]];
                    pw_jobs[j].page_rgb = &pw.work_rgb;
                    pw_jobs[j].watermark_boxes = &pw.dets.watermark_boxes;
                    pw_jobs[j].out_applied_mask = &pw_masks[j];
                }

                int total_wm_cleaned = 0;
                const bool pw_ok = m_patchwiper.clean_watermarks_batch(pw_jobs, use_cache, &total_wm_cleaned, &err);
                m_patchwiper.unload();
                if (is_cancelled() || task_cancel_requested()) {
                    enforce_idle_vram_budget_locked();
                    return BackendCallResult{ false, true, "Cancelled." };
                }
                if (!pw_ok) {
                    LOG_WARN("Chunk PatchWiper warning: " + err);
                }
                else if (total_wm_cleaned > 0) {
                    LOG_INFO(QString("Chunk PatchWiper cleaned %1 watermark(s) across %2 page(s).")
                                 .arg(total_wm_cleaned).arg(pw_chunk_indices.size()));
                    for (size_t j = 0; j < pw_chunk_indices.size(); ++j) {
                        auto& pw = chunk[pw_chunk_indices[j]];
                        if (!pw_masks[j].empty() && pw_masks[j].size() == pw.applied_clean_mask.size()) {
                            cv::bitwise_or(pw.applied_clean_mask, pw_masks[j], pw.applied_clean_mask);
                        }
                    }
                }
            }
        }

        // --- STAGE 5: Adaptive 3-Tier Clean (Parallel Classify + Compact CPU Solid || GPU LaMa -> Batched Moebius!) ---
        if (run_clean) {
            report_chunk(chunk_start, chunk_len, 0.56,
                         QString("Classifying regions (pages %1–%2)...").arg(chunk_start + 1).arg(chunk_end));

            // 5a. Parallel classify_regions across pages in chunk (up to 4 threads)
            {
                std::atomic<size_t> next_page{ 0 };
                const unsigned int n_workers = std::min<unsigned int>(hw_threads, static_cast<unsigned int>(chunk.size()));
                std::vector<std::future<void>> workers;
                workers.reserve(n_workers);
                for (unsigned int t = 0; t < n_workers; ++t) {
                    workers.push_back(std::async(std::launch::async, [&]() {
                        for (;;) {
                            if (task_cancel_requested()) return;
                            const size_t idx = next_page.fetch_add(1u, std::memory_order_relaxed);
                            if (idx >= chunk.size()) return;
                            auto& pw = chunk[idx];
                            if (!pw.ok || pw.dilated_mask.empty() || cv::countNonZero(pw.dilated_mask) == 0) {
                                continue;
                            }
                            std::vector<cv::Rect> hints;
                            std::vector<axis_cleaner_ops::RegionHint> region_hints;
                            hints.reserve(pw.bubbles.size());
                            region_hints.reserve(pw.bubbles.size());
                            for (const auto& b : pw.bubbles) {
                                const cv::Rect br = clamp_rect_to_image(b.tight_rect, pw.work_rgb.cols, pw.work_rgb.rows);
                                hints.push_back(br);
                                axis_cleaner_ops::RegionHint rh;
                                rh.bbox = br;
                                rh.ocr_btype_id = b.ocr_valid ? b.ocr_btype_id : -1;
                                rh.is_sfx = b.is_sfx;
                                rh.is_borderless = b.is_borderless;
                                region_hints.push_back(rh);
                            }
                            pw.clean_plans = axis_cleaner_ops::classify_regions(
                                pw.work_rgb, pw.dilated_mask, mode, cfg, hints, region_hints);
                        }
                    }));
                }
                for (auto& w : workers) w.get();
            }

            if (is_cancelled() || task_cancel_requested()) {
                enforce_idle_vram_budget_locked();
                return BackendCallResult{ false, true, "Cancelled." };
            }

            std::vector<std::vector<cv::Rect>> lama_per_page(static_cast<size_t>(chunk_len));
            std::vector<MoebiusPageJob> moebius_jobs;
            std::vector<std::vector<axis_cleaner_ops::IsolatedCpuSolidJob>> cpu_jobs_per_page(static_cast<size_t>(chunk_len));
            bool any_cpu = false, any_lama = false, any_moeb = false;

            for (int i = 0; i < chunk_len; ++i) {
                auto& pw = chunk[static_cast<size_t>(i)];
                if (!pw.ok || pw.clean_plans.empty()) continue;

                std::vector<MoebiusRegion> page_moeb;
                bool page_has_cpu = false;

                for (const auto& plan : pw.clean_plans) {
                    axis_cleaner_ops::RegionCleanTier effective_tier = plan.tier;
                    if (effective_tier == axis_cleaner_ops::RegionCleanTier::CpuSolid) {
                        page_has_cpu = true;
                        any_cpu = true;
                    }
                    else if (effective_tier == axis_cleaner_ops::RegionCleanTier::Moebius && !moebius_available && mode == InpaintEngine::Auto) {
                        effective_tier = axis_cleaner_ops::RegionCleanTier::Lama;
                        lama_per_page[static_cast<size_t>(i)].push_back(plan.bbox);
                        any_lama = true;
                    }
                    else if (effective_tier == axis_cleaner_ops::RegionCleanTier::Moebius) {
                        page_moeb.push_back(MoebiusRegion{ plan.bbox, plan.moebius_steps });
                        any_moeb = true;
                    }
                    else {
                        effective_tier = axis_cleaner_ops::RegionCleanTier::Lama;
                        lama_per_page[static_cast<size_t>(i)].push_back(plan.bbox);
                        any_lama = true;
                    }

                    for (auto& b : pw.bubbles) {
                        const cv::Rect br = clamp_rect_to_image(b.tight_rect, pw.work_rgb.cols, pw.work_rgb.rows);
                        if ((br & plan.bbox).area() > 0) {
                            b.clean_tier = clean_tier_to_int(effective_tier);
                            b.variance_score = plan.variance_score;
                        }
                    }
                }

                if (page_has_cpu) {
                    // Extract ONLY compact padded solid ROIs (~1-2 MB total instead of cloning 434 MB!).
                    cpu_jobs_per_page[static_cast<size_t>(i)] =
                        axis_cleaner_ops::prepare_cpu_solid_jobs(pw.work_rgb, pw.dilated_mask, pw.clean_plans);
                }
                if (!page_moeb.empty()) {
                    MoebiusPageJob mj;
                    mj.page_rgb = &pw.work_rgb;
                    mj.full_mask = &pw.dilated_mask;
                    mj.regions = std::move(page_moeb);
                    moebius_jobs.push_back(std::move(mj));
                }
            }

            // 5b. Launch Compact Isolated CPU Solid asynchronously in parallel with GPU LaMa + Moebius!
            std::future<std::vector<std::vector<axis_cleaner_ops::CpuCleanedPatch>>> cpu_chunk_future;
            if (any_cpu) {
                cpu_chunk_future = std::async(
                    std::launch::async,
                    [jobs = std::move(cpu_jobs_per_page)]() {
                        std::vector<std::vector<axis_cleaner_ops::CpuCleanedPatch>> res(jobs.size());
                        for (size_t i = 0; i < jobs.size(); ++i) {
                            if (task_cancel_requested()) break;
                            if (!jobs[i].empty()) {
                                res[i] = axis_cleaner_ops::run_isolated_cpu_solid_jobs(jobs[i]);
                            }
                        }
                        return res;
                    });
            }

            // 5c. GPU LaMa ONCE for the entire chunk (kept warm after chunk if idle budget permits!)
            if (any_lama) {
                unload_heavy_engines_locked();
                report_chunk(chunk_start, chunk_len, 0.62,
                             QString("Fast GPU cleaning (pages %1–%2)...").arg(chunk_start + 1).arg(chunk_end));
                if (!m_lama.load(use_cache, &err)) {
                    if (cpu_chunk_future.valid()) cpu_chunk_future.wait();
                    enforce_idle_vram_budget_locked();
                    return BackendCallResult{ false, false, err };
                }
                for (int i = 0; i < chunk_len; ++i) {
                    if (is_cancelled() || task_cancel_requested()) {
                        if (cpu_chunk_future.valid()) cpu_chunk_future.wait();
                        enforce_idle_vram_budget_locked();
                        return BackendCallResult{ false, true, "Cancelled." };
                    }
                    auto& pw = chunk[static_cast<size_t>(i)];
                    if (!pw.ok || lama_per_page[static_cast<size_t>(i)].empty()) continue;
                    if (!m_lama.clean_regions(pw.work_rgb, pw.dilated_mask, lama_per_page[static_cast<size_t>(i)], nullptr, &err)) {
                        if (cpu_chunk_future.valid()) cpu_chunk_future.wait();
                        enforce_idle_vram_budget_locked();
                        return BackendCallResult{ false, false, err };
                    }
                }
            }

            // 5d. Chunk-Batched Staged Moebius ONCE across ALL pages in chunk (1x enc -> 1x unet -> 1x dec!)
            if (any_moeb && !moebius_jobs.empty()) {
                prepare_for_heavy_stage_locked();
                report_chunk(chunk_start, chunk_len, 0.72,
                             QString("Heavy GPU redrawing (pages %1–%2)...").arg(chunk_start + 1).arg(chunk_end));
                m_moebius.set_staged_vram_mode(true);
                if (!m_moebius.load(use_cache, &err)) {
                    if (cpu_chunk_future.valid()) cpu_chunk_future.wait();
                    enforce_idle_vram_budget_locked();
                    return BackendCallResult{ false, false, err };
                }
                const bool moeb_ok = m_moebius.clean_pages_batch(
                    moebius_jobs,
                    cfg.random_seed,
                    [&](int done, int total) {
                        const double frac = 0.72 + 0.14 * (total > 0 ? (static_cast<double>(done) / static_cast<double>(total)) : 1.0);
                        report_chunk(chunk_start, chunk_len, frac,
                                     QString("Heavy GPU redrawing %1 / %2 steps...").arg(done).arg(total));
                    },
                    &err);
                m_moebius.unload();
                if (is_cancelled() || task_cancel_requested()) {
                    if (cpu_chunk_future.valid()) cpu_chunk_future.wait();
                    enforce_idle_vram_budget_locked();
                    return BackendCallResult{ false, true, "Cancelled." };
                }
                if (!moeb_ok) {
                    if (cpu_chunk_future.valid()) cpu_chunk_future.wait();
                    enforce_idle_vram_budget_locked();
                    return BackendCallResult{ false, false, err };
                }
            }

            // 5e. Join Parallel CPU Solid & Composite Cleanly
            if (cpu_chunk_future.valid()) {
                const auto all_patches = cpu_chunk_future.get();
                for (int i = 0; i < chunk_len; ++i) {
                    if (chunk[static_cast<size_t>(i)].ok && !all_patches[static_cast<size_t>(i)].empty()) {
                        axis_cleaner_ops::composite_cpu_patches(chunk[static_cast<size_t>(i)].work_rgb,
                                                                all_patches[static_cast<size_t>(i)]);
                    }
                }
            }
        }

        // Exclude SFX bubbles from translation & typesetting when sfx_mode == 1 ("Just Clean")
        // (SFX was kept in dilated_mask & cleaned in Stage 5 above, now omitted from text layers!).
        if (!allow_typeset_sfx) {
            for (auto& pw : chunk) {
                if (!pw.ok || pw.bubbles.empty()) continue;
                pw.bubbles.erase(
                    std::remove_if(pw.bubbles.begin(), pw.bubbles.end(), [](const DetectedBubbleMeta& b) {
                        return is_bubble_meta_sfx(b);
                    }),
                    pw.bubbles.end());
            }
        }

        // 5f. Parallel Merged-Bubble-Proof Geometry on cleaned pages (up to 4 threads)
        if (run_clean || run_typeset) {
            std::atomic<size_t> next_geo{ 0 };
            const unsigned int n_workers = std::min<unsigned int>(hw_threads, static_cast<unsigned int>(chunk.size()));
            std::vector<std::future<void>> workers;
            workers.reserve(n_workers);
            for (unsigned int t = 0; t < n_workers; ++t) {
                workers.push_back(std::async(std::launch::async, [&]() {
                    for (;;) {
                        if (task_cancel_requested()) return;
                        const size_t idx = next_geo.fetch_add(1u, std::memory_order_relaxed);
                        if (idx >= chunk.size()) return;
                        auto& pw = chunk[idx];
                        if (!pw.ok || pw.bubbles.empty()) continue;
                        std::vector<bubble_geometry::RegionGeoInput> geo_inputs;
                        geo_inputs.reserve(pw.bubbles.size());
                        for (size_t k = 0; k < pw.bubbles.size(); ++k) {
                            const auto& b = pw.bubbles[k];
                            bubble_geometry::RegionGeoInput gi;
                            gi.id = static_cast<int>(k);
                            gi.rfdetr_box = clamp_rect_to_image(b.tight_rect, pw.work_rgb.cols, pw.work_rgb.rows);
                            gi.ocr_btype_id = b.ocr_btype_id;
                            gi.tilt_deg = b.tilt_deg;
                            gi.is_free_class = is_free_btype_slot(b.ocr_btype_id, b.is_borderless, b.is_sfx);
                            gi.is_vertical_source = b.is_vertical;
                            geo_inputs.push_back(std::move(gi));
                        }
                        const bool has_raw_hisam = !pw.gated_hisam_mask.empty();
                        const cv::Mat& hisam_ref = has_raw_hisam
                            ? pw.gated_hisam_mask : pw.dilated_mask;
                        const auto placements = bubble_geometry::compute_page_placements(
                            pw.work_rgb, hisam_ref, geo_inputs, /*mask_out_hisam_text=*/!run_clean);
                        for (const auto& p : placements) {
                            if (p.id >= 0 && static_cast<size_t>(p.id) < pw.bubbles.size()) {
                                auto& dst = pw.bubbles[static_cast<size_t>(p.id)];
                                dst.placement_rect = p.placement_rect;
                                dst.split_merged_bubble = p.split_merged_bubble;
                                if (has_raw_hisam && p.ref_font_px > 0.0f) {
                                    dst.ref_font_px = p.ref_font_px;
                                }
                            }
                        }
                    }
                }));
            }
            for (auto& w : workers) w.get();
        }

        // --- STAGE 6: Chunk-Wide Batched Translation (1 reused WinHTTP session across all pages!) ---
        if (run_translate || run_typeset) {
            QStringList flat_src;
            QStringList flat_existing;
            std::vector<int> page_start_off(static_cast<size_t>(chunk_len), 0);
            std::vector<int> page_line_cnt(static_cast<size_t>(chunk_len), 0);

            for (int i = 0; i < chunk_len; ++i) {
                const auto& pw = chunk[static_cast<size_t>(i)];
                page_start_off[static_cast<size_t>(i)] = static_cast<int>(flat_src.size());
                if (!pw.ok || pw.bubbles.empty()) continue;

                const QStringList existing = existing_translations_by_page.value(pw.filepath);
                page_line_cnt[static_cast<size_t>(i)] = static_cast<int>(pw.bubbles.size());
                for (size_t k = 0; k < pw.bubbles.size(); ++k) {
                    flat_src << pw.bubbles[k].ocr_text;
                    flat_existing << ((static_cast<int>(k) < existing.size()) ? existing.at(static_cast<int>(k)) : QString());
                }
            }

            QStringList flat_translated;
            bool tr_ok = false;
            if (!flat_src.isEmpty()) {
                report_chunk(chunk_start, chunk_len, 0.88,
                             QString("Translating %1 line(s) (pages %2–%3)...")
                                 .arg(flat_src.size()).arg(chunk_start + 1).arg(chunk_end));
                const BackendCallResult tr_res = translate_lines(
                    flat_src,
                    flat_existing,
                    flat_translated,
                    [&](int pct, const QString& msg) {
                        report_chunk(chunk_start, chunk_len, 0.88 + 0.11 * (static_cast<double>(pct) / 100.0), msg);
                    });
                if (tr_res.cancelled) {
                    enforce_idle_vram_budget_locked();
                    return BackendCallResult{ false, true, "Cancelled." };
                }
                tr_ok = tr_res.ok;
                if (!tr_ok) {
                    LOG_WARN(QString("Chunk translation warning (pages %1–%2): %3")
                                 .arg(chunk_start + 1).arg(chunk_end).arg(tr_res.message));
                }
            }

            for (int i = 0; i < chunk_len; ++i) {
                auto& pw = chunk[static_cast<size_t>(i)];
                ChapterPageOutput& dst = out_pages[static_cast<size_t>(pw.global_idx)];
                dst.filepath = pw.filepath;
                dst.ok = pw.ok;
                dst.error = pw.err;
                if (!pw.ok) continue;

                dst.cleaned_rgb = std::move(pw.work_rgb);
                // Preserve exact applied clean mask (text mask | PatchWiper watermark mask) for PSD Layer 2!
                dst.final_mask = std::move(pw.applied_clean_mask);
                dst.bubbles = std::move(pw.bubbles);

                const int cnt = page_line_cnt[static_cast<size_t>(i)];
                if (cnt > 0) {
                    if (tr_ok && page_start_off[static_cast<size_t>(i)] + cnt <= flat_translated.size()) {
                        dst.translated_lines.reserve(cnt);
                        const int off = page_start_off[static_cast<size_t>(i)];
                        for (int k = 0; k < cnt; ++k) {
                            dst.translated_lines << flat_translated.at(off + k);
                        }
                    }
                    else {
                        dst.translated_lines = existing_translations_by_page.value(pw.filepath);
                    }
                }
            }
        }
        else {
            for (int i = 0; i < chunk_len; ++i) {
                auto& pw = chunk[static_cast<size_t>(i)];
                ChapterPageOutput& dst = out_pages[static_cast<size_t>(pw.global_idx)];
                dst.filepath = pw.filepath;
                dst.ok = pw.ok;
                dst.error = pw.err;
                if (!pw.ok) continue;

                dst.cleaned_rgb = std::move(pw.work_rgb);
                dst.final_mask = std::move(pw.applied_clean_mask);
                dst.bubbles = std::move(pw.bubbles);
            }
        }
    }

    enforce_idle_vram_budget_locked();
    if (progress) progress(100, "Chapter processing complete.");
    return BackendCallResult{ true, false, QString("Processed %1 page(s).").arg(total_pages) };
}

BackendCallResult TrtRtxBackend::free_vram() {
    std::lock_guard<std::mutex> lock(m_state_mutex);
    unload_all_engines_locked();
    if (m_active_kind == InferenceBackendKind::OpenVino) {
        return BackendCallResult{
            true,
            false,
            QStringLiteral("OpenVINO compiled model cache cleared from memory.")
        };
    }
    if (m_amd_selected) {
        return BackendCallResult{ true, false, QStringLiteral("Model cache cleared.") };
    }
    size_t free_b = 0, total_b = 0;
    if (TrtRtxRuntime::query_vram(free_b, total_b) && total_b > 0) {
        const double free_gb = static_cast<double>(free_b) / (1024.0 * 1024.0 * 1024.0);
        const double total_gb = static_cast<double>(total_b) / (1024.0 * 1024.0 * 1024.0);
        return BackendCallResult{
            true,
            false,
            QString("VRAM cleared (%1 / %2 GB free).").arg(free_gb, 0, 'f', 2).arg(total_gb, 0, 'f', 2)
        };
    }
    return BackendCallResult{ true, false, "VRAM cache cleared." };
}

void TrtRtxBackend::request_cancel() {
    m_cancelled.store(true, std::memory_order_relaxed);
}

void TrtRtxBackend::clear_cancel() {
    m_cancelled.store(false, std::memory_order_relaxed);
}

bool TrtRtxBackend::is_cancelled() const {
    return m_cancelled.load(std::memory_order_relaxed);
}

} // namespace axis_engine
