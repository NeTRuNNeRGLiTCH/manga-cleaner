#include "task_queue.h"
#include "src/diagnostics/logger.h"

task_queue::task_queue() : m_stop(false), m_cancel(false) {
    LOG_TRACE("Task Queue initialized.");
}

void task_queue::cancel() {
    m_cancel.store(true);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        std::queue<AI_Task> empty;
        std::swap(m_queue, empty);
    }
    m_cond_var.notify_all();
}

void task_queue::rearm() {
    m_cancel.store(false);
}

void task_queue::push_task(const AI_Task& task) {
    rearm();
    LOG_TRACE(QString("Pushing task to queue: %1").arg(task_type_to_string(task.type)));
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_queue.push(task);
    }
    m_cond_var.notify_one();
}

bool task_queue::pop_task(AI_Task& out_task) {
    std::unique_lock<std::mutex> lock(m_mutex);

    for (;;) {
        m_cond_var.wait(lock, [this]() {
            return m_stop.load() || !m_queue.empty();
        });

        if (m_stop.load()) {
            return false;
        }

        if (m_cancel.load()) {
            std::queue<AI_Task> empty;
            std::swap(m_queue, empty);
            continue;
        }

        out_task = std::move(m_queue.front());
        m_queue.pop();
        LOG_TRACE(QString("Popped task from queue: %1").arg(task_type_to_string(out_task.type)));
        return true;
    }
}

bool task_queue::has_pending() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return !m_queue.empty();
}

void task_queue::stop() {
    LOG_TRACE("Stopping Task Queue and waking up sleeping threads...");
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        std::queue<AI_Task> empty;
        std::swap(m_queue, empty);
        m_stop.store(true);
    }
    m_cond_var.notify_all();
}

void task_queue::clear() {
    LOG_TRACE("Clearing all pending tasks from the queue.");
    std::lock_guard<std::mutex> lock(m_mutex);
    std::queue<AI_Task> empty;
    std::swap(m_queue, empty);
}

const char* task_queue::task_type_to_string(AI_TaskType type) {
    switch (type) {
    case AI_TaskType::RunOCR:             return "RunOCR";
    case AI_TaskType::RunClean:           return "RunClean";
    case AI_TaskType::RunTranslatePage:   return "RunTranslatePage";
    case AI_TaskType::RunAutoTypesetPage: return "RunAutoTypesetPage";
    case AI_TaskType::RunChapterScanlate: return "RunChapterScanlate";
    default:                              return "Unknown";
    }
}
