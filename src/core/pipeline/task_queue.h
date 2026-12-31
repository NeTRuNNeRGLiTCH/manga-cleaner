#ifndef CORE_PIPELINE_TASK_QUEUE_H
#define CORE_PIPELINE_TASK_QUEUE_H

#include <QHash>
#include <QString>
#include <QStringList>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <queue>
#include <vector>

#include "ai_backend.h"
#include "ai_types.h"

// ==========================================================
// Cooperative cancellation hook.
// pipeline_manager points this at its atomic cancel flag; inference
// backends poll task_cancel_requested() at safe checkpoints (tile /
// page / DDIM step boundaries) so a running job aborts promptly on Stop.
// ==========================================================
inline std::atomic<bool>* g_task_cancel_flag = nullptr;
inline bool task_cancel_requested() {
    return g_task_cancel_flag && g_task_cancel_flag->load(std::memory_order_relaxed);
}

// Defines what the AI Worker should do (strictly decoupled per button)
enum class AI_TaskType {
    RunOCR,             // Detect Masks button: RF-DETR -> Hi-SAM ONLY (no OCR)
    RunClean,           // Clean Page button: PatchWiper + 3-tier Solid || LaMa -> Moebius ONLY
    RunTranslatePage,   // Translate button: Google Translate / Placeholder on left clipboard lines ONLY
    RunAutoTypesetPage, // Auto-Typeset button: Unified OCR + Merged-Bubble Geometry (requires Detect Masks)
    RunChapterScanlate  // Stage-batched multi-page chapter pipeline (<4 GB VRAM)
};

struct AI_Task {
    AI_TaskType type = AI_TaskType::RunOCR;
    InpaintEngine inpaint_engine = InpaintEngine::Auto;

    // Single-page context snapshot from UI thread
    QString page_key;
    std::vector<DetectedBubbleMeta> existing_bubbles;
    QStringList clipboard_ocr_lines;
    QStringList existing_translations;

    // Multi-page chapter context snapshot from UI thread
    QStringList chapter_files;
    QHash<QString, QStringList> chapter_existing_translations;
    bool chapter_clean = false;
    bool chapter_translate = false;
    bool chapter_typeset = false;
};

class task_queue {
public:
    task_queue();
    ~task_queue() = default;

    void cancel();
    void rearm();
    bool is_cancelled() const { return m_cancel.load(std::memory_order_relaxed); }

    void push_task(const AI_Task& task);
    bool pop_task(AI_Task& out_task);
    bool has_pending() const;
    void stop();
    void clear();

private:
    std::queue<AI_Task> m_queue;
    mutable std::mutex m_mutex;
    std::condition_variable m_cond_var;
    std::atomic<bool> m_stop;
    std::atomic<bool> m_cancel;

    const char* task_type_to_string(AI_TaskType type);
};

#endif // CORE_PIPELINE_TASK_QUEUE_H
