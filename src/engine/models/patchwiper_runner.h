#ifndef ENGINE_MODELS_PATCHWIPER_RUNNER_H
#define ENGINE_MODELS_PATCHWIPER_RUNNER_H

#include "src/engine/openvino_runtime.h"
#include "src/engine/trt_rtx_runtime.h"
#include "src/engine/models/rfdetr_runner.h"

#include <QString>
#include <opencv2/core.hpp>

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace axis_engine {

struct PatchWiperPageJob {
    cv::Mat* page_rgb = nullptr;
    const std::vector<RfDetrBox>* watermark_boxes = nullptr;
    cv::Mat* out_applied_mask = nullptr;
    int cleaned_count = 0;
};

// Stage 3: PatchWiper watermark localization (WLN) + 2-pass sparse residual removal (RGN).
// Strictly loads WLN first, evaluates all watermark candidates, unloads WLN, and ONLY
// instantiates RGN when at least one watermark has a non-empty active_idx set.
class PatchWiperRunner {
public:
    static constexpr int kCropSize = 512;
    static constexpr int kTileStride = 384;
    static constexpr int kFeatherPx = 48;
    static constexpr int kPatchGrid = 128; // 512 / 4

    PatchWiperRunner() = default;
    ~PatchWiperRunner() { unload(); }

    PatchWiperRunner(const PatchWiperRunner&) = delete;
    PatchWiperRunner& operator=(const PatchWiperRunner&) = delete;

    void set_backend(InferenceBackendKind kind) noexcept {
        if (kind != m_backend_kind) {
            unload();
            m_backend_kind = kind;
        }
    }
    InferenceBackendKind backend() const noexcept { return m_backend_kind; }

    // Loads WLN ahead of time if desired; RGN is always lazy-loaded strictly on demand.
    bool load(bool use_jit_cache = true, QString* err = nullptr);
    void unload() noexcept;
    bool is_loaded() const noexcept;
    bool is_wln_loaded() const noexcept { return m_wln_loaded.load(std::memory_order_acquire); }
    bool is_rgn_loaded() const noexcept { return m_rgn_loaded.load(std::memory_order_acquire); }

    // Chunk-batched multi-page watermark removal:
    // Loads WLN ONCE across all pages in `jobs` -> localizes & gates all candidates -> unloads WLN ->
    // if >= 1 active watermark exists across the chunk, loads RGN ONCE -> 2-pass cleans all -> unloads RGN.
    bool clean_watermarks_batch(
        std::vector<PatchWiperPageJob>& jobs,
        bool use_jit_cache = true,
        int* out_total_cleaned = nullptr,
        QString* err = nullptr);

    // Cleans detected watermarks in-place on page_rgb (CV_8UC3 RGB).
    // Strictly obeys sequential low-VRAM lifecycle: load WLN -> localize -> unload WLN ->
    // if >= 1 non-empty active_idx: load RGN -> 2-pass clean -> paste masked px -> unload RGN.
    // If out_applied_mask is non-null, writes CV_8UC1 (255 on every pixel cleaned by RGN).
    bool clean_watermarks(
        cv::Mat& page_rgb,
        const std::vector<RfDetrBox>& watermark_boxes,
        bool use_jit_cache = true,
        int* out_cleaned_count = nullptr,
        QString* err = nullptr,
        cv::Mat* out_applied_mask = nullptr);

private:
    bool load_wln(bool use_jit_cache, QString* err);
    void unload_wln() noexcept;

    bool load_rgn(bool use_jit_cache, QString* err);
    void unload_rgn() noexcept;

    bool run_wln_512(const cv::Mat& crop_rgb_512, cv::Mat& out_prob_512, QString* err);
    bool run_rgn_2pass_512(
        const cv::Mat& crop_rgb_512,
        const cv::Mat& mask_u8_512,
        const std::vector<int64_t>& active_idx,
        cv::Mat& out_cleaned_rgb_512,
        QString* err);

    InferenceBackendKind m_backend_kind = InferenceBackendKind::TensorRtRtx;
    std::atomic<bool> m_wln_loaded{ false };
    std::atomic<bool> m_rgn_loaded{ false };

    std::unique_ptr<TrtEngine> m_wln;
    std::unique_ptr<OvEngine> m_ov_wln;
    GpuBuffer m_d_wln_img;
    GpuBuffer m_d_wln_prob;
    std::vector<float> m_h_wln_img;
    std::vector<float> m_h_wln_prob;

    std::unique_ptr<TrtEngine> m_rgn;
    std::unique_ptr<OvEngine> m_ov_rgn;
    GpuBuffer m_d_rgn_img_a;
    GpuBuffer m_d_rgn_img_b;
    GpuBuffer m_d_rgn_mask;
    GpuBuffer m_d_rgn_active_idx;
    std::vector<float> m_h_rgn_img;
    std::vector<float> m_h_rgn_pass1;
    std::vector<float> m_h_rgn_mask;
};

} // namespace axis_engine

#endif // ENGINE_MODELS_PATCHWIPER_RUNNER_H
