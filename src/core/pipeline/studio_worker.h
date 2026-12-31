#ifndef CORE_PIPELINE_STUDIO_WORKER_H
#define CORE_PIPELINE_STUDIO_WORKER_H

#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QThread>
#include <QVector>
#include <memory>
#include <mutex>

#include "ai_backend.h"
#include "task_queue.h"
#include "src/core/state/history_stack.h"
#include "src/core/state/session_data.h"

Q_DECLARE_METATYPE(DetectedBubbleMeta)
Q_DECLARE_METATYPE(QVector<DetectedBubbleMeta>)
Q_DECLARE_METATYPE(ChapterPageOutput)
Q_DECLARE_METATYPE(QVector<ChapterPageOutput>)

class studio_worker : public QThread {
    Q_OBJECT

public:
    studio_worker(
        task_queue* queue,
        session_data* session,
        history_stack* history,
        std::shared_ptr<ai_backend> backend,
        std::shared_ptr<std::mutex> inference_mutex,
        QObject* parent = nullptr);
    ~studio_worker() override;

    void set_backend(std::shared_ptr<ai_backend> backend);

signals:
    void task_started(const QString& task_name);
    void progress_updated(int percentage);
    void task_finished(bool success);
    void error_occurred(const QString& message);
    void backend_notice(const QString& message);
    void transcript_extracted(const QString& text);

    // Rich structured outputs emitted to UI thread for scanlation_doc & clipboard updates.
    void page_analysis_ready(const QString& page_key, const QVector<DetectedBubbleMeta>& bubbles, int watermarks_detected);
    void page_cleaned_bubbles_ready(const QString& page_key, const QVector<DetectedBubbleMeta>& bubbles);
    void page_ocr_typeset_ready(const QString& page_key, const QVector<DetectedBubbleMeta>& bubbles);
    void clipboard_translations_ready(const QStringList& translations);
    void page_translations_ready(const QString& page_key, const QVector<DetectedBubbleMeta>& bubbles, const QStringList& translations);
    void chapter_scanlate_ready(const QVector<ChapterPageOutput>& pages, bool show_text_layer);

protected:
    void run() override;

private:
    task_queue* m_queue;
    session_data* m_session;
    history_stack* m_history;
    std::shared_ptr<ai_backend> m_backend;
    std::shared_ptr<std::mutex> m_inference_mutex;

    static cv::Mat to_rgb3(const cv::Mat& src);

    void process_ocr(const AI_Task& task, ai_backend& backend);
    void process_clean(const AI_Task& task, ai_backend& backend);
    void process_translate_page(const AI_Task& task, ai_backend& backend);
    void process_auto_typeset_page(const AI_Task& task, ai_backend& backend);
    void process_chapter_scanlate(const AI_Task& task, ai_backend& backend);
};

#endif // CORE_PIPELINE_STUDIO_WORKER_H
