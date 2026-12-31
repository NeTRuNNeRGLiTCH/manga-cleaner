#ifndef ENGINE_MODELS_RFDETR_RUNNER_H
#define ENGINE_MODELS_RFDETR_RUNNER_H

#include "src/engine/openvino_runtime.h"
#include "src/engine/trt_rtx_runtime.h"

#include <QString>
#include <opencv2/core.hpp>

#include <atomic>
#include <memory>
#include <vector>

namespace axis_engine {

struct RfDetrBox {
    cv::Rect2f tight_box;
    cv::Rect2f expanded_roi;
    int class_id = 0;
    float confidence = 0.0f;
    bool is_sfx = false;
    bool is_borderless = false;
    bool is_watermark = false;
};

struct RfDetrResult {
    std::vector<RfDetrBox> text_boxes;
    std::vector<RfDetrBox> watermark_boxes;
};

// Stage 1: RF-DETR 14-class Bubble / Borderless Text / SFX / Watermark detector (TRT-RTX B=1).
class RfDetrRunner {
public:
    static constexpr int kInputSize = 832;
    static constexpr int kNumFgClasses = 14;
    static constexpr int kTopKGlobal = 300;

    RfDetrRunner() = default;
    ~RfDetrRunner() { unload(); }

    RfDetrRunner(const RfDetrRunner&) = delete;
    RfDetrRunner& operator=(const RfDetrRunner&) = delete;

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

    // Runs vertical-tiled detection on an RGB uint8 page image.
    bool detect(
        const cv::Mat& page_rgb,
        bool include_sfx,
        bool include_watermarks,
        RfDetrResult& out,
        QString* err = nullptr);

    // Expands a tight box using exact RF-DETR per-group ROI expansion rules.
    static cv::Rect2f expand_roi(const cv::Rect2f& tight, float scale, float min_pad_px, int page_w, int page_h);

private:
    InferenceBackendKind m_backend_kind = InferenceBackendKind::TensorRtRtx;
    std::atomic<bool> m_loaded{ false };
    std::unique_ptr<TrtEngine> m_engine;
    std::unique_ptr<OvEngine> m_ov_engine;
    int m_num_queries = 300;
    int m_num_label_cols = 15;

    GpuBuffer m_d_input;
    GpuBuffer m_d_dets;
    GpuBuffer m_d_labels;

    std::vector<float> m_h_input;
    std::vector<float> m_h_dets;
    std::vector<float> m_h_labels;
};

} // namespace axis_engine

#endif // ENGINE_MODELS_RFDETR_RUNNER_H
