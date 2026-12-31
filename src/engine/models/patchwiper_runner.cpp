#include "src/engine/models/patchwiper_runner.h"
#include "src/core/pipeline/task_queue.h"
#include "src/diagnostics/logger.h"

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace axis_engine {

namespace {

constexpr int kCrop = PatchWiperRunner::kCropSize;
constexpr int kStride = PatchWiperRunner::kTileStride;
constexpr int kFeather = PatchWiperRunner::kFeatherPx;
constexpr int kGrid = PatchWiperRunner::kPatchGrid;

cv::Mat pad_rgb_to_512(const cv::Mat& src_rgb) {
    if (src_rgb.cols == kCrop && src_rgb.rows == kCrop) {
        return src_rgb;
    }
    const int pad_r = std::max(0, kCrop - src_rgb.cols);
    const int pad_b = std::max(0, kCrop - src_rgb.rows);
    const int border_mode = (src_rgb.cols >= 2 && src_rgb.rows >= 2)
                                ? cv::BORDER_REFLECT_101
                                : cv::BORDER_REPLICATE;
    cv::Mat padded;
    cv::copyMakeBorder(src_rgb, padded, 0, pad_b, 0, pad_r, border_mode);
    return padded;
}

cv::Mat pad_mask_to_512(const cv::Mat& src_mask) {
    if (src_mask.cols == kCrop && src_mask.rows == kCrop) {
        return src_mask;
    }
    const int pad_r = std::max(0, kCrop - src_mask.cols);
    const int pad_b = std::max(0, kCrop - src_mask.rows);
    cv::Mat padded;
    cv::copyMakeBorder(src_mask, padded, 0, pad_b, 0, pad_r, cv::BORDER_CONSTANT, cv::Scalar(0));
    return padded;
}

void pack_rgb_u8_to_nchw_01(const cv::Mat& rgb_512, std::vector<float>& dst) {
    constexpr size_t kPlane = static_cast<size_t>(kCrop) * static_cast<size_t>(kCrop);
    dst.resize(3u * kPlane);
    float* r_ptr = dst.data();
    float* g_ptr = r_ptr + kPlane;
    float* b_ptr = g_ptr + kPlane;
    constexpr float kInv255 = 1.0f / 255.0f;

    for (int y = 0; y < kCrop; ++y) {
        const uint8_t* row = rgb_512.ptr<uint8_t>(y);
        const size_t off = static_cast<size_t>(y) * static_cast<size_t>(kCrop);
        for (int x = 0; x < kCrop; ++x) {
            const uint8_t* px = row + static_cast<size_t>(x) * 3u;
            r_ptr[off + static_cast<size_t>(x)] = static_cast<float>(px[0]) * kInv255;
            g_ptr[off + static_cast<size_t>(x)] = static_cast<float>(px[1]) * kInv255;
            b_ptr[off + static_cast<size_t>(x)] = static_cast<float>(px[2]) * kInv255;
        }
    }
}

void unpack_nchw_01_to_rgb_u8(const std::vector<float>& src, const cv::Mat& fallback_rgb_512, cv::Mat& out_rgb_512) {
    constexpr size_t kPlane = static_cast<size_t>(kCrop) * static_cast<size_t>(kCrop);
    out_rgb_512.create(kCrop, kCrop, CV_8UC3);
    const float* r_ptr = src.data();
    const float* g_ptr = r_ptr + kPlane;
    const float* b_ptr = g_ptr + kPlane;

    auto to_u8 = [](float v, uint8_t fb) noexcept -> uint8_t {
        if (!std::isfinite(v)) {
            return fb;
        }
        const float clamped = std::clamp(v, 0.0f, 1.0f);
        return static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(clamped * 255.0f)), 0, 255));
    };

    for (int y = 0; y < kCrop; ++y) {
        uint8_t* row = out_rgb_512.ptr<uint8_t>(y);
        const uint8_t* fb_row = fallback_rgb_512.ptr<uint8_t>(y);
        const size_t off = static_cast<size_t>(y) * static_cast<size_t>(kCrop);
        for (int x = 0; x < kCrop; ++x) {
            const size_t idx = off + static_cast<size_t>(x);
            uint8_t* px = row + static_cast<size_t>(x) * 3u;
            const uint8_t* fb_px = fb_row + static_cast<size_t>(x) * 3u;
            px[0] = to_u8(r_ptr[idx], fb_px[0]);
            px[1] = to_u8(g_ptr[idx], fb_px[1]);
            px[2] = to_u8(b_ptr[idx], fb_px[2]);
        }
    }
}

// Computes active 4x4 block flat indices in the 128x128 patch grid (docs/tensorrt_rtx.md 3.2).
std::vector<int64_t> compute_active_indices(const cv::Mat& mask_u8_512) {
    std::vector<int64_t> active_idx;
    active_idx.reserve(2048);
    for (int py = 0; py < kGrid; ++py) {
        const int y0 = py * 4;
        for (int px = 0; px < kGrid; ++px) {
            const int x0 = px * 4;
            bool hit = false;
            for (int dy = 0; dy < 4 && !hit; ++dy) {
                const uint8_t* row = mask_u8_512.ptr<uint8_t>(y0 + dy);
                for (int dx = 0; dx < 4; ++dx) {
                    if (row[x0 + dx] > 0) {
                        hit = true;
                        break;
                    }
                }
            }
            if (hit) {
                active_idx.push_back(static_cast<int64_t>(py * kGrid + px));
            }
        }
    }
    return active_idx;
}

// Exact WLN mask gating (docs/patchwiper.md Section 3):
//   raw = (prob > 0.25)
//   bridged = dilate(raw, 7x7 ones)
//   8-CC keeping components with area >= 24 intersecting seed_roi
//   mask_base = raw & kept_cc
//   optional high-conf low-cov fallback (conf >= 0.55 && cov < 0.08 -> fill tight box)
//   halo dilate +6 px (13x13 MORPH_ELLIPSE, V3 Art-Hard RGN spec)
// Returns CV_8UC1 mask (values 0 or 1) of size prob.size(), zeroed outside [0:valid_w, 0:valid_h].
cv::Mat gate_wln_probability(
    const cv::Mat& prob,
    const cv::Rect& seed_roi_local,
    const cv::Rect& tight_box_local,
    float rfdetr_conf,
    int valid_w,
    int valid_h)
{
    const int W = prob.cols;
    const int H = prob.rows;

    cv::Mat raw = cv::Mat::zeros(H, W, CV_8UC1);
    for (int y = 0; y < valid_h; ++y) {
        const float* p_row = prob.ptr<float>(y);
        uint8_t* r_row = raw.ptr<uint8_t>(y);
        for (int x = 0; x < valid_w; ++x) {
            if (p_row[x] > 0.25f) {
                r_row[x] = 1;
            }
        }
    }

    cv::Mat bridged;
    cv::dilate(raw, bridged, cv::Mat::ones(7, 7, CV_8UC1));

    cv::Mat labels;
    cv::Mat stats;
    cv::Mat centroids;
    const int num_labels = cv::connectedComponentsWithStats(bridged, labels, stats, centroids, 8, CV_32S);

    const cv::Rect valid_rect(0, 0, valid_w, valid_h);
    const cv::Rect roi_clipped = seed_roi_local & valid_rect;

    std::vector<uint8_t> keep_label(static_cast<size_t>(std::max(1, num_labels)), 0);
    if (roi_clipped.width > 0 && roi_clipped.height > 0) {
        for (int y = roi_clipped.y; y < roi_clipped.y + roi_clipped.height; ++y) {
            const int32_t* l_row = labels.ptr<int32_t>(y);
            for (int x = roi_clipped.x; x < roi_clipped.x + roi_clipped.width; ++x) {
                const int32_t cid = l_row[x];
                if (cid > 0 && stats.at<int>(cid, cv::CC_STAT_AREA) >= 24) {
                    keep_label[static_cast<size_t>(cid)] = 1;
                }
            }
        }
    }

    cv::Mat mask_base = cv::Mat::zeros(H, W, CV_8UC1);
    for (int y = 0; y < valid_h; ++y) {
        const uint8_t* r_row = raw.ptr<uint8_t>(y);
        const int32_t* l_row = labels.ptr<int32_t>(y);
        uint8_t* m_row = mask_base.ptr<uint8_t>(y);
        for (int x = 0; x < valid_w; ++x) {
            const int32_t cid = l_row[x];
            if (r_row[x] > 0 && cid > 0 && keep_label[static_cast<size_t>(cid)] > 0) {
                m_row[x] = 1;
            }
        }
    }

    // High-confidence low-coverage safety fallback.
    const cv::Rect tb_clipped = tight_box_local & valid_rect;
    if (rfdetr_conf >= 0.55f && tb_clipped.width > 0 && tb_clipped.height > 0) {
        const double tb_area = std::max(1.0, static_cast<double>(tb_clipped.width) * static_cast<double>(tb_clipped.height));
        const int hit_px = cv::countNonZero(mask_base(tb_clipped));
        const double cov = static_cast<double>(hit_px) / tb_area;
        if (cov < 0.08) {
            mask_base(tb_clipped).setTo(1);
        }
    }

    if (cv::countNonZero(mask_base) == 0) {
        return mask_base;
    }

    // Halo dilation (+6 px -> 13x13 MORPH_ELLIPSE, docs/patchwiper.md Section 3 Step 5).
    cv::Mat mask_dilated;
    const cv::Mat halo_kernel = cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(13, 13));
    cv::dilate(mask_base, mask_dilated, halo_kernel);

    // Ensure padded area outside the page remains zero.
    if (valid_h < H) {
        mask_dilated.rowRange(valid_h, H).setTo(0);
    }
    if (valid_w < W) {
        mask_dilated.colRange(valid_w, W).setTo(0);
    }

    return mask_dilated;
}

std::vector<int> build_tile_starts(int length) {
    std::vector<int> starts;
    if (length <= kCrop) {
        starts.push_back(0);
        return starts;
    }
    const int last_start = length - kCrop;
    for (int s = 0; s < last_start; s += kStride) {
        starts.push_back(s);
    }
    if (starts.empty() || starts.back() < last_start) {
        starts.push_back(last_start);
    }
    return starts;
}

std::vector<float> make_feather_1d(int start, int valid_len, int total_len) {
    std::vector<float> w(static_cast<size_t>(valid_len), 1.0f);
    const bool has_left = (start > 0);
    const bool has_right = (start + valid_len < total_len);
    for (int i = 0; i < valid_len; ++i) {
        float v = 1.0f;
        if (has_left && i < kFeather) {
            v = std::min(v, static_cast<float>(i + 1) / static_cast<float>(kFeather));
        }
        if (has_right && i >= valid_len - kFeather) {
            v = std::min(v, static_cast<float>(valid_len - i) / static_cast<float>(kFeather));
        }
        w[static_cast<size_t>(i)] = std::max(1e-4f, v);
    }
    return w;
}

struct StandardPatchJob {
    size_t page_idx = 0;
    int x0 = 0;
    int y0 = 0;
    int vw = 0;
    int vh = 0;
    cv::Mat mask_512; // CV_8UC1 (0 or 1)
    std::vector<int64_t> active_idx;
};

struct TiledPatchJob {
    size_t page_idx = 0;
    int sx1 = 0;
    int sy1 = 0;
    int sub_w = 0;
    int sub_h = 0;
    cv::Mat sub_mask; // CV_8UC1 (0 or 1), sub_h x sub_w
    std::vector<int> tx_list;
    std::vector<int> ty_list;
};

} // namespace

bool PatchWiperRunner::is_loaded() const noexcept {
    return is_wln_loaded() || is_rgn_loaded();
}

bool PatchWiperRunner::load(bool use_jit_cache, QString* err) {
    return load_wln(use_jit_cache, err);
}

void PatchWiperRunner::unload() noexcept {
    unload_wln();
    unload_rgn();
}

bool PatchWiperRunner::load_wln(bool use_jit_cache, QString* err) {
    if (m_backend_kind == InferenceBackendKind::OpenVino) {
        if (m_ov_wln && m_ov_wln->is_loaded()) {
            return true;
        }
        unload_wln();

        m_ov_wln = OpenVinoRuntime::instance().load_engine(
            QStringLiteral("patchwiper_wln"),
            QStringLiteral("patchwiper_wln.xml"),
            OvModelRole::DefaultCNN,
            err);
        if (!m_ov_wln) {
            return false;
        }

        const size_t img_elems = static_cast<size_t>(3) * kCrop * kCrop;
        const size_t prob_elems = static_cast<size_t>(kCrop) * kCrop;
        m_h_wln_img.resize(img_elems);
        m_h_wln_prob.resize(prob_elems);
        m_wln_loaded.store(true, std::memory_order_release);
        return true;
    }

    if (m_wln && m_wln->is_loaded()) {
        return true;
    }
    unload_wln();

    m_wln = TrtRtxRuntime::instance().load_engine(
        QStringLiteral("patchwiper_wln"),
        QStringLiteral("patchwiper_wln.trt"),
        /*enable_cuda_graph=*/true,
        use_jit_cache,
        err);
    if (!m_wln) {
        return false;
    }

    const size_t img_elems = static_cast<size_t>(3) * kCrop * kCrop;
    const size_t prob_elems = static_cast<size_t>(kCrop) * kCrop;
    if (!m_d_wln_img.ensure(img_elems * sizeof(float)) ||
        !m_d_wln_prob.ensure(prob_elems * sizeof(float))) {
        if (err) {
            *err = QStringLiteral("PatchWiper WLN: failed to allocate GPU I/O buffers");
        }
        unload_wln();
        return false;
    }

    m_h_wln_img.resize(img_elems);
    m_h_wln_prob.resize(prob_elems);
    m_wln_loaded.store(true, std::memory_order_release);
    return true;
}

void PatchWiperRunner::unload_wln() noexcept {
    m_wln_loaded.store(false, std::memory_order_release);
    m_d_wln_img.free();
    m_d_wln_prob.free();
    m_h_wln_img.clear();
    m_h_wln_img.shrink_to_fit();
    m_h_wln_prob.clear();
    m_h_wln_prob.shrink_to_fit();
    if (m_ov_wln) {
        m_ov_wln->unload();
        m_ov_wln.reset();
    }
    if (m_wln) {
        m_wln->unload();
        m_wln.reset();
    }
}

bool PatchWiperRunner::load_rgn(bool use_jit_cache, QString* err) {
    if (m_backend_kind == InferenceBackendKind::OpenVino) {
        if (m_ov_rgn && m_ov_rgn->is_loaded()) {
            return true;
        }
        unload_rgn();

        m_ov_rgn = OpenVinoRuntime::instance().load_engine(
            QStringLiteral("patchwiper_rgn"),
            QStringLiteral("patchwiper_rgn.xml"),
            OvModelRole::DefaultCNN,
            err);
        if (!m_ov_rgn) {
            return false;
        }

        const size_t img_elems = static_cast<size_t>(3) * kCrop * kCrop;
        const size_t mask_elems = static_cast<size_t>(kCrop) * kCrop;
        m_h_rgn_img.resize(img_elems);
        m_h_rgn_pass1.resize(img_elems);
        m_h_rgn_mask.resize(mask_elems);
        m_rgn_loaded.store(true, std::memory_order_release);
        return true;
    }

    if (m_rgn && m_rgn->is_loaded()) {
        return true;
    }
    unload_rgn();

    // active_idx has dynamic length [1..16384], so CUDA Graph must be disabled.
    m_rgn = TrtRtxRuntime::instance().load_engine(
        QStringLiteral("patchwiper_rgn"),
        QStringLiteral("patchwiper_rgn.trt"),
        /*enable_cuda_graph=*/false,
        use_jit_cache,
        err);
    if (!m_rgn) {
        return false;
    }

    const size_t img_elems = static_cast<size_t>(3) * kCrop * kCrop;
    const size_t mask_elems = static_cast<size_t>(kCrop) * kCrop;
    const size_t max_idx_elems = static_cast<size_t>(kGrid) * kGrid;

    if (!m_d_rgn_img_a.ensure(img_elems * sizeof(float)) ||
        !m_d_rgn_img_b.ensure(img_elems * sizeof(float)) ||
        !m_d_rgn_mask.ensure(mask_elems * sizeof(float)) ||
        !m_d_rgn_active_idx.ensure(max_idx_elems * sizeof(int64_t))) {
        if (err) {
            *err = QStringLiteral("PatchWiper RGN: failed to allocate GPU I/O buffers");
        }
        unload_rgn();
        return false;
    }

    m_h_rgn_img.resize(img_elems);
    m_h_rgn_mask.resize(mask_elems);
    m_rgn_loaded.store(true, std::memory_order_release);
    return true;
}

void PatchWiperRunner::unload_rgn() noexcept {
    m_rgn_loaded.store(false, std::memory_order_release);
    m_d_rgn_img_a.free();
    m_d_rgn_img_b.free();
    m_d_rgn_mask.free();
    m_d_rgn_active_idx.free();
    m_h_rgn_img.clear();
    m_h_rgn_img.shrink_to_fit();
    m_h_rgn_pass1.clear();
    m_h_rgn_pass1.shrink_to_fit();
    m_h_rgn_mask.clear();
    m_h_rgn_mask.shrink_to_fit();
    if (m_ov_rgn) {
        m_ov_rgn->unload();
        m_ov_rgn.reset();
    }
    if (m_rgn) {
        m_rgn->unload();
        m_rgn.reset();
    }
}

bool PatchWiperRunner::run_wln_512(const cv::Mat& crop_rgb_512, cv::Mat& out_prob_512, QString* err) {
    if (m_backend_kind == InferenceBackendKind::OpenVino) {
        if (!m_ov_wln || !m_ov_wln->is_loaded()) {
            if (err) {
                *err = QStringLiteral("PatchWiper WLN (OpenVINO): engine is not loaded");
            }
            return false;
        }

        pack_rgb_u8_to_nchw_01(crop_rgb_512, m_h_wln_img);
        if (!m_ov_wln->set_input_host_ptr(
                "image",
                ov_element_type_e::F32,
                { 1, 3, kCrop, kCrop },
                m_h_wln_img.data(),
                err) ||
            !m_ov_wln->infer(err)) {
            return false;
        }

        OvTensorHandle prob_t = m_ov_wln->get_output_tensor("prob", err);
        const size_t prob_bytes = static_cast<size_t>(kCrop) * static_cast<size_t>(kCrop) * sizeof(float);
        if (!prob_t || !prob_t.data<const float>() || prob_t.byte_size() < prob_bytes) {
            if (err && err->isEmpty()) {
                *err = QStringLiteral("PatchWiper WLN (OpenVINO): invalid prob output tensor");
            }
            return false;
        }

        out_prob_512.create(kCrop, kCrop, CV_32FC1);
        std::memcpy(out_prob_512.data, prob_t.data<const float>(), prob_bytes);
        return true;
    }

    if (!m_wln || !m_wln->is_loaded()) {
        if (err) {
            *err = QStringLiteral("PatchWiper WLN: engine is not loaded");
        }
        return false;
    }

    pack_rgb_u8_to_nchw_01(crop_rgb_512, m_h_wln_img);

    if (!m_wln->set_tensor_address("image", m_d_wln_img.data()) ||
        !m_wln->set_tensor_address("prob", m_d_wln_prob.data())) {
        if (err) {
            *err = QStringLiteral("PatchWiper WLN: failed to bind tensor addresses");
        }
        return false;
    }

    const cudaStream_t stream = m_wln->stream();
    if (!m_d_wln_img.upload_async(m_h_wln_img.data(), m_h_wln_img.size() * sizeof(float), stream) ||
        !m_wln->enqueue() ||
        !m_d_wln_prob.download_async(m_h_wln_prob.data(), m_h_wln_prob.size() * sizeof(float), stream) ||
        !m_wln->sync()) {
        if (err) {
            *err = QStringLiteral("PatchWiper WLN: inference execution failed");
        }
        return false;
    }

    out_prob_512.create(kCrop, kCrop, CV_32FC1);
    std::memcpy(out_prob_512.data, m_h_wln_prob.data(), m_h_wln_prob.size() * sizeof(float));
    return true;
}

bool PatchWiperRunner::run_rgn_2pass_512(
    const cv::Mat& crop_rgb_512,
    const cv::Mat& mask_u8_512,
    const std::vector<int64_t>& active_idx,
    cv::Mat& out_cleaned_rgb_512,
    QString* err)
{
    if (active_idx.empty()) {
        crop_rgb_512.copyTo(out_cleaned_rgb_512);
        return true;
    }

    if (m_backend_kind == InferenceBackendKind::OpenVino) {
        if (!m_ov_rgn || !m_ov_rgn->is_loaded()) {
            if (err) {
                *err = QStringLiteral("PatchWiper RGN (OpenVINO): engine is not loaded");
            }
            return false;
        }

        pack_rgb_u8_to_nchw_01(crop_rgb_512, m_h_rgn_img);

        constexpr size_t kMaskElems = static_cast<size_t>(kCrop) * static_cast<size_t>(kCrop);
        m_h_rgn_mask.resize(kMaskElems);
        for (int y = 0; y < kCrop; ++y) {
            const uint8_t* m_row = mask_u8_512.ptr<uint8_t>(y);
            float* dst_row = m_h_rgn_mask.data() + static_cast<size_t>(y) * static_cast<size_t>(kCrop);
            for (int x = 0; x < kCrop; ++x) {
                dst_row[x] = (m_row[x] > 0) ? 1.0f : 0.0f;
            }
        }

        const size_t img_bytes = m_h_rgn_img.size() * sizeof(float);
        const std::vector<int64_t> idx_shape = { static_cast<int64_t>(active_idx.size()) };

        // Pass 1: image (m_h_rgn_img) -> cleaned copied into separate m_h_rgn_pass1 (never alias input==output!).
        if (!m_ov_rgn->set_input_host_ptr("image", ov_element_type_e::F32, { 1, 3, kCrop, kCrop }, m_h_rgn_img.data(), err) ||
            !m_ov_rgn->set_input_host_ptr("mask", ov_element_type_e::F32, { 1, 1, kCrop, kCrop }, m_h_rgn_mask.data(), err) ||
            !m_ov_rgn->set_input_host_ptr("active_idx", ov_element_type_e::I64, idx_shape, active_idx.data(), err) ||
            !m_ov_rgn->infer(err)) {
            return false;
        }

        OvTensorHandle out1 = m_ov_rgn->get_output_tensor("cleaned", err);
        if (!out1 || !out1.data<const float>() || out1.byte_size() < img_bytes) {
            if (err && err->isEmpty()) {
                *err = QStringLiteral("PatchWiper RGN (OpenVINO): invalid Pass 1 cleaned output tensor");
            }
            return false;
        }
        m_h_rgn_pass1.resize(m_h_rgn_img.size());
        std::memcpy(m_h_rgn_pass1.data(), out1.data<const float>(), img_bytes);

        // Pass 2: image (m_h_rgn_pass1) -> cleaned copied into m_h_rgn_img with same mask & active_idx.
        if (!m_ov_rgn->set_input_host_ptr("image", ov_element_type_e::F32, { 1, 3, kCrop, kCrop }, m_h_rgn_pass1.data(), err) ||
            !m_ov_rgn->set_input_host_ptr("mask", ov_element_type_e::F32, { 1, 1, kCrop, kCrop }, m_h_rgn_mask.data(), err) ||
            !m_ov_rgn->set_input_host_ptr("active_idx", ov_element_type_e::I64, idx_shape, active_idx.data(), err) ||
            !m_ov_rgn->infer(err)) {
            return false;
        }

        OvTensorHandle out2 = m_ov_rgn->get_output_tensor("cleaned", err);
        if (!out2 || !out2.data<const float>() || out2.byte_size() < img_bytes) {
            if (err && err->isEmpty()) {
                *err = QStringLiteral("PatchWiper RGN (OpenVINO): invalid Pass 2 cleaned output tensor");
            }
            return false;
        }
        std::memcpy(m_h_rgn_img.data(), out2.data<const float>(), img_bytes);
        unpack_nchw_01_to_rgb_u8(m_h_rgn_img, crop_rgb_512, out_cleaned_rgb_512);
        return true;
    }

    if (!m_rgn || !m_rgn->is_loaded()) {
        if (err) {
            *err = QStringLiteral("PatchWiper RGN: engine is not loaded");
        }
        return false;
    }

    pack_rgb_u8_to_nchw_01(crop_rgb_512, m_h_rgn_img);

    constexpr size_t kMaskElems = static_cast<size_t>(kCrop) * static_cast<size_t>(kCrop);
    m_h_rgn_mask.resize(kMaskElems);
    for (int y = 0; y < kCrop; ++y) {
        const uint8_t* m_row = mask_u8_512.ptr<uint8_t>(y);
        float* dst_row = m_h_rgn_mask.data() + static_cast<size_t>(y) * static_cast<size_t>(kCrop);
        for (int x = 0; x < kCrop; ++x) {
            dst_row[x] = (m_row[x] > 0) ? 1.0f : 0.0f;
        }
    }

    nvinfer1::Dims idx_dims{};
    idx_dims.nbDims = 1;
    idx_dims.d[0] = static_cast<int64_t>(active_idx.size());
    if (!m_rgn->set_input_shape("active_idx", idx_dims)) {
        if (err) {
            *err = QStringLiteral("PatchWiper RGN: set_input_shape('active_idx') failed");
        }
        return false;
    }

    const cudaStream_t stream = m_rgn->stream();
    const size_t img_bytes = m_h_rgn_img.size() * sizeof(float);
    const size_t mask_bytes = m_h_rgn_mask.size() * sizeof(float);
    const size_t idx_bytes = active_idx.size() * sizeof(int64_t);

    if (!m_d_rgn_img_a.upload_async(m_h_rgn_img.data(), img_bytes, stream) ||
        !m_d_rgn_mask.upload_async(m_h_rgn_mask.data(), mask_bytes, stream) ||
        !m_d_rgn_active_idx.upload_async(active_idx.data(), idx_bytes, stream)) {
        if (err) {
            *err = QStringLiteral("PatchWiper RGN: failed to upload input tensors");
        }
        return false;
    }

    // Pass 1: x (img_a) -> y1 (img_b), stays GPU-resident!
    if (!m_rgn->set_tensor_address("image", m_d_rgn_img_a.data()) ||
        !m_rgn->set_tensor_address("mask", m_d_rgn_mask.data()) ||
        !m_rgn->set_tensor_address("active_idx", m_d_rgn_active_idx.data()) ||
        !m_rgn->set_tensor_address("cleaned", m_d_rgn_img_b.data()) ||
        !m_rgn->enqueue()) {
        if (err) {
            *err = QStringLiteral("PatchWiper RGN: Pass 1 execution failed");
        }
        return false;
    }

    // Pass 2: y1 (img_b) -> y2 (img_a) using the exact same mask & active_idx.
    if (!m_rgn->set_tensor_address("image", m_d_rgn_img_b.data()) ||
        !m_rgn->set_tensor_address("cleaned", m_d_rgn_img_a.data()) ||
        !m_rgn->enqueue() ||
        !m_d_rgn_img_a.download_async(m_h_rgn_img.data(), img_bytes, stream) ||
        !m_rgn->sync()) {
        if (err) {
            *err = QStringLiteral("PatchWiper RGN: Pass 2 execution failed");
        }
        return false;
    }

    unpack_nchw_01_to_rgb_u8(m_h_rgn_img, crop_rgb_512, out_cleaned_rgb_512);
    return true;
}

bool PatchWiperRunner::clean_watermarks(
    cv::Mat& page_rgb,
    const std::vector<RfDetrBox>& watermark_boxes,
    bool use_jit_cache,
    int* out_cleaned_count,
    QString* err,
    cv::Mat* out_applied_mask)
{
    std::vector<PatchWiperPageJob> jobs(1);
    jobs[0].page_rgb = &page_rgb;
    jobs[0].watermark_boxes = &watermark_boxes;
    jobs[0].out_applied_mask = out_applied_mask;
    return clean_watermarks_batch(jobs, use_jit_cache, out_cleaned_count, err);
}

bool PatchWiperRunner::clean_watermarks_batch(
    std::vector<PatchWiperPageJob>& jobs,
    bool use_jit_cache,
    int* out_total_cleaned,
    QString* err)
{
    if (out_total_cleaned) {
        *out_total_cleaned = 0;
    }

    bool any_candidate = false;
    for (PatchWiperPageJob& pj : jobs) {
        pj.cleaned_count = 0;
        if (pj.out_applied_mask && pj.page_rgb && !pj.page_rgb->empty()) {
            *pj.out_applied_mask = cv::Mat::zeros(pj.page_rgb->size(), CV_8UC1);
        }
        if (!pj.page_rgb || pj.page_rgb->empty() || !pj.watermark_boxes || pj.watermark_boxes->empty()) {
            continue;
        }
        if (pj.page_rgb->type() != CV_8UC3) {
            if (err) {
                *err = QStringLiteral("PatchWiper: page_rgb must be CV_8UC3 RGB");
            }
            return false;
        }
        for (const RfDetrBox& wm : *pj.watermark_boxes) {
            if (wm.confidence >= 0.25f) {
                any_candidate = true;
                break;
            }
        }
    }

    if (!any_candidate) {
        return true;
    }

    // ------------------------------------------------------------------------
    // Stage A: Load WLN ONCE across the entire chunk, localize & gate every
    // watermark candidate on every page, then unload WLN immediately.
    // ------------------------------------------------------------------------
    if (!load_wln(use_jit_cache, err)) {
        return false;
    }

    struct WlnGuard {
        PatchWiperRunner* self;
        ~WlnGuard() { self->unload_wln(); }
    } wln_guard{ this };

    std::vector<StandardPatchJob> std_jobs;
    std::vector<TiledPatchJob> tiled_jobs;

    for (size_t pi = 0; pi < jobs.size(); ++pi) {
        PatchWiperPageJob& pj = jobs[pi];
        if (!pj.page_rgb || pj.page_rgb->empty() || !pj.watermark_boxes || pj.watermark_boxes->empty()) {
            continue;
        }
        const cv::Mat& page_rgb = *pj.page_rgb;
        const int W = page_rgb.cols;
        const int H = page_rgb.rows;

        for (const RfDetrBox& wm : *pj.watermark_boxes) {
            if (task_cancel_requested()) {
                if (err) {
                    *err = QStringLiteral("Cancelled");
                }
                return false;
            }
            if (wm.confidence < 0.25f) {
                continue;
            }

            // Seed ROI: 1.25x expansion with min 16 px padding (docs/patchwiper.md Section 2).
            const cv::Rect2f seed_roi = RfDetrRunner::expand_roi(wm.tight_box, 1.25f, 16.0f, W, H);
            if (seed_roi.width <= 0.0f || seed_roi.height <= 0.0f) {
                continue;
            }

            const float rx1 = seed_roi.x;
            const float ry1 = seed_roi.y;
            const float rx2 = seed_roi.x + seed_roi.width;
            const float ry2 = seed_roi.y + seed_roi.height;

            if (seed_roi.width <= static_cast<float>(kCrop) && seed_roi.height <= static_cast<float>(kCrop)) {
                // Standard 1:1 native 512x512 crop centered on seed ROI.
                const float cx = 0.5f * (rx1 + rx2);
                const float cy = 0.5f * (ry1 + ry2);
                const int x0 = (W >= kCrop)
                                   ? std::clamp(static_cast<int>(std::lround(cx - 256.0f)), 0, W - kCrop)
                                   : 0;
                const int y0 = (H >= kCrop)
                                   ? std::clamp(static_cast<int>(std::lround(cy - 256.0f)), 0, H - kCrop)
                                   : 0;
                const int vw = std::min(kCrop, W - x0);
                const int vh = std::min(kCrop, H - y0);

                const cv::Mat crop_512 = pad_rgb_to_512(page_rgb(cv::Rect(x0, y0, vw, vh)));
                cv::Mat prob_512;
                if (!run_wln_512(crop_512, prob_512, err)) {
                    return false;
                }

                const cv::Rect seed_local(
                    static_cast<int>(std::floor(rx1)) - x0,
                    static_cast<int>(std::floor(ry1)) - y0,
                    static_cast<int>(std::ceil(rx2)) - static_cast<int>(std::floor(rx1)),
                    static_cast<int>(std::ceil(ry2)) - static_cast<int>(std::floor(ry1)));

                const cv::Rect tight_local(
                    static_cast<int>(std::floor(wm.tight_box.x)) - x0,
                    static_cast<int>(std::floor(wm.tight_box.y)) - y0,
                    static_cast<int>(std::ceil(wm.tight_box.x + wm.tight_box.width)) - static_cast<int>(std::floor(wm.tight_box.x)),
                    static_cast<int>(std::ceil(wm.tight_box.y + wm.tight_box.height)) - static_cast<int>(std::floor(wm.tight_box.y)));

                cv::Mat mask_512 = gate_wln_probability(prob_512, seed_local, tight_local, wm.confidence, vw, vh);
                std::vector<int64_t> active_idx = compute_active_indices(mask_512);
                if (!active_idx.empty()) {
                    StandardPatchJob job;
                    job.page_idx = pi;
                    job.x0 = x0;
                    job.y0 = y0;
                    job.vw = vw;
                    job.vh = vh;
                    job.mask_512 = std::move(mask_512);
                    job.active_idx = std::move(active_idx);
                    std_jobs.push_back(std::move(job));
                }
            }
            else {
                // Oversized watermark ROI: crop [roi - 64 : roi + 64] and tile at stride 384 with 48 px feather.
                const int sx1 = std::max(0, static_cast<int>(std::floor(rx1)) - 64);
                const int sy1 = std::max(0, static_cast<int>(std::floor(ry1)) - 64);
                const int sx2 = std::min(W, static_cast<int>(std::ceil(rx2)) + 64);
                const int sy2 = std::min(H, static_cast<int>(std::ceil(ry2)) + 64);
                const int sub_w = sx2 - sx1;
                const int sub_h = sy2 - sy1;
                if (sub_w <= 0 || sub_h <= 0) {
                    continue;
                }

                const std::vector<int> tx_list = build_tile_starts(sub_w);
                const std::vector<int> ty_list = build_tile_starts(sub_h);

                cv::Mat prob_sum = cv::Mat::zeros(sub_h, sub_w, CV_32FC1);
                cv::Mat weight_sum = cv::Mat::zeros(sub_h, sub_w, CV_32FC1);

                for (const int ty : ty_list) {
                    const int tvh = std::min(kCrop, sub_h - ty);
                    const std::vector<float> wy = make_feather_1d(ty, tvh, sub_h);
                    for (const int tx : tx_list) {
                        if (task_cancel_requested()) {
                            if (err) {
                                *err = QStringLiteral("Cancelled");
                            }
                            return false;
                        }
                        const int tvw = std::min(kCrop, sub_w - tx);
                        const std::vector<float> wx = make_feather_1d(tx, tvw, sub_w);

                        const cv::Mat tile_512 = pad_rgb_to_512(page_rgb(cv::Rect(sx1 + tx, sy1 + ty, tvw, tvh)));
                        cv::Mat prob_512;
                        if (!run_wln_512(tile_512, prob_512, err)) {
                            return false;
                        }

                        for (int y = 0; y < tvh; ++y) {
                            const float fy = wy[static_cast<size_t>(y)];
                            const float* p_row = prob_512.ptr<float>(y);
                            float* ps_row = prob_sum.ptr<float>(ty + y) + tx;
                            float* ws_row = weight_sum.ptr<float>(ty + y) + tx;
                            for (int x = 0; x < tvw; ++x) {
                                const float w = fy * wx[static_cast<size_t>(x)];
                                ps_row[x] += p_row[x] * w;
                                ws_row[x] += w;
                            }
                        }
                    }
                }

                cv::Mat sub_prob(sub_h, sub_w, CV_32FC1);
                for (int y = 0; y < sub_h; ++y) {
                    const float* ps_row = prob_sum.ptr<float>(y);
                    const float* ws_row = weight_sum.ptr<float>(y);
                    float* dst_row = sub_prob.ptr<float>(y);
                    for (int x = 0; x < sub_w; ++x) {
                        dst_row[x] = ps_row[x] / std::max(1e-6f, ws_row[x]);
                    }
                }

                const cv::Rect seed_local(
                    static_cast<int>(std::floor(rx1)) - sx1,
                    static_cast<int>(std::floor(ry1)) - sy1,
                    static_cast<int>(std::ceil(rx2)) - static_cast<int>(std::floor(rx1)),
                    static_cast<int>(std::ceil(ry2)) - static_cast<int>(std::floor(ry1)));

                const cv::Rect tight_local(
                    static_cast<int>(std::floor(wm.tight_box.x)) - sx1,
                    static_cast<int>(std::floor(wm.tight_box.y)) - sy1,
                    static_cast<int>(std::ceil(wm.tight_box.x + wm.tight_box.width)) - static_cast<int>(std::floor(wm.tight_box.x)),
                    static_cast<int>(std::ceil(wm.tight_box.y + wm.tight_box.height)) - static_cast<int>(std::floor(wm.tight_box.y)));

                cv::Mat sub_mask = gate_wln_probability(sub_prob, seed_local, tight_local, wm.confidence, sub_w, sub_h);
                if (cv::countNonZero(sub_mask) > 0) {
                    TiledPatchJob job;
                    job.page_idx = pi;
                    job.sx1 = sx1;
                    job.sy1 = sy1;
                    job.sub_w = sub_w;
                    job.sub_h = sub_h;
                    job.sub_mask = std::move(sub_mask);
                    job.tx_list = tx_list;
                    job.ty_list = ty_list;
                    tiled_jobs.push_back(std::move(job));
                }
            }
        }
    }

    // Release WLN VRAM immediately before considering RGN.
    unload_wln();

    if (std_jobs.empty() && tiled_jobs.empty()) {
        return true;
    }

    // ------------------------------------------------------------------------
    // Stage B: Load RGN ONCE across all active chunk crops, run 2-pass clean,
    // paste strictly on mask, then unload RGN immediately.
    // ------------------------------------------------------------------------
    if (!load_rgn(use_jit_cache, err)) {
        return false;
    }

    struct RgnGuard {
        PatchWiperRunner* self;
        ~RgnGuard() { self->unload_rgn(); }
    } rgn_guard{ this };

    int total_cleaned = 0;

    for (const StandardPatchJob& job : std_jobs) {
        if (task_cancel_requested()) {
            if (err) {
                *err = QStringLiteral("Cancelled");
            }
            return false;
        }

        PatchWiperPageJob& pj = jobs[job.page_idx];
        cv::Mat& page_rgb = *pj.page_rgb;
        cv::Mat* out_applied_mask = pj.out_applied_mask;

        const cv::Mat crop_512 = pad_rgb_to_512(page_rgb(cv::Rect(job.x0, job.y0, job.vw, job.vh)));
        cv::Mat cleaned_512;
        if (!run_rgn_2pass_512(crop_512, job.mask_512, job.active_idx, cleaned_512, err)) {
            return false;
        }

        for (int y = 0; y < job.vh; ++y) {
            const uint8_t* m_row = job.mask_512.ptr<uint8_t>(y);
            const cv::Vec3b* src_row = cleaned_512.ptr<cv::Vec3b>(y);
            cv::Vec3b* dst_row = page_rgb.ptr<cv::Vec3b>(job.y0 + y) + job.x0;
            uint8_t* am_row = out_applied_mask
                                  ? (out_applied_mask->ptr<uint8_t>(job.y0 + y) + job.x0)
                                  : nullptr;
            for (int x = 0; x < job.vw; ++x) {
                if (m_row[x] > 0) {
                    dst_row[x] = src_row[x];
                    if (am_row) {
                        am_row[x] = 255;
                    }
                }
            }
        }
        ++pj.cleaned_count;
        ++total_cleaned;
    }

    for (const TiledPatchJob& job : tiled_jobs) {
        if (task_cancel_requested()) {
            if (err) {
                *err = QStringLiteral("Cancelled");
            }
            return false;
        }

        PatchWiperPageJob& pj = jobs[job.page_idx];
        cv::Mat& page_rgb = *pj.page_rgb;
        cv::Mat* out_applied_mask = pj.out_applied_mask;

        cv::Mat clean_sum = cv::Mat::zeros(job.sub_h, job.sub_w, CV_32FC3);
        cv::Mat weight_sum = cv::Mat::zeros(job.sub_h, job.sub_w, CV_32FC1);

        for (const int ty : job.ty_list) {
            const int tvh = std::min(kCrop, job.sub_h - ty);
            const std::vector<float> wy = make_feather_1d(ty, tvh, job.sub_h);
            for (const int tx : job.tx_list) {
                if (task_cancel_requested()) {
                    if (err) {
                        *err = QStringLiteral("Cancelled");
                    }
                    return false;
                }
                const int tvw = std::min(kCrop, job.sub_w - tx);
                const std::vector<float> wx = make_feather_1d(tx, tvw, job.sub_w);

                const cv::Mat tile_rgb = pad_rgb_to_512(page_rgb(cv::Rect(job.sx1 + tx, job.sy1 + ty, tvw, tvh)));
                const cv::Mat tile_mask = pad_mask_to_512(job.sub_mask(cv::Rect(tx, ty, tvw, tvh)));
                const std::vector<int64_t> active_idx = compute_active_indices(tile_mask);

                cv::Mat tile_cleaned;
                if (active_idx.empty()) {
                    tile_cleaned = tile_rgb;
                }
                else {
                    if (!run_rgn_2pass_512(tile_rgb, tile_mask, active_idx, tile_cleaned, err)) {
                        return false;
                    }
                }

                for (int y = 0; y < tvh; ++y) {
                    const float fy = wy[static_cast<size_t>(y)];
                    const cv::Vec3b* src_row = tile_cleaned.ptr<cv::Vec3b>(y);
                    cv::Vec3f* cs_row = clean_sum.ptr<cv::Vec3f>(ty + y) + tx;
                    float* ws_row = weight_sum.ptr<float>(ty + y) + tx;
                    for (int x = 0; x < tvw; ++x) {
                        const float w = fy * wx[static_cast<size_t>(x)];
                        cs_row[x][0] += static_cast<float>(src_row[x][0]) * w;
                        cs_row[x][1] += static_cast<float>(src_row[x][1]) * w;
                        cs_row[x][2] += static_cast<float>(src_row[x][2]) * w;
                        ws_row[x] += w;
                    }
                }
            }
        }

        for (int y = 0; y < job.sub_h; ++y) {
            const uint8_t* m_row = job.sub_mask.ptr<uint8_t>(y);
            const cv::Vec3f* cs_row = clean_sum.ptr<cv::Vec3f>(y);
            const float* ws_row = weight_sum.ptr<float>(y);
            cv::Vec3b* dst_row = page_rgb.ptr<cv::Vec3b>(job.sy1 + y) + job.sx1;
            uint8_t* am_row = out_applied_mask
                                  ? (out_applied_mask->ptr<uint8_t>(job.sy1 + y) + job.sx1)
                                  : nullptr;
            for (int x = 0; x < job.sub_w; ++x) {
                if (m_row[x] > 0) {
                    const float inv_w = 1.0f / std::max(1e-6f, ws_row[x]);
                    dst_row[x][0] = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(cs_row[x][0] * inv_w)), 0, 255));
                    dst_row[x][1] = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(cs_row[x][1] * inv_w)), 0, 255));
                    dst_row[x][2] = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(cs_row[x][2] * inv_w)), 0, 255));
                    if (am_row) {
                        am_row[x] = 255;
                    }
                }
            }
        }
        ++pj.cleaned_count;
        ++total_cleaned;
    }

    if (out_total_cleaned) {
        *out_total_cleaned = total_cleaned;
    }
    return true;
}

} // namespace axis_engine
