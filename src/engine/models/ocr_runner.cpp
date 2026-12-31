#include "src/engine/models/ocr_runner.h"
#include "src/core/pipeline/task_queue.h"
#include "src/diagnostics/logger.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

namespace axis_engine {

namespace {

constexpr int64_t kTokPad        = 0;
constexpr int64_t kTokBos        = 1;
constexpr int64_t kTokEos        = 2;
constexpr int64_t kTokTaskFull   = 4;
constexpr int64_t kTokDirHoriz   = 6;
constexpr int64_t kTokDirVert    = 7;
constexpr int64_t kTokFillSolid  = 8;
constexpr int64_t kTokFillGrad   = 9;
constexpr int64_t kTokStrokeNone = 10;
constexpr int64_t kTokStrokeSol  = 11;
constexpr int64_t kTokStrokeGrad = 12;
constexpr int64_t kTokGlowNone   = 13;
constexpr int64_t kTokGlowOn     = 14;
constexpr int64_t kTokShadNone   = 15;
constexpr int64_t kTokShadOn     = 16;
constexpr int64_t kTokText       = 17;
constexpr int64_t kTokBtypeStart = 18;
constexpr int64_t kTokBtypeEnd   = 49;
constexpr int64_t kTokBinStart   = 50;
constexpr int64_t kTokBinEnd     = 305;
constexpr int64_t kTokByteStart  = 306;
constexpr int64_t kTokByteEnd    = 561;
constexpr int64_t kTokVocabStart = 562;

struct BtypeMapping {
    const char* name;
    const char* vault_id;
};

constexpr std::array<BtypeMapping, 20> kBtypeTable = {{
    { "regular",    "speech"     }, // 0
    { "thought",    "thought"    }, // 1
    { "shout",      "shout"      }, // 2
    { "joy",        "comedy"     }, // 3
    { "side_dia",   "side_dia"   }, // 4
    { "narrator",   "narration"  }, // 5
    { "skills",     "system"     }, // 6  (untrained fallback -> system)
    { "sad",        "sad"        }, // 7
    { "SFX",        "sfx"        }, // 8  (+7 px Hi-SAM dilation)
    { "system",     "system"     }, // 9
    { "threat",     "shout"      }, // 10 (untrained fallback -> shout)
    { "malice",     "shout"      }, // 11 (untrained fallback -> shout)
    { "titles",     "titles"     }, // 12
    { "electronic", "electronic" }, // 13
    { "monsters",   "monster"    }, // 14
    { "paper",      "paper"      }, // 15
    { "free_text",  "free_text"  }, // 16 (+7 px Hi-SAM dilation)
    { "special",    "special"    }, // 17
    { "elegant",    "elegant"    }, // 18
    { "blood",      "shout"      }, // 19 (untrained fallback -> shout)
}};

inline float rect_intersection_area(const cv::Rect2f& a, const cv::Rect2f& b) noexcept {
    const float ix1 = std::max(a.x, b.x);
    const float iy1 = std::max(a.y, b.y);
    const float ix2 = std::min(a.x + a.width, b.x + b.width);
    const float iy2 = std::min(a.y + a.height, b.y + b.height);
    const float iw = ix2 - ix1;
    const float ih = iy2 - iy1;
    return (iw > 0.0f && ih > 0.0f) ? (iw * ih) : 0.0f;
}

inline QColor lab_bins_to_qcolor(int L, int a, int b) {
    const cv::Mat lab(1, 1, CV_8UC3, cv::Scalar(L, a, b));
    cv::Mat rgb;
    cv::cvtColor(lab, rgb, cv::COLOR_Lab2RGB);
    const cv::Vec3b px = rgb.at<cv::Vec3b>(0, 0);
    return QColor(static_cast<int>(px[0]), static_cast<int>(px[1]), static_cast<int>(px[2]));
}

inline int64_t argmax_row(const float* row, int length) noexcept {
    int best_idx = static_cast<int>(kTokEos);
    float best_val = -std::numeric_limits<float>::infinity();
    for (int i = 0; i < length; ++i) {
        const float v = row[i];
        if (std::isfinite(v) && v > best_val) {
            best_val = v;
            best_idx = i;
        }
    }
    return static_cast<int64_t>(best_idx);
}

} // namespace

void OcrRunner::map_btype_slot(
    int slot,
    int& out_btype_id,
    QString& out_btype_name,
    QString& out_vault_class_id)
{
    if (slot < 0 || slot >= static_cast<int>(kBtypeTable.size())) {
        out_btype_id = 0;
        out_btype_name = QStringLiteral("regular");
        out_vault_class_id = QStringLiteral("speech");
        return;
    }
    out_btype_id = slot;
    out_btype_name = QString::fromLatin1(kBtypeTable[static_cast<size_t>(slot)].name);
    out_vault_class_id = QString::fromLatin1(kBtypeTable[static_cast<size_t>(slot)].vault_id);
}

bool OcrRunner::is_loaded() const noexcept {
    return m_loaded.load(std::memory_order_acquire);
}

bool OcrRunner::load_vocab(QString* err) {
    m_vocab.clear();
    const QString vocab_path = (m_backend_kind == InferenceBackendKind::OpenVino)
        ? OpenVinoRuntime::instance().resolve_model_file(QStringLiteral("ocr_vocab_16384.json"))
        : TrtRtxRuntime::instance().resolve_model_file(QStringLiteral("ocr_vocab_16384.json"));
    if (vocab_path.isEmpty()) {
        if (err) {
            *err = QStringLiteral("Unified OCR: could not locate ocr_vocab_16384.json");
        }
        return false;
    }

    QFile file(vocab_path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (err) {
            *err = QStringLiteral("Unified OCR: failed to open %1").arg(vocab_path);
        }
        return false;
    }

    QJsonParseError parse_err{};
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &parse_err);
    file.close();

    if (parse_err.error != QJsonParseError::NoError || !doc.isObject()) {
        if (err) {
            *err = QStringLiteral("Unified OCR: invalid ocr_vocab_16384.json (%1)").arg(parse_err.errorString());
        }
        return false;
    }

    const QJsonArray tokens = doc.object().value(QStringLiteral("tokens")).toArray();
    if (tokens.size() != kVocabSize) {
        if (err) {
            *err = QStringLiteral("Unified OCR: expected %1 vocab tokens, found %2")
                       .arg(kVocabSize)
                       .arg(tokens.size());
        }
        return false;
    }

    m_vocab.reserve(static_cast<size_t>(kVocabSize));
    for (const QJsonValue& val : tokens) {
        const QByteArray utf8 = val.toString().toUtf8();
        m_vocab.emplace_back(utf8.constData(), static_cast<size_t>(utf8.size()));
    }
    return true;
}

bool OcrRunner::load(bool use_jit_cache, QString* err) {
    if (is_loaded()) {
        return true;
    }
    unload();

    if (!load_vocab(err)) {
        return false;
    }

    const size_t pixel_elems = static_cast<size_t>(4) * kCropSize * kCropSize;

    if (m_backend_kind == InferenceBackendKind::OpenVino) {
        m_ov_encoder = OpenVinoRuntime::instance().load_engine(
            QStringLiteral("ocr_encoder"),
            QStringLiteral("ocr_encoder.xml"),
            OvModelRole::OcrEncoder,
            err);
        if (!m_ov_encoder) {
            unload();
            return false;
        }

        m_ov_decoder = OpenVinoRuntime::instance().load_engine(
            QStringLiteral("ocr_decoder"),
            QStringLiteral("ocr_decoder.xml"),
            OvModelRole::OcrDecoder,
            err);
        if (!m_ov_decoder) {
            unload();
            return false;
        }

        m_h_pixel_4ch.resize(pixel_elems);
        m_roi_gate.resize(static_cast<size_t>(kCropSize) * kCropSize);
        m_loaded.store(true, std::memory_order_release);
        return true;
    }

    m_encoder = TrtRtxRuntime::instance().load_engine(
        QStringLiteral("ocr_encoder"),
        QStringLiteral("ocr_encoder.trt"),
        /*enable_cuda_graph=*/true,
        use_jit_cache,
        err);
    if (!m_encoder) {
        unload();
        return false;
    }

    m_decoder = TrtRtxRuntime::instance().load_engine(
        QStringLiteral("ocr_decoder"),
        QStringLiteral("ocr_decoder.trt"),
        /*enable_cuda_graph=*/false,
        use_jit_cache,
        err);
    if (!m_decoder) {
        unload();
        return false;
    }

    nvinfer1::Dims enc_dims{};
    enc_dims.nbDims = 4;
    enc_dims.d[0] = 1;
    enc_dims.d[1] = 4;
    enc_dims.d[2] = kCropSize;
    enc_dims.d[3] = kCropSize;
    if (!m_encoder->set_input_shape("pixel_4ch", enc_dims)) {
        if (err) {
            *err = QStringLiteral("Unified OCR: set_input_shape('pixel_4ch') failed");
        }
        unload();
        return false;
    }

    const size_t cross_elems = static_cast<size_t>(kNumLayers) * 1u * kNumHeads * kCrossLen * kHeadDim;
    const size_t self_elems = static_cast<size_t>(kNumLayers) * 1u * kNumHeads * kMaxPastLen * kHeadDim;
    const size_t logits_elems = static_cast<size_t>(2) * kVocabSize;

    if (!m_d_pixel_4ch.ensure(pixel_elems * sizeof(float)) ||
        !m_d_cross_k.ensure(cross_elems * sizeof(float)) ||
        !m_d_cross_v.ensure(cross_elems * sizeof(float)) ||
        !m_d_self_k_a.ensure(self_elems * sizeof(float)) ||
        !m_d_self_k_b.ensure(self_elems * sizeof(float)) ||
        !m_d_self_v_a.ensure(self_elems * sizeof(float)) ||
        !m_d_self_v_b.ensure(self_elems * sizeof(float)) ||
        !m_d_input_ids.ensure(2u * sizeof(int64_t)) ||
        !m_d_logits.ensure(logits_elems * sizeof(float))) {
        if (err) {
            *err = QStringLiteral("Unified OCR: failed to allocate GPU buffers");
        }
        unload();
        return false;
    }

    m_h_pixel_4ch.resize(pixel_elems);
    m_h_logits.resize(logits_elems);
    m_roi_gate.resize(static_cast<size_t>(kCropSize) * kCropSize);
    m_loaded.store(true, std::memory_order_release);
    return true;
}

void OcrRunner::unload() noexcept {
    m_loaded.store(false, std::memory_order_release);
    m_d_pixel_4ch.free();
    m_d_cross_k.free();
    m_d_cross_v.free();
    m_d_self_k_a.free();
    m_d_self_k_b.free();
    m_d_self_v_a.free();
    m_d_self_v_b.free();
    m_d_input_ids.free();
    m_d_logits.free();

    m_h_pixel_4ch.clear();
    m_h_pixel_4ch.shrink_to_fit();
    m_h_logits.clear();
    m_h_logits.shrink_to_fit();
    m_roi_gate.clear();
    m_roi_gate.shrink_to_fit();

    if (m_ov_decoder) {
        m_ov_decoder->unload();
        m_ov_decoder.reset();
    }
    if (m_ov_encoder) {
        m_ov_encoder->unload();
        m_ov_encoder.reset();
    }
    if (m_decoder) {
        m_decoder->unload();
        m_decoder.reset();
    }
    if (m_encoder) {
        m_encoder->unload();
        m_encoder.reset();
    }
    m_vocab.clear();
    m_vocab.shrink_to_fit();
}

bool OcrRunner::parse_sequence(
    const std::vector<int64_t>& seq,
    float crop_scale,
    OcrStyleResult& out) const
{
    out = OcrStyleResult{};
    map_btype_slot(0, out.btype_id, out.btype_name, out.vault_class_id);

    // Strip <bos>=1 and <pad>=0, truncate at first <eos>=2.
    std::vector<int64_t> tokens;
    tokens.reserve(seq.size());
    for (const int64_t tid : seq) {
        if (tid == kTokEos) {
            break;
        }
        if (tid == kTokBos || tid == kTokPad) {
            continue;
        }
        tokens.push_back(tid);
    }

    // Locate <text> (id == 17) first so text detokenization still succeeds even if metadata is malformed.
    size_t text_pos = tokens.size();
    for (size_t i = 0; i < tokens.size(); ++i) {
        if (tokens[i] == kTokText) {
            text_pos = i;
            break;
        }
    }
    const bool found_text = (text_pos < tokens.size());

    if (found_text) {
        std::string utf8_out;
        std::string byte_buf;
        utf8_out.reserve(128);

        auto flush_bytes = [&]() {
            if (!byte_buf.empty()) {
                utf8_out.append(byte_buf);
                byte_buf.clear();
            }
        };

        for (size_t i = text_pos + 1; i < tokens.size(); ++i) {
            const int64_t tid = tokens[i];
            if (tid >= kTokByteStart && tid <= kTokByteEnd) {
                byte_buf.push_back(static_cast<char>(static_cast<uint8_t>(tid - kTokByteStart)));
            }
            else {
                flush_bytes();
                if (tid >= kTokVocabStart && static_cast<size_t>(tid) < m_vocab.size()) {
                    utf8_out.append(m_vocab[static_cast<size_t>(tid)]);
                }
            }
        }
        flush_bytes();
        out.text = QString::fromUtf8(utf8_out.data(), static_cast<qsizetype>(utf8_out.size()));
    }

    // Deterministic <task:full> metadata state machine over tokens[0 .. text_pos).
    const size_t meta_end = text_pos;
    size_t pos = 0;
    bool meta_ok = true;

    const float inv_scale = (crop_scale > 1e-6f && crop_scale < 1.0f) ? (1.0f / crop_scale) : 1.0f;

    auto read_bin = [&](int& out_bin) -> bool {
        if (pos >= meta_end) {
            return false;
        }
        const int64_t t = tokens[pos];
        if (t < kTokBinStart || t > kTokBinEnd) {
            return false;
        }
        out_bin = static_cast<int>(t - kTokBinStart);
        ++pos;
        return true;
    };

    // 1. Optional leading <task:full> (id 4)
    if (pos < meta_end && tokens[pos] == kTokTaskFull) {
        ++pos;
    }

    // 2. <btype_k> (18..49)
    if (pos < meta_end && tokens[pos] >= kTokBtypeStart && tokens[pos] <= kTokBtypeEnd) {
        const int slot = static_cast<int>(tokens[pos] - kTokBtypeStart);
        map_btype_slot(slot, out.btype_id, out.btype_name, out.vault_class_id);
        ++pos;
    }
    else {
        meta_ok = false;
    }

    // 3. <dir:horiz> (6) | <dir:vert> (7)
    if (meta_ok && pos < meta_end && (tokens[pos] == kTokDirHoriz || tokens[pos] == kTokDirVert)) {
        out.is_vertical = (tokens[pos] == kTokDirVert);
        ++pos;
    }
    else {
        meta_ok = false;
    }

    // 4. <tilt_bin>
    int b_tilt = 128;
    if (meta_ok && read_bin(b_tilt)) {
        out.tilt_deg = (static_cast<float>(b_tilt) / 255.0f) * 180.0f - 90.0f;
    }
    else {
        meta_ok = false;
    }

    // 5. Fill: <fill:solid> + 3 bins | <fill:grad> + 7 bins
    if (meta_ok && pos < meta_end) {
        const int64_t ft = tokens[pos++];
        if (ft == kTokFillSolid) {
            int L = 0, a = 128, b = 128;
            if (read_bin(L) && read_bin(a) && read_bin(b)) {
                out.fill_gradient = false;
                out.fill_c1 = lab_bins_to_qcolor(L, a, b);
                out.fill_c2 = out.fill_c1;
            }
            else {
                meta_ok = false;
            }
        }
        else if (ft == kTokFillGrad) {
            int L1 = 0, a1 = 128, b1 = 128, L2 = 0, a2 = 128, b2 = 128, ang = 0;
            if (read_bin(L1) && read_bin(a1) && read_bin(b1) &&
                read_bin(L2) && read_bin(a2) && read_bin(b2) && read_bin(ang)) {
                out.fill_gradient = true;
                out.fill_c1 = lab_bins_to_qcolor(L1, a1, b1);
                out.fill_c2 = lab_bins_to_qcolor(L2, a2, b2);
                out.fill_grad_angle = (static_cast<float>(ang) / 256.0f) * 360.0f;
            }
            else {
                meta_ok = false;
            }
        }
        else {
            meta_ok = false;
        }
    }
    else {
        meta_ok = false;
    }

    // 6. Stroke: <stroke:none> | <stroke:solid> + 4 bins | <stroke:grad> + 8 bins
    if (meta_ok && pos < meta_end) {
        const int64_t st = tokens[pos++];
        if (st == kTokStrokeNone) {
            out.stroke_mode = 0;
            out.stroke_px = 0.0f;
        }
        else if (st == kTokStrokeSol) {
            int px = 0, L = 0, a = 128, b = 128;
            if (read_bin(px) && read_bin(L) && read_bin(a) && read_bin(b)) {
                out.stroke_mode = 1;
                out.stroke_px = (static_cast<float>(px) / 8.0f) * inv_scale;
                out.stroke_c1 = lab_bins_to_qcolor(L, a, b);
                out.stroke_c2 = out.stroke_c1;
            }
            else {
                meta_ok = false;
            }
        }
        else if (st == kTokStrokeGrad) {
            int px = 0, L1 = 0, a1 = 128, b1 = 128, L2 = 0, a2 = 128, b2 = 128, ang = 0;
            if (read_bin(px) &&
                read_bin(L1) && read_bin(a1) && read_bin(b1) &&
                read_bin(L2) && read_bin(a2) && read_bin(b2) && read_bin(ang)) {
                out.stroke_mode = 2;
                out.stroke_px = (static_cast<float>(px) / 8.0f) * inv_scale;
                out.stroke_c1 = lab_bins_to_qcolor(L1, a1, b1);
                out.stroke_c2 = lab_bins_to_qcolor(L2, a2, b2);
                out.stroke_grad_angle = (static_cast<float>(ang) / 256.0f) * 360.0f;
            }
            else {
                meta_ok = false;
            }
        }
        else {
            meta_ok = false;
        }
    }
    else {
        meta_ok = false;
    }

    // 7. Outer Glow: <glow:none> | <glow:on> + 4 bins
    if (meta_ok && pos < meta_end) {
        const int64_t gt = tokens[pos++];
        if (gt == kTokGlowNone) {
            out.glow_on = false;
            out.glow_px = 0.0f;
        }
        else if (gt == kTokGlowOn) {
            int px = 0, L = 0, a = 128, b = 128;
            if (read_bin(px) && read_bin(L) && read_bin(a) && read_bin(b)) {
                out.glow_on = true;
                out.glow_px = (static_cast<float>(px) / 4.0f) * inv_scale;
                out.glow_color = lab_bins_to_qcolor(L, a, b);
            }
            else {
                meta_ok = false;
            }
        }
        else {
            meta_ok = false;
        }
    }
    else {
        meta_ok = false;
    }

    // 8. Drop Shadow: <shadow:none> | <shadow:on> + 7 bins
    if (meta_ok && pos < meta_end) {
        const int64_t dt = tokens[pos++];
        if (dt == kTokShadNone) {
            out.shadow_on = false;
        }
        else if (dt == kTokShadOn) {
            int dx = 128, dy = 128, blur = 0, opac = 0, L = 0, a = 128, b = 128;
            if (read_bin(dx) && read_bin(dy) && read_bin(blur) && read_bin(opac) &&
                read_bin(L) && read_bin(a) && read_bin(b)) {
                out.shadow_on = true;
                out.shadow_dx = (static_cast<float>(dx) / 4.0f - 32.0f) * inv_scale;
                out.shadow_dy = (static_cast<float>(dy) / 4.0f - 32.0f) * inv_scale;
                out.shadow_blur = (static_cast<float>(blur) / 8.0f) * inv_scale;
                out.shadow_opacity = static_cast<float>(opac) / 255.0f;
                out.shadow_color = lab_bins_to_qcolor(L, a, b);
            }
            else {
                meta_ok = false;
            }
        }
        else {
            meta_ok = false;
        }
    }
    else {
        meta_ok = false;
    }

    // Parser resilience (docs/ocr.md 4.2): preserve decoded text whenever <text> (id 17)
    // is present, even if a metadata token was malformed (safe default metadata applies).
    if (found_text && !meta_ok) {
        LOG_WARN(QStringLiteral("[OCR] Malformed styling metadata before <text>; preserving decoded text with default styling."));
    }
    out.valid = found_text;
    return out.valid;
}

bool OcrRunner::recognize_bubble(
    const cv::Mat& page_rgb,
    const cv::Mat& full_prob,
    const std::vector<RfDetrBox>& all_text_boxes,
    int box_idx,
    OcrStyleResult& out,
    QString* err)
{
    out = OcrStyleResult{};
    if (!is_loaded()) {
        if (err) {
            *err = QStringLiteral("Unified OCR: engine or vocabulary is not loaded");
        }
        return false;
    }
    if (page_rgb.empty() || box_idx < 0 || static_cast<size_t>(box_idx) >= all_text_boxes.size()) {
        if (err) {
            *err = QStringLiteral("Unified OCR: invalid image or box index");
        }
        return false;
    }

    cv::Mat rgb_u8;
    if (page_rgb.type() == CV_8UC3) {
        rgb_u8 = page_rgb;
    }
    else if (page_rgb.type() == CV_8UC4) {
        cv::cvtColor(page_rgb, rgb_u8, cv::COLOR_RGBA2RGB);
    }
    else if (page_rgb.type() == CV_8UC1) {
        cv::cvtColor(page_rgb, rgb_u8, cv::COLOR_GRAY2RGB);
    }
    else {
        page_rgb.convertTo(rgb_u8, CV_8U);
        if (rgb_u8.channels() == 1) {
            cv::cvtColor(rgb_u8, rgb_u8, cv::COLOR_GRAY2RGB);
        }
        else if (rgb_u8.channels() == 4) {
            cv::cvtColor(rgb_u8, rgb_u8, cv::COLOR_RGBA2RGB);
        }
    }

    const int W = rgb_u8.cols;
    const int H = rgb_u8.rows;
    const bool has_prob_f32 = (!full_prob.empty() &&
                               full_prob.type() == CV_32FC1 &&
                               full_prob.cols == W &&
                               full_prob.rows == H);
    const bool has_prob_u8 = (!full_prob.empty() &&
                              full_prob.type() == CV_8UC1 &&
                              full_prob.cols == W &&
                              full_prob.rows == H);
    const bool has_prob = has_prob_f32 || has_prob_u8;

    auto extract_prob_slice_f32 = [&](const cv::Rect& rect) -> cv::Mat {
        if (has_prob_f32) {
            return full_prob(rect);
        }
        cv::Mat f32;
        full_prob(rect).convertTo(f32, CV_32FC1, 1.0 / 255.0);
        return f32;
    };

    const RfDetrBox& box = all_text_boxes[static_cast<size_t>(box_idx)];

    // 1. Expanded ROI (exact RF-DETR expansion rule).
    cv::Rect2f roi = box.expanded_roi;
    if (roi.width <= 0.0f || roi.height <= 0.0f) {
        const float scale = (box.is_borderless || box.is_sfx) ? 1.50f : 1.15f;
        const float pad = (box.is_borderless || box.is_sfx) ? 20.0f : 8.0f;
        roi = RfDetrRunner::expand_roi(box.tight_box, scale, pad, W, H);
    }

    const float rx1 = roi.x;
    const float ry1 = roi.y;
    const float rx2 = roi.x + roi.width;
    const float ry2 = roi.y + roi.height;
    const float rw = rx2 - rx1;
    const float rh = ry2 - ry1;
    const float cx = 0.5f * (rx1 + rx2);
    const float cy = 0.5f * (ry1 + ry2);

    // 2. Extract 512x512 aspect-ratio-preserving crop + track crop_scale (docs/ocr.md Section 2).
    int x0 = 0;
    int y0 = 0;
    float crop_scale = 1.0f;
    cv::Mat raw_crop;
    cv::Mat prob_crop;

    if (rw <= 480.0f && rh <= 480.0f) {
        crop_scale = 1.0f;
        x0 = (W >= kCropSize) ? std::clamp(static_cast<int>(std::lround(cx - 256.0f)), 0, W - kCropSize) : 0;
        y0 = (H >= kCropSize) ? std::clamp(static_cast<int>(std::lround(cy - 256.0f)), 0, H - kCropSize) : 0;
        const int vw = std::min(kCropSize, W - x0);
        const int vh = std::min(kCropSize, H - y0);
        const cv::Rect sub_rect(x0, y0, vw, vh);

        const cv::Mat rgb_slice = rgb_u8(sub_rect);
        if (vw < kCropSize || vh < kCropSize) {
            const int bmode = (vw >= 2 && vh >= 2) ? cv::BORDER_REFLECT_101 : cv::BORDER_REPLICATE;
            cv::copyMakeBorder(rgb_slice, raw_crop, 0, kCropSize - vh, 0, kCropSize - vw, bmode);
        }
        else {
            raw_crop = rgb_slice;
        }

        if (has_prob) {
            const cv::Mat prob_slice = extract_prob_slice_f32(sub_rect);
            if (vw < kCropSize || vh < kCropSize) {
                cv::copyMakeBorder(prob_slice, prob_crop, 0, kCropSize - vh, 0, kCropSize - vw,
                                   cv::BORDER_CONSTANT, cv::Scalar(0.0f));
            }
            else {
                prob_crop = prob_slice;
            }
        }
        else {
            prob_crop = cv::Mat::zeros(kCropSize, kCropSize, CV_32FC1);
        }
    }
    else {
        const int side = std::max(1, std::min(static_cast<int>(std::ceil(std::max(rw, rh) * 1.15f)), std::max(W, H)));
        x0 = (W >= side) ? std::clamp(static_cast<int>(std::lround(cx - 0.5f * static_cast<float>(side))), 0, W - side) : 0;
        y0 = (H >= side) ? std::clamp(static_cast<int>(std::lround(cy - 0.5f * static_cast<float>(side))), 0, H - side) : 0;
        const int vw = std::min(side, W - x0);
        const int vh = std::min(side, H - y0);
        const int sq = std::max(vw, vh);
        const cv::Rect sub_rect(x0, y0, vw, vh);

        cv::Mat sq_rgb;
        const cv::Mat rgb_slice = rgb_u8(sub_rect);
        if (vw < sq || vh < sq) {
            const int bmode = (vw >= 2 && vh >= 2) ? cv::BORDER_REFLECT_101 : cv::BORDER_REPLICATE;
            cv::copyMakeBorder(rgb_slice, sq_rgb, 0, sq - vh, 0, sq - vw, bmode);
        }
        else {
            sq_rgb = rgb_slice;
        }
        cv::resize(sq_rgb, raw_crop, cv::Size(kCropSize, kCropSize), 0.0, 0.0, cv::INTER_AREA);

        if (has_prob) {
            cv::Mat sq_prob;
            const cv::Mat prob_slice = extract_prob_slice_f32(sub_rect);
            if (vw < sq || vh < sq) {
                cv::copyMakeBorder(prob_slice, sq_prob, 0, sq - vh, 0, sq - vw,
                                   cv::BORDER_CONSTANT, cv::Scalar(0.0f));
            }
            else {
                sq_prob = prob_slice;
            }
            cv::resize(sq_prob, prob_crop, cv::Size(kCropSize, kCropSize), 0.0, 0.0, cv::INTER_LINEAR);
        }
        else {
            prob_crop = cv::Mat::zeros(kCropSize, kCropSize, CV_32FC1);
        }

        crop_scale = static_cast<float>(kCropSize) / static_cast<float>(sq);
    }

    // 3. Voronoi multi-bubble gate on Channel 4 (docs/ocr.md Step 4).
    std::memset(m_roi_gate.data(), 0, m_roi_gate.size());

    const int gx1 = std::clamp(static_cast<int>(std::floor((rx1 - static_cast<float>(x0)) * crop_scale)), 0, kCropSize);
    const int gy1 = std::clamp(static_cast<int>(std::floor((ry1 - static_cast<float>(y0)) * crop_scale)), 0, kCropSize);
    const int gx2 = std::clamp(static_cast<int>(std::ceil((rx2 - static_cast<float>(x0)) * crop_scale)), 0, kCropSize);
    const int gy2 = std::clamp(static_cast<int>(std::ceil((ry2 - static_cast<float>(y0)) * crop_scale)), 0, kCropSize);

    for (int y = gy1; y < gy2; ++y) {
        std::memset(m_roi_gate.data() + static_cast<size_t>(y) * kCropSize + static_cast<size_t>(gx1),
                    1,
                    static_cast<size_t>(gx2 - gx1));
    }

    const cv::Rect2f& tb = box.tight_box;
    const float b_area = std::max(1.0f, tb.width * tb.height);
    const float bcx = ((tb.x + 0.5f * tb.width) - static_cast<float>(x0)) * crop_scale;
    const float bcy = ((tb.y + 0.5f * tb.height) - static_cast<float>(y0)) * crop_scale;

    for (size_t j = 0; j < all_text_boxes.size(); ++j) {
        if (static_cast<int>(j) == box_idx || all_text_boxes[j].is_watermark) {
            continue;
        }
        const cv::Rect2f& ob = all_text_boxes[j].tight_box;
        if (rect_intersection_area(tb, ob) / b_area >= 0.35f) {
            continue;
        }

        const float fox1 = (ob.x - static_cast<float>(x0)) * crop_scale;
        const float foy1 = (ob.y - static_cast<float>(y0)) * crop_scale;
        const float fox2 = (ob.x + ob.width - static_cast<float>(x0)) * crop_scale;
        const float foy2 = (ob.y + ob.height - static_cast<float>(y0)) * crop_scale;

        const int ox1 = std::max(gx1, std::clamp(static_cast<int>(std::floor(fox1)), 0, kCropSize));
        const int oy1 = std::max(gy1, std::clamp(static_cast<int>(std::floor(foy1)), 0, kCropSize));
        const int ox2 = std::min(gx2, std::clamp(static_cast<int>(std::ceil(fox2)), 0, kCropSize));
        const int oy2 = std::min(gy2, std::clamp(static_cast<int>(std::ceil(foy2)), 0, kCropSize));
        if (ox2 <= ox1 || oy2 <= oy1) {
            continue;
        }

        const float ocx = 0.5f * (fox1 + fox2);
        const float ocy = 0.5f * (foy1 + foy2);

        for (int y = oy1; y < oy2; ++y) {
            const float fy = static_cast<float>(y);
            const float doy = fy - ocy;
            const float dby = fy - bcy;
            const float doy2 = doy * doy;
            const float dby2 = dby * dby;
            uint8_t* gate_row = m_roi_gate.data() + static_cast<size_t>(y) * kCropSize;
            for (int x = ox1; x < ox2; ++x) {
                const float fx = static_cast<float>(x);
                const float dox = fx - ocx;
                const float dbx = fx - bcx;
                if (dox * dox + doy2 <= dbx * dbx + dby2) {
                    gate_row[x] = 0;
                }
            }
        }
    }

    // 4. Pack [1, 4, 512, 512]: Ch 0..2 = rgb * 2/255 - 1, Ch 3 = gated prob_crop.
    static const std::array<float, 256> lut_m11 = []() {
        std::array<float, 256> t{};
        for (int i = 0; i < 256; ++i) {
            t[static_cast<size_t>(i)] = static_cast<float>(i) * (2.0f / 255.0f) - 1.0f;
        }
        return t;
    }();

    constexpr size_t kPlane = static_cast<size_t>(kCropSize) * static_cast<size_t>(kCropSize);
    float* dst_r = m_h_pixel_4ch.data();
    float* dst_g = dst_r + kPlane;
    float* dst_b = dst_g + kPlane;
    float* dst_p = dst_b + kPlane;

    for (int y = 0; y < kCropSize; ++y) {
        const uint8_t* rgb_row = raw_crop.ptr<uint8_t>(y);
        const float* prob_row = prob_crop.ptr<float>(y);
        const uint8_t* gate_row = m_roi_gate.data() + static_cast<size_t>(y) * kCropSize;
        const size_t row_off = static_cast<size_t>(y) * kCropSize;
        for (int x = 0; x < kCropSize; ++x) {
            const uint8_t* px = rgb_row + static_cast<size_t>(x) * 3u;
            const size_t idx = row_off + static_cast<size_t>(x);
            dst_r[idx] = lut_m11[px[0]];
            dst_g[idx] = lut_m11[px[1]];
            dst_b[idx] = lut_m11[px[2]];
            dst_p[idx] = gate_row[x] ? prob_row[x] : 0.0f;
        }
    }

    if (m_backend_kind == InferenceBackendKind::OpenVino) {
        // 5. Run OpenVINO Encoder ONCE -> zero-copy cross_k & cross_v bound directly to decoder!
        if (!m_ov_encoder->set_input_host_ptr(
                "pixel_4ch",
                ov_element_type_e::F32,
                { 1, 4, kCropSize, kCropSize },
                m_h_pixel_4ch.data(),
                err) ||
            !m_ov_encoder->infer(err)) {
            return false;
        }

        // Keep cross_k and cross_v handles alive across the entire autoregressive decode loop.
        OvTensorHandle cross_k = m_ov_encoder->get_output_tensor("cross_k", err);
        OvTensorHandle cross_v = m_ov_encoder->get_output_tensor("cross_v", err);
        if (!cross_k || !cross_v) {
            return false;
        }

        if (!m_ov_decoder->set_input_tensor("cross_k", cross_k.get(), err) ||
            !m_ov_decoder->set_input_tensor("cross_v", cross_v.get(), err)) {
            return false;
        }

        std::vector<int64_t> seq;
        seq.reserve(static_cast<size_t>(kMaxNewTokens) + 2u);
        seq.push_back(kTokTaskFull);

        // 6a. Prefill step: input_ids = [1, 4], empty past_self_k/v [8, 1, 12, 0, 64].
        int64_t prefill_ids[2] = { kTokBos, kTokTaskFull };
        OvTensorHandle past_k = OvTensorHandle::create_allocated(
            ov_element_type_e::F32, { kNumLayers, 1, kNumHeads, 0, kHeadDim }, err);
        OvTensorHandle past_v = OvTensorHandle::create_allocated(
            ov_element_type_e::F32, { kNumLayers, 1, kNumHeads, 0, kHeadDim }, err);
        if (!past_k || !past_v) {
            return false;
        }

        if (!m_ov_decoder->set_input_host_ptr("input_ids", ov_element_type_e::I64, { 1, 2 }, prefill_ids, err) ||
            !m_ov_decoder->set_input_tensor("past_self_k", past_k.get(), err) ||
            !m_ov_decoder->set_input_tensor("past_self_v", past_v.get(), err) ||
            !m_ov_decoder->infer(err)) {
            return false;
        }

        OvTensorHandle logits_t = m_ov_decoder->get_output_tensor("logits", err);
        if (!logits_t || !logits_t.data<const float>() ||
            logits_t.element_count() < static_cast<size_t>(2) * static_cast<size_t>(kVocabSize)) {
            if (err && err->isEmpty()) {
                *err = QStringLiteral("Unified OCR (OpenVINO): invalid prefill logits tensor");
            }
            return false;
        }

        int64_t next_token = argmax_row(logits_t.data<const float>() + kVocabSize, kVocabSize);
        seq.push_back(next_token);

        // 6b. Autoregressive decode loop (clone present_self_k/v into fresh past_k/v — never alias!).
        for (int step = 1; step < kMaxNewTokens && next_token != kTokEos; ++step) {
            if ((step & 15) == 0 && task_cancel_requested()) {
                if (err) {
                    *err = QStringLiteral("Cancelled");
                }
                return false;
            }
            if (step + 1 > kMaxPastLen) {
                break;
            }

            OvTensorHandle pres_k = m_ov_decoder->get_output_tensor("present_self_k", err);
            OvTensorHandle pres_v = m_ov_decoder->get_output_tensor("present_self_v", err);
            if (!pres_k || !pres_v) {
                return false;
            }

            OvTensorHandle next_past_k = OvTensorHandle::clone_from(pres_k.get(), err);
            OvTensorHandle next_past_v = OvTensorHandle::clone_from(pres_v.get(), err);
            if (!next_past_k || !next_past_v) {
                return false;
            }

            past_k = std::move(next_past_k);
            past_v = std::move(next_past_v);

            int64_t step_id = next_token;
            if (!m_ov_decoder->set_input_host_ptr("input_ids", ov_element_type_e::I64, { 1, 1 }, &step_id, err) ||
                !m_ov_decoder->set_input_tensor("past_self_k", past_k.get(), err) ||
                !m_ov_decoder->set_input_tensor("past_self_v", past_v.get(), err) ||
                !m_ov_decoder->infer(err)) {
                return false;
            }

            logits_t = m_ov_decoder->get_output_tensor("logits", err);
            if (!logits_t || !logits_t.data<const float>() ||
                logits_t.element_count() < static_cast<size_t>(kVocabSize)) {
                if (err && err->isEmpty()) {
                    *err = QStringLiteral("Unified OCR (OpenVINO): invalid decode logits tensor at step %1").arg(step);
                }
                return false;
            }

            next_token = argmax_row(logits_t.data<const float>(), kVocabSize);
            seq.push_back(next_token);
        }

        (void)parse_sequence(seq, crop_scale, out);
        return true;
    }

    // 5. Run Encoder ONCE -> cross_k & cross_v remain GPU-resident!
    if (!m_encoder->set_tensor_address("pixel_4ch", m_d_pixel_4ch.data()) ||
        !m_encoder->set_tensor_address("cross_k", m_d_cross_k.data()) ||
        !m_encoder->set_tensor_address("cross_v", m_d_cross_v.data())) {
        if (err) {
            *err = QStringLiteral("Unified OCR: failed to bind encoder tensor addresses");
        }
        return false;
    }

    if (!m_d_pixel_4ch.upload_async(m_h_pixel_4ch.data(), m_h_pixel_4ch.size() * sizeof(float), m_encoder->stream()) ||
        !m_encoder->enqueue_and_sync()) {
        if (err) {
            *err = QStringLiteral("Unified OCR: encoder execution failed");
        }
        return false;
    }

    // 6. Bind constant cross_k/v once on decoder, then run prefill + autoregressive decode loop.
    nvinfer1::Dims cross_dims{};
    cross_dims.nbDims = 5;
    cross_dims.d[0] = kNumLayers;
    cross_dims.d[1] = 1;
    cross_dims.d[2] = kNumHeads;
    cross_dims.d[3] = kCrossLen;
    cross_dims.d[4] = kHeadDim;

    if (!m_decoder->set_input_shape("cross_k", cross_dims) ||
        !m_decoder->set_input_shape("cross_v", cross_dims) ||
        !m_decoder->set_tensor_address("cross_k", m_d_cross_k.data()) ||
        !m_decoder->set_tensor_address("cross_v", m_d_cross_v.data()) ||
        !m_decoder->set_tensor_address("input_ids", m_d_input_ids.data()) ||
        !m_decoder->set_tensor_address("logits", m_d_logits.data())) {
        if (err) {
            *err = QStringLiteral("Unified OCR: failed to bind decoder constant tensors");
        }
        return false;
    }

    std::vector<int64_t> seq;
    seq.reserve(static_cast<size_t>(kMaxNewTokens) + 2u);
    seq.push_back(kTokTaskFull);

    int cur_buf = 0; // 0 = A holds latest self-KV, 1 = B holds latest self-KV
    int64_t next_token = kTokTaskFull;
    const cudaStream_t dec_stream = m_decoder->stream();

    for (int step = 0; step < kMaxNewTokens; ++step) {
        if ((step & 15) == 0 && task_cancel_requested()) {
            if (err) {
                *err = QStringLiteral("Cancelled");
            }
            return false;
        }

        const int64_t T = (step == 0) ? 2 : 1;
        const int64_t P = (step == 0) ? 0 : static_cast<int64_t>(step + 1);

        int64_t h_ids[2] = { kTokBos, kTokTaskFull };
        if (step > 0) {
            h_ids[0] = next_token;
        }

        nvinfer1::Dims id_dims{};
        id_dims.nbDims = 2;
        id_dims.d[0] = 1;
        id_dims.d[1] = T;

        nvinfer1::Dims past_dims{};
        past_dims.nbDims = 5;
        past_dims.d[0] = kNumLayers;
        past_dims.d[1] = 1;
        past_dims.d[2] = kNumHeads;
        past_dims.d[3] = P;
        past_dims.d[4] = kHeadDim;

        void* past_k_ptr = nullptr;
        void* past_v_ptr = nullptr;
        void* pres_k_ptr = nullptr;
        void* pres_v_ptr = nullptr;

        if (step == 0) {
            // CRITICAL (docs/tensorrt_rtx.md 3.1): TRT-RTX requires non-null dummy GPU pointer for P=0!
            past_k_ptr = m_decoder->dummy_gpu_ptr();
            past_v_ptr = m_decoder->dummy_gpu_ptr();
            pres_k_ptr = m_d_self_k_a.data();
            pres_v_ptr = m_d_self_v_a.data();
            cur_buf = 0;
        }
        else if (cur_buf == 0) {
            past_k_ptr = m_d_self_k_a.data();
            past_v_ptr = m_d_self_v_a.data();
            pres_k_ptr = m_d_self_k_b.data();
            pres_v_ptr = m_d_self_v_b.data();
            cur_buf = 1;
        }
        else {
            past_k_ptr = m_d_self_k_b.data();
            past_v_ptr = m_d_self_v_b.data();
            pres_k_ptr = m_d_self_k_a.data();
            pres_v_ptr = m_d_self_v_a.data();
            cur_buf = 0;
        }

        if (!m_decoder->set_input_shape("input_ids", id_dims) ||
            !m_decoder->set_input_shape("past_self_k", past_dims) ||
            !m_decoder->set_input_shape("past_self_v", past_dims) ||
            !m_decoder->set_tensor_address("past_self_k", past_k_ptr) ||
            !m_decoder->set_tensor_address("past_self_v", past_v_ptr) ||
            !m_decoder->set_tensor_address("present_self_k", pres_k_ptr) ||
            !m_decoder->set_tensor_address("present_self_v", pres_v_ptr)) {
            if (err) {
                *err = QStringLiteral("Unified OCR: failed to bind decoder step %1 tensors").arg(step);
            }
            return false;
        }

        const size_t logits_bytes = static_cast<size_t>(T) * static_cast<size_t>(kVocabSize) * sizeof(float);
        if (!m_d_input_ids.upload_async(h_ids, static_cast<size_t>(T) * sizeof(int64_t), dec_stream) ||
            !m_decoder->enqueue() ||
            !m_d_logits.download_async(m_h_logits.data(), logits_bytes, dec_stream) ||
            !m_decoder->sync()) {
            if (err) {
                *err = QStringLiteral("Unified OCR: decoder step %1 execution failed").arg(step);
            }
            return false;
        }

        const float* last_row = m_h_logits.data() + static_cast<size_t>(T - 1) * static_cast<size_t>(kVocabSize);
        next_token = argmax_row(last_row, kVocabSize);
        seq.push_back(next_token);

        if (next_token == kTokEos) {
            break;
        }
    }

    (void)parse_sequence(seq, crop_scale, out);
    return true;
}

bool OcrRunner::recognize_page(
    const cv::Mat& page_rgb,
    const cv::Mat& full_prob,
    const std::vector<RfDetrBox>& text_boxes,
    std::vector<OcrStyleResult>& out_results,
    const std::function<void(int done, int total)>& progress_cb,
    QString* err)
{
    out_results.clear();
    if (text_boxes.empty()) {
        return true;
    }
    if (!is_loaded()) {
        if (err) {
            *err = QStringLiteral("Unified OCR: engine or vocabulary is not loaded");
        }
        return false;
    }

    const int total = static_cast<int>(text_boxes.size());
    out_results.resize(text_boxes.size());

    for (int i = 0; i < total; ++i) {
        if (task_cancel_requested()) {
            if (err) {
                *err = QStringLiteral("Cancelled");
            }
            return false;
        }

        if (!recognize_bubble(page_rgb, full_prob, text_boxes, i, out_results[static_cast<size_t>(i)], err)) {
            return false;
        }

        if (progress_cb) {
            progress_cb(i + 1, total);
        }
    }

    return true;
}

} // namespace axis_engine
