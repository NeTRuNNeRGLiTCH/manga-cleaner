#ifndef ENGINE_MODELS_LAMA_RUNNER_H
#define ENGINE_MODELS_LAMA_RUNNER_H

#include <QString>
#include <atomic>
#include <functional>
#include <memory>
#include <vector>
#include <opencv2/opencv.hpp>

#include "src/engine/openvino_runtime.h"
#include "src/engine/trt_rtx_runtime.h"

namespace axis_engine {

// Fast TensorRT-RTX LaMa FP16 inpainting runner (strict static [1, 3, 512, 512] B=1).
// Uses CUDA Graph capture/replay with reusable pre-allocated GPU buffers (~195 MiB total VRAM).
class LamaRunner {
public:
    LamaRunner() = default;
    ~LamaRunner() { unload(); }

    LamaRunner(const LamaRunner&) = delete;
    LamaRunner& operator=(const LamaRunner&) = delete;

    void set_backend(InferenceBackendKind kind) noexcept {
        if (kind != m_backend_kind) {
            unload();
            m_backend_kind = kind;
        }
    }
    InferenceBackendKind backend() const noexcept { return m_backend_kind; }

    // Loads lama_fp16.trt (TensorRT-RTX) or lama_fp16.xml (OpenVINO) and pre-allocates I/O buffers.
    bool load(bool use_jit_cache = true, QString* err = nullptr);

    // Releases engine and all GPU buffers immediately.
    void unload() noexcept;

    bool is_loaded() const noexcept { return m_loaded.load(std::memory_order_acquire); }

    // Runs a single native 512x512 RGB CV_8UC3 + binary mask CV_8UC1 crop.
    bool run_crop_512(
        const cv::Mat& crop_rgb_512,
        const cv::Mat& crop_mask_512,
        cv::Mat& out_rgb_512,
        QString* err = nullptr);

    // Cleans all LaMa-routed regions on page_rgb (CV_8UC3 RGB) in-place:
    // - Greedily packs nearby small bboxes inside single 512x512 windows (>= 48 px context margin).
    // - Slides overlapping 512x512 tiles (stride 384, 48 px linear feather) for bboxes > 448 px.
    // - Reflect-pads bottom/right (BORDER_REFLECT_101) when page width or height < 512.
    // - Pastes strictly where target mask > 127 and checks task_cancel_requested() per crop.
    bool clean_regions(
        cv::Mat& page_rgb,
        const cv::Mat& full_mask,
        const std::vector<cv::Rect>& region_bboxes,
        const std::function<void(int, int)>& on_crop = nullptr,
        QString* err = nullptr);

private:
    static constexpr int kTileSize = 512;
    static constexpr int kContextMargin = 48;
    static constexpr int kMaxPackedSpan = kTileSize - 2 * kContextMargin; // 416 px
    static constexpr int kLargeRegionThresh = 448;
    static constexpr int kTileStride = 384;
    static constexpr int kFeatherWidth = 48;

    bool bind_static_tensors(QString* err);

    InferenceBackendKind m_backend_kind = InferenceBackendKind::TensorRtRtx;
    std::atomic<bool> m_loaded{ false };
    std::unique_ptr<TrtEngine> m_engine;
    std::unique_ptr<OvEngine> m_ov_engine;
    GpuBuffer m_gpu_image;
    GpuBuffer m_gpu_mask;
    GpuBuffer m_gpu_out;

    std::vector<float> m_host_image;
    std::vector<float> m_host_mask;
    std::vector<float> m_host_out;
};

} // namespace axis_engine

#endif // ENGINE_MODELS_LAMA_RUNNER_H
