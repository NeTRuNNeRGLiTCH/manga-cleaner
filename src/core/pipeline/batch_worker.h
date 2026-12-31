#ifndef CORE_PIPELINE_BATCH_WORKER_H
#define CORE_PIPELINE_BATCH_WORKER_H

#include <QHash>
#include <QString>
#include <QStringList>
#include <QThread>
#include <QVector>
#include <atomic>
#include <memory>
#include <mutex>
#include <opencv2/opencv.hpp>

#include "ai_backend.h"
#include "src/ui/models/scanlation_doc.h"

class session_data;

struct BatchConfig {
    QStringList input_files;
    QString output_dir;
    QString export_format;

    // Detection + inpainting are separate stages so export-only mode leaves both off.
    bool run_detection = false;
    bool run_inpaint = false;

    bool halt_on_error = false;
    bool create_zip = false;
    bool include_text_layer = true;

    // Export-only mode: skip AI stages and write each page's cleaned pixels
    // from the Studio's per-page working state (falling back to the original
    // file on disk for untouched pages).
    bool use_session_state = false;

    // Snapshot of per-page typeset items for Layer 3 PSD export (copied on UI thread).
    QHash<QString, QVector<BubbleItem>> page_bubbles;
};

class batch_worker : public QThread {
    Q_OBJECT

public:
    batch_worker(
        std::shared_ptr<ai_backend> backend,
        std::shared_ptr<std::mutex> inference_mutex,
        session_data* session = nullptr,
        QObject* parent = nullptr);
    ~batch_worker() override;

    void set_backend(std::shared_ptr<ai_backend> backend);

    void start_batch(const BatchConfig& config);
    void cancel();

signals:
    void batch_progress(int processed, int total);
    void batch_progress_failed(int failed);
    void current_task_changed(const QString& task_name);
    void batch_finished(bool completed_successfully);
    void error_occurred(const QString& message);
    void backend_notice(const QString& message);

protected:
    void run() override;

private:
    BatchConfig m_config;
    std::atomic<bool> m_cancel_requested;
    std::shared_ptr<ai_backend> m_backend;
    std::shared_ptr<std::mutex> m_inference_mutex;
    session_data* m_session; // not owned; used for export-from-session state

    bool run_export_only_loop();
    bool run_ai_batch(ai_backend& backend);

    cv::Mat page_rgb(const QString& filepath, const cv::Mat& raw_img) const;
    cv::Mat transparency_mask(const cv::Mat& raw_img) const;
    bool save_page(const QString& filepath, const cv::Mat& cleaned_rgb, const cv::Mat& original_rgb);

    bool process_session_state_image(const QString& filepath, const cv::Mat& raw_img, bool* out_skipped = nullptr);
    static cv::Mat decode_image_file(const QString& filepath);
    bool save_image_unicode(const QString& save_path, const cv::Mat& img);
    void create_zip_archive(const QString& folder_path, const QString& batch_name);
};

#endif // CORE_PIPELINE_BATCH_WORKER_H
