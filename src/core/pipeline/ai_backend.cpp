#include "ai_backend.h"
#include "src/core/translation/google_translator.h"
#include "src/storage/config_mgr.h"
#include <algorithm>

namespace {

const char* kNotLoadedMsg = "Models are not installed yet.";

} // namespace

QStringList ai_backend::missing_models_for_pack(int pack_tier) const {
    const int tier = std::clamp(pack_tier, 1, 3);
    const BackendStatus st = status();
    if (!st.connected && st.models.empty()) {
        return { QString::fromLatin1(kNotLoadedMsg) };
    }
    QStringList missing;
    for (const ModelSlotInfo& m : st.models) {
        if (m.min_pack_tier <= tier && !m.available) {
            missing << (m.filename.isEmpty()
                            ? m.role
                            : QString("%1 (%2)").arg(m.role, m.filename));
        }
    }
    return missing;
}

BackendCallResult ai_backend::detect_masks_only(
    const cv::Mat& page_rgb,
    const QString& page_key,
    PageAnalysisResult& out,
    const BackendProgressFn& progress)
{
    Q_UNUSED(page_key);
    out = PageAnalysisResult{};
    const BackendCallResult res = detect_text(page_rgb, out.dilated_mask, progress);
    out.raw_hisam_mask = out.dilated_mask.clone();
    return res;
}

bool ai_backend::has_detected_page(const QString& page_key) const {
    Q_UNUSED(page_key);
    return false;
}

BackendCallResult ai_backend::run_ocr_and_geometry(
    const cv::Mat& orig_rgb,
    const cv::Mat& cleaned_rgb,
    const QString& page_key,
    std::vector<DetectedBubbleMeta>& out_bubbles,
    const BackendProgressFn& progress)
{
    Q_UNUSED(orig_rgb);
    Q_UNUSED(cleaned_rgb);
    Q_UNUSED(page_key);
    Q_UNUSED(progress);
    out_bubbles.clear();
    return BackendCallResult{ false, false, kNotLoadedMsg };
}

BackendCallResult ai_backend::detect_and_ocr(
    const cv::Mat& page_rgb,
    const QString& page_key,
    PageAnalysisResult& out,
    const BackendProgressFn& progress)
{
    return detect_masks_only(page_rgb, page_key, out, progress);
}

BackendCallResult ai_backend::clean_page_full(
    cv::Mat& page_rgb,
    const cv::Mat& mask,
    const QString& page_key,
    InpaintEngine mode,
    std::vector<DetectedBubbleMeta>& inout_bubbles,
    const BackendProgressFn& progress,
    cv::Mat* out_applied_mask)
{
    Q_UNUSED(page_key);
    Q_UNUSED(inout_bubbles);
    if (out_applied_mask && !page_rgb.empty()) {
        if (!mask.empty() && mask.size() == page_rgb.size()) {
            cv::Mat gray;
            if (mask.type() == CV_8UC1) gray = mask;
            else if (mask.channels() == 3) cv::cvtColor(mask, gray, cv::COLOR_RGB2GRAY);
            else if (mask.channels() == 4) cv::cvtColor(mask, gray, cv::COLOR_RGBA2GRAY);
            else gray = cv::Mat::zeros(page_rgb.size(), CV_8UC1);
            cv::threshold(gray, *out_applied_mask, 127.0, 255.0, cv::THRESH_BINARY);
        }
        else {
            *out_applied_mask = cv::Mat::zeros(page_rgb.size(), CV_8UC1);
        }
    }
    return inpaint_page(page_rgb, mask, mode, progress);
}

BackendCallResult ai_backend::translate_lines(
    const QStringList& source_lines,
    const QStringList& existing_translations,
    QStringList& out_translations,
    const BackendProgressFn& progress)
{
    const AppSettings s = config_mgr::instance().get_settings();
    axis_translate::TranslateRequest req;
    req.source_lines = source_lines;
    req.existing_translations = existing_translations;
    req.source_lang = s.trans_source_lang;
    req.target_lang = s.trans_target_lang;
    req.mode = static_cast<axis_translate::TranslationMode>(std::clamp(s.trans_provider, 0, 2));
    req.google_cloud_api_key = s.google_api_key;

    const axis_translate::TranslateResult tr = axis_translate::translate_batch(
        req,
        [&](int done, int total) {
            if (progress && total > 0) {
                const int pct = std::clamp((done * 100) / total, 0, 100);
                progress(pct, QString("Translating %1 / %2...").arg(done).arg(total));
            }
        });

    out_translations = tr.translations;
    if (tr.cancelled) return BackendCallResult{ false, true, "Translation cancelled." };
    if (!tr.ok) return BackendCallResult{ false, false, tr.error };
    return BackendCallResult{
        true,
        false,
        QString("Translated %1 line(s) (%2 preserved).").arg(tr.translated_count).arg(tr.preserved_count)
    };
}

BackendCallResult ai_backend::process_chapter_staged(
    const QStringList& filepaths,
    const QHash<QString, QStringList>& existing_translations_by_page,
    bool run_clean,
    bool run_translate,
    bool run_typeset,
    InpaintEngine mode,
    std::vector<ChapterPageOutput>& out_pages,
    const BackendProgressFn& progress)
{
    Q_UNUSED(filepaths);
    Q_UNUSED(existing_translations_by_page);
    Q_UNUSED(run_clean);
    Q_UNUSED(run_translate);
    Q_UNUSED(run_typeset);
    Q_UNUSED(mode);
    Q_UNUSED(out_pages);
    Q_UNUSED(progress);
    return BackendCallResult{ false, false, kNotLoadedMsg };
}

bool stub_ai_backend::is_connected() const {
    return false;
}

BackendStatus stub_ai_backend::status() const {
    BackendStatus st;
    st.runtime_name = "TensorRT-RTX";
    st.connected = false;
    st.summary = kNotLoadedMsg;
    return st;
}

BackendStatus stub_ai_backend::refresh_models() {
    return status();
}

QString stub_ai_backend::status_bar_text() const {
    return "Standby";
}

BackendCallResult stub_ai_backend::detect_text(
    const cv::Mat& page_rgb,
    cv::Mat& out_mask,
    const BackendProgressFn& progress)
{
    Q_UNUSED(page_rgb);
    Q_UNUSED(out_mask);
    Q_UNUSED(progress);
    return BackendCallResult{ false, false, kNotLoadedMsg };
}

BackendCallResult stub_ai_backend::inpaint_page(
    cv::Mat& page_rgb,
    const cv::Mat& mask,
    InpaintEngine mode,
    const BackendProgressFn& progress)
{
    Q_UNUSED(page_rgb);
    Q_UNUSED(mask);
    Q_UNUSED(mode);
    Q_UNUSED(progress);
    return BackendCallResult{ false, false, kNotLoadedMsg };
}

BackendCallResult stub_ai_backend::free_vram() {
    return BackendCallResult{ true, false, "VRAM cache is clear." };
}

void stub_ai_backend::request_cancel() {
    m_cancelled.store(true, std::memory_order_relaxed);
}

void stub_ai_backend::clear_cancel() {
    m_cancelled.store(false, std::memory_order_relaxed);
}

bool stub_ai_backend::is_cancelled() const {
    return m_cancelled.load(std::memory_order_relaxed);
}
