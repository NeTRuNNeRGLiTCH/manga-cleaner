#ifndef CORE_PIPELINE_MANAGER_H
#define CORE_PIPELINE_MANAGER_H

#include <QHash>
#include <QObject>
#include <QStringList>
#include <QVector>
#include <atomic>
#include <memory>
#include <mutex>
#include <thread>

#include "ai_backend.h"
#include "batch_worker.h"
#include "studio_worker.h"
#include "task_queue.h"

class session_data;
class history_stack;

class pipeline_manager : public QObject {
    Q_OBJECT

public:
    explicit pipeline_manager(
        session_data* session,
        history_stack* history,
        QObject* parent = nullptr);
    ~pipeline_manager() override;

    // === BACKEND PLUG-IN POINT ===
    ai_backend* backend() const { return m_backend.get(); }
    bool is_backend_connected() const { return m_backend && m_backend->is_connected(); }
    void set_backend(std::shared_ptr<ai_backend> backend);

    // === STUDIO API (Interactive Single Image & Stage-Batched Chapters) ===
    void request_studio_task(AI_TaskType task_type);
    void request_studio_task(AI_Task task);

    // === BATCH / EXPORT API ===
    void start_batch_job(const BatchConfig& config);

    // === CANCELLATION (Stop button) ===
    void request_cancel();
    bool is_cancelled() const;
    bool is_busy() const;

    // === FREE VRAM & CLEAR ALL MEMORY (right-panel buttons) ===
    void free_all_vram();
    void request_clear_all_memory();

    // === STATUS QUERY ===
    QString get_loaded_models_status() const;

signals:
    void loaded_models_changed(const QString& models_status);
    void global_progress_updated(int percentage);
    void global_status_changed(const QString& status_message);
    void global_error_occurred(const QString& error_message);
    void backend_notice(const QString& notice_message);
    void memory_cleared(bool ok, const QString& message);

    void studio_task_finished(bool success);
    void batch_job_finished(bool success);
    void batch_progress_stepped(int processed, int total);
    void batch_progress_failed(int failed);
    void new_transcript_available(const QString& text);

    // Rich structured outputs from background studio/chapter worker
    void page_analysis_ready(const QString& page_key, const QVector<DetectedBubbleMeta>& bubbles, int watermarks_detected);
    void page_cleaned_bubbles_ready(const QString& page_key, const QVector<DetectedBubbleMeta>& bubbles);
    void page_ocr_typeset_ready(const QString& page_key, const QVector<DetectedBubbleMeta>& bubbles);
    void clipboard_translations_ready(const QStringList& translations);
    void page_translations_ready(const QString& page_key, const QVector<DetectedBubbleMeta>& bubbles, const QStringList& translations);
    void chapter_scanlate_ready(const QVector<ChapterPageOutput>& pages, bool show_text_layer);

private:
    task_queue* m_queue;
    studio_worker* m_studio_worker;
    batch_worker* m_batch_worker;

    std::shared_ptr<ai_backend> m_backend;
    std::shared_ptr<std::mutex> m_inference_mutex;
    std::atomic<bool> m_cancel_requested{ false };
    std::atomic<bool> m_clearing_memory{ false };
    std::thread m_clear_thread;

    void setup_signal_routing();
};

#endif // CORE_PIPELINE_MANAGER_H
