#ifndef ENGINE_TRT_RTX_BACKEND_H
#define ENGINE_TRT_RTX_BACKEND_H

#include "src/core/pipeline/ai_backend.h"
#include "src/engine/models/hisam_runner.h"
#include "src/engine/models/lama_runner.h"
#include "src/engine/models/moebius_runner.h"
#include "src/engine/models/ocr_runner.h"
#include "src/engine/models/patchwiper_runner.h"
#include "src/engine/models/rfdetr_runner.h"

#include <QString>
#include <atomic>
#include <deque>
#include <mutex>

namespace axis_engine {

// ==========================================================
// Unified TensorRT-RTX 1.8.2 + Hybrid CPU/GPU Scanlation Backend
//
// Strict < 4 GB peak VRAM & <= 1 GB idle VRAM guarantee
// (Turing SM75 / Ampere SM86 / Ada SM89 / Blackwell SM120):
//   - Only one heavy GPU stage stays resident at a time.
//   - Moebius always runs in staged sub-engine mode (< 0.65 GB peak).
//   - LaMa (~0.24 GB) stays warmly resident when idle (total <= 1.0 GB)
//     so repeated Clean Page passes run in ~35 ms; Free VRAM unloads
//     everything and trims CUDA mempool + graph pool back to OS.
//   - 3-tier cleaning: CPU Solid runs asynchronously in parallel with
//     GPU LaMa -> Moebius.
// ==========================================================
class TrtRtxBackend final : public ai_backend {
public:
    explicit TrtRtxBackend(const QString& app_dir);
    ~TrtRtxBackend() override;

    bool is_connected() const override;
    BackendStatus status() const override;
    BackendStatus refresh_models() override;
    QString status_bar_text() const override;

    BackendCallResult detect_text(
        const cv::Mat& page_rgb,
        cv::Mat& out_mask,
        const BackendProgressFn& progress) override;

    BackendCallResult detect_masks_only(
        const cv::Mat& page_rgb,
        const QString& page_key,
        PageAnalysisResult& out,
        const BackendProgressFn& progress) override;

    bool has_detected_page(const QString& page_key) const override;

    BackendCallResult run_ocr_and_geometry(
        const cv::Mat& orig_rgb,
        const cv::Mat& cleaned_rgb,
        const QString& page_key,
        std::vector<DetectedBubbleMeta>& out_bubbles,
        const BackendProgressFn& progress) override;

    BackendCallResult detect_and_ocr(
        const cv::Mat& page_rgb,
        const QString& page_key,
        PageAnalysisResult& out,
        const BackendProgressFn& progress) override;

    BackendCallResult inpaint_page(
        cv::Mat& page_rgb,
        const cv::Mat& mask,
        InpaintEngine mode,
        const BackendProgressFn& progress) override;

    BackendCallResult clean_page_full(
        cv::Mat& page_rgb,
        const cv::Mat& mask,
        const QString& page_key,
        InpaintEngine mode,
        std::vector<DetectedBubbleMeta>& inout_bubbles,
        const BackendProgressFn& progress,
        cv::Mat* out_applied_mask = nullptr) override;

    BackendCallResult process_chapter_staged(
        const QStringList& filepaths,
        const QHash<QString, QStringList>& existing_translations_by_page,
        bool run_clean,
        bool run_translate,
        bool run_typeset,
        InpaintEngine mode,
        std::vector<ChapterPageOutput>& out_pages,
        const BackendProgressFn& progress) override;

    BackendCallResult free_vram() override;
    void clear_page_cache() override;

    void request_cancel() override;
    void clear_cancel() override;
    bool is_cancelled() const override;

private:
    struct CachedPageContext {
        QString page_key;
        cv::Size image_size;
        RfDetrResult dets;
        cv::Mat raw_prob_u8;      // Compact CV_8UC1 quantized round(raw_prob * 255) (4x less RAM)
        cv::Mat raw_hisam_mask;   // CV_8UC1 pre-dilation gated stroke mask
        std::vector<DetectedBubbleMeta> bubbles;
        bool has_detected = false;
        bool watermarks_cleaned = false;
    };

    void unload_heavy_engines_locked() noexcept;
    void prepare_for_heavy_stage_locked() noexcept;
    void enforce_idle_vram_budget_locked() noexcept;
    void unload_all_engines_locked() noexcept;

    void cache_page_context(CachedPageContext ctx);
    bool find_cached_context(const QString& page_key, const cv::Size& size, CachedPageContext& out) const;
    void update_cached_bubbles(const QString& page_key, const std::vector<DetectedBubbleMeta>& bubbles);
    void update_cached_after_ocr_prune(
        const QString& page_key,
        const RfDetrResult& dets,
        const cv::Mat& raw_hisam_mask,
        const std::vector<DetectedBubbleMeta>& bubbles);
    void mark_watermarks_cleaned(const QString& page_key);

    BackendCallResult detect_masks_internal(
        const cv::Mat& page_rgb,
        const QString& page_key,
        PageAnalysisResult& out,
        cv::Mat* out_avg_logit,
        cv::Mat* out_raw_prob,
        RfDetrResult* out_dets,
        const BackendProgressFn& progress,
        bool force_include_rfdetr_sfx = false,
        bool compute_initial_dilation = true);

    static DetectedBubbleMeta build_bubble_meta(
        const RfDetrBox& box,
        const OcrStyleResult* ocr_opt);

    static cv::Mat decode_rgb_file(const QString& filepath);

    QString m_app_dir;
    std::atomic<bool> m_cancelled{ false };
    mutable std::mutex m_state_mutex;

    // Individual GPU runners (strictly loaded one heavy stage at a time).
    RfDetrRunner m_rfdetr;
    HisamRunner m_hisam;
    PatchWiperRunner m_patchwiper;
    OcrRunner m_ocr;
    LamaRunner m_lama;
    MoebiusRunner m_moebius;

    // Bounded LRU (max 12 pages) storing compact CV_8UC1 pre-dilation Hi-SAM probabilities,
    // RF-DETR boxes, and raw stroke masks so decoupled Detect Masks -> Clean Page -> OCR/Typeset
    // workflows share results with zero redundant GPU passes and low RAM footprint.
    static constexpr size_t kMaxCachedPages = 12;
    std::deque<CachedPageContext> m_page_cache;
};

} // namespace axis_engine

#endif // ENGINE_TRT_RTX_BACKEND_H
