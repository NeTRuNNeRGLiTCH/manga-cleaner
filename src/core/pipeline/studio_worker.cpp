#include "studio_worker.h"
#include "src/diagnostics/logger.h"
#include <QFile>
#include <algorithm>
#include <vector>

namespace {

cv::Mat decode_image_from_disk_rgb(const QString& filepath) {
    if (filepath.isEmpty()) return cv::Mat();
    QFile f(filepath);
    if (!f.open(QIODevice::ReadOnly)) return cv::Mat();
    const QByteArray raw = f.readAll();
    f.close();
    if (raw.isEmpty()) return cv::Mat();
    const std::vector<uchar> buf(raw.cbegin(), raw.cend());
    cv::Mat dec = cv::imdecode(buf, cv::IMREAD_UNCHANGED);
    if (dec.empty()) return cv::Mat();
    cv::Mat out;
    if (dec.channels() == 4) cv::cvtColor(dec, out, cv::COLOR_BGRA2RGBA);
    else if (dec.channels() == 3) cv::cvtColor(dec, out, cv::COLOR_BGR2RGB);
    else cv::cvtColor(dec, out, cv::COLOR_GRAY2RGB);
    return out;
}

cv::Mat merge_clean_masks(const cv::Mat& existing, const cv::Mat& added, const cv::Size& expected) {
    cv::Mat acc = (!existing.empty() && existing.size() == expected && existing.type() == CV_8UC1)
        ? existing.clone()
        : cv::Mat::zeros(expected, CV_8UC1);
    if (!added.empty() && added.size() == expected) {
        cv::Mat bin;
        if (added.channels() != 1) cv::cvtColor(added, bin, cv::COLOR_BGR2GRAY);
        else bin = added;
        cv::threshold(bin, bin, 0, 255, cv::THRESH_BINARY);
        cv::bitwise_or(acc, bin, acc);
    }
    return acc;
}

} // namespace

studio_worker::studio_worker(
    task_queue* queue,
    session_data* session,
    history_stack* history,
    std::shared_ptr<ai_backend> backend,
    std::shared_ptr<std::mutex> inference_mutex,
    QObject* parent)
    : QThread(parent),
      m_queue(queue),
      m_session(session),
      m_history(history),
      m_backend(std::move(backend)),
      m_inference_mutex(std::move(inference_mutex)) {
    qRegisterMetaType<DetectedBubbleMeta>("DetectedBubbleMeta");
    qRegisterMetaType<QVector<DetectedBubbleMeta>>("QVector<DetectedBubbleMeta>");
    qRegisterMetaType<ChapterPageOutput>("ChapterPageOutput");
    qRegisterMetaType<QVector<ChapterPageOutput>>("QVector<ChapterPageOutput>");
    LOG_TRACE("Studio Worker background thread initialized.");
}

studio_worker::~studio_worker() {
    wait();
}

void studio_worker::set_backend(std::shared_ptr<ai_backend> backend) {
    if (m_inference_mutex) {
        std::lock_guard<std::mutex> lock(*m_inference_mutex);
        m_backend = std::move(backend);
    }
    else {
        m_backend = std::move(backend);
    }
}

cv::Mat studio_worker::to_rgb3(const cv::Mat& src) {
    if (src.empty()) return cv::Mat();
    if (src.channels() == 3) return src.clone();
    cv::Mat out;
    if (src.channels() == 4) cv::cvtColor(src, out, cv::COLOR_RGBA2RGB);
    else cv::cvtColor(src, out, cv::COLOR_GRAY2RGB);
    return out;
}

void studio_worker::run() {
    LOG_INFO("Studio Worker background thread is active and listening for tasks.");
    AI_Task current_task;

    while (m_queue->pop_task(current_task)) {
        try {
            std::unique_lock<std::mutex> gpu_lock;
            if (m_inference_mutex) gpu_lock = std::unique_lock<std::mutex>(*m_inference_mutex);

            std::shared_ptr<ai_backend> active_backend = m_backend;

            // Translate operates purely on the left clipboard text via Google Translate / Placeholder
            // and never requires GPU engines or an open page image.
            const bool requires_gpu_backend = (current_task.type != AI_TaskType::RunTranslatePage);
            const bool requires_active_image = (current_task.type != AI_TaskType::RunChapterScanlate
                                                && current_task.type != AI_TaskType::RunTranslatePage);

            if (requires_gpu_backend && (!active_backend || !active_backend->is_connected())) {
                const QString msg = active_backend
                    ? active_backend->status().summary
                    : QString("TensorRT-RTX models not found.");
                LOG_INFO("Studio Worker skipped task: " + msg);
                emit backend_notice(msg);
                emit task_finished(false);
                m_queue->rearm();
                continue;
            }

            if (requires_active_image && (!m_session || !m_session->has_active_image())) {
                LOG_WARN("Studio Worker received task, but no image is active.");
                emit error_occurred("No active image on canvas.");
                emit task_finished(false);
                m_queue->rearm();
                continue;
            }

            if (!active_backend) {
                emit error_occurred("No AI backend available.");
                emit task_finished(false);
                m_queue->rearm();
                continue;
            }

            switch (current_task.type) {
            case AI_TaskType::RunOCR:
                process_ocr(current_task, *active_backend);
                break;
            case AI_TaskType::RunClean:
                process_clean(current_task, *active_backend);
                break;
            case AI_TaskType::RunTranslatePage:
                process_translate_page(current_task, *active_backend);
                break;
            case AI_TaskType::RunAutoTypesetPage:
                process_auto_typeset_page(current_task, *active_backend);
                break;
            case AI_TaskType::RunChapterScanlate:
                process_chapter_scanlate(current_task, *active_backend);
                break;
            }
        }
        catch (const cv::Exception& e) {
            LOG_ERROR(QString("OpenCV Exception in Studio Worker: ") + e.what());
            emit error_occurred("OpenCV Math Error. Check logs.");
            emit task_finished(false);
        }
        catch (const std::exception& e) {
            LOG_ERROR(QString("Standard Exception in Studio Worker: ") + e.what());
            emit error_occurred(QString("Pipeline Error: %1").arg(e.what()));
            emit task_finished(false);
        }

        m_queue->rearm();
    }
}

// ==========================================================
// Detect Masks button: strictly RF-DETR -> Hi-SAM ONLY (no OCR).
// ==========================================================
void studio_worker::process_ocr(const AI_Task& task, ai_backend& backend) {
    emit task_started("Detecting bubbles & stroke masks...");
    emit progress_updated(5);

    const QString active_before = m_session ? m_session->get_current_filepath() : QString();
    const QString page_key = task.page_key.isEmpty() ? active_before : task.page_key;
    const bool on_same_page_start = (m_session && active_before == page_key && m_session->has_active_image());

    cv::Mat orig_img;
    cv::Mat old_mask;
    if (on_same_page_start) {
        orig_img = m_session->get_original_image();
        if (orig_img.empty()) orig_img = m_session->get_current_image();
        old_mask = m_session->get_current_mask();
    }
    else {
        orig_img = decode_image_from_disk_rgb(page_key);
    }
    if (orig_img.empty()) {
        emit error_occurred("Could not read target page for mask detection.");
        emit task_finished(false);
        return;
    }

    cv::Mat rgb_page = to_rgb3(orig_img);
    PageAnalysisResult analysis;
    const BackendCallResult res = backend.detect_masks_only(
        rgb_page,
        page_key,
        analysis,
        [this](int pct, const QString& status) {
            if (!status.isEmpty()) emit task_started(status);
            emit progress_updated(std::clamp(pct, 0, 100));
        });

    if (res.cancelled || task_cancel_requested()) {
        LOG_INFO("Mask detection cancelled by user.");
        emit progress_updated(0);
        emit task_finished(false);
        return;
    }

    if (!res.ok) {
        emit error_occurred(res.message.isEmpty() ? "Mask detection failed." : res.message);
        emit task_finished(false);
        return;
    }

    if ((analysis.dilated_mask.empty() || cv::countNonZero(analysis.dilated_mask) == 0)
        && analysis.watermarks_detected == 0) {
        emit backend_notice("No text, SFX, or watermarks found on this page.");
        emit task_finished(false);
        return;
    }

    if (!analysis.dilated_mask.empty() && cv::countNonZero(analysis.dilated_mask) > 0) {
        if (m_session && m_session->get_current_filepath() == page_key) {
            if (m_history) m_history->commit_mask_state(old_mask, analysis.dilated_mask);
            m_session->set_mask(analysis.dilated_mask);
        }
        else {
            // User switched pages while detecting — persist mask to disk for page_key without clobbering active page.
            session_data::save_persisted_page_state(page_key, cv::Mat(), analysis.dilated_mask);
        }
    }

    QVector<DetectedBubbleMeta> qbubbles;
    qbubbles.reserve(static_cast<int>(analysis.bubbles.size()));
    for (const auto& b : analysis.bubbles) qbubbles.push_back(b);
    emit page_analysis_ready(page_key, qbubbles, analysis.watermarks_detected);

    emit progress_updated(100);
    LOG_INFO("Detect Masks (RF-DETR + Hi-SAM) completed.");
    emit task_finished(true);
}

// ==========================================================
// Clean Page button: strictly PatchWiper + 3-tier Solid || LaMa -> Moebius.
// Never silently runs Detect Masks or OCR.
// ==========================================================
void studio_worker::process_clean(const AI_Task& task, ai_backend& backend) {
    const QString active_before = m_session ? m_session->get_current_filepath() : QString();
    const QString page_key = task.page_key.isEmpty() ? active_before : task.page_key;
    const bool on_same_page_start = (m_session && active_before == page_key && m_session->has_active_image());

    cv::Mat current_img;
    cv::Mat current_mask;
    cv::Mat before_clean_mask;
    if (on_same_page_start) {
        current_img = m_session->get_current_image();
        current_mask = m_session->get_current_mask();
        before_clean_mask = m_session->get_cleaned_mask();
    }
    else {
        cv::Mat orig = decode_image_from_disk_rgb(page_key);
        if (orig.empty()) {
            emit error_occurred("Could not read target page for cleaning.");
            emit task_finished(false);
            return;
        }
        cv::Mat persisted_img, persisted_mask;
        session_data::load_persisted_page_state(page_key, orig.size(), persisted_img, persisted_mask);
        current_img = persisted_img.empty() ? orig : persisted_img;
        current_mask = persisted_mask.empty() ? cv::Mat::zeros(orig.size(), CV_8UC1) : persisted_mask;
        before_clean_mask = session_data::load_persisted_clean_mask(page_key, orig.size());
    }

    std::vector<DetectedBubbleMeta> bubbles = task.existing_bubbles;

    const bool has_mask = !current_mask.empty() && cv::countNonZero(current_mask) > 0;
    const bool has_cached_detect = backend.has_detected_page(page_key);
    if (!has_mask && !has_cached_detect) {
        emit backend_notice("Run Detect Masks or draw a mask on the canvas first.");
        emit task_finished(false);
        return;
    }

    emit task_started("Cleaning page (Solid || LaMa -> Moebius)...");
    emit progress_updated(8);

    const bool had_alpha = (current_img.channels() == 4);
    cv::Mat work_rgb;
    cv::Mat alpha_channel;
    if (had_alpha) {
        std::vector<cv::Mat> ch;
        cv::split(current_img, ch);
        alpha_channel = ch[3];
        cv::cvtColor(current_img, work_rgb, cv::COLOR_RGBA2RGB);
    }
    else {
        work_rgb = to_rgb3(current_img);
    }

    cv::Mat before_full = current_img.clone();
    cv::Mat applied_mask;

    const BackendCallResult res = backend.clean_page_full(
        work_rgb,
        current_mask,
        page_key,
        task.inpaint_engine,
        bubbles,
        [this](int pct, const QString& status) {
            if (!status.isEmpty()) emit task_started(status);
            emit progress_updated(std::clamp(8 + (pct * 92) / 100, 8, 100));
        },
        &applied_mask);

    if (res.cancelled || task_cancel_requested()) {
        LOG_INFO("Cleaning cancelled by user.");
        emit progress_updated(0);
        emit task_finished(false);
        return;
    }

    if (!res.ok) {
        emit error_occurred(res.message.isEmpty() ? "Cleaning failed." : res.message);
        emit task_finished(false);
        return;
    }

    if (had_alpha) {
        std::vector<cv::Mat> rgb_ch;
        cv::split(work_rgb, rgb_ch);
        cv::Mat new_alpha = alpha_channel.clone();
        const cv::Mat& eff_mask = applied_mask.empty() ? current_mask : applied_mask;
        if (!eff_mask.empty() && eff_mask.size() == new_alpha.size()) {
            new_alpha.setTo(255, eff_mask);
        }
        rgb_ch.push_back(new_alpha);
        cv::merge(rgb_ch, current_img);
    }
    else {
        current_img = work_rgb;
    }

    const cv::Mat& mask_to_record = applied_mask.empty() ? current_mask : applied_mask;
    const bool actually_cleaned_pixels = !mask_to_record.empty() && cv::countNonZero(mask_to_record) > 0;
    const cv::Mat merged_cm = merge_clean_masks(before_clean_mask, mask_to_record, current_img.size());

    if (m_session && m_session->get_current_filepath() == page_key) {
        if (m_history && actually_cleaned_pixels) {
            const cv::Rect full_rect(0, 0, current_img.cols, current_img.rows);
            const cv::Mat prev_cm = before_clean_mask.empty()
                ? cv::Mat::zeros(current_img.size(), CV_8UC1)
                : before_clean_mask;
            m_history->commit_image_patch(full_rect, before_full, current_img, prev_cm, merged_cm);
        }
        // Preserve original image AND accumulate exact cleaning mask for PSD Layer 2!
        m_session->set_cleaned_image(current_img, mask_to_record);
        session_data::save_persisted_clean_mask(page_key, m_session->get_cleaned_mask());
    }
    else {
        // User switched pages mid-clean: persist page_key's cleaned output to disk without overwriting the active page!
        const cv::Mat zero_mask = cv::Mat::zeros(current_img.size(), CV_8UC1);
        session_data::save_persisted_page_state(page_key, current_img, zero_mask, merged_cm);
    }

    QVector<DetectedBubbleMeta> qbubbles;
    qbubbles.reserve(static_cast<int>(bubbles.size()));
    for (const auto& b : bubbles) qbubbles.push_back(b);
    emit page_cleaned_bubbles_ready(page_key, qbubbles);

    emit progress_updated(100);
    LOG_INFO("Page cleaning completed.");
    emit task_finished(true);
}

// ==========================================================
// Translate button: strictly translates left clipboard lines via API / Placeholder.
// Never triggers detection, OCR, or cleaning.
// ==========================================================
void studio_worker::process_translate_page(const AI_Task& task, ai_backend& backend) {
    const QStringList& src_lines = task.clipboard_ocr_lines;
    bool has_any_text = false;
    for (const QString& ln : src_lines) {
        if (!ln.trimmed().isEmpty()) {
            has_any_text = true;
            break;
        }
    }
    if (!has_any_text) {
        emit backend_notice("No text in the left clipboard to translate.");
        emit task_finished(false);
        return;
    }

    emit task_started("Translating clipboard lines...");
    emit progress_updated(15);

    QStringList translated;
    const BackendCallResult tr_res = backend.translate_lines(
        src_lines,
        task.existing_translations,
        translated,
        [this](int pct, const QString& status) {
            if (!status.isEmpty()) emit task_started(status);
            emit progress_updated(std::clamp(15 + (pct * 85) / 100, 15, 100));
        });

    if (tr_res.cancelled || task_cancel_requested()) {
        emit progress_updated(0);
        emit task_finished(false);
        return;
    }
    if (!tr_res.ok) {
        emit error_occurred(tr_res.message.isEmpty() ? "Translation failed." : tr_res.message);
        emit task_finished(false);
        return;
    }

    emit clipboard_translations_ready(translated);
    emit progress_updated(100);
    LOG_INFO("Clipboard translation completed: " + tr_res.message);
    emit task_finished(true);
}

// ==========================================================
// Auto-Typeset button: strictly runs Unified OCR + Merged-Bubble Geometry + paste.
// Requires Detect Masks to have been run for the active page first.
// ==========================================================
void studio_worker::process_auto_typeset_page(const AI_Task& task, ai_backend& backend) {
    const QString active_before = m_session ? m_session->get_current_filepath() : QString();
    const QString page_key = task.page_key.isEmpty() ? active_before : task.page_key;

    if (!backend.has_detected_page(page_key)) {
        emit backend_notice("Please run Detect Masks on this page first.");
        emit task_finished(false);
        return;
    }

    emit task_started("Running OCR & bubble typesetting geometry...");
    emit progress_updated(10);

    cv::Mat orig;
    cv::Mat cleaned;
    if (m_session && active_before == page_key && m_session->has_active_image()) {
        orig = m_session->get_original_image();
        cleaned = m_session->get_current_image();
    }
    else {
        orig = decode_image_from_disk_rgb(page_key);
        if (!orig.empty()) {
            cv::Mat persisted_img, persisted_mask;
            session_data::load_persisted_page_state(page_key, orig.size(), persisted_img, persisted_mask);
            cleaned = persisted_img.empty() ? orig : persisted_img;
        }
    }
    if (orig.empty()) orig = cleaned;
    if (cleaned.empty()) cleaned = orig;
    if (orig.empty()) {
        emit error_occurred("Could not read target page for Auto-Typeset.");
        emit task_finished(false);
        return;
    }

    std::vector<DetectedBubbleMeta> bubbles;
    const BackendCallResult res = backend.run_ocr_and_geometry(
        to_rgb3(orig),
        to_rgb3(cleaned),
        page_key,
        bubbles,
        [this](int pct, const QString& status) {
            if (!status.isEmpty()) emit task_started(status);
            emit progress_updated(std::clamp(10 + (pct * 90) / 100, 10, 100));
        });

    if (res.cancelled || task_cancel_requested()) {
        emit progress_updated(0);
        emit task_finished(false);
        return;
    }
    if (!res.ok) {
        emit backend_notice(res.message.isEmpty() ? "Auto-Typeset failed." : res.message);
        emit task_finished(false);
        return;
    }

    QVector<DetectedBubbleMeta> qbubbles;
    qbubbles.reserve(static_cast<int>(bubbles.size()));
    for (const auto& b : bubbles) qbubbles.push_back(b);
    emit page_ocr_typeset_ready(page_key, qbubbles);

    emit progress_updated(100);
    LOG_INFO(QString("Auto-Typeset OCR + geometry completed (%1 bubbles).").arg(qbubbles.size()));
    emit task_finished(true);
}

void studio_worker::process_chapter_scanlate(const AI_Task& task, ai_backend& backend) {
    if (task.chapter_files.isEmpty()) {
        emit error_occurred("No pages loaded in chapter.");
        emit task_finished(false);
        return;
    }

    emit task_started(QString("Starting chapter job (%1 pages)...").arg(task.chapter_files.size()));
    emit progress_updated(2);

    std::vector<ChapterPageOutput> pages;
    const BackendCallResult res = backend.process_chapter_staged(
        task.chapter_files,
        task.chapter_existing_translations,
        task.chapter_clean,
        task.chapter_translate,
        task.chapter_typeset,
        task.inpaint_engine,
        pages,
        [this](int pct, const QString& status) {
            if (!status.isEmpty()) emit task_started(status);
            emit progress_updated(std::clamp(pct, 0, 100));
        });

    if (res.cancelled || task_cancel_requested()) {
        emit progress_updated(0);
        emit task_finished(false);
        return;
    }
    if (!res.ok) {
        emit error_occurred(res.message.isEmpty() ? "Chapter processing failed." : res.message);
        emit task_finished(false);
        return;
    }

    QVector<ChapterPageOutput> qpages;
    qpages.reserve(static_cast<int>(pages.size()));

    for (auto& p : pages) {
        if (p.ok && !p.cleaned_rgb.empty()) {
            const QString active_path = m_session ? m_session->get_current_filepath() : QString();
            if (task.chapter_clean) {
                const cv::Mat zero_mask = cv::Mat::zeros(p.cleaned_rgb.size(), CV_8UC1);
                // Always persist chapter results unconditionally (independent of active page's dirty flag!)
                session_data::save_persisted_page_state(p.filepath, p.cleaned_rgb, zero_mask, p.final_mask);
                if (m_session && p.filepath == active_path) {
                    m_session->set_cleaned_image(p.cleaned_rgb, p.final_mask);
                }
            }
            else if (!p.final_mask.empty()) {
                if (m_session && p.filepath == active_path) {
                    m_session->set_mask(p.final_mask);
                }
                else {
                    session_data::save_persisted_page_state(p.filepath, cv::Mat(), p.final_mask);
                }
            }
        }
        p.cleaned_rgb.release();
        p.final_mask.release();
        qpages.push_back(std::move(p));
    }

    emit chapter_scanlate_ready(qpages, task.chapter_typeset || task.chapter_translate);
    emit progress_updated(100);
    emit task_finished(true);
}
