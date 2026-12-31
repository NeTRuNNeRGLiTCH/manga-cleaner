#ifndef CORE_PIPELINE_AI_BACKEND_H
#define CORE_PIPELINE_AI_BACKEND_H

#include <QColor>
#include <QHash>
#include <QRectF>
#include <QString>
#include <QStringList>
#include <atomic>
#include <functional>
#include <vector>
#include <opencv2/opencv.hpp>

#include "ai_types.h"

// ==========================================================
// Backend-agnostic AI inference contract.
//
// Everything above this header (UI, session, history, workers,
// settings) knows ZERO TensorRT / CUDA types. TensorRT-RTX
// plugs in via TrtRtxBackend implementing this interface.
// ==========================================================

enum class ModelPackTier {
    Cleaning = 1,       // Pack 1: LaMa + Moebius (manual mask + Clean Page)
    DetectAndClean = 2, // Pack 2: + RF-DETR + Hi-SAM + PatchWiper (Detect Masks + Clean Page)
    FullScanlation = 3  // Pack 3: + Unified OCR Encoder & Decoder (Full Scanlation)
};

struct ModelSlotInfo {
    QString id;             // Stable machine identifier (e.g. "rfdetr", "lama")
    QString role;           // Human-facing role label shown in Settings > Models
    QString description;    // Short explanation of what the model does
    bool available = false; // Model file / engine present on disk
    bool resident = false;  // Currently loaded in VRAM
    int min_pack_tier = 1;  // 1 = Cleaning, 2 = Detect & Clean, 3 = Full Scanlation
    QString filename;       // On-disk engine filename (e.g. "lama_fp16.trt")
};
using ModelSlotStatus = ModelSlotInfo;

struct BackendStatus {
    QString runtime_name;              // e.g. "TensorRT-RTX 1.8.2" or "OpenVINO 2026.5.1"
    bool connected = false;            // True once a real inference backend is attached
    bool is_openvino = false;          // True when OpenVINO (Intel GPU / iGPU / CPU) is active
    QString active_model_folder;       // e.g. "sm89_ada" or "openvino"
    QString active_device_name;        // e.g. "Intel(R) UHD Graphics (iGPU)" or "NVIDIA GeForce RTX 4060"
    QString models_dir;                // Resolved absolute path to active model directory on disk
    QString summary;                   // Single-line summary for Settings > Models
    std::vector<ModelSlotInfo> models; // Generic model slot statuses
};

struct BackendCallResult {
    bool ok = false;
    bool cancelled = false;
    QString message;
};

// Full structured metadata for one detected text / SFX region on a page.
struct DetectedBubbleMeta {
    QRectF tight_rect;       // RF-DETR tight box (image px)
    QRectF placement_rect;   // Refined bubble interior / mask-centered lettering rect
    int rfdetr_class_id = 0;
    float confidence = 0.0f;
    bool is_sfx = false;
    bool is_borderless = false;
    bool is_watermark = false;

    // Unified OCR output + 20-slot bubble classification
    QString ocr_text;
    int ocr_btype_id = 0;         // 0..19
    QString ocr_btype_name;       // e.g. "regular", "shout", "narrator", "SFX"
    QString vault_class_id = "speech";
    bool is_vertical = false;
    float tilt_deg = 0.0f;

    // OCR typographic styling
    bool fill_gradient = false;
    QColor fill_c1 = QColor(18, 18, 22);
    QColor fill_c2 = QColor(18, 18, 22);
    float fill_grad_angle = 90.0f;

    int stroke_mode = 0;          // 0=none, 1=solid, 2=gradient
    float stroke_px = 0.0f;
    QColor stroke_c1 = QColor(255, 255, 255);
    QColor stroke_c2 = QColor(255, 255, 255);
    float stroke_grad_angle = 90.0f;

    bool glow_on = false;
    float glow_px = 0.0f;
    QColor glow_color = QColor(255, 255, 255);

    bool shadow_on = false;
    float shadow_dx = 0.0f;
    float shadow_dy = 0.0f;
    float shadow_blur = 0.0f;
    float shadow_opacity = 0.0f;
    QColor shadow_color = QColor(0, 0, 0);

    bool ocr_valid = false;

    // Cleaning classification telemetry (matches CleanTier enum values 0..5)
    int clean_tier = 0;
    float variance_score = 0.15f;
    bool split_merged_bubble = false;
    float ref_font_px = 0.0f;
};

struct PageAnalysisResult {
    cv::Mat dilated_mask;                    // CV_8UC1 final dilated cleaning mask
    cv::Mat raw_hisam_mask;                  // CV_8UC1 pre-dilation stroke mask
    std::vector<DetectedBubbleMeta> bubbles; // Text + SFX regions with OCR & style
    std::vector<QRectF> watermark_boxes;     // RF-DETR class 13 ("others")
    int watermarks_detected = 0;
};

struct ChapterPageOutput {
    QString filepath;
    bool ok = false;
    QString error;
    cv::Mat cleaned_rgb;
    cv::Mat final_mask;
    std::vector<DetectedBubbleMeta> bubbles;
    QStringList translated_lines;
};

using BackendProgressFn = std::function<void(int percent, const QString& status)>;

class ai_backend {
public:
    virtual ~ai_backend() = default;

    // Lifecycle & introspection
    virtual bool is_connected() const = 0;
    virtual BackendStatus status() const = 0;
    virtual BackendStatus refresh_models() = 0;
    virtual QString status_bar_text() const = 0;

    // Live hardware/backend switching (TensorRT-RTX <-> OpenVINO GPU/iGPU/CPU) from config_mgr.
    virtual void apply_hardware_settings() {}

    // Headless CLI runtime override (without mutating persisted settings).
    virtual void set_runtime_override(int /*gpu_vendor*/, int /*intel_device*/) {}
    virtual void clear_runtime_override() {}

    // Returns display labels for any required models in pack_tier (1..3) that are missing on disk.
    virtual QStringList missing_models_for_pack(int pack_tier) const;
    QStringList missing_models_for_pack(ModelPackTier tier) const {
        return missing_models_for_pack(static_cast<int>(tier));
    }

    // Stage 1: detect text / SFX on a 3-channel RGB page -> binary CV_8UC1 mask
    virtual BackendCallResult detect_text(
        const cv::Mat& page_rgb,
        cv::Mat& out_mask,
        const BackendProgressFn& progress) = 0;

    // Stage 1 (Decoupled): RF-DETR -> Hi-SAM -> FP prune & merge -> mask dilation (NO OCR).
    virtual BackendCallResult detect_masks_only(
        const cv::Mat& page_rgb,
        const QString& page_key,
        PageAnalysisResult& out,
        const BackendProgressFn& progress);

    // Returns true if Detect Masks has been run and cached for page_key.
    virtual bool has_detected_page(const QString& page_key) const;

    // Stage 1b (Decoupled): Unified OCR on orig_rgb + cached pre-dilation Hi-SAM prob,
    // followed by merged-bubble-proof placement geometry on cleaned_rgb (or orig_rgb if empty).
    virtual BackendCallResult run_ocr_and_geometry(
        const cv::Mat& orig_rgb,
        const cv::Mat& cleaned_rgb,
        const QString& page_key,
        std::vector<DetectedBubbleMeta>& out_bubbles,
        const BackendProgressFn& progress);

    // Stage 1+OCR: detect regions + Hi-SAM stroke mask + Unified OCR + styling metadata.
    virtual BackendCallResult detect_and_ocr(
        const cv::Mat& page_rgb,
        const QString& page_key,
        PageAnalysisResult& out,
        const BackendProgressFn& progress);

    // Stage 2: inpaint masked pixels on a 3-channel RGB page in-place
    virtual BackendCallResult inpaint_page(
        cv::Mat& page_rgb,
        const cv::Mat& mask,
        InpaintEngine mode,
        const BackendProgressFn& progress) = 0;

    // Stage 2 (Full): PatchWiper watermarks + parallel CPU Solid / GPU LaMa -> Moebius clean + bubble geometry.
    // Optional out_applied_mask receives union of input cleaning mask and PatchWiper's cleaned mask (CV_8UC1).
    virtual BackendCallResult clean_page_full(
        cv::Mat& page_rgb,
        const cv::Mat& mask,
        const QString& page_key,
        InpaintEngine mode,
        std::vector<DetectedBubbleMeta>& inout_bubbles,
        const BackendProgressFn& progress,
        cv::Mat* out_applied_mask = nullptr);

    // Stage 3: translate OCR lines (Google Translate API / Placeholder, preserving user edits).
    virtual BackendCallResult translate_lines(
        const QStringList& source_lines,
        const QStringList& existing_translations,
        QStringList& out_translations,
        const BackendProgressFn& progress);

    // Stage-batched multi-page chapter pipeline (loads each TRT-RTX engine once per chunk, <4 GB VRAM).
    virtual BackendCallResult process_chapter_staged(
        const QStringList& filepaths,
        const QHash<QString, QStringList>& existing_translations_by_page,
        bool run_clean,
        bool run_translate,
        bool run_typeset,
        InpaintEngine mode,
        std::vector<ChapterPageOutput>& out_pages,
        const BackendProgressFn& progress);

    // Unload every model currently resident in VRAM
    virtual BackendCallResult free_vram() = 0;

    // Releases any RAM-cached per-page detection / Hi-SAM probability data.
    virtual void clear_page_cache() {}

    // Cooperative cancellation polled by long-running inference loops
    virtual void request_cancel() = 0;
    virtual void clear_cancel() = 0;
    virtual bool is_cancelled() const = 0;
};

// ==========================================================
// Disconnected fallback backend (used if GPU/runtime unavailable).
// ==========================================================
class stub_ai_backend final : public ai_backend {
public:
    stub_ai_backend() = default;
    ~stub_ai_backend() override = default;

    bool is_connected() const override;
    BackendStatus status() const override;
    BackendStatus refresh_models() override;
    QString status_bar_text() const override;

    BackendCallResult detect_text(
        const cv::Mat& page_rgb,
        cv::Mat& out_mask,
        const BackendProgressFn& progress) override;

    BackendCallResult inpaint_page(
        cv::Mat& page_rgb,
        const cv::Mat& mask,
        InpaintEngine mode,
        const BackendProgressFn& progress) override;

    BackendCallResult free_vram() override;

    void request_cancel() override;
    void clear_cancel() override;
    bool is_cancelled() const override;

private:
    std::atomic<bool> m_cancelled{ false };
};

#endif // CORE_PIPELINE_AI_BACKEND_H
