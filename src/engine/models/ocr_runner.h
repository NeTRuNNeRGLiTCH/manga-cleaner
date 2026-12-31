#ifndef ENGINE_MODELS_OCR_RUNNER_H
#define ENGINE_MODELS_OCR_RUNNER_H

#include "src/engine/openvino_runtime.h"
#include "src/engine/trt_rtx_runtime.h"
#include "src/engine/models/rfdetr_runner.h"

#include <QColor>
#include <QString>
#include <opencv2/core.hpp>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace axis_engine {

struct OcrStyleResult {
    QString text;
    int btype_id = 0;               // 0..19 active bubble type slot
    QString btype_name;             // e.g. "regular", "thought", "shout", "SFX", ...
    QString vault_class_id;         // mapped font_vault ID (incl. untrained fallbacks)
    bool is_vertical = false;
    float tilt_deg = 0.0f;

    bool fill_gradient = false;
    QColor fill_c1 = QColor(0, 0, 0);
    QColor fill_c2 = QColor(0, 0, 0);
    float fill_grad_angle = 0.0f;

    int stroke_mode = 0;            // 0=none, 1=solid, 2=grad
    float stroke_px = 0.0f;
    QColor stroke_c1 = QColor(255, 255, 255);
    QColor stroke_c2 = QColor(255, 255, 255);
    float stroke_grad_angle = 0.0f;

    bool glow_on = false;
    float glow_px = 0.0f;
    QColor glow_color = QColor(255, 255, 255);

    bool shadow_on = false;
    float shadow_dx = 0.0f;
    float shadow_dy = 0.0f;
    float shadow_blur = 0.0f;
    float shadow_opacity = 0.0f;
    QColor shadow_color = QColor(0, 0, 0);

    bool valid = false;
};

// Stage 4: Unified Multilingual Manga OCR + Styling Metadata + 20-Class Bubble Classifier.
// Runs ocr_encoder.trt (CUDA Graph ON) + ocr_decoder.trt (CUDA Graph OFF, GPU-resident KV ping-pong).
class OcrRunner {
public:
    static constexpr int kCropSize = 512;
    static constexpr int kVocabSize = 16384;
    static constexpr int kNumLayers = 8;
    static constexpr int kNumHeads = 12;
    static constexpr int kHeadDim = 64;
    static constexpr int kCrossLen = 1024;
    static constexpr int kMaxPastLen = 170;
    static constexpr int kMaxNewTokens = 160;

    OcrRunner() = default;
    ~OcrRunner() { unload(); }

    OcrRunner(const OcrRunner&) = delete;
    OcrRunner& operator=(const OcrRunner&) = delete;

    void set_backend(InferenceBackendKind kind) noexcept {
        if (kind != m_backend_kind) {
            unload();
            m_backend_kind = kind;
        }
    }
    InferenceBackendKind backend() const noexcept { return m_backend_kind; }

    bool load(bool use_jit_cache = true, QString* err = nullptr);
    void unload() noexcept;
    bool is_loaded() const noexcept;

    // Recognizes a single bubble (box_idx inside all_text_boxes) on the original uncleaned RGB page.
    // full_prob is optional CV_32FC1 raw pre-dilation Hi-SAM probability map in [0, 1].
    bool recognize_bubble(
        const cv::Mat& page_rgb,
        const cv::Mat& full_prob,
        const std::vector<RfDetrBox>& all_text_boxes,
        int box_idx,
        OcrStyleResult& out,
        QString* err = nullptr);

    // Recognizes all text boxes on a page sequentially (B=1 low-VRAM).
    bool recognize_page(
        const cv::Mat& page_rgb,
        const cv::Mat& full_prob,
        const std::vector<RfDetrBox>& text_boxes,
        std::vector<OcrStyleResult>& out_results,
        const std::function<void(int done, int total)>& progress_cb = nullptr,
        QString* err = nullptr);

    // Maps raw decoder btype slot (0..31) to canonical (btype_id 0..19, btype_name, font_vault class_id).
    static void map_btype_slot(int slot, int& out_btype_id, QString& out_btype_name, QString& out_vault_class_id);

    // Deterministic <task:full> grammar parser + CIELAB dequantizer + UTF-8 byte-fallback detokenizer.
    bool parse_sequence(const std::vector<int64_t>& seq, float crop_scale, OcrStyleResult& out) const;

private:
    bool load_vocab(QString* err);

    InferenceBackendKind m_backend_kind = InferenceBackendKind::TensorRtRtx;
    std::atomic<bool> m_loaded{ false };
    std::vector<std::string> m_vocab;

    std::unique_ptr<TrtEngine> m_encoder;
    std::unique_ptr<TrtEngine> m_decoder;
    std::unique_ptr<OvEngine> m_ov_encoder;
    std::unique_ptr<OvEngine> m_ov_decoder;

    // Pre-allocated GPU buffers (zero per-step cudaMalloc!).
    GpuBuffer m_d_pixel_4ch;   // [1, 4, 512, 512] float32
    GpuBuffer m_d_cross_k;     // [8, 1, 12, 1024, 64] float32
    GpuBuffer m_d_cross_v;     // [8, 1, 12, 1024, 64] float32
    GpuBuffer m_d_self_k_a;    // [8, 1, 12, 170, 64] float32
    GpuBuffer m_d_self_k_b;    // [8, 1, 12, 170, 64] float32
    GpuBuffer m_d_self_v_a;    // [8, 1, 12, 170, 64] float32
    GpuBuffer m_d_self_v_b;    // [8, 1, 12, 170, 64] float32
    GpuBuffer m_d_input_ids;   // [1, 2] int64
    GpuBuffer m_d_logits;      // [1, 2, 16384] float32

    // Reusable host staging buffers.
    std::vector<float> m_h_pixel_4ch;
    std::vector<float> m_h_logits;
    std::vector<uint8_t> m_roi_gate;
};

} // namespace axis_engine

#endif // ENGINE_MODELS_OCR_RUNNER_H
