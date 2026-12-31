#include "lama_runner.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

#include "src/core/pipeline/task_queue.h"
#include "src/diagnostics/logger.h"

namespace axis_engine {
namespace {

constexpr size_t kImgPlaneElems = 512u * 512u;
constexpr size_t kImgTotalElems = 3u * kImgPlaneElems;
constexpr size_t kMaskTotalElems = 1u * kImgPlaneElems;

bool has_dynamic_dim(const nvinfer1::Dims& d) noexcept {
    for (int i = 0; i < d.nbDims; ++i) {
        if (d.d[i] < 0) return true;
    }
    return false;
}

// Safely pads src to exact 512x512 on bottom/right (BORDER_REFLECT_101 for RGB, 0 for mask).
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

// Generates 1D tile origins covering [r0, r1) inside [0, limit) with tile size 512 and stride 384.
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

// Builds separable 2D linear feather weights for a tile inside a tiled grid (48 px linear ramp
// on interior overlap edges, 1.0 on outer tile boundaries so outer edges never dim).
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

} // namespace

bool LamaRunner::load(bool use_jit_cache, QString* err) {
    if (is_loaded()) {
        return true;
    }

    if (m_backend_kind == InferenceBackendKind::OpenVino) {
        m_ov_engine = OpenVinoRuntime::instance().load_engine(
            QStringLiteral("lama"),
            QStringLiteral("lama_fp16.xml"),
            OvModelRole::DefaultCNN,
            err);
        if (!m_ov_engine || !m_ov_engine->is_loaded()) {
            m_ov_engine.reset();
            return false;
        }

        m_host_image.resize(kImgTotalElems);
        m_host_mask.resize(kMaskTotalElems);
        m_host_out.resize(kImgTotalElems);
        m_loaded.store(true, std::memory_order_release);
        LOG_INFO(QStringLiteral("LamaRunner loaded (OpenVINO on %1)").arg(m_ov_engine->device_id()));
        return true;
    }

    m_engine = TrtRtxRuntime::instance().load_engine(
        "lama",
        "lama_fp16.trt",
        /*enable_cuda_graph=*/true,
        use_jit_cache,
        err);

    if (!m_engine || !m_engine->is_loaded()) {
        m_engine.reset();
        return false;
    }

    if (!m_gpu_image.ensure(kImgTotalElems * sizeof(float)) ||
        !m_gpu_mask.ensure(kMaskTotalElems * sizeof(float)) ||
        !m_gpu_out.ensure(kImgTotalElems * sizeof(float))) {
        const QString msg = "LamaRunner: failed to allocate GPU I/O buffers";
        LOG_ERROR(msg);
        if (err) *err = msg;
        unload();
        return false;
    }

    m_host_image.resize(kImgTotalElems);
    m_host_mask.resize(kMaskTotalElems);
    m_host_out.resize(kImgTotalElems);

    if (!bind_static_tensors(err)) {
        unload();
        return false;
    }

    m_loaded.store(true, std::memory_order_release);
    LOG_INFO(QString("LamaRunner loaded (workspace: %1 MiB)")
        .arg(static_cast<double>(m_engine->workspace_bytes()) / (1024.0 * 1024.0), 0, 'f', 1));
    return true;
}

void LamaRunner::unload() noexcept {
    m_loaded.store(false, std::memory_order_release);
    // Free GPU I/O buffers before TrtEngine::unload() so trim_vram_pool() reclaims everything.
    m_gpu_image.free();
    m_gpu_mask.free();
    m_gpu_out.free();
    if (m_ov_engine) {
        m_ov_engine->unload();
        m_ov_engine.reset();
    }
    if (m_engine) {
        m_engine->save_cache_if_dirty();
        m_engine->unload();
        m_engine.reset();
    }
    m_host_image.clear();
    m_host_image.shrink_to_fit();
    m_host_mask.clear();
    m_host_mask.shrink_to_fit();
    m_host_out.clear();
    m_host_out.shrink_to_fit();
}

bool LamaRunner::bind_static_tensors(QString* err) {
    if (!m_engine || !m_engine->is_loaded()) {
        if (err) *err = "LamaRunner: engine not loaded";
        return false;
    }

    const nvinfer1::Dims img_shape = m_engine->get_tensor_shape("image");
    if (has_dynamic_dim(img_shape)) {
        nvinfer1::Dims d{};
        d.nbDims = 4;
        d.d[0] = 1;
        d.d[1] = 3;
        d.d[2] = kTileSize;
        d.d[3] = kTileSize;
        if (!m_engine->set_input_shape("image", d)) {
            if (err) *err = "LamaRunner: set_input_shape('image') failed";
            return false;
        }
    }

    const nvinfer1::Dims mask_shape = m_engine->get_tensor_shape("mask");
    if (has_dynamic_dim(mask_shape)) {
        nvinfer1::Dims d{};
        d.nbDims = 4;
        d.d[0] = 1;
        d.d[1] = 1;
        d.d[2] = kTileSize;
        d.d[3] = kTileSize;
        if (!m_engine->set_input_shape("mask", d)) {
            if (err) *err = "LamaRunner: set_input_shape('mask') failed";
            return false;
        }
    }

    if (!m_engine->set_tensor_address("image", m_gpu_image.data()) ||
        !m_engine->set_tensor_address("mask", m_gpu_mask.data()) ||
        !m_engine->set_tensor_address("inpainted", m_gpu_out.data())) {
        const QString msg = "LamaRunner: failed to bind tensor addresses ('image', 'mask', 'inpainted')";
        LOG_ERROR(msg);
        if (err) *err = msg;
        return false;
    }
    return true;
}

bool LamaRunner::run_crop_512(
    const cv::Mat& crop_rgb_512,
    const cv::Mat& crop_mask_512,
    cv::Mat& out_rgb_512,
    QString* err)
{
    if (!is_loaded()) {
        const QString msg = "LamaRunner::run_crop_512 called while engine is not loaded";
        if (err) *err = msg;
        return false;
    }
    if (crop_rgb_512.cols != kTileSize || crop_rgb_512.rows != kTileSize || crop_rgb_512.type() != CV_8UC3) {
        const QString msg = "LamaRunner::run_crop_512 expects 512x512 CV_8UC3 RGB input";
        if (err) *err = msg;
        return false;
    }
    if (crop_mask_512.cols != kTileSize || crop_mask_512.rows != kTileSize || crop_mask_512.type() != CV_8UC1) {
        const QString msg = "LamaRunner::run_crop_512 expects 512x512 CV_8UC1 mask input";
        if (err) *err = msg;
        return false;
    }

    // Pack HWC RGB [0, 255] -> NCHW FP32 [0.0, 1.0] and binary mask {0.0, 1.0} (> 127).
    float* dst_r = m_host_image.data();
    float* dst_g = dst_r + kImgPlaneElems;
    float* dst_b = dst_g + kImgPlaneElems;
    float* dst_m = m_host_mask.data();

    constexpr float kInv255 = 1.0f / 255.0f;
    for (int y = 0; y < kTileSize; ++y) {
        const cv::Vec3b* rp = crop_rgb_512.ptr<cv::Vec3b>(y);
        const uint8_t* mp = crop_mask_512.ptr<uint8_t>(y);
        const size_t row_off = static_cast<size_t>(y) * static_cast<size_t>(kTileSize);
        for (int x = 0; x < kTileSize; ++x) {
            const size_t idx = row_off + static_cast<size_t>(x);
            dst_r[idx] = static_cast<float>(rp[x][0]) * kInv255;
            dst_g[idx] = static_cast<float>(rp[x][1]) * kInv255;
            dst_b[idx] = static_cast<float>(rp[x][2]) * kInv255;
            dst_m[idx] = (mp[x] > 127) ? 1.0f : 0.0f;
        }
    }

    if (m_backend_kind == InferenceBackendKind::OpenVino) {
        if (!m_ov_engine || !m_ov_engine->is_loaded()) {
            const QString msg = "LamaRunner (OpenVINO): engine is not loaded";
            if (err) *err = msg;
            return false;
        }
        if (!m_ov_engine->set_input_host_ptr(
                "image",
                ov_element_type_e::F32,
                { 1, 3, kTileSize, kTileSize },
                m_host_image.data(),
                err) ||
            !m_ov_engine->set_input_host_ptr(
                "mask",
                ov_element_type_e::F32,
                { 1, 1, kTileSize, kTileSize },
                m_host_mask.data(),
                err) ||
            !m_ov_engine->infer(err)) {
            return false;
        }
        OvTensorHandle out_t = m_ov_engine->get_output_tensor("inpainted", err);
        const size_t out_bytes = kImgTotalElems * sizeof(float);
        if (!out_t || !out_t.data<const float>() || out_t.byte_size() < out_bytes) {
            if (err && err->isEmpty()) {
                *err = "LamaRunner (OpenVINO): invalid inpainted output tensor";
            }
            return false;
        }
        std::memcpy(m_host_out.data(), out_t.data<const float>(), out_bytes);
    }
    else {
        cudaStream_t stream = m_engine->stream();
        if (!m_gpu_image.upload_async(m_host_image.data(), kImgTotalElems * sizeof(float), stream) ||
            !m_gpu_mask.upload_async(m_host_mask.data(), kMaskTotalElems * sizeof(float), stream)) {
            const QString msg = "LamaRunner: GPU upload failed";
            LOG_ERROR(msg);
            if (err) *err = msg;
            return false;
        }

        if (!m_engine->enqueue()) {
            const QString msg = "LamaRunner: TensorRT-RTX enqueue failed";
            LOG_ERROR(msg);
            if (err) *err = msg;
            return false;
        }

        if (!m_gpu_out.download_async(m_host_out.data(), kImgTotalElems * sizeof(float), stream) ||
            !m_engine->sync()) {
            const QString msg = "LamaRunner: GPU download/sync failed";
            LOG_ERROR(msg);
            if (err) *err = msg;
            return false;
        }
    }

    // Unpack NCHW FP32 [0.0, 1.0] -> HWC CV_8UC3 RGB.
    out_rgb_512.create(kTileSize, kTileSize, CV_8UC3);
    const float* src_r = m_host_out.data();
    const float* src_g = src_r + kImgPlaneElems;
    const float* src_b = src_g + kImgPlaneElems;

    auto to_u8 = [](float v, uint8_t fb) noexcept -> uint8_t {
        if (!std::isfinite(v)) return fb;
        const float scaled = std::clamp(v, 0.0f, 1.0f) * 255.0f;
        return static_cast<uint8_t>(std::clamp(static_cast<int>(scaled + 0.5f), 0, 255));
    };

    for (int y = 0; y < kTileSize; ++y) {
        cv::Vec3b* op = out_rgb_512.ptr<cv::Vec3b>(y);
        const cv::Vec3b* ip = crop_rgb_512.ptr<cv::Vec3b>(y);
        const size_t row_off = static_cast<size_t>(y) * static_cast<size_t>(kTileSize);
        for (int x = 0; x < kTileSize; ++x) {
            const size_t idx = row_off + static_cast<size_t>(x);
            op[x][0] = to_u8(src_r[idx], ip[x][0]);
            op[x][1] = to_u8(src_g[idx], ip[x][1]);
            op[x][2] = to_u8(src_b[idx], ip[x][2]);
        }
    }

    return true;
}

bool LamaRunner::clean_regions(
    cv::Mat& page_rgb,
    const cv::Mat& full_mask,
    const std::vector<cv::Rect>& region_bboxes,
    const std::function<void(int, int)>& on_crop,
    QString* err)
{
    if (region_bboxes.empty()) {
        return true;
    }
    if (!is_loaded()) {
        const QString msg = "LamaRunner::clean_regions called while engine is not loaded";
        if (err) *err = msg;
        return false;
    }
    if (page_rgb.empty() || page_rgb.type() != CV_8UC3 ||
        full_mask.empty() || full_mask.size() != page_rgb.size() || full_mask.type() != CV_8UC1) {
        const QString msg = "LamaRunner::clean_regions received invalid page_rgb or full_mask";
        if (err) *err = msg;
        return false;
    }

    const int W = page_rgb.cols;
    const int H = page_rgb.rows;
    const cv::Rect page_bounds(0, 0, W, H);

    // Working copy of the page mask; cleared progressively as regions are cleaned so
    // subsequent crops benefit from already-cleaned neighboring pixels.
    cv::Mat remaining_mask;
    cv::threshold(full_mask, remaining_mask, 127.0, 255.0, cv::THRESH_BINARY);

    // Clamp bboxes and partition into packable (<= 448 px) vs tiled (> 448 px).
    std::vector<cv::Rect> packable;
    std::vector<cv::Rect> large_boxes;
    packable.reserve(region_bboxes.size());

    for (const auto& raw_b : region_bboxes) {
        const cv::Rect b = raw_b & page_bounds;
        if (b.width <= 0 || b.height <= 0) continue;
        if (cv::countNonZero(remaining_mask(b)) == 0) continue;
        if (b.width > kLargeRegionThresh || b.height > kLargeRegionThresh) {
            large_boxes.push_back(b);
        }
        else {
            packable.push_back(b);
        }
    }

    if (packable.empty() && large_boxes.empty()) {
        return true;
    }

    // Sort packable bboxes for good spatial locality before greedy packing.
    std::sort(packable.begin(), packable.end(), [](const cv::Rect& a, const cv::Rect& b) {
        const int strip_a = a.y / 256;
        const int strip_b = b.y / 256;
        if (strip_a != strip_b) return strip_a < strip_b;
        if (a.x != b.x) return a.x < b.x;
        return a.y < b.y;
    });

    // ------------------------------------------------------------------
    // 1. Greedy packing of nearby small bboxes into 512x512 windows
    //    (maintaining >= 48 px context margin whenever multiple boxes merge)
    // ------------------------------------------------------------------
    struct PackedWindow {
        int wx = 0;
        int wy = 0;
        std::vector<cv::Rect> member_boxes;
    };
    std::vector<PackedWindow> single_windows;
    std::vector<uint8_t> visited(packable.size(), 0);

    for (size_t i = 0; i < packable.size(); ++i) {
        if (visited[i]) continue;
        visited[i] = 1;

        cv::Rect group_union = packable[i];
        std::vector<cv::Rect> members;
        members.push_back(packable[i]);

        // Only merge additional boxes if the combined span keeps >= 48 px margin (<= 416 px).
        if (group_union.width <= kMaxPackedSpan && group_union.height <= kMaxPackedSpan) {
            for (;;) {
                int best_j = -1;
                double best_dist = std::numeric_limits<double>::max();
                const double gcx = static_cast<double>(group_union.x) + static_cast<double>(group_union.width) * 0.5;
                const double gcy = static_cast<double>(group_union.y) + static_cast<double>(group_union.height) * 0.5;

                for (size_t j = 0; j < packable.size(); ++j) {
                    if (visited[j]) continue;
                    const cv::Rect cand = group_union | packable[j];
                    if (cand.width > kMaxPackedSpan || cand.height > kMaxPackedSpan) continue;

                    const double bcx = static_cast<double>(packable[j].x) + static_cast<double>(packable[j].width) * 0.5;
                    const double bcy = static_cast<double>(packable[j].y) + static_cast<double>(packable[j].height) * 0.5;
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
                group_union = group_union | packable[static_cast<size_t>(best_j)];
                members.push_back(packable[static_cast<size_t>(best_j)]);
            }
        }

        const int cx = group_union.x + group_union.width / 2;
        const int cy = group_union.y + group_union.height / 2;
        PackedWindow win;
        win.wx = (W > kTileSize) ? std::clamp(cx - kTileSize / 2, 0, W - kTileSize) : 0;
        win.wy = (H > kTileSize) ? std::clamp(cy - kTileSize / 2, 0, H - kTileSize) : 0;
        win.member_boxes = std::move(members);
        single_windows.push_back(std::move(win));
    }

    // ------------------------------------------------------------------
    // 2. Plan overlapping 512x512 tiles (stride 384) for large bboxes (> 448 px)
    // ------------------------------------------------------------------
    struct LargeTileJob {
        cv::Rect bbox;
        cv::Rect union_rect;
        std::vector<int> xs;
        std::vector<int> ys;
        std::vector<cv::Point> active_tiles; // (tx_idx, ty_idx)
    };
    std::vector<LargeTileJob> large_jobs;
    large_jobs.reserve(large_boxes.size());

    int total_crops = static_cast<int>(single_windows.size());

    for (const auto& lb : large_boxes) {
        const int r_x0 = std::max(0, lb.x - kContextMargin);
        const int r_y0 = std::max(0, lb.y - kContextMargin);
        const int r_x1 = std::min(W, lb.x + lb.width + kContextMargin);
        const int r_y1 = std::min(H, lb.y + lb.height + kContextMargin);

        LargeTileJob job;
        job.bbox = lb;
        job.xs = plan_tile_axis(r_x0, r_x1, W, kTileSize, kTileStride);
        job.ys = plan_tile_axis(r_y0, r_y1, H, kTileSize, kTileStride);

        const int ux0 = job.xs.front();
        const int uy0 = job.ys.front();
        const int ux1 = std::min(W, job.xs.back() + kTileSize);
        const int uy1 = std::min(H, job.ys.back() + kTileSize);
        job.union_rect = cv::Rect(ux0, uy0, ux1 - ux0, uy1 - uy0);

        for (int yi = 0; yi < static_cast<int>(job.ys.size()); ++yi) {
            for (int xi = 0; xi < static_cast<int>(job.xs.size()); ++xi) {
                const int tx = job.xs[static_cast<size_t>(xi)];
                const int ty = job.ys[static_cast<size_t>(yi)];
                const cv::Rect tile_valid(tx, ty, std::min(kTileSize, W - tx), std::min(kTileSize, H - ty));
                const cv::Rect inter = tile_valid & lb;
                if (inter.width > 0 && inter.height > 0 && cv::countNonZero(remaining_mask(inter)) > 0) {
                    job.active_tiles.emplace_back(xi, yi);
                }
            }
        }

        if (!job.active_tiles.empty()) {
            total_crops += static_cast<int>(job.active_tiles.size());
            large_jobs.push_back(std::move(job));
        }
    }

    int done_crops = 0;
    cv::Mat crop_rgb;
    cv::Mat crop_mask;
    cv::Mat out_rgb;

    // ------------------------------------------------------------------
    // 3. Execute single packed 512x512 windows
    // ------------------------------------------------------------------
    for (const auto& win : single_windows) {
        if (task_cancel_requested()) {
            if (err) *err = "Cancelled";
            return false;
        }

        int valid_w = 0;
        int valid_h = 0;
        extract_padded_crop_512(page_rgb, remaining_mask, win.wx, win.wy, crop_rgb, crop_mask, valid_w, valid_h);

        if (!run_crop_512(crop_rgb, crop_mask, out_rgb, err)) {
            return false;
        }

        // Paste strictly where target mask (> 127) inside this window's assigned bboxes.
        const cv::Rect valid_rect(win.wx, win.wy, valid_w, valid_h);
        for (const auto& mb : win.member_boxes) {
            const cv::Rect sub = mb & valid_rect;
            if (sub.width <= 0 || sub.height <= 0) continue;

            for (int y = sub.y; y < sub.y + sub.height; ++y) {
                cv::Vec3b* dstp = page_rgb.ptr<cv::Vec3b>(y);
                uint8_t* rmp = remaining_mask.ptr<uint8_t>(y);
                const cv::Vec3b* srcp = out_rgb.ptr<cv::Vec3b>(y - win.wy);
                for (int x = sub.x; x < sub.x + sub.width; ++x) {
                    if (rmp[x] > 127) {
                        dstp[x] = srcp[x - win.wx];
                        rmp[x] = 0;
                    }
                }
            }
        }

        ++done_crops;
        if (on_crop) {
            on_crop(done_crops, total_crops);
        }
    }

    // ------------------------------------------------------------------
    // 4. Execute tiled large regions (> 448 px) with 48 px linear feather
    // ------------------------------------------------------------------
    for (const auto& job : large_jobs) {
        cv::Mat acc(job.union_rect.size(), CV_32FC3, cv::Scalar(0.0f, 0.0f, 0.0f));
        cv::Mat wsum(job.union_rect.size(), CV_32FC1, cv::Scalar(0.0f));
        cv::Mat tile_weights;

        const int num_x = static_cast<int>(job.xs.size());
        const int num_y = static_cast<int>(job.ys.size());

        for (const auto& coord : job.active_tiles) {
            if (task_cancel_requested()) {
                if (err) *err = "Cancelled";
                return false;
            }

            const int xi = coord.x;
            const int yi = coord.y;
            const int tx = job.xs[static_cast<size_t>(xi)];
            const int ty = job.ys[static_cast<size_t>(yi)];

            int valid_w = 0;
            int valid_h = 0;
            extract_padded_crop_512(page_rgb, remaining_mask, tx, ty, crop_rgb, crop_mask, valid_w, valid_h);

            if (!run_crop_512(crop_rgb, crop_mask, out_rgb, err)) {
                return false;
            }

            build_tile_weight_map(
                valid_w,
                valid_h,
                xi > 0,
                xi + 1 < num_x,
                yi > 0,
                yi + 1 < num_y,
                kFeatherWidth,
                tile_weights);

            const int ox = tx - job.union_rect.x;
            const int oy = ty - job.union_rect.y;
            for (int y = 0; y < valid_h; ++y) {
                cv::Vec3f* ap = acc.ptr<cv::Vec3f>(oy + y) + ox;
                float* wsp = wsum.ptr<float>(oy + y) + ox;
                const cv::Vec3b* sp = out_rgb.ptr<cv::Vec3b>(y);
                const float* twp = tile_weights.ptr<float>(y);
                for (int x = 0; x < valid_w; ++x) {
                    const float w = twp[x];
                    ap[x][0] += static_cast<float>(sp[x][0]) * w;
                    ap[x][1] += static_cast<float>(sp[x][1]) * w;
                    ap[x][2] += static_cast<float>(sp[x][2]) * w;
                    wsp[x] += w;
                }
            }

            ++done_crops;
            if (on_crop) {
                on_crop(done_crops, total_crops);
            }
        }

        // Normalize blended accumulator and paste strictly where remaining_mask > 127 inside job.bbox.
        const cv::Rect paste_rect = job.bbox & job.union_rect;
        for (int y = paste_rect.y; y < paste_rect.y + paste_rect.height; ++y) {
            cv::Vec3b* dstp = page_rgb.ptr<cv::Vec3b>(y);
            uint8_t* rmp = remaining_mask.ptr<uint8_t>(y);
            const cv::Vec3f* ap = acc.ptr<cv::Vec3f>(y - job.union_rect.y);
            const float* wsp = wsum.ptr<float>(y - job.union_rect.y);
            for (int x = paste_rect.x; x < paste_rect.x + paste_rect.width; ++x) {
                if (rmp[x] <= 127) continue;
                const int lx = x - job.union_rect.x;
                const float w = wsp[lx];
                if (w > 1e-6f) {
                    const float inv_w = 1.0f / w;
                    dstp[x][0] = static_cast<uint8_t>(std::clamp(static_cast<int>(ap[lx][0] * inv_w + 0.5f), 0, 255));
                    dstp[x][1] = static_cast<uint8_t>(std::clamp(static_cast<int>(ap[lx][1] * inv_w + 0.5f), 0, 255));
                    dstp[x][2] = static_cast<uint8_t>(std::clamp(static_cast<int>(ap[lx][2] * inv_w + 0.5f), 0, 255));
                    rmp[x] = 0;
                }
            }
        }
    }

    return true;
}

} // namespace axis_engine
