#include "moebius_runner.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <random>
#include <vector>

#include "src/core/pipeline/task_queue.h"
#include "src/diagnostics/logger.h"

namespace axis_engine {
namespace {

constexpr size_t kImgPlaneElems = 512u * 512u;
constexpr size_t kLatentPlaneElems = 64u * 64u;

// Learned LCG category tokens (exact spec from assets/sm89_ada/docs/moebius.md).
constexpr int64_t kUncondTokens[10] = { 10, 11, 12, 13, 14, 15, 16, 17, 18, 19 };
constexpr int64_t kCondTokens[10] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9 };

bool has_dynamic_dim(const nvinfer1::Dims& d) noexcept {
    for (int i = 0; i < d.nbDims; ++i) {
        if (d.d[i] < 0) return true;
    }
    return false;
}

void extract_padded_crop_512(
    const cv::Mat& page_rgb,
    const cv::Mat& page_mask,
    int wx,
    int wy,
    cv::Mat& out_rgb_512,
    cv::Mat& out_mask_512,
    int& out_valid_w,
    int& out_valid_h)
{
    out_valid_w = std::min(512, page_rgb.cols - wx);
    out_valid_h = std::min(512, page_rgb.rows - wy);
    const cv::Rect valid_rect(wx, wy, out_valid_w, out_valid_h);

    const cv::Mat sub_rgb = page_rgb(valid_rect);
    const cv::Mat sub_mask = page_mask(valid_rect);

    const int pad_right = 512 - out_valid_w;
    const int pad_bottom = 512 - out_valid_h;

    if (pad_right == 0 && pad_bottom == 0) {
        out_rgb_512 = sub_rgb;
        out_mask_512 = sub_mask;
        return;
    }

    const int border_mode = (sub_rgb.rows >= 2 && sub_rgb.cols >= 2)
        ? cv::BORDER_REFLECT_101
        : cv::BORDER_REPLICATE;
    cv::copyMakeBorder(sub_rgb, out_rgb_512, 0, pad_bottom, 0, pad_right, border_mode);
    cv::copyMakeBorder(sub_mask, out_mask_512, 0, pad_bottom, 0, pad_right, cv::BORDER_CONSTANT, cv::Scalar(0));
}

// Closes tiny unmasked interior holes inside dense kanji/SFX strokes without expanding outer borders.
cv::Mat prepare_working_mask(const cv::Mat& raw_mask_512, bool apply_morph_close) {
    cv::Mat bin;
    cv::threshold(raw_mask_512, bin, 127.0, 255.0, cv::THRESH_BINARY);
    if (!apply_morph_close) {
        return bin;
    }
    cv::Mat kernel = cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(9, 9));
    cv::Mat closed;
    cv::morphologyEx(bin, closed, cv::MORPH_CLOSE, kernel);
    return closed;
}

std::vector<int> plan_tile_axis(int r0, int r1, int limit, int tile_size, int stride) {
    std::vector<int> coords;
    if (limit <= tile_size) {
        coords.push_back(0);
        return coords;
    }

    const int span = r1 - r0;
    if (span <= tile_size) {
        const int center = (r0 + r1) / 2;
        coords.push_back(std::clamp(center - tile_size / 2, 0, limit - tile_size));
        return coords;
    }

    const int max_origin = limit - tile_size;
    const int first = std::clamp(r0, 0, max_origin);
    const int last = std::clamp(r1 - tile_size, first, max_origin);

    for (int pos = first; pos < last; pos += stride) {
        coords.push_back(pos);
    }
    if (coords.empty() || coords.back() != last) {
        coords.push_back(last);
    }
    return coords;
}

void build_tile_weight_map(
    int valid_w,
    int valid_h,
    bool feather_left,
    bool feather_right,
    bool feather_top,
    bool feather_bottom,
    int feather_px,
    cv::Mat& out_weights)
{
    std::vector<float> wx(static_cast<size_t>(valid_w), 1.0f);
    std::vector<float> wy(static_cast<size_t>(valid_h), 1.0f);

    const float inv_f = 1.0f / static_cast<float>(std::max(1, feather_px));
    if (feather_left) {
        const int lim = std::min(valid_w, feather_px);
        for (int x = 0; x < lim; ++x) {
            wx[static_cast<size_t>(x)] = std::min(wx[static_cast<size_t>(x)], std::max(0.01f, static_cast<float>(x + 1) * inv_f));
        }
    }
    if (feather_right) {
        const int lim = std::min(valid_w, feather_px);
        for (int i = 0; i < lim; ++i) {
            const int x = valid_w - 1 - i;
            wx[static_cast<size_t>(x)] = std::min(wx[static_cast<size_t>(x)], std::max(0.01f, static_cast<float>(i + 1) * inv_f));
        }
    }
    if (feather_top) {
        const int lim = std::min(valid_h, feather_px);
        for (int y = 0; y < lim; ++y) {
            wy[static_cast<size_t>(y)] = std::min(wy[static_cast<size_t>(y)], std::max(0.01f, static_cast<float>(y + 1) * inv_f));
        }
    }
    if (feather_bottom) {
        const int lim = std::min(valid_h, feather_px);
        for (int i = 0; i < lim; ++i) {
            const int y = valid_h - 1 - i;
            wy[static_cast<size_t>(y)] = std::min(wy[static_cast<size_t>(y)], std::max(0.01f, static_cast<float>(i + 1) * inv_f));
        }
    }

    out_weights.create(valid_h, valid_w, CV_32FC1);
    for (int y = 0; y < valid_h; ++y) {
        float* wp = out_weights.ptr<float>(y);
        const float vy = wy[static_cast<size_t>(y)];
        for (int x = 0; x < valid_w; ++x) {
            wp[x] = vy * wx[static_cast<size_t>(x)];
        }
    }
}

// Soft Gaussian feathered paste (sigma = 2.5 px on binary target mask) preserving 100%
// untouched original artwork outside the masked region.
void feathered_paste_onto_page(
    cv::Mat& page_rgb,
    const cv::Mat& gen_roi_rgb,
    const cv::Mat& target_mask_roi,
    const cv::Rect& page_rect,
    float sigma)
{
    if (cv::countNonZero(target_mask_roi) == 0) return;

    cv::Mat mask_f;
    target_mask_roi.convertTo(mask_f, CV_32FC1, 1.0 / 255.0);

    cv::Mat alpha;
    cv::GaussianBlur(mask_f, alpha, cv::Size(0, 0), static_cast<double>(sigma), static_cast<double>(sigma), cv::BORDER_REPLICATE);

    for (int y = 0; y < page_rect.height; ++y) {
        cv::Vec3b* dp = page_rgb.ptr<cv::Vec3b>(page_rect.y + y) + page_rect.x;
        const cv::Vec3b* gp = gen_roi_rgb.ptr<cv::Vec3b>(y);
        const float* ap = alpha.ptr<float>(y);

        for (int x = 0; x < page_rect.width; ++x) {
            const float a = std::clamp(ap[x], 0.0f, 1.0f);
            if (a <= 0.001f) continue;
            if (a >= 0.999f) {
                dp[x] = gp[x];
                continue;
            }
            const float inv_a = 1.0f - a;
            for (int c = 0; c < 3; ++c) {
                const float v = static_cast<float>(gp[x][c]) * a + static_cast<float>(dp[x][c]) * inv_a;
                dp[x][c] = static_cast<uint8_t>(std::clamp(static_cast<int>(v + 0.5f), 0, 255));
            }
        }
    }
}

} // namespace

MoebiusRunner::MoebiusRunner() {
    init_ddim_schedule();
}

void MoebiusRunner::init_ddim_schedule() {
    const double sqrt_start = std::sqrt(kBetaStart);
    const double sqrt_end = std::sqrt(kBetaEnd);
    double cumprod = 1.0;

    for (int i = 0; i < kNumTrainTimesteps; ++i) {
        const double frac = static_cast<double>(i) / static_cast<double>(kNumTrainTimesteps - 1);
        const double b = sqrt_start + (sqrt_end - sqrt_start) * frac;
        const double beta = b * b;
        cumprod *= (1.0 - beta);
        m_alphas_cumprod[static_cast<size_t>(i)] = cumprod;
    }
}

bool MoebiusRunner::is_loaded() const noexcept {
    if (m_staged_mode) {
        return m_staged_ready.load(std::memory_order_acquire);
    }
    return is_vae_encoder_loaded() && is_unet_loaded() && is_vae_decoder_loaded();
}

bool MoebiusRunner::load_vae_encoder(QString* err) {
    if (m_backend_kind == InferenceBackendKind::OpenVino) {
        if (m_ov_vae_encoder && m_ov_vae_encoder->is_loaded()) {
            return true;
        }
        m_ov_vae_encoder = OpenVinoRuntime::instance().load_engine(
            QStringLiteral("moebius_vae_encoder"),
            QStringLiteral("vae_encoder.xml"),
            OvModelRole::DefaultCNN,
            err);
        if (!m_ov_vae_encoder || !m_ov_vae_encoder->is_loaded()) {
            m_ov_vae_encoder.reset();
            return false;
        }
        m_host_vae_in.resize(kImgElems);
        m_host_vae_out.resize(kLatentElems);
        m_vae_enc_loaded.store(true, std::memory_order_release);
        return true;
    }

    if (m_vae_encoder && m_vae_encoder->is_loaded()) {
        return true;
    }
    m_vae_encoder = TrtRtxRuntime::instance().load_engine(
        "moebius_vae_encoder",
        "vae_encoder.trt",
        /*enable_cuda_graph=*/false,
        m_use_jit_cache,
        err);
    if (!m_vae_encoder || !m_vae_encoder->is_loaded()) {
        m_vae_encoder.reset();
        return false;
    }

    if (!m_gpu_vae_in.ensure(kImgElems * sizeof(uint16_t)) ||
        !m_gpu_vae_latents.ensure(kLatentElems * sizeof(uint16_t))) {
        const QString msg = "MoebiusRunner: failed to allocate VAE encoder GPU buffers";
        LOG_ERROR(msg);
        if (err) *err = msg;
        unload_vae_encoder();
        return false;
    }

    const nvinfer1::Dims s = m_vae_encoder->get_tensor_shape("sample");
    if (has_dynamic_dim(s)) {
        nvinfer1::Dims d{};
        d.nbDims = 4;
        d.d[0] = 1;
        d.d[1] = 3;
        d.d[2] = kTileSize;
        d.d[3] = kTileSize;
        if (!m_vae_encoder->set_input_shape("sample", d)) {
            if (err) *err = "MoebiusRunner: set_input_shape('sample') failed for vae_encoder";
            unload_vae_encoder();
            return false;
        }
    }

    if (!m_vae_encoder->set_tensor_address("sample", m_gpu_vae_in.data()) ||
        !m_vae_encoder->set_tensor_address("latents", m_gpu_vae_latents.data())) {
        const QString msg = "MoebiusRunner: failed to bind vae_encoder tensors";
        LOG_ERROR(msg);
        if (err) *err = msg;
        unload_vae_encoder();
        return false;
    }

    m_host_vae_in.resize(kImgElems);
    m_host_vae_out.resize(kLatentElems);
    m_vae_enc_loaded.store(true, std::memory_order_release);
    return true;
}

bool MoebiusRunner::load_unet(QString* err) {
    if (m_backend_kind == InferenceBackendKind::OpenVino) {
        if (m_ov_unet && m_ov_unet->is_loaded()) {
            return true;
        }
        m_ov_unet = OpenVinoRuntime::instance().load_engine(
            QStringLiteral("moebius_unet"),
            QStringLiteral("moebius_unet.xml"),
            OvModelRole::DefaultCNN,
            err);
        if (!m_ov_unet || !m_ov_unet->is_loaded()) {
            m_ov_unet.reset();
            return false;
        }
        m_host_unet_sample.resize(kUnetSampleElems);
        m_host_eps_uncond.resize(kLatentElems);
        m_host_eps_cond.resize(kLatentElems);
        m_host_noisy.resize(kLatentElems);
        m_unet_loaded.store(true, std::memory_order_release);
        return true;
    }

    if (m_unet && m_unet->is_loaded()) {
        return true;
    }
    m_unet = TrtRtxRuntime::instance().load_engine(
        "moebius_unet",
        "moebius_unet.trt",
        /*enable_cuda_graph=*/false,
        m_use_jit_cache,
        err);
    if (!m_unet || !m_unet->is_loaded()) {
        m_unet.reset();
        return false;
    }

    if (!m_gpu_unet_sample.ensure(kUnetSampleElems * sizeof(uint16_t)) ||
        !m_gpu_timestep.ensure(sizeof(int64_t)) ||
        !m_gpu_tokens.ensure(10u * sizeof(int64_t)) ||
        !m_gpu_noise_pred.ensure(kLatentElems * sizeof(uint16_t))) {
        const QString msg = "MoebiusRunner: failed to allocate UNet GPU buffers";
        LOG_ERROR(msg);
        if (err) *err = msg;
        unload_unet();
        return false;
    }

    if (has_dynamic_dim(m_unet->get_tensor_shape("sample"))) {
        nvinfer1::Dims d{};
        d.nbDims = 4;
        d.d[0] = 1;
        d.d[1] = 9;
        d.d[2] = kLatentSize;
        d.d[3] = kLatentSize;
        if (!m_unet->set_input_shape("sample", d)) {
            if (err) *err = "MoebiusRunner: set_input_shape('sample') failed for moebius_unet";
            unload_unet();
            return false;
        }
    }
    if (has_dynamic_dim(m_unet->get_tensor_shape("timestep"))) {
        nvinfer1::Dims d{};
        d.nbDims = 1;
        d.d[0] = 1;
        if (!m_unet->set_input_shape("timestep", d)) {
            if (err) *err = "MoebiusRunner: set_input_shape('timestep') failed for moebius_unet";
            unload_unet();
            return false;
        }
    }
    if (has_dynamic_dim(m_unet->get_tensor_shape("category_tokens"))) {
        nvinfer1::Dims d{};
        d.nbDims = 2;
        d.d[0] = 1;
        d.d[1] = 10;
        if (!m_unet->set_input_shape("category_tokens", d)) {
            if (err) *err = "MoebiusRunner: set_input_shape('category_tokens') failed for moebius_unet";
            unload_unet();
            return false;
        }
    }

    if (!m_unet->set_tensor_address("sample", m_gpu_unet_sample.data()) ||
        !m_unet->set_tensor_address("timestep", m_gpu_timestep.data()) ||
        !m_unet->set_tensor_address("category_tokens", m_gpu_tokens.data()) ||
        !m_unet->set_tensor_address("noise_pred", m_gpu_noise_pred.data())) {
        const QString msg = "MoebiusRunner: failed to bind moebius_unet tensors";
        LOG_ERROR(msg);
        if (err) *err = msg;
        unload_unet();
        return false;
    }

    m_host_unet_sample.resize(kUnetSampleElems);
    m_host_eps_uncond.resize(kLatentElems);
    m_host_eps_cond.resize(kLatentElems);
    m_host_noisy.resize(kLatentElems);
    m_unet_loaded.store(true, std::memory_order_release);
    return true;
}

bool MoebiusRunner::load_vae_decoder(QString* err) {
    if (m_backend_kind == InferenceBackendKind::OpenVino) {
        if (m_ov_vae_decoder && m_ov_vae_decoder->is_loaded()) {
            return true;
        }
        m_ov_vae_decoder = OpenVinoRuntime::instance().load_engine(
            QStringLiteral("moebius_vae_decoder"),
            QStringLiteral("vae_decoder.xml"),
            OvModelRole::DefaultCNN,
            err);
        if (!m_ov_vae_decoder || !m_ov_vae_decoder->is_loaded()) {
            m_ov_vae_decoder.reset();
            return false;
        }
        m_host_dec_out.resize(kImgElems);
        m_vae_dec_loaded.store(true, std::memory_order_release);
        return true;
    }

    if (m_vae_decoder && m_vae_decoder->is_loaded()) {
        return true;
    }
    m_vae_decoder = TrtRtxRuntime::instance().load_engine(
        "moebius_vae_decoder",
        "vae_decoder.trt",
        /*enable_cuda_graph=*/false,
        m_use_jit_cache,
        err);
    if (!m_vae_decoder || !m_vae_decoder->is_loaded()) {
        m_vae_decoder.reset();
        return false;
    }

    if (!m_gpu_dec_in.ensure(kLatentElems * sizeof(uint16_t)) ||
        !m_gpu_dec_out.ensure(kImgElems * sizeof(uint16_t))) {
        const QString msg = "MoebiusRunner: failed to allocate VAE decoder GPU buffers";
        LOG_ERROR(msg);
        if (err) *err = msg;
        unload_vae_decoder();
        return false;
    }

    if (has_dynamic_dim(m_vae_decoder->get_tensor_shape("latents"))) {
        nvinfer1::Dims d{};
        d.nbDims = 4;
        d.d[0] = 1;
        d.d[1] = 4;
        d.d[2] = kLatentSize;
        d.d[3] = kLatentSize;
        if (!m_vae_decoder->set_input_shape("latents", d)) {
            if (err) *err = "MoebiusRunner: set_input_shape('latents') failed for vae_decoder";
            unload_vae_decoder();
            return false;
        }
    }

    if (!m_vae_decoder->set_tensor_address("latents", m_gpu_dec_in.data()) ||
        !m_vae_decoder->set_tensor_address("sample", m_gpu_dec_out.data())) {
        const QString msg = "MoebiusRunner: failed to bind vae_decoder tensors";
        LOG_ERROR(msg);
        if (err) *err = msg;
        unload_vae_decoder();
        return false;
    }

    m_host_dec_out.resize(kImgElems);
    m_vae_dec_loaded.store(true, std::memory_order_release);
    return true;
}

void MoebiusRunner::unload_vae_encoder() noexcept {
    m_vae_enc_loaded.store(false, std::memory_order_release);
    if (m_ov_vae_encoder) {
        m_ov_vae_encoder->unload();
        m_ov_vae_encoder.reset();
    }
    // Free GPU I/O buffers before TrtEngine::unload() so trim_vram_pool() reclaims everything.
    m_gpu_vae_in.free();
    m_gpu_vae_latents.free();
    if (m_vae_encoder) {
        m_vae_encoder->save_cache_if_dirty();
        m_vae_encoder->unload();
        m_vae_encoder.reset();
    }
}

void MoebiusRunner::unload_unet() noexcept {
    m_unet_loaded.store(false, std::memory_order_release);
    if (m_ov_unet) {
        m_ov_unet->unload();
        m_ov_unet.reset();
    }
    m_gpu_unet_sample.free();
    m_gpu_timestep.free();
    m_gpu_tokens.free();
    m_gpu_noise_pred.free();
    if (m_unet) {
        m_unet->save_cache_if_dirty();
        m_unet->unload();
        m_unet.reset();
    }
}

void MoebiusRunner::unload_vae_decoder() noexcept {
    m_vae_dec_loaded.store(false, std::memory_order_release);
    if (m_ov_vae_decoder) {
        m_ov_vae_decoder->unload();
        m_ov_vae_decoder.reset();
    }
    m_gpu_dec_in.free();
    m_gpu_dec_out.free();
    if (m_vae_decoder) {
        m_vae_decoder->save_cache_if_dirty();
        m_vae_decoder->unload();
        m_vae_decoder.reset();
    }
}

bool MoebiusRunner::load(bool use_jit_cache, QString* err) {
    m_use_jit_cache = use_jit_cache;

    if (m_backend_kind == InferenceBackendKind::OpenVino) {
        const auto& ov = OpenVinoRuntime::instance();
        if (!ov.has_model_pair(QStringLiteral("vae_encoder.xml")) ||
            !ov.has_model_pair(QStringLiteral("moebius_unet.xml")) ||
            !ov.has_model_pair(QStringLiteral("vae_decoder.xml"))) {
            const QString msg = "MoebiusRunner (OpenVINO): missing one or more Moebius IR models (vae_encoder, moebius_unet, vae_decoder)";
            LOG_ERROR(msg);
            if (err) *err = msg;
            return false;
        }
    }
    else {
        auto& rt = TrtRtxRuntime::instance();
        if (!rt.has_model_file("vae_encoder.trt") ||
            !rt.has_model_file("moebius_unet.trt") ||
            !rt.has_model_file("vae_decoder.trt")) {
            const QString msg = "MoebiusRunner: missing one or more Moebius .trt engines (vae_encoder, moebius_unet, vae_decoder)";
            LOG_ERROR(msg);
            if (err) *err = msg;
            return false;
        }
    }

    // Always enforce staged sub-engine loading so vae_encoder, moebius_unet, and vae_decoder
    // are NEVER held simultaneously in VRAM (< 0.65 GiB peak Moebius VRAM).
    m_staged_mode = true;
    unload_vae_encoder();
    unload_unet();
    unload_vae_decoder();
    m_staged_ready.store(true, std::memory_order_release);
    LOG_INFO("MoebiusRunner ready in staged low-VRAM mode");
    return true;
}

void MoebiusRunner::unload() noexcept {
    m_staged_ready.store(false, std::memory_order_release);
    unload_vae_encoder();
    unload_unet();
    unload_vae_decoder();
    m_host_vae_in.clear();
    m_host_vae_in.shrink_to_fit();
    m_host_vae_out.clear();
    m_host_vae_out.shrink_to_fit();
    m_host_unet_sample.clear();
    m_host_unet_sample.shrink_to_fit();
    m_host_eps_uncond.clear();
    m_host_eps_uncond.shrink_to_fit();
    m_host_eps_cond.clear();
    m_host_eps_cond.shrink_to_fit();
    m_host_noisy.clear();
    m_host_noisy.shrink_to_fit();
    m_host_dec_out.clear();
    m_host_dec_out.shrink_to_fit();
}

bool MoebiusRunner::encode_image_and_masked(
    const cv::Mat& crop_rgb_512,
    const cv::Mat& working_mask_512,
    std::vector<float>& out_latents_fp32,
    std::vector<uint16_t>& out_masked_latents_fp16,
    std::vector<uint16_t>& out_mask64_fp16,
    QString* err)
{
    const bool use_ov = (m_backend_kind == InferenceBackendKind::OpenVino);
    if (use_ov) {
        if (!m_ov_vae_encoder || !m_ov_vae_encoder->is_loaded()) {
            if (err) *err = "MoebiusRunner (OpenVINO): vae_encoder is not loaded";
            return false;
        }
    }
    else {
        if (!m_vae_encoder || !m_vae_encoder->is_loaded()) {
            if (err) *err = "MoebiusRunner: vae_encoder is not loaded";
            return false;
        }
    }

    // 1. Pack img_f = (crop_rgb / 255.0) * 2.0 - 1.0 as NCHW FP16 and run B=1 vae_encoder.
    uint16_t* dst_r = m_host_vae_in.data();
    uint16_t* dst_g = dst_r + kImgPlaneElems;
    uint16_t* dst_b = dst_g + kImgPlaneElems;
    constexpr float kScale = 2.0f / 255.0f;

    for (int y = 0; y < kTileSize; ++y) {
        const cv::Vec3b* rp = crop_rgb_512.ptr<cv::Vec3b>(y);
        const size_t row_off = static_cast<size_t>(y) * static_cast<size_t>(kTileSize);
        for (int x = 0; x < kTileSize; ++x) {
            const size_t idx = row_off + static_cast<size_t>(x);
            dst_r[idx] = float_to_half(static_cast<float>(rp[x][0]) * kScale - 1.0f);
            dst_g[idx] = float_to_half(static_cast<float>(rp[x][1]) * kScale - 1.0f);
            dst_b[idx] = float_to_half(static_cast<float>(rp[x][2]) * kScale - 1.0f);
        }
    }

    if (use_ov) {
        if (!m_ov_vae_encoder->set_input_host_ptr(
                "sample",
                ov_element_type_e::F16,
                { 1, 3, kTileSize, kTileSize },
                m_host_vae_in.data(),
                err) ||
            !m_ov_vae_encoder->infer(err)) {
            return false;
        }
        OvTensorHandle lat_t = m_ov_vae_encoder->get_output_tensor("latents", err);
        const size_t lat_bytes = kLatentElems * sizeof(uint16_t);
        if (!lat_t || !lat_t.data<const uint16_t>() || lat_t.byte_size() < lat_bytes) {
            if (err && err->isEmpty()) {
                *err = "MoebiusRunner (OpenVINO): invalid vae_encoder pass 1 latents tensor";
            }
            return false;
        }
        std::memcpy(m_host_vae_out.data(), lat_t.data<const uint16_t>(), lat_bytes);
    }
    else {
        cudaStream_t stream = m_vae_encoder->stream();
        if (!m_gpu_vae_in.upload_async(m_host_vae_in.data(), kImgElems * sizeof(uint16_t), stream) ||
            !m_vae_encoder->enqueue() ||
            !m_gpu_vae_latents.download_async(m_host_vae_out.data(), kLatentElems * sizeof(uint16_t), stream) ||
            !m_vae_encoder->sync()) {
            const QString msg = "MoebiusRunner: vae_encoder pass 1 (img_f) failed";
            LOG_ERROR(msg);
            if (err) *err = msg;
            return false;
        }
    }

    // Convert original latents to FP32 for DDIM scheduler math (0.13025 is ALREADY baked into vae_encoder!).
    out_latents_fp32.resize(kLatentElems);
    for (size_t i = 0; i < kLatentElems; ++i) {
        out_latents_fp32[i] = half_to_float(m_host_vae_out[i]);
    }

    // 2. Pack masked_img = img_f * (1.0 - mask_bin) (zeros out masked pixels to 0.0 in [-1, 1] space).
    const uint16_t kHalfZero = float_to_half(0.0f);
    for (int y = 0; y < kTileSize; ++y) {
        const uint8_t* mp = working_mask_512.ptr<uint8_t>(y);
        const size_t row_off = static_cast<size_t>(y) * static_cast<size_t>(kTileSize);
        for (int x = 0; x < kTileSize; ++x) {
            if (mp[x] >= 128) {
                const size_t idx = row_off + static_cast<size_t>(x);
                dst_r[idx] = kHalfZero;
                dst_g[idx] = kHalfZero;
                dst_b[idx] = kHalfZero;
            }
        }
    }

    if (use_ov) {
        if (!m_ov_vae_encoder->set_input_host_ptr(
                "sample",
                ov_element_type_e::F16,
                { 1, 3, kTileSize, kTileSize },
                m_host_vae_in.data(),
                err) ||
            !m_ov_vae_encoder->infer(err)) {
            return false;
        }
        OvTensorHandle lat_t = m_ov_vae_encoder->get_output_tensor("latents", err);
        const size_t lat_bytes = kLatentElems * sizeof(uint16_t);
        if (!lat_t || !lat_t.data<const uint16_t>() || lat_t.byte_size() < lat_bytes) {
            if (err && err->isEmpty()) {
                *err = "MoebiusRunner (OpenVINO): invalid vae_encoder pass 2 latents tensor";
            }
            return false;
        }
        std::memcpy(m_host_vae_out.data(), lat_t.data<const uint16_t>(), lat_bytes);
    }
    else {
        cudaStream_t stream = m_vae_encoder->stream();
        if (!m_gpu_vae_in.upload_async(m_host_vae_in.data(), kImgElems * sizeof(uint16_t), stream) ||
            !m_vae_encoder->enqueue() ||
            !m_gpu_vae_latents.download_async(m_host_vae_out.data(), kLatentElems * sizeof(uint16_t), stream) ||
            !m_vae_encoder->sync()) {
            const QString msg = "MoebiusRunner: vae_encoder pass 2 (masked_img) failed";
            LOG_ERROR(msg);
            if (err) *err = msg;
            return false;
        }
    }

    out_masked_latents_fp16 = m_host_vae_out;

    // 3. Downsample binary mask 512 -> 64 via exact 8x8 max-pooling (preserves thin strokes!).
    out_mask64_fp16.resize(kMaskLatentElems);
    const uint16_t kHalfOne = float_to_half(1.0f);

    for (int by = 0; by < kLatentSize; ++by) {
        const int y0 = by * 8;
        for (int bx = 0; bx < kLatentSize; ++bx) {
            const int x0 = bx * 8;
            bool hit = false;
            for (int dy = 0; dy < 8 && !hit; ++dy) {
                const uint8_t* mp = working_mask_512.ptr<uint8_t>(y0 + dy) + x0;
                for (int dx = 0; dx < 8; ++dx) {
                    if (mp[dx] >= 128) {
                        hit = true;
                        break;
                    }
                }
            }
            out_mask64_fp16[static_cast<size_t>(by * kLatentSize + bx)] = hit ? kHalfOne : kHalfZero;
        }
    }

    return true;
}

bool MoebiusRunner::denoise_latents(
    const std::vector<float>& orig_latents_fp32,
    const std::vector<uint16_t>& masked_latents_fp16,
    const std::vector<uint16_t>& mask64_fp16,
    int num_steps,
    int seed,
    std::vector<uint16_t>& out_final_latents_fp16,
    const std::function<void(int, int)>& on_step,
    QString* err)
{
    const bool use_ov = (m_backend_kind == InferenceBackendKind::OpenVino);
    if (use_ov) {
        if (!m_ov_unet || !m_ov_unet->is_loaded()) {
            if (err) *err = "MoebiusRunner (OpenVINO): moebius_unet is not loaded";
            return false;
        }
    }
    else {
        if (!m_unet || !m_unet->is_loaded()) {
            if (err) *err = "MoebiusRunner: moebius_unet is not loaded";
            return false;
        }
    }

    // Build exact DDIM leading timestep schedule (strength = 0.99 skips index 0 -> num_steps - 1 active steps).
    const int steps = std::clamp(num_steps, 4, 80);
    const int step_ratio = kNumTrainTimesteps / steps;

    std::vector<int> all_timesteps;
    all_timesteps.reserve(static_cast<size_t>(steps));
    for (int k = steps - 1; k >= 0; --k) {
        all_timesteps.push_back(k * step_ratio);
    }

    const int init_ts = std::min(static_cast<int>(static_cast<float>(steps) * kStrength), steps);
    const int t_start = std::clamp(steps - init_ts, 0, steps - 1);

    std::vector<int> active_timesteps(
        all_timesteps.begin() + static_cast<std::ptrdiff_t>(t_start),
        all_timesteps.end());

    // Initial Gaussian noise + channel-wise noise_offset (0.0357).
    uint32_t rng_seed = 0;
    if (seed >= 0) {
        rng_seed = static_cast<uint32_t>(seed);
    }
    else {
        std::random_device rd;
        rng_seed = rd();
    }
    std::mt19937 rng(rng_seed);
    std::normal_distribution<float> norm_dist(0.0f, 1.0f);

    const int t0 = active_timesteps.front();
    const float alpha_t0 = static_cast<float>(m_alphas_cumprod[static_cast<size_t>(t0)]);
    const float sqrt_alpha_t0 = std::sqrt(alpha_t0);
    const float sqrt_one_minus_alpha_t0 = std::sqrt(1.0f - alpha_t0);

    float chan_offset[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    for (int c = 0; c < 4; ++c) {
        chan_offset[c] = kNoiseOffset * norm_dist(rng);
    }

    m_host_noisy.resize(kLatentElems);
    for (int c = 0; c < 4; ++c) {
        const size_t base = static_cast<size_t>(c) * kLatentPlaneElems;
        const float off = chan_offset[c];
        for (size_t i = 0; i < kLatentPlaneElems; ++i) {
            const size_t idx = base + i;
            const float eps0 = norm_dist(rng) + off;
            m_host_noisy[idx] = sqrt_alpha_t0 * orig_latents_fp32[idx] + sqrt_one_minus_alpha_t0 * eps0;
        }
    }

    // Copy static conditioning channels [4] = mask_64 and [5..8] = masked_latents ONCE before the loop.
    std::memcpy(
        m_host_unet_sample.data() + 4u * kLatentPlaneElems,
        mask64_fp16.data(),
        kMaskLatentElems * sizeof(uint16_t));
    std::memcpy(
        m_host_unet_sample.data() + 5u * kLatentPlaneElems,
        masked_latents_fp16.data(),
        kLatentElems * sizeof(uint16_t));

    cudaStream_t stream = use_ov ? nullptr : m_unet->stream();
    const int total_steps = static_cast<int>(active_timesteps.size());

    for (int si = 0; si < total_steps; ++si) {
        if (task_cancel_requested()) {
            if (err) *err = "Cancelled";
            return false;
        }

        const int t = active_timesteps[static_cast<size_t>(si)];
        const int64_t t64 = static_cast<int64_t>(t);

        // Pack current noisy_latents into channels [0..3] as FP16.
        for (size_t i = 0; i < kLatentElems; ++i) {
            m_host_unet_sample[i] = float_to_half(m_host_noisy[i]);
        }

        if (use_ov) {
            const size_t lat_bytes = kLatentElems * sizeof(uint16_t);
            // Pass 1: unconditional [10..19]
            if (!m_ov_unet->set_input_host_ptr("sample", ov_element_type_e::F16, { 1, 9, kLatentSize, kLatentSize }, m_host_unet_sample.data(), err) ||
                !m_ov_unet->set_input_host_ptr("timestep", ov_element_type_e::I64, { 1 }, &t64, err) ||
                !m_ov_unet->set_input_host_ptr("category_tokens", ov_element_type_e::I64, { 1, 10 }, kUncondTokens, err) ||
                !m_ov_unet->infer(err)) {
                return false;
            }
            OvTensorHandle np_u = m_ov_unet->get_output_tensor("noise_pred", err);
            if (!np_u || !np_u.data<const uint16_t>() || np_u.byte_size() < lat_bytes) {
                if (err && err->isEmpty()) {
                    *err = QString("MoebiusRunner (OpenVINO): invalid uncond noise_pred at step %1").arg(si);
                }
                return false;
            }
            std::memcpy(m_host_eps_uncond.data(), np_u.data<const uint16_t>(), lat_bytes);

            // Pass 2: conditional [0..9] (reuses bound sample & timestep tensors)
            if (!m_ov_unet->set_input_host_ptr("category_tokens", ov_element_type_e::I64, { 1, 10 }, kCondTokens, err) ||
                !m_ov_unet->infer(err)) {
                return false;
            }
            OvTensorHandle np_c = m_ov_unet->get_output_tensor("noise_pred", err);
            if (!np_c || !np_c.data<const uint16_t>() || np_c.byte_size() < lat_bytes) {
                if (err && err->isEmpty()) {
                    *err = QString("MoebiusRunner (OpenVINO): invalid cond noise_pred at step %1").arg(si);
                }
                return false;
            }
            std::memcpy(m_host_eps_cond.data(), np_c.data<const uint16_t>(), lat_bytes);
        }
        else {
            // Queue BOTH B=1 CFG passes (uncond -> cond) on the same FIFO stream with a single sync!
            if (!m_gpu_unet_sample.upload_async(m_host_unet_sample.data(), kUnetSampleElems * sizeof(uint16_t), stream) ||
                !m_gpu_timestep.upload_async(&t64, sizeof(int64_t), stream) ||
                !m_gpu_tokens.upload_async(kUncondTokens, sizeof(kUncondTokens), stream) ||
                !m_unet->enqueue() ||
                !m_gpu_noise_pred.download_async(m_host_eps_uncond.data(), kLatentElems * sizeof(uint16_t), stream) ||
                !m_gpu_tokens.upload_async(kCondTokens, sizeof(kCondTokens), stream) ||
                !m_unet->enqueue() ||
                !m_gpu_noise_pred.download_async(m_host_eps_cond.data(), kLatentElems * sizeof(uint16_t), stream) ||
                !m_unet->sync()) {
                const QString msg = QString("MoebiusRunner: UNet DDIM step %1 (t=%2) failed").arg(si).arg(t);
                LOG_ERROR(msg);
                if (err) *err = msg;
                return false;
            }
        }

        // Exact CFG (guidance_scale = 2.0) + DDIM update (clip_sample = false, eta = 0) in FP32.
        const int prev_t = t - step_ratio;
        const float alpha_t = static_cast<float>(m_alphas_cumprod[static_cast<size_t>(t)]);
        const float alpha_prev = (prev_t >= 0) ? static_cast<float>(m_alphas_cumprod[static_cast<size_t>(prev_t)]) : 1.0f;
        const float sqrt_alpha_t = std::sqrt(alpha_t);
        const float sqrt_one_minus_alpha_t = std::sqrt(1.0f - alpha_t);
        const float sqrt_alpha_prev = std::sqrt(alpha_prev);
        const float sqrt_one_minus_alpha_prev = std::sqrt(1.0f - alpha_prev);

        for (size_t i = 0; i < kLatentElems; ++i) {
            const float eu = half_to_float(m_host_eps_uncond[i]);
            const float ec = half_to_float(m_host_eps_cond[i]);
            if (!std::isfinite(eu) || !std::isfinite(ec)) {
                continue;
            }
            const float eps = eu + kGuidanceScale * (ec - eu);
            const float pred_x0 = (m_host_noisy[i] - sqrt_one_minus_alpha_t * eps) / sqrt_alpha_t;
            const float next_val = sqrt_alpha_prev * pred_x0 + sqrt_one_minus_alpha_prev * eps;
            if (std::isfinite(next_val)) {
                m_host_noisy[i] = next_val;
            }
        }

        if (on_step) {
            on_step(si + 1, total_steps);
        }
    }

    out_final_latents_fp16.resize(kLatentElems);
    for (size_t i = 0; i < kLatentElems; ++i) {
        out_final_latents_fp16[i] = float_to_half(m_host_noisy[i]);
    }
    return true;
}

bool MoebiusRunner::decode_latents(
    const std::vector<uint16_t>& final_latents_fp16,
    cv::Mat& out_rgb_512,
    QString* err)
{
    // DO NOT divide by 0.13025 (already baked inside vae_decoder!).
    if (m_backend_kind == InferenceBackendKind::OpenVino) {
        if (!m_ov_vae_decoder || !m_ov_vae_decoder->is_loaded()) {
            if (err) *err = "MoebiusRunner (OpenVINO): vae_decoder is not loaded";
            return false;
        }
        if (!m_ov_vae_decoder->set_input_host_ptr(
                "latents",
                ov_element_type_e::F16,
                { 1, 4, kLatentSize, kLatentSize },
                final_latents_fp16.data(),
                err) ||
            !m_ov_vae_decoder->infer(err)) {
            return false;
        }
        OvTensorHandle dec_t = m_ov_vae_decoder->get_output_tensor("sample", err);
        const size_t img_bytes = kImgElems * sizeof(uint16_t);
        if (!dec_t || !dec_t.data<const uint16_t>() || dec_t.byte_size() < img_bytes) {
            if (err && err->isEmpty()) {
                *err = "MoebiusRunner (OpenVINO): invalid vae_decoder sample output tensor";
            }
            return false;
        }
        std::memcpy(m_host_dec_out.data(), dec_t.data<const uint16_t>(), img_bytes);
    }
    else {
        if (!m_vae_decoder || !m_vae_decoder->is_loaded()) {
            if (err) *err = "MoebiusRunner: vae_decoder is not loaded";
            return false;
        }

        cudaStream_t stream = m_vae_decoder->stream();
        if (!m_gpu_dec_in.upload_async(final_latents_fp16.data(), kLatentElems * sizeof(uint16_t), stream) ||
            !m_vae_decoder->enqueue() ||
            !m_gpu_dec_out.download_async(m_host_dec_out.data(), kImgElems * sizeof(uint16_t), stream) ||
            !m_vae_decoder->sync()) {
            const QString msg = "MoebiusRunner: vae_decoder execution failed";
            LOG_ERROR(msg);
            if (err) *err = msg;
            return false;
        }
    }

    out_rgb_512.create(kTileSize, kTileSize, CV_8UC3);
    const uint16_t* src_r = m_host_dec_out.data();
    const uint16_t* src_g = src_r + kImgPlaneElems;
    const uint16_t* src_b = src_g + kImgPlaneElems;

    for (int y = 0; y < kTileSize; ++y) {
        cv::Vec3b* op = out_rgb_512.ptr<cv::Vec3b>(y);
        const size_t row_off = static_cast<size_t>(y) * static_cast<size_t>(kTileSize);
        for (int x = 0; x < kTileSize; ++x) {
            const size_t idx = row_off + static_cast<size_t>(x);
            auto to_u8 = [](uint16_t h) noexcept -> uint8_t {
                const float f = half_to_float(h);
                if (!std::isfinite(f)) return 0;
                const float v = std::clamp((f + 1.0f) * 0.5f, 0.0f, 1.0f) * 255.0f;
                return static_cast<uint8_t>(std::clamp(static_cast<int>(v + 0.5f), 0, 255));
            };
            op[x][0] = to_u8(src_r[idx]);
            op[x][1] = to_u8(src_g[idx]);
            op[x][2] = to_u8(src_b[idx]);
        }
    }
    return true;
}

bool MoebiusRunner::run_crop_512(
    const cv::Mat& crop_rgb_512,
    const cv::Mat& crop_mask_512,
    cv::Mat& out_rgb_512,
    int num_steps,
    int seed,
    bool apply_morph_close,
    const std::function<void(int, int)>& on_step,
    QString* err)
{
    if (!is_loaded()) {
        if (err) *err = "MoebiusRunner::run_crop_512 called while not loaded";
        return false;
    }
    if (crop_rgb_512.cols != kTileSize || crop_rgb_512.rows != kTileSize || crop_rgb_512.type() != CV_8UC3) {
        if (err) *err = "MoebiusRunner::run_crop_512 expects 512x512 CV_8UC3 RGB input";
        return false;
    }
    if (crop_mask_512.cols != kTileSize || crop_mask_512.rows != kTileSize || crop_mask_512.type() != CV_8UC1) {
        if (err) *err = "MoebiusRunner::run_crop_512 expects 512x512 CV_8UC1 mask input";
        return false;
    }

    const cv::Mat working_mask = prepare_working_mask(crop_mask_512, apply_morph_close);

    std::vector<float> orig_latents_fp32;
    std::vector<uint16_t> masked_latents_fp16;
    std::vector<uint16_t> mask64_fp16;
    std::vector<uint16_t> final_latents_fp16;

    if (m_staged_mode) {
        if (!load_vae_encoder(err)) return false;
        const bool enc_ok = encode_image_and_masked(
            crop_rgb_512, working_mask, orig_latents_fp32, masked_latents_fp16, mask64_fp16, err);
        unload_vae_encoder();
        if (!enc_ok) return false;

        if (task_cancel_requested()) {
            if (err) *err = "Cancelled";
            return false;
        }

        if (!load_unet(err)) return false;
        const bool den_ok = denoise_latents(
            orig_latents_fp32, masked_latents_fp16, mask64_fp16, num_steps, seed, final_latents_fp16, on_step, err);
        unload_unet();
        if (!den_ok) return false;

        if (task_cancel_requested()) {
            if (err) *err = "Cancelled";
            return false;
        }

        if (!load_vae_decoder(err)) return false;
        const bool dec_ok = decode_latents(final_latents_fp16, out_rgb_512, err);
        unload_vae_decoder();
        return dec_ok;
    }

    if (!encode_image_and_masked(
            crop_rgb_512, working_mask, orig_latents_fp32, masked_latents_fp16, mask64_fp16, err)) {
        return false;
    }
    if (!denoise_latents(
            orig_latents_fp32, masked_latents_fp16, mask64_fp16, num_steps, seed, final_latents_fp16, on_step, err)) {
        return false;
    }
    return decode_latents(final_latents_fp16, out_rgb_512, err);
}

bool MoebiusRunner::clean_regions(
    cv::Mat& page_rgb,
    const cv::Mat& full_mask,
    const std::vector<cv::Rect>& region_bboxes,
    int num_steps,
    int seed,
    const std::function<void(int, int)>& on_progress,
    QString* err)
{
    std::vector<MoebiusRegion> specs;
    specs.reserve(region_bboxes.size());
    for (const auto& b : region_bboxes) {
        specs.push_back(MoebiusRegion{ b, num_steps });
    }
    return clean_regions(page_rgb, full_mask, specs, seed, on_progress, err);
}

bool MoebiusRunner::clean_regions(
    cv::Mat& page_rgb,
    const cv::Mat& full_mask,
    const std::vector<MoebiusRegion>& regions,
    int seed,
    const std::function<void(int, int)>& on_progress,
    QString* err)
{
    if (regions.empty()) {
        return true;
    }
    std::vector<MoebiusPageJob> jobs(1);
    jobs[0].page_rgb = &page_rgb;
    jobs[0].full_mask = &full_mask;
    jobs[0].regions = regions;
    return clean_pages_batch(jobs, seed, on_progress, err);
}

bool MoebiusRunner::clean_pages_batch(
    std::vector<MoebiusPageJob>& jobs,
    int seed,
    const std::function<void(int, int)>& on_progress,
    QString* err)
{
    if (jobs.empty()) {
        return true;
    }
    if (!is_loaded()) {
        if (err) *err = "MoebiusRunner::clean_pages_batch called while not loaded";
        return false;
    }

    struct PackedWindow {
        int wx = 0;
        int wy = 0;
        int valid_w = 0;
        int valid_h = 0;
        int steps = 20;
        std::vector<cv::Rect> member_boxes;
        bool done = false;
    };

    struct LargeTileJob {
        cv::Rect bbox;
        cv::Rect union_rect;
        int steps = 20;
        std::vector<int> xs;
        std::vector<int> ys;
        std::vector<cv::Point> active_tiles;
        bool done = false;
    };

    struct PagePlan {
        size_t job_idx = 0;
        int W = 0;
        int H = 0;
        cv::Mat remaining_mask;
        std::vector<PackedWindow> single_windows;
        std::vector<LargeTileJob> large_jobs;
    };

    std::vector<PagePlan> page_plans;
    page_plans.reserve(jobs.size());

    int total_work_steps = 0;

    for (size_t ji = 0; ji < jobs.size(); ++ji) {
        const MoebiusPageJob& job = jobs[ji];
        if (job.regions.empty()) continue;
        if (!job.page_rgb || job.page_rgb->empty() || job.page_rgb->type() != CV_8UC3 ||
            !job.full_mask || job.full_mask->empty() || job.full_mask->size() != job.page_rgb->size() ||
            job.full_mask->type() != CV_8UC1) {
            if (err) *err = "MoebiusRunner::clean_pages_batch received invalid page_rgb or full_mask";
            return false;
        }

        const int W = job.page_rgb->cols;
        const int H = job.page_rgb->rows;
        const cv::Rect page_bounds(0, 0, W, H);

        PagePlan pp;
        pp.job_idx = ji;
        pp.W = W;
        pp.H = H;
        cv::threshold(*job.full_mask, pp.remaining_mask, 127.0, 255.0, cv::THRESH_BINARY);

        std::vector<MoebiusRegion> packable;
        std::vector<MoebiusRegion> large_regions;
        packable.reserve(job.regions.size());

        for (const auto& reg : job.regions) {
            const cv::Rect b = reg.bbox & page_bounds;
            if (b.width <= 0 || b.height <= 0) continue;
            if (cv::countNonZero(pp.remaining_mask(b)) == 0) continue;
            MoebiusRegion clamped{ b, std::clamp(reg.steps, 4, 80) };
            if (b.width > kLargeRegionThresh || b.height > kLargeRegionThresh) {
                large_regions.push_back(clamped);
            }
            else {
                packable.push_back(clamped);
            }
        }

        if (packable.empty() && large_regions.empty()) {
            continue;
        }

        std::sort(packable.begin(), packable.end(), [](const MoebiusRegion& a, const MoebiusRegion& b) {
            const int strip_a = a.bbox.y / 256;
            const int strip_b = b.bbox.y / 256;
            if (strip_a != strip_b) return strip_a < strip_b;
            if (a.bbox.x != b.bbox.x) return a.bbox.x < b.bbox.x;
            return a.bbox.y < b.bbox.y;
        });

        // Pack nearby Moebius regions that fit inside 416x416 (>= 48 px margin) into shared 512x512 tiles.
        std::vector<uint8_t> visited(packable.size(), 0);
        for (size_t i = 0; i < packable.size(); ++i) {
            if (visited[i]) continue;
            visited[i] = 1;

            cv::Rect group_union = packable[i].bbox;
            int group_steps = packable[i].steps;
            std::vector<cv::Rect> members;
            members.push_back(packable[i].bbox);

            if (group_union.width <= kMaxPackedSpan && group_union.height <= kMaxPackedSpan) {
                for (;;) {
                    int best_j = -1;
                    double best_dist = std::numeric_limits<double>::max();
                    const double gcx = static_cast<double>(group_union.x) + static_cast<double>(group_union.width) * 0.5;
                    const double gcy = static_cast<double>(group_union.y) + static_cast<double>(group_union.height) * 0.5;

                    for (size_t j = 0; j < packable.size(); ++j) {
                        if (visited[j]) continue;
                        const cv::Rect cand = group_union | packable[j].bbox;
                        if (cand.width > kMaxPackedSpan || cand.height > kMaxPackedSpan) continue;

                        const double bcx = static_cast<double>(packable[j].bbox.x) + static_cast<double>(packable[j].bbox.width) * 0.5;
                        const double bcy = static_cast<double>(packable[j].bbox.y) + static_cast<double>(packable[j].bbox.height) * 0.5;
                        const double dx = bcx - gcx;
                        const double dy = bcy - gcy;
                        const double d2 = dx * dx + dy * dy;
                        if (d2 < best_dist) {
                            best_dist = d2;
                            best_j = static_cast<int>(j);
                        }
                    }

                    if (best_j < 0) break;
                    visited[static_cast<size_t>(best_j)] = 1;
                    group_union = group_union | packable[static_cast<size_t>(best_j)].bbox;
                    group_steps = std::max(group_steps, packable[static_cast<size_t>(best_j)].steps);
                    members.push_back(packable[static_cast<size_t>(best_j)].bbox);
                }
            }

            const int cx = group_union.x + group_union.width / 2;
            const int cy = group_union.y + group_union.height / 2;
            PackedWindow win;
            win.wx = (W > kTileSize) ? std::clamp(cx - kTileSize / 2, 0, W - kTileSize) : 0;
            win.wy = (H > kTileSize) ? std::clamp(cy - kTileSize / 2, 0, H - kTileSize) : 0;
            win.valid_w = std::min(kTileSize, W - win.wx);
            win.valid_h = std::min(kTileSize, H - win.wy);
            win.steps = group_steps;
            win.member_boxes = std::move(members);
            total_work_steps += std::max(1, win.steps - 1);
            pp.single_windows.push_back(std::move(win));
        }

        // Plan overlapping 512x512 tiles (stride 384) for any large region (> 448 px).
        for (const auto& lr : large_regions) {
            const int r_x0 = std::max(0, lr.bbox.x - kContextMargin);
            const int r_y0 = std::max(0, lr.bbox.y - kContextMargin);
            const int r_x1 = std::min(W, lr.bbox.x + lr.bbox.width + kContextMargin);
            const int r_y1 = std::min(H, lr.bbox.y + lr.bbox.height + kContextMargin);

            LargeTileJob ljob;
            ljob.bbox = lr.bbox;
            ljob.steps = lr.steps;
            ljob.xs = plan_tile_axis(r_x0, r_x1, W, kTileSize, kTileStride);
            ljob.ys = plan_tile_axis(r_y0, r_y1, H, kTileSize, kTileStride);

            const int ux0 = ljob.xs.front();
            const int uy0 = ljob.ys.front();
            const int ux1 = std::min(W, ljob.xs.back() + kTileSize);
            const int uy1 = std::min(H, ljob.ys.back() + kTileSize);
            ljob.union_rect = cv::Rect(ux0, uy0, ux1 - ux0, uy1 - uy0);

            for (int yi = 0; yi < static_cast<int>(ljob.ys.size()); ++yi) {
                for (int xi = 0; xi < static_cast<int>(ljob.xs.size()); ++xi) {
                    const int tx = ljob.xs[static_cast<size_t>(xi)];
                    const int ty = ljob.ys[static_cast<size_t>(yi)];
                    const cv::Rect tile_valid(tx, ty, std::min(kTileSize, W - tx), std::min(kTileSize, H - ty));
                    const cv::Rect inter = tile_valid & lr.bbox;
                    if (inter.width > 0 && inter.height > 0 && cv::countNonZero(pp.remaining_mask(inter)) > 0) {
                        ljob.active_tiles.emplace_back(xi, yi);
                    }
                }
            }

            if (!ljob.active_tiles.empty()) {
                total_work_steps += static_cast<int>(ljob.active_tiles.size()) * std::max(1, ljob.steps - 1);
                pp.large_jobs.push_back(std::move(ljob));
            }
        }

        if (!pp.single_windows.empty() || !pp.large_jobs.empty()) {
            page_plans.push_back(std::move(pp));
        }
    }

    if (page_plans.empty()) {
        return true;
    }

    auto build_window_paste_mask = [](const PackedWindow& win, const cv::Mat& working_crop_mask) -> cv::Mat {
        cv::Mat paste_mask = cv::Mat::zeros(win.valid_h, win.valid_w, CV_8UC1);
        const cv::Rect valid_rect(win.wx, win.wy, win.valid_w, win.valid_h);
        for (const auto& mb : win.member_boxes) {
            const cv::Rect sub = mb & valid_rect;
            if (sub.width <= 0 || sub.height <= 0) continue;
            const cv::Rect local_sub(sub.x - win.wx, sub.y - win.wy, sub.width, sub.height);
            working_crop_mask(local_sub).copyTo(paste_mask(local_sub));
        }
        return paste_mask;
    };

    auto clear_pasted_mask = [](cv::Mat& rem_mask, const PackedWindow& win) {
        const cv::Rect valid_rect(win.wx, win.wy, win.valid_w, win.valid_h);
        for (const auto& mb : win.member_boxes) {
            const cv::Rect sub = mb & valid_rect;
            if (sub.width <= 0 || sub.height <= 0) continue;
            rem_mask(sub).setTo(0);
        }
    };

    // Wave-batched chunk execution:
    // Each wave gathers non-overlapping tiles across ALL pages (so a typical chapter finishes
    // in 1 single wave: load vae_encoder 1x -> unload -> load unet 1x -> unload -> load vae_decoder 1x -> unload!).
    constexpr size_t kMaxWaveTiles = 96u;
    int completed_steps = 0;
    int global_tile_seq = 0;

    struct WaveTile {
        bool is_large = false;
        size_t plan_idx = 0;
        size_t item_idx = 0;  // window index or large_job index
        size_t acc_idx = 0;   // index into wave_large_accs when is_large
        int xi = 0;
        int yi = 0;
        int wx = 0;
        int wy = 0;
        int valid_w = 0;
        int valid_h = 0;
        int steps = 20;
        int tile_seed_offset = 0;

        cv::Mat paste_mask;
        std::vector<float> orig_latents_fp32;
        std::vector<uint16_t> masked_latents_fp16;
        std::vector<uint16_t> mask64_fp16;
        std::vector<uint16_t> final_latents_fp16;
    };

    struct WaveLargeAcc {
        size_t plan_idx = 0;
        size_t ljob_idx = 0;
        cv::Mat acc;
        cv::Mat wsum;
    };

    for (;;) {
        if (task_cancel_requested()) {
            if (err) *err = "Cancelled";
            return false;
        }

        std::vector<WaveTile> wave_tiles;
        std::vector<WaveLargeAcc> wave_large_accs;

        for (size_t pi = 0; pi < page_plans.size(); ++pi) {
            PagePlan& pp = page_plans[pi];
            std::vector<cv::Rect> used_rects_on_page;

            // 1) Greedily schedule mutually non-overlapping packed windows on this page.
            for (size_t wi = 0; wi < pp.single_windows.size(); ++wi) {
                PackedWindow& win = pp.single_windows[wi];
                if (win.done) continue;
                if (wave_tiles.size() >= kMaxWaveTiles && !wave_tiles.empty()) break;

                const cv::Rect wr(win.wx, win.wy, win.valid_w, win.valid_h);
                bool overlaps = false;
                for (const auto& prev : used_rects_on_page) {
                    if ((wr & prev).area() > 0) {
                        overlaps = true;
                        break;
                    }
                }
                if (overlaps) continue;

                win.done = true;
                used_rects_on_page.push_back(wr);

                WaveTile wt;
                wt.is_large = false;
                wt.plan_idx = pi;
                wt.item_idx = wi;
                wt.wx = win.wx;
                wt.wy = win.wy;
                wt.valid_w = win.valid_w;
                wt.valid_h = win.valid_h;
                wt.steps = win.steps;
                wt.tile_seed_offset = global_tile_seq++;
                wave_tiles.push_back(std::move(wt));
            }

            // 2) Greedily schedule non-overlapping large tiled regions on this page.
            for (size_t li = 0; li < pp.large_jobs.size(); ++li) {
                LargeTileJob& lj = pp.large_jobs[li];
                if (lj.done) continue;
                if (!wave_tiles.empty() && wave_tiles.size() + lj.active_tiles.size() > kMaxWaveTiles) continue;

                bool overlaps = false;
                for (const auto& prev : used_rects_on_page) {
                    if ((lj.union_rect & prev).area() > 0) {
                        overlaps = true;
                        break;
                    }
                }
                if (overlaps) continue;

                lj.done = true;
                used_rects_on_page.push_back(lj.union_rect);

                const size_t acc_idx = wave_large_accs.size();
                WaveLargeAcc wla;
                wla.plan_idx = pi;
                wla.ljob_idx = li;
                wla.acc = cv::Mat::zeros(lj.union_rect.size(), CV_32FC3);
                wla.wsum = cv::Mat::zeros(lj.union_rect.size(), CV_32FC1);
                wave_large_accs.push_back(std::move(wla));

                for (size_t ti = 0; ti < lj.active_tiles.size(); ++ti) {
                    const int xi = lj.active_tiles[ti].x;
                    const int yi = lj.active_tiles[ti].y;
                    const int tx = lj.xs[static_cast<size_t>(xi)];
                    const int ty = lj.ys[static_cast<size_t>(yi)];

                    WaveTile wt;
                    wt.is_large = true;
                    wt.plan_idx = pi;
                    wt.item_idx = li;
                    wt.acc_idx = acc_idx;
                    wt.xi = xi;
                    wt.yi = yi;
                    wt.wx = tx;
                    wt.wy = ty;
                    wt.valid_w = std::min(kTileSize, pp.W - tx);
                    wt.valid_h = std::min(kTileSize, pp.H - ty);
                    wt.steps = lj.steps;
                    wt.tile_seed_offset = 1000 + global_tile_seq++;
                    wave_tiles.push_back(std::move(wt));
                }
            }
        }

        if (wave_tiles.empty()) {
            break;
        }

        LOG_INFO(QString("MoebiusRunner wave: encoding/denoising/decoding %1 tile(s) across %2 page(s)")
                     .arg(wave_tiles.size())
                     .arg(page_plans.size()));

        // --- Stage A: VAE Encoder ONCE for the entire wave ---
        {
            if (m_staged_mode && !load_vae_encoder(err)) return false;
            struct EncGuard {
                MoebiusRunner* self;
                bool active;
                ~EncGuard() { if (active) self->unload_vae_encoder(); }
            } enc_guard{ this, m_staged_mode };

            cv::Mat crop_rgb;
            cv::Mat crop_mask;
            for (WaveTile& wt : wave_tiles) {
                if (task_cancel_requested()) {
                    if (err) *err = "Cancelled";
                    return false;
                }
                const PagePlan& pp = page_plans[wt.plan_idx];
                const cv::Mat& page_rgb = *jobs[pp.job_idx].page_rgb;
                int vw = 0, vh = 0;
                extract_padded_crop_512(page_rgb, pp.remaining_mask, wt.wx, wt.wy, crop_rgb, crop_mask, vw, vh);
                const cv::Mat working_mask = prepare_working_mask(crop_mask, true);

                if (!wt.is_large) {
                    wt.paste_mask = build_window_paste_mask(pp.single_windows[wt.item_idx], working_mask);
                }

                if (!encode_image_and_masked(
                        crop_rgb,
                        working_mask,
                        wt.orig_latents_fp32,
                        wt.masked_latents_fp16,
                        wt.mask64_fp16,
                        err)) {
                    return false;
                }
            }
        }

        // --- Stage B: UNet DDIM loop ONCE for the entire wave ---
        {
            if (m_staged_mode && !load_unet(err)) return false;
            struct UnetGuard {
                MoebiusRunner* self;
                bool active;
                ~UnetGuard() { if (active) self->unload_unet(); }
            } unet_guard{ this, m_staged_mode };

            for (WaveTile& wt : wave_tiles) {
                if (task_cancel_requested()) {
                    if (err) *err = "Cancelled";
                    return false;
                }
                const int tile_seed = (seed >= 0) ? (seed + wt.tile_seed_offset) : -1;
                const int step_base = completed_steps;
                auto step_cb = [&](int cur, int /*tot*/) {
                    if (on_progress) {
                        on_progress(step_base + cur, total_work_steps);
                    }
                };
                if (!denoise_latents(
                        wt.orig_latents_fp32,
                        wt.masked_latents_fp16,
                        wt.mask64_fp16,
                        wt.steps,
                        tile_seed,
                        wt.final_latents_fp16,
                        step_cb,
                        err)) {
                    return false;
                }
                completed_steps += std::max(1, wt.steps - 1);

                // Release input conditioning latents immediately to keep host RAM minimal.
                wt.orig_latents_fp32.clear();
                wt.orig_latents_fp32.shrink_to_fit();
                wt.masked_latents_fp16.clear();
                wt.masked_latents_fp16.shrink_to_fit();
                wt.mask64_fp16.clear();
                wt.mask64_fp16.shrink_to_fit();
            }
        }

        // --- Stage C: VAE Decoder ONCE for the entire wave + feathered paste ---
        {
            if (m_staged_mode && !load_vae_decoder(err)) return false;
            struct DecGuard {
                MoebiusRunner* self;
                bool active;
                ~DecGuard() { if (active) self->unload_vae_decoder(); }
            } dec_guard{ this, m_staged_mode };

            cv::Mat decoded_512;
            cv::Mat tile_weights;

            for (WaveTile& wt : wave_tiles) {
                if (task_cancel_requested()) {
                    if (err) *err = "Cancelled";
                    return false;
                }
                if (!decode_latents(wt.final_latents_fp16, decoded_512, err)) {
                    return false;
                }
                wt.final_latents_fp16.clear();
                wt.final_latents_fp16.shrink_to_fit();

                PagePlan& pp = page_plans[wt.plan_idx];
                cv::Mat& page_rgb = *jobs[pp.job_idx].page_rgb;

                if (!wt.is_large) {
                    const PackedWindow& win = pp.single_windows[wt.item_idx];
                    const cv::Rect valid_local(0, 0, win.valid_w, win.valid_h);
                    const cv::Rect page_rect(win.wx, win.wy, win.valid_w, win.valid_h);
                    feathered_paste_onto_page(
                        page_rgb,
                        decoded_512(valid_local),
                        wt.paste_mask,
                        page_rect,
                        kPasteFeatherSigma);
                    clear_pasted_mask(pp.remaining_mask, win);
                }
                else {
                    const LargeTileJob& lj = pp.large_jobs[wt.item_idx];
                    WaveLargeAcc& wla = wave_large_accs[wt.acc_idx];
                    const int num_x = static_cast<int>(lj.xs.size());
                    const int num_y = static_cast<int>(lj.ys.size());
                    build_tile_weight_map(
                        wt.valid_w,
                        wt.valid_h,
                        wt.xi > 0,
                        wt.xi + 1 < num_x,
                        wt.yi > 0,
                        wt.yi + 1 < num_y,
                        kFeatherWidth,
                        tile_weights);

                    const int ox = wt.wx - lj.union_rect.x;
                    const int oy = wt.wy - lj.union_rect.y;
                    for (int y = 0; y < wt.valid_h; ++y) {
                        cv::Vec3f* ap = wla.acc.ptr<cv::Vec3f>(oy + y) + ox;
                        float* wsp = wla.wsum.ptr<float>(oy + y) + ox;
                        const cv::Vec3b* sp = decoded_512.ptr<cv::Vec3b>(y);
                        const float* twp = tile_weights.ptr<float>(y);
                        for (int x = 0; x < wt.valid_w; ++x) {
                            const float w = twp[x];
                            ap[x][0] += static_cast<float>(sp[x][0]) * w;
                            ap[x][1] += static_cast<float>(sp[x][1]) * w;
                            ap[x][2] += static_cast<float>(sp[x][2]) * w;
                            wsp[x] += w;
                        }
                    }
                }
            }
        }

        // Finalize & composite any large tiled jobs completed in this wave.
        for (const WaveLargeAcc& wla : wave_large_accs) {
            PagePlan& pp = page_plans[wla.plan_idx];
            const LargeTileJob& lj = pp.large_jobs[wla.ljob_idx];
            cv::Mat& page_rgb = *jobs[pp.job_idx].page_rgb;

            cv::Mat gen_roi = page_rgb(lj.union_rect).clone();
            for (int y = 0; y < lj.union_rect.height; ++y) {
                cv::Vec3b* gp = gen_roi.ptr<cv::Vec3b>(y);
                const cv::Vec3f* ap = wla.acc.ptr<cv::Vec3f>(y);
                const float* wsp = wla.wsum.ptr<float>(y);
                for (int x = 0; x < lj.union_rect.width; ++x) {
                    const float w = wsp[x];
                    if (w > 1e-6f) {
                        const float inv_w = 1.0f / w;
                        gp[x][0] = static_cast<uint8_t>(std::clamp(static_cast<int>(ap[x][0] * inv_w + 0.5f), 0, 255));
                        gp[x][1] = static_cast<uint8_t>(std::clamp(static_cast<int>(ap[x][1] * inv_w + 0.5f), 0, 255));
                        gp[x][2] = static_cast<uint8_t>(std::clamp(static_cast<int>(ap[x][2] * inv_w + 0.5f), 0, 255));
                    }
                }
            }

            const cv::Rect paste_rect = lj.bbox & lj.union_rect;
            const cv::Rect local_paste(
                paste_rect.x - lj.union_rect.x,
                paste_rect.y - lj.union_rect.y,
                paste_rect.width,
                paste_rect.height);

            const cv::Mat target_closed = prepare_working_mask(pp.remaining_mask(paste_rect), true);
            feathered_paste_onto_page(
                page_rgb,
                gen_roi(local_paste),
                target_closed,
                paste_rect,
                kPasteFeatherSigma);
            pp.remaining_mask(paste_rect).setTo(0);
        }
    }

    return true;
}

} // namespace axis_engine
