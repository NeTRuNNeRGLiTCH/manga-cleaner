#ifndef ENGINE_MODELS_MOEBIUS_RUNNER_H
#define ENGINE_MODELS_MOEBIUS_RUNNER_H

#include <QString>
#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>
#include <opencv2/opencv.hpp>

#include "src/engine/openvino_runtime.h"
#include "src/engine/trt_rtx_runtime.h"

namespace axis_engine {

struct MoebiusRegion {
    cv::Rect bbox;
    int steps = 20;
};

struct MoebiusPageJob {
    cv::Mat* page_rgb = nullptr;        // CV_8UC3 RGB modified in-place
    const cv::Mat* full_mask = nullptr; // CV_8UC1 binary page mask
    std::vector<MoebiusRegion> regions;
};

// Strict B=1 TensorRT-RTX Moebius diffusion inpainting runner (VAE Encoder + UNet DDIM + VAE Decoder).
// Always runs in staged low-VRAM mode (loads/unloads each sub-engine per stage, < 0.65 GiB peak VRAM).
class MoebiusRunner {
public:
    MoebiusRunner();
    ~MoebiusRunner() { unload(); }

    MoebiusRunner(const MoebiusRunner&) = delete;
    MoebiusRunner& operator=(const MoebiusRunner&) = delete;

    void set_backend(InferenceBackendKind kind) noexcept {
        if (kind != m_backend_kind) {
            unload();
            m_backend_kind = kind;
        }
    }
    InferenceBackendKind backend() const noexcept { return m_backend_kind; }

    // Staged sub-engine loading is enabled by default (and enforced in load()) to guarantee < 4 GB VRAM.
    void set_staged_vram_mode(bool enabled) noexcept { m_staged_mode = enabled; }
    bool staged_vram_mode() const noexcept { return m_staged_mode; }

    // Verifies availability of all 3 Moebius engines in staged mode.
    bool load(bool use_jit_cache = true, QString* err = nullptr);

    // Releases all engines and GPU buffers immediately.
    void unload() noexcept;

    bool is_loaded() const noexcept;
    bool is_vae_encoder_loaded() const noexcept { return m_vae_enc_loaded.load(std::memory_order_acquire); }
    bool is_unet_loaded() const noexcept { return m_unet_loaded.load(std::memory_order_acquire); }
    bool is_vae_decoder_loaded() const noexcept { return m_vae_dec_loaded.load(std::memory_order_acquire); }
    bool has_resident_engine() const noexcept {
        return is_vae_encoder_loaded() || is_unet_loaded() || is_vae_decoder_loaded();
    }

    // Runs one native 512x512 diffusion inpaint crop (RGB CV_8UC3 + binary mask CV_8UC1 -> RGB CV_8UC3).
    // Output is the raw decoded 512x512 RGB image (caller applies feathered compositing onto page_rgb).
    bool run_crop_512(
        const cv::Mat& crop_rgb_512,
        const cv::Mat& crop_mask_512,
        cv::Mat& out_rgb_512,
        int num_steps = 20,
        int seed = -1,
        bool apply_morph_close = true,
        const std::function<void(int, int)>& on_step = nullptr,
        QString* err = nullptr);

    // Chunk-batched multi-page cleaner: plans packed 512x512 windows & large-region tiles
    // across ALL pages in `jobs`, then runs staged sub-engines ONCE per wave
    // (vae_encoder all -> unload -> unet all -> unload -> vae_decoder all -> unload),
    // eliminating per-page sub-engine reloads while keeping peak VRAM < 0.65 GiB.
    bool clean_pages_batch(
        std::vector<MoebiusPageJob>& jobs,
        int seed = -1,
        const std::function<void(int, int)>& on_progress = nullptr,
        QString* err = nullptr);

    // Cleans Moebius-routed regions on page_rgb (CV_8UC3 RGB) in-place with per-region adaptive steps.
    // Applies sigma=2.5 px Gaussian feathered paste.
    bool clean_regions(
        cv::Mat& page_rgb,
        const cv::Mat& full_mask,
        const std::vector<MoebiusRegion>& regions,
        int seed = -1,
        const std::function<void(int, int)>& on_progress = nullptr,
        QString* err = nullptr);

    // Convenience overload accepting plain cv::Rect regions with uniform num_steps.
    bool clean_regions(
        cv::Mat& page_rgb,
        const cv::Mat& full_mask,
        const std::vector<cv::Rect>& region_bboxes,
        int num_steps = 20,
        int seed = -1,
        const std::function<void(int, int)>& on_progress = nullptr,
        QString* err = nullptr);

private:
    static constexpr int kTileSize = 512;
    static constexpr int kLatentSize = 64;
    static constexpr int kContextMargin = 48;
    static constexpr int kMaxPackedSpan = kTileSize - 2 * kContextMargin; // 416 px
    static constexpr int kLargeRegionThresh = 448;
    static constexpr int kTileStride = 384;
    static constexpr int kFeatherWidth = 48;

    static constexpr int kNumTrainTimesteps = 1000;
    static constexpr double kBetaStart = 0.00085;
    static constexpr double kBetaEnd = 0.012;
    static constexpr float kStrength = 0.99f;
    static constexpr float kGuidanceScale = 2.0f;
    static constexpr float kNoiseOffset = 0.0357f;
    static constexpr float kPasteFeatherSigma = 2.5f;

    static constexpr size_t kImgElems = 3u * kTileSize * kTileSize;
    static constexpr size_t kLatentElems = 4u * kLatentSize * kLatentSize;
    static constexpr size_t kMaskLatentElems = 1u * kLatentSize * kLatentSize;
    static constexpr size_t kUnetSampleElems = 9u * kLatentSize * kLatentSize;

    void init_ddim_schedule();

    bool load_vae_encoder(QString* err);
    bool load_unet(QString* err);
    bool load_vae_decoder(QString* err);
    void unload_vae_encoder() noexcept;
    void unload_unet() noexcept;
    void unload_vae_decoder() noexcept;

    bool encode_image_and_masked(
        const cv::Mat& crop_rgb_512,
        const cv::Mat& working_mask_512,
        std::vector<float>& out_latents_fp32,
        std::vector<uint16_t>& out_masked_latents_fp16,
        std::vector<uint16_t>& out_mask64_fp16,
        QString* err);

    bool denoise_latents(
        const std::vector<float>& orig_latents_fp32,
        const std::vector<uint16_t>& masked_latents_fp16,
        const std::vector<uint16_t>& mask64_fp16,
        int num_steps,
        int seed,
        std::vector<uint16_t>& out_final_latents_fp16,
        const std::function<void(int, int)>& on_step,
        QString* err);

    bool decode_latents(
        const std::vector<uint16_t>& final_latents_fp16,
        cv::Mat& out_rgb_512,
        QString* err);

    std::array<double, kNumTrainTimesteps> m_alphas_cumprod{};

    InferenceBackendKind m_backend_kind = InferenceBackendKind::TensorRtRtx;
    bool m_use_jit_cache = true;
    bool m_staged_mode = true;
    std::atomic<bool> m_staged_ready{ false };
    std::atomic<bool> m_vae_enc_loaded{ false };
    std::atomic<bool> m_unet_loaded{ false };
    std::atomic<bool> m_vae_dec_loaded{ false };

    std::unique_ptr<TrtEngine> m_vae_encoder;
    std::unique_ptr<TrtEngine> m_unet;
    std::unique_ptr<TrtEngine> m_vae_decoder;
    std::unique_ptr<OvEngine> m_ov_vae_encoder;
    std::unique_ptr<OvEngine> m_ov_unet;
    std::unique_ptr<OvEngine> m_ov_vae_decoder;

    // Reusable static GPU buffers (constant pointers for CUDA Graph replay).
    GpuBuffer m_gpu_vae_in;
    GpuBuffer m_gpu_vae_latents;
    GpuBuffer m_gpu_unet_sample;
    GpuBuffer m_gpu_timestep;
    GpuBuffer m_gpu_tokens;
    GpuBuffer m_gpu_noise_pred;
    GpuBuffer m_gpu_dec_in;
    GpuBuffer m_gpu_dec_out;

    // Reusable host staging buffers.
    std::vector<uint16_t> m_host_vae_in;
    std::vector<uint16_t> m_host_vae_out;
    std::vector<uint16_t> m_host_unet_sample;
    std::vector<uint16_t> m_host_eps_uncond;
    std::vector<uint16_t> m_host_eps_cond;
    std::vector<float> m_host_noisy;
    std::vector<uint16_t> m_host_dec_out;
};

} // namespace axis_engine

#endif // ENGINE_MODELS_MOEBIUS_RUNNER_H
