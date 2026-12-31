#include "pipeline_manager.h"
#include "src/diagnostics/logger.h"
#include "src/storage/config_mgr.h"
#include <QMetaObject>
#include <algorithm>

pipeline_manager::pipeline_manager(
    session_data* session,
    history_stack* history,
    QObject* parent)
    : QObject(parent) {

    LOG_TRACE("Booting Pipeline Manager facade...");

    m_inference_mutex = std::make_shared<std::mutex>();
    m_backend = std::make_shared<stub_ai_backend>();

    g_task_cancel_flag = &m_cancel_requested;

    m_queue = new task_queue();
    m_studio_worker = new studio_worker(m_queue, session, history, m_backend, m_inference_mutex, this);
    m_studio_worker->start();

    m_batch_worker = new batch_worker(m_backend, m_inference_mutex, session, this);

    setup_signal_routing();
    LOG_INFO("Pipeline Manager ready.");
}

pipeline_manager::~pipeline_manager() {
    LOG_TRACE("Shutting down Pipeline Manager...");

    m_cancel_requested.store(true);
    if (m_backend) m_backend->request_cancel();
    m_queue->cancel();
    m_queue->stop();
    m_studio_worker->quit();
    m_studio_worker->wait();

    if (m_batch_worker->isRunning()) {
        m_batch_worker->cancel();
        m_batch_worker->wait();
    }

    if (m_clear_thread.joinable()) {
        m_clear_thread.join();
    }

    if (g_task_cancel_flag == &m_cancel_requested) {
        g_task_cancel_flag = nullptr;
    }

    delete m_queue;
    LOG_TRACE("Pipeline Manager safely destroyed.");
}

void pipeline_manager::set_backend(std::shared_ptr<ai_backend> backend) {
    if (!backend) {
        backend = std::make_shared<stub_ai_backend>();
    }
    m_backend = std::move(backend);
    if (m_studio_worker) m_studio_worker->set_backend(m_backend);
    if (m_batch_worker) m_batch_worker->set_backend(m_backend);
    emit loaded_models_changed(get_loaded_models_status());
}

void pipeline_manager::setup_signal_routing() {
    connect(m_studio_worker, &studio_worker::task_started, this, &pipeline_manager::global_status_changed);
    connect(m_studio_worker, &studio_worker::progress_updated, this, &pipeline_manager::global_progress_updated);
    connect(m_studio_worker, &studio_worker::error_occurred, this, &pipeline_manager::global_error_occurred);
    connect(m_studio_worker, &studio_worker::backend_notice, this, &pipeline_manager::backend_notice);
    connect(m_studio_worker, &studio_worker::task_finished, this, &pipeline_manager::studio_task_finished);
    connect(m_studio_worker, &studio_worker::transcript_extracted, this, &pipeline_manager::new_transcript_available);

    connect(m_studio_worker, &studio_worker::page_analysis_ready, this, &pipeline_manager::page_analysis_ready);
    connect(m_studio_worker, &studio_worker::page_cleaned_bubbles_ready, this, &pipeline_manager::page_cleaned_bubbles_ready);
    connect(m_studio_worker, &studio_worker::page_ocr_typeset_ready, this, &pipeline_manager::page_ocr_typeset_ready);
    connect(m_studio_worker, &studio_worker::clipboard_translations_ready, this, &pipeline_manager::clipboard_translations_ready);
    connect(m_studio_worker, &studio_worker::page_translations_ready, this, &pipeline_manager::page_translations_ready);
    connect(m_studio_worker, &studio_worker::chapter_scanlate_ready, this, &pipeline_manager::chapter_scanlate_ready);

    connect(m_batch_worker, &batch_worker::current_task_changed, this, &pipeline_manager::global_status_changed);
    connect(m_batch_worker, &batch_worker::batch_progress, this, [this](int processed, int total) {
        emit batch_progress_stepped(processed, total);
        if (total > 0) {
            emit global_progress_updated(std::clamp((processed * 100) / total, 0, 100));
        }
    });
    connect(m_batch_worker, &batch_worker::batch_progress_failed, this, &pipeline_manager::batch_progress_failed);
    connect(m_batch_worker, &batch_worker::error_occurred, this, &pipeline_manager::global_error_occurred);
    connect(m_batch_worker, &batch_worker::backend_notice, this, &pipeline_manager::backend_notice);
    connect(m_batch_worker, &batch_worker::batch_finished, this, &pipeline_manager::batch_job_finished);

    connect(m_studio_worker, &studio_worker::task_finished, this, [this](bool) {
        emit loaded_models_changed(get_loaded_models_status());
    });
    connect(m_batch_worker, &batch_worker::batch_finished, this, [this](bool) {
        emit loaded_models_changed(get_loaded_models_status());
    });
}

void pipeline_manager::free_all_vram() {
    std::unique_lock<std::mutex> gpu_lock(*m_inference_mutex, std::try_to_lock);
    if (!gpu_lock.owns_lock()) {
        emit backend_notice("GPU is busy right now — press Free VRAM again once the current task finishes.");
        return;
    }

    if (!m_backend) {
        emit backend_notice("No AI backend active.");
        return;
    }

    const BackendCallResult res = m_backend->free_vram();
    emit backend_notice(res.message.isEmpty() ? "VRAM cleared." : res.message);
    emit loaded_models_changed(get_loaded_models_status());
}

bool pipeline_manager::is_busy() const {
    if (m_clearing_memory.load(std::memory_order_relaxed)) return true;
    if (m_queue && m_queue->has_pending()) return true;
    if (m_batch_worker && m_batch_worker->isRunning()) return true;
    if (m_inference_mutex) {
        std::unique_lock<std::mutex> probe(*m_inference_mutex, std::try_to_lock);
        if (!probe.owns_lock()) return true;
    }
    return false;
}

void pipeline_manager::request_clear_all_memory() {
    if (m_clearing_memory.exchange(true)) {
        return;
    }
    if (m_clear_thread.joinable()) {
        m_clear_thread.join();
    }

    const std::shared_ptr<ai_backend> be = m_backend;
    const std::shared_ptr<std::mutex> mtx = m_inference_mutex;

    m_clear_thread = std::thread([this, be, mtx]() {
        bool ok = true;
        QString msg;
        {
            std::unique_lock<std::mutex> gpu_lock(*mtx, std::try_to_lock);
            if (!gpu_lock.owns_lock()) {
                ok = false;
                msg = QStringLiteral("GPU is busy right now — stop active task first.");
            }
            else if (be) {
                be->clear_page_cache();
                const BackendCallResult res = be->free_vram();
                ok = res.ok;
                msg = res.message.isEmpty()
                    ? QStringLiteral("Workspace, RAM cache, and VRAM cleared.")
                    : res.message;
            }
            else {
                msg = QStringLiteral("Workspace, RAM cache, and VRAM cleared.");
            }
        }
        m_clearing_memory.store(false, std::memory_order_relaxed);
        QMetaObject::invokeMethod(this, [this, ok, msg]() {
            emit loaded_models_changed(get_loaded_models_status());
            emit memory_cleared(ok, msg);
        }, Qt::QueuedConnection);
    });
}

void pipeline_manager::request_studio_task(AI_TaskType task_type) {
    AI_Task task;
    task.type = task_type;
    request_studio_task(std::move(task));
}

void pipeline_manager::request_studio_task(AI_Task task) {
    m_cancel_requested.store(false);
    if (m_backend) m_backend->clear_cancel();

    const int mode = config_mgr::instance().get_settings().inpaint_engine;
    task.inpaint_engine = static_cast<InpaintEngine>(std::clamp(mode, 0, 2));

    m_queue->push_task(task);
}

void pipeline_manager::start_batch_job(const BatchConfig& config) {
    m_cancel_requested.store(false);
    if (m_backend) m_backend->clear_cancel();

    if (m_batch_worker->isRunning()) {
        LOG_WARN("Attempted to start batch job while one is already active.");
        emit global_error_occurred("A batch operation is already in progress.");
        return;
    }
    m_batch_worker->start_batch(config);
}

void pipeline_manager::request_cancel() {
    if (m_cancel_requested.exchange(true)) return;

    LOG_WARN("Stop requested: dropping queued tasks and aborting active work.");
    if (m_backend) m_backend->request_cancel();
    m_queue->cancel();
    m_batch_worker->cancel();
    emit global_status_changed("Stopping current task...");
}

bool pipeline_manager::is_cancelled() const {
    return m_cancel_requested.load();
}

QString pipeline_manager::get_loaded_models_status() const {
    if (!m_backend) return "Standby";
    return m_backend->status_bar_text();
}
