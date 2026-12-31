#ifndef ENGINE_MODELS_HISAM_RUNNER_H
#define ENGINE_MODELS_HISAM_RUNNER_H

#include "src/engine/openvino_runtime.h"
#include "src/engine/trt_rtx_runtime.h"
#include "src/engine/models/rfdetr_runner.h"

#include <QString>
#include <opencv2/core.hpp>

#include <atomic>
#include <memory>
#include <vector>

namespace axis_engine {

struct HisamPageOutput {
    cv::Mat avg_logit;          // CV_32FC1, page HxW (averaged raw logits; -20.0f where uncovered)
    cv::Mat raw_prob;           // CV_32FC1, page HxW (sigmoid(clamp(avg_logit, -20, 20)); 0 where uncovered)
    cv::Mat gated_binary_mask;  // CV_8UC1,  page HxW (0 or 255; ROI-gated pre-dilation binary mask)
};

// Stage 2: Hi-SAM pixel-level text stroke segmenter (TRT-RTX B=1, greedy 1024x1024 windows).
class HisamRunner {
public:
    static constexpr int kWindowSize = 1024;
    static constexpr int kMarginPx = 96;
    static constexpr int kOversizedStride = 768;

    HisamRunner() = default;
    ~HisamRunner() { unload(); }

    HisamRunner(const HisamRunner&) = delete;
    HisamRunner& operator=(const HisamRunner&) = delete;

    void set_backend(InferenceBackendKind kind) noexcept {
        if (kind != m_backend_kind) {
            unload();
            m_backend_kind = kind;
        }
    }
    InferenceBackendKind backend() const noexcept { return m_backend_kind; }

    bool load(bool use_jit_cache = true, QString* err = nullptr);
    void unload() noexcept;
    bool is_loaded() const noexcept { return m_loaded.load(std::memory_order_acquire); }

    // Runs greedy 1024x1024 window segmentation over RF-DETR text ROIs.
    // Skips completely (0 GPU calls) when text_boxes is empty.
    bool segment(
        const cv::Mat& page_rgb,
        const std::vector<RfDetrBox>& text_boxes,
        HisamPageOutput& out,
        QString* err = nullptr);

    // Produces the final cleaning mask by coupling Hi-SAM raw logits with Unified OCR's
    // predicted btype_id: SFX (slot 8) and free_text (slot 16) receive +(base + sfx_extra) px
    // (default +7px, 15x15 ellipse); normal bubbles receive +base_dilate_px (default +4px, 9x9 ellipse).
    // When ocr_btype_ids is empty or an entry is < 0, falls back to RF-DETR borderless/SFX flags.
    static cv::Mat dilate_mask_for_bubbles(
        const cv::Mat& avg_logit,
        const std::vector<RfDetrBox>& text_boxes,
        const std::vector<int>& ocr_btype_ids,
        int base_dilate_px = 4,
        int sfx_extra_px = 3);

private:
    InferenceBackendKind m_backend_kind = InferenceBackendKind::TensorRtRtx;
    std::atomic<bool> m_loaded{ false };
    std::unique_ptr<TrtEngine> m_engine;
    std::unique_ptr<OvEngine> m_ov_engine;

    GpuBuffer m_d_image;
    GpuBuffer m_d_stroke_mask;

    std::vector<float> m_h_image;
    std::vector<float> m_h_stroke_mask;
};

} // namespace axis_engine

#endif // ENGINE_MODELS_HISAM_RUNNER_H
