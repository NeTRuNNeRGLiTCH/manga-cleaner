#include "batch_worker.h"
#include "src/diagnostics/logger.h"
#include "src/storage/config_mgr.h"
#include "src/storage/psd_exporter.h"
#include "src/core/state/session_data.h"

#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <QProcess>
#include <algorithm>
#include <vector>

batch_worker::batch_worker(
    std::shared_ptr<ai_backend> backend,
    std::shared_ptr<std::mutex> inference_mutex,
    session_data* session,
    QObject* parent)
    : QThread(parent),
      m_cancel_requested(false),
      m_backend(std::move(backend)),
      m_inference_mutex(std::move(inference_mutex)),
      m_session(session) {
    LOG_TRACE("Batch Worker thread initialized.");
}

batch_worker::~batch_worker() {
    cancel();
    wait();
}

void batch_worker::set_backend(std::shared_ptr<ai_backend> backend) {
    if (m_inference_mutex) {
        std::lock_guard<std::mutex> lock(*m_inference_mutex);
        m_backend = std::move(backend);
    }
    else {
        m_backend = std::move(backend);
    }
}

void batch_worker::start_batch(const BatchConfig& config) {
    LOG_INFO("Initializing Batch Sequence...");
    m_config = config;
    m_cancel_requested = false;
    start();
}

void batch_worker::cancel() {
    if (isRunning()) {
        LOG_WARN("Batch cancellation requested by user.");
    }
    m_cancel_requested = true;
}

cv::Mat batch_worker::decode_image_file(const QString& filepath) {
    QFile file(filepath);
    if (!file.open(QIODevice::ReadOnly)) return cv::Mat();

    const QByteArray file_data = file.readAll();
    file.close();
    if (file_data.isEmpty()) return cv::Mat();

    const std::vector<uchar> buffer(file_data.begin(), file_data.end());
    return cv::imdecode(buffer, cv::IMREAD_UNCHANGED);
}

cv::Mat batch_worker::page_rgb(const QString& filepath, const cv::Mat& raw_img) const {
    cv::Mat src = raw_img.empty() ? decode_image_file(filepath) : raw_img;
    if (src.empty()) return cv::Mat();
    if (src.channels() == 4) { cv::Mat rgb; cv::cvtColor(src, rgb, cv::COLOR_BGRA2RGB); return rgb; }
    if (src.channels() == 3) { cv::Mat rgb; cv::cvtColor(src, rgb, cv::COLOR_BGR2RGB); return rgb; }
    cv::Mat rgb; cv::cvtColor(src, rgb, cv::COLOR_GRAY2RGB); return rgb;
}

cv::Mat batch_worker::transparency_mask(const cv::Mat& raw_img) const {
    if (raw_img.empty() || raw_img.channels() != 4) return cv::Mat();

    std::vector<cv::Mat> channels;
    cv::split(raw_img, channels);
    cv::Mat trans_mask;
    cv::compare(channels[3], 0, trans_mask, cv::CMP_EQ); // alpha == 0
    return trans_mask;
}

bool batch_worker::save_page(const QString& filepath, const cv::Mat& cleaned_rgb, const cv::Mat& original_rgb) {
    QFileInfo fi(filepath);
    const QString base_name = fi.completeBaseName() + "_cleaned";

    if (m_config.export_format.toUpper() == "PSD") {
        const QString out_path = QDir(m_config.output_dir).filePath(base_name + ".psd");
        cv::Mat clean_mask = session_data::load_persisted_clean_mask(filepath, cleaned_rgb.size());
        QVector<BubbleItem> items;
        if (m_config.include_text_layer) {
            const auto it = m_config.page_bubbles.constFind(filepath);
            if (it != m_config.page_bubbles.constEnd()) {
                items = it.value();
            }
        }
        return psd_exporter::save_layered_psd(out_path, original_rgb, cleaned_rgb, clean_mask, items);
    }

    cv::Mat bgr_out;
    cv::cvtColor(cleaned_rgb, bgr_out, cv::COLOR_RGB2BGR);
    const QString out_path = QDir(m_config.output_dir).filePath(base_name + "." + m_config.export_format.toLower());
    return save_image_unicode(out_path, bgr_out);
}

// ==========================================================
// EXPORT-ONLY LOOP (File > Export / Save / Save All)
// Works completely offline with no AI backend required.
// ==========================================================
bool batch_worker::process_session_state_image(const QString& filepath, const cv::Mat& raw_img, bool* out_skipped) {
    if (out_skipped) *out_skipped = false;

    cv::Mat working_img;
    cv::Mat persisted_mask;

    const bool has_state = session_data::load_persisted_page_state(
        filepath, raw_img.size(), working_img, persisted_mask);
    if (!has_state) {
        LOG_INFO(QString("No Studio edits for %1; exporting the original page.")
            .arg(QFileInfo(filepath).fileName()));
        working_img.release();
    }
    if (working_img.empty()) {
        if (raw_img.channels() == 4) cv::cvtColor(raw_img, working_img, cv::COLOR_BGRA2RGB);
        else if (raw_img.channels() == 3) cv::cvtColor(raw_img, working_img, cv::COLOR_BGR2RGB);
        else cv::cvtColor(raw_img, working_img, cv::COLOR_GRAY2RGB);
    }

    cv::Mat original_rgb;
    if (raw_img.channels() == 4) cv::cvtColor(raw_img, original_rgb, cv::COLOR_BGRA2RGB);
    else if (raw_img.channels() == 3) cv::cvtColor(raw_img, original_rgb, cv::COLOR_BGR2RGB);
    else cv::cvtColor(raw_img, original_rgb, cv::COLOR_GRAY2RGB);

    return save_page(filepath, working_img, original_rgb);
}

bool batch_worker::run_export_only_loop() {
    const int total = m_config.input_files.size();
    int processed = 0;
    int failed = 0;

    for (int index = 0; index < total; ++index) {
        if (m_cancel_requested) return false;

        const QString filepath = m_config.input_files.at(index);
        const QFileInfo file_info(filepath);
        emit current_task_changed("Exporting: " + file_info.fileName());

        const cv::Mat raw_img = decode_image_file(filepath);
        if (raw_img.empty()) {
            LOG_ERROR("Failed to decode image: " + filepath);
            ++failed;
            emit batch_progress_failed(failed);
        }
        else if (!process_session_state_image(filepath, raw_img, nullptr)) {
            LOG_ERROR("Failed to process image: " + filepath);
            ++failed;
            emit batch_progress_failed(failed);
        }

        processed++;
        emit batch_progress(processed, total);
    }
    return (total == 0) || (failed < total);
}

// ==========================================================
// AI BATCH LOOP (ready for the TensorRT-RTX backend)
// ==========================================================
bool batch_worker::run_ai_batch(ai_backend& backend) {
    const AppSettings s = config_mgr::instance().get_settings();
    const InpaintEngine mode = static_cast<InpaintEngine>(std::clamp(s.inpaint_engine, 0, 2));
    const int total = m_config.input_files.size();
    int failed = 0;

    for (int i = 0; i < total; ++i) {
        if (m_cancel_requested) return false;

        const QString filepath = m_config.input_files.at(i);
        const QString filename = QFileInfo(filepath).fileName();
        emit current_task_changed("Processing: " + filename);

        const cv::Mat raw_img = decode_image_file(filepath);
        cv::Mat rgb = page_rgb(filepath, raw_img);
        if (rgb.empty()) {
            LOG_ERROR("Failed to decode image: " + filepath);
            ++failed;
            emit batch_progress_failed(failed);
            if (m_config.halt_on_error) return false;
            emit batch_progress(i + 1, total);
            continue;
        }

        const cv::Mat original = rgb.clone();
        cv::Mat mask = transparency_mask(raw_img);

        if (m_config.run_detection) {
            cv::Mat detected;
            const BackendCallResult det = backend.detect_text(rgb, detected, nullptr);
            if (det.cancelled || m_cancel_requested) return false;
            if (!det.ok) {
                LOG_ERROR("Detection failed on " + filename + ": " + det.message);
                ++failed;
                emit batch_progress_failed(failed);
                if (m_config.halt_on_error) return false;
            }
            else if (!detected.empty()) {
                if (mask.empty()) mask = detected;
                else cv::bitwise_or(mask, detected, mask);
            }
        }

        if (m_config.run_inpaint && !mask.empty() && cv::countNonZero(mask) > 0) {
            const BackendCallResult inp = backend.inpaint_page(rgb, mask, mode, nullptr);
            if (inp.cancelled || m_cancel_requested) return false;
            if (!inp.ok) {
                LOG_ERROR("Inpainting failed on " + filename + ": " + inp.message);
                ++failed;
                emit batch_progress_failed(failed);
                if (m_config.halt_on_error) return false;
            }
        }

        if (!save_page(filepath, rgb, original)) {
            LOG_ERROR("Failed to save: " + filepath);
            ++failed;
            emit batch_progress_failed(failed);
            if (m_config.halt_on_error) return false;
        }

        emit batch_progress(i + 1, total);
    }

    return true;
}

void batch_worker::run() {
    const int total = m_config.input_files.size();

    if (m_config.use_session_state) {
        LOG_INFO(QString("Starting export of %1 image(s). Output: %2").arg(total).arg(m_config.output_dir));
        QDir().mkpath(m_config.output_dir);
        const bool ok = run_export_only_loop();
        if (m_cancel_requested) {
            LOG_INFO("Export cancelled by user.");
            emit current_task_changed("Cancelled by User.");
            emit batch_finished(false);
            return;
        }
        if (!ok) {
            emit error_occurred("Export failed for all selected pages.");
            emit batch_finished(false);
            return;
        }
        if (m_config.create_zip) {
            emit current_task_changed("Packaging to ZIP Archive...");
            QDir out_dir(m_config.output_dir);
            create_zip_archive(m_config.output_dir, out_dir.dirName());
        }
        emit current_task_changed("Batch Complete.");
        emit batch_finished(true);
        return;
    }

    std::unique_lock<std::mutex> gpu_lock;
    if (m_inference_mutex) gpu_lock = std::unique_lock<std::mutex>(*m_inference_mutex);

    std::shared_ptr<ai_backend> active_backend = m_backend;
    if (!active_backend || !active_backend->is_connected()) {
        const QString msg = active_backend
            ? active_backend->status().summary
            : QString("Awaiting backend — TensorRT-RTX models not connected yet.");
        LOG_INFO("Batch Worker skipped AI job: " + msg);
        emit backend_notice(msg);
        emit batch_finished(false);
        return;
    }

    LOG_INFO(QString("Starting AI batch processing of %1 images. Output: %2").arg(total).arg(m_config.output_dir));
    QDir().mkpath(m_config.output_dir);

    const bool ok = run_ai_batch(*active_backend);

    if (m_cancel_requested) {
        LOG_INFO("Batch sequence interrupted by user.");
        emit current_task_changed("Cancelled by User.");
        emit batch_finished(false);
        return;
    }

    if (!ok) {
        emit current_task_changed("Batch stopped early.");
        emit batch_finished(false);
        return;
    }

    if (m_config.create_zip) {
        emit current_task_changed("Packaging to ZIP Archive...");
        QDir out_dir(m_config.output_dir);
        create_zip_archive(m_config.output_dir, out_dir.dirName());
    }

    LOG_INFO("Batch processing sequence completed.");
    emit current_task_changed("Batch Complete.");
    emit batch_finished(true);
}

bool batch_worker::save_image_unicode(const QString& save_path, const cv::Mat& img) {
    std::vector<uchar> out_buf;
    const QString ext_q = QFileInfo(save_path).suffix().toLower();
    const std::string ext = ext_q.toStdString();

    std::vector<int> params;
    const int quality = std::clamp(config_mgr::instance().get_settings().jpg_quality, 10, 100);
    if (ext_q == QLatin1String("jpg") || ext_q == QLatin1String("jpeg")) {
        params = { cv::IMWRITE_JPEG_QUALITY, quality };
    }
    else if (ext_q == QLatin1String("webp")) {
        params = { cv::IMWRITE_WEBP_QUALITY, quality };
    }

    if (!cv::imencode("." + ext, img, out_buf, params)) return false;

    QFile outFile(save_path);
    if (!outFile.open(QIODevice::WriteOnly)) return false;

    const qint64 written = outFile.write(
        reinterpret_cast<const char*>(out_buf.data()), static_cast<qint64>(out_buf.size()));
    outFile.close();
    return written == static_cast<qint64>(out_buf.size());
}

namespace {

QString ps_single_quote(const QString& value) {
    QString escaped = value;
    escaped.replace("'", "''");
    return "'" + escaped + "'";
}

} // namespace

void batch_worker::create_zip_archive(const QString& folder_path, const QString& batch_name) {
    QDir dir(folder_path);
    dir.cdUp();
    const QString zip_path = dir.absoluteFilePath(batch_name + ".zip");

    const QString script = QString("Compress-Archive -Path %1 -DestinationPath %2 -Force")
        .arg(ps_single_quote(QDir::toNativeSeparators(folder_path) + "\\*"),
             ps_single_quote(QDir::toNativeSeparators(zip_path)));

    QByteArray utf16;
    utf16.reserve(script.size() * 2);
    for (const QChar ch : script) {
        const ushort unit = ch.unicode();
        utf16.append(static_cast<char>(unit & 0xFF));
        utf16.append(static_cast<char>((unit >> 8) & 0xFF));
    }

    QStringList arguments;
    arguments << "-NoProfile" << "-NonInteractive"
              << "-EncodedCommand" << QString::fromLatin1(utf16.toBase64());

    QProcess process;
    process.start("powershell.exe", arguments);

    if (!process.waitForStarted(10000)) {
        LOG_ERROR("Failed to launch PowerShell for ZIP archive creation.");
        return;
    }
    int waited_ms = 0;
    while (!process.waitForFinished(250)) {
        if (m_cancel_requested) {
            process.kill();
            process.waitForFinished(2000);
            LOG_WARN("ZIP archive creation cancelled by user.");
            return;
        }
        waited_ms += 250;
        if (waited_ms >= 600000) {
            process.kill();
            LOG_ERROR("ZIP archive creation timed out.");
            return;
        }
    }

    if (process.exitCode() == 0) {
        LOG_INFO("Successfully created zip archive: " + zip_path);
    }
    else {
        LOG_ERROR("Failed to create ZIP archive. PowerShell code: " + QString::number(process.exitCode()));
    }
}
