#include "axis_cleaner.h"

#include "src/core/hardware/system_scanner.h"
#include "src/core/hardware/telemetry.h"
#include "src/core/input/shortcut_mgr.h"
#include "src/core/network/model_downloader.h"
#include "src/core/pipeline/pipeline_manager.h"
#include "src/core/state/history_stack.h"
#include "src/core/state/session_data.h"
#include "src/diagnostics/logger.h"
#include "src/engine/trt_rtx_backend.h"
#include "src/engine/trt_rtx_runtime.h"
#include "src/storage/config_mgr.h"
#include "src/storage/psd_exporter.h"
#include "src/storage/workspace.h"

#include "src/ui/canvas/studio_canvas.h"
#include "src/ui/canvas/welcome_3d_widget.h"
#include "src/ui/dialogs/about_dialog.h"
#include "src/ui/dialogs/export_dialog.h"
#include "src/ui/dialogs/font_vault_dialog.h"
#include "src/ui/dialogs/model_setup_dialog.h"
#include "src/ui/dialogs/settings_dialog.h"
#include "src/ui/models/font_vault.h"
#include "src/ui/models/scanlation_doc.h"
#include "src/ui/models/text_shaper.h"
#include "src/ui/panels/inspector_panel.h"
#include "src/ui/panels/top_command_bar.h"
#include "src/ui/widgets/command_palette.h"
#include "src/ui/widgets/download_banner.h"
#include "src/ui/widgets/filmstrip_drawer.h"
#include "src/ui/widgets/toast_overlay.h"

#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QCollator>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QStandardPaths>
#include <QTextStream>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#endif

namespace {

void sort_paths_naturally(QStringList& paths) {
    QCollator collator;
    collator.setNumericMode(true);
    collator.setCaseSensitivity(Qt::CaseInsensitive);
    std::sort(paths.begin(), paths.end(), [&collator](const QString& a, const QString& b) {
        return collator.compare(a, b) < 0;
    });
}

// Generates a temporary local verification image solely for --ui-snapshot testing.
void create_snapshot_fixture(const QString& raw_path, const QString& clean_path) {
    auto render_page = [](bool with_raw_text) {
        QImage img(1200, 1800, QImage::Format_RGB32);
        img.fill(QColor("#F7F6F2"));
        QPainter p(&img);
        p.setRenderHint(QPainter::Antialiasing, true);

        auto draw_panel = [&](QRectF r, QColor fill, bool halftone) {
            p.setBrush(fill);
            p.setPen(QPen(QColor("#141418"), 5.0));
            p.drawRect(r);
            if (halftone) {
                p.save();
                p.setClipRect(r.adjusted(4, 4, -4, -4));
                p.setPen(Qt::NoPen);
                p.setBrush(QColor(20, 20, 26, 26));
                for (int y = static_cast<int>(r.top()); y < r.bottom(); y += 12) {
                    for (int x = static_cast<int>(r.left()); x < r.right(); x += 12) {
                        p.drawEllipse(QPointF(x + ((y / 12) % 2) * 6, y), 2.0, 2.0);
                    }
                }
                p.restore();
            }
        };

        draw_panel(QRectF(60, 60, 1080, 460), QColor("#ECEAE3"), true);
        draw_panel(QRectF(60, 560, 520, 520), QColor("#DCDCE4"), true);
        draw_panel(QRectF(620, 560, 520, 520), QColor("#252836"), false);
        draw_panel(QRectF(60, 1120, 1080, 620), QColor("#E4E2EC"), true);

        p.save();
        p.setClipRect(QRectF(624, 564, 512, 512));
        p.setPen(QPen(QColor(255, 255, 255, 34), 2.0));
        const QPointF focal(880, 820);
        for (int a = 0; a < 360; a += 8) {
            const double rad = a * 3.14159265 / 180.0;
            p.drawLine(focal + QPointF(std::cos(rad) * 140, std::sin(rad) * 140),
                       focal + QPointF(std::cos(rad) * 440, std::sin(rad) * 440));
        }
        p.restore();

        p.setPen(QPen(QColor("#1E1F28"), 4.0));
        p.setBrush(QColor("#2E3140"));
        p.drawRect(QRectF(450, 180, 260, 340));
        p.setBrush(QColor("#F7F6F2"));
        p.drawRoundedRect(QRectF(505, 230, 150, 290), 75, 75);

        p.setBrush(QColor("#FFFFFF"));
        p.setPen(QPen(QColor("#141418"), 3.5));
        p.drawEllipse(QRectF(750, 95, 330, 270));
        p.drawEllipse(QRectF(120, 160, 310, 220));
        p.setBrush(QColor("#FAF9F5"));
        p.drawRect(QRectF(670, 600, 420, 210));
        p.setBrush(QColor("#FFFFFF"));
        p.drawEllipse(QRectF(125, 695, 380, 300));

        if (with_raw_text) {
            QFont jp("Yu Gothic UI", 22, QFont::DemiBold);
            p.setFont(jp);
            p.setPen(QColor("#16161C"));
            p.drawText(QRectF(775, 130, 280, 200), Qt::AlignCenter | Qt::TextWordWrap, "やっとここまで\n辿り着いたな…");
            p.drawText(QRectF(145, 185, 260, 170), Qt::AlignCenter | Qt::TextWordWrap, "この先には\n何があるんだろう");
            p.drawText(QRectF(690, 620, 380, 170), Qt::AlignCenter | Qt::TextWordWrap, "その瞬間、街の灯りが\nすべて消えた。");
            QFont jp_shout("Yu Gothic UI", 26, QFont::Black);
            p.setFont(jp_shout);
            p.drawText(QRectF(145, 735, 340, 220), Qt::AlignCenter | Qt::TextWordWrap, "止まれ!!\n今すぐ下がれ!!");
        }

        p.end();
        return img;
    };

    render_page(true).save(raw_path, "PNG");
    render_page(false).save(clean_path, "PNG");
}

} // namespace

axis_cleaner::axis_cleaner(QWidget* parent) : QMainWindow(parent) {
    Logger::instance().init(QCoreApplication::applicationDirPath());
    workspace::instance().init(QCoreApplication::applicationDirPath());
    config_mgr::instance().init(QCoreApplication::applicationDirPath());
    font_vault::instance().init(QCoreApplication::applicationDirPath());

    // Synchronize Font Vault with the unified axis_studio_state.json file
    const QJsonObject saved_fv = config_mgr::instance().get_section("font_vault");
    if (!saved_fv.isEmpty()) {
        font_vault::instance().from_json(saved_fv);
    }
    else {
        config_mgr::instance().set_section("font_vault", font_vault::instance().to_json(), false);
    }
    connect(&font_vault::instance(), &font_vault::vault_changed, this, [this]() {
        if (!m_headless_cli) {
            config_mgr::instance().set_section("font_vault", font_vault::instance().to_json(), true);
        }
    });

    session_data::prune_working_state(30);

    const AppSettings s = config_mgr::instance().get_settings();
    theme_manager::instance().set_theme(s.theme_id);

    setup_core();
    setup_layout();
    setup_connections();
    rebuild_command_palette();

    m_canvas->set_screentone_grid(s.canvas_screentone_grid);
    set_phase(StudioPhase::Redraw, false);
}

axis_cleaner::~axis_cleaner() {
    if (m_downloader) {
        m_downloader->cancel();
    }
    if (m_pipeline) {
        m_pipeline->request_cancel();
    }
    if (m_telemetry) {
        m_telemetry->stop();
    }
    if (!m_headless_cli) {
        if (m_session && m_session->has_active_image()) {
            m_session->flush_active_working_state();
        }
        save_workspace_state(true);
        config_mgr::instance().flush();
    }
    // Destroy background workers BEFORE deleting m_history / m_session or shutting down Logger!
    delete m_downloader;
    m_downloader = nullptr;
    delete m_pipeline;
    m_pipeline = nullptr;
    delete m_telemetry;
    m_telemetry = nullptr;
    delete m_history;
    m_history = nullptr;
    delete m_session;
    m_session = nullptr;
    Logger::instance().shutdown();
}

void axis_cleaner::schedule_startup_checks() {
    if (m_headless_cli) return;
    restore_workspace_state();
    QTimer::singleShot(180, this, &axis_cleaner::run_startup_model_check);
}

void axis_cleaner::run_startup_model_check() {
    if (m_headless_cli) return;
    const AppSettings cfg = config_mgr::instance().get_settings();
    ai_backend* be = m_pipeline ? m_pipeline->backend() : nullptr;

    if (!cfg.first_run_completed) {
        model_setup_dialog dlg(model_setup_dialog::Mode::FirstRunSetup, be, this);
        connect(&dlg, &model_setup_dialog::download_requested,
                this, &axis_cleaner::start_model_pack_download);
        dlg.exec();
        if (m_inspector && m_pipeline) {
            m_inspector->set_engine_status(
                m_pipeline->get_loaded_models_status(), false, m_pipeline->is_backend_connected());
        }
        return;
    }

    if (model_setup_dialog::has_missing_models_for_pack(be, cfg.selected_model_pack)) {
        model_setup_dialog dlg(model_setup_dialog::Mode::MissingModelsAlert, be, this);
        connect(&dlg, &model_setup_dialog::download_requested,
                this, &axis_cleaner::start_model_pack_download);
        dlg.exec();
        if (m_inspector && m_pipeline) {
            m_inspector->set_engine_status(
                m_pipeline->get_loaded_models_status(), false, m_pipeline->is_backend_connected());
        }
    }
}

void axis_cleaner::start_model_pack_download(
    int pack_id,
    const QString& sm_folder,
    const QString& arch_label,
    const QString& models_dir)
{
    if (!m_downloader) return;
    if (m_downloader->is_running()) {
        show_toast("A model download is already in progress.");
        return;
    }
    if (!m_downloader->start_pack_download(sm_folder, arch_label, models_dir, pack_id)) {
        show_toast("Unable to start model download for this GPU.",
                   theme_manager::instance().current().accent_danger);
    }
}

void axis_cleaner::closeEvent(QCloseEvent* event) {
    if (m_downloader) {
        m_downloader->cancel();
    }
    if (m_pipeline) {
        m_pipeline->request_cancel();
    }
    if (m_telemetry) {
        m_telemetry->stop();
    }
    if (!m_headless_cli) {
        if (m_session && m_session->has_active_image()) {
            m_session->flush_active_working_state();
        }
        save_workspace_state(true);
        config_mgr::instance().flush();
    }
    QMainWindow::closeEvent(event);
}

void axis_cleaner::setup_core() {
    m_session = new session_data();
    m_history = new history_stack(24);
    m_doc = new scanlation_doc(this);
    m_pipeline = new pipeline_manager(m_session, m_history, this);
    m_pipeline->set_backend(
        std::make_shared<axis_engine::TrtRtxBackend>(QCoreApplication::applicationDirPath()));
    m_shortcuts = new shortcut_mgr(this);
    m_downloader = new ModelDownloader(this);

    m_workspace_save_timer = new QTimer(this);
    m_workspace_save_timer->setSingleShot(true);
    m_workspace_save_timer->setInterval(300);
    connect(m_workspace_save_timer, &QTimer::timeout, this, [this]() {
        flush_workspace_state(false);
    });

    const ComputeDevice best_gpu = system_scanner::get_best_device();
    m_gpu_active = (best_gpu.type != DeviceType::CPU);
    m_telemetry = new telemetry(best_gpu.adapter_index, this);
}

void axis_cleaner::setup_layout() {
    setWindowTitle("Axis Studio");
    setMinimumSize(1160, 700);
    resize(1460, 900);

    auto* central = new QWidget(this);
    auto* master = new QVBoxLayout(central);
    master->setContentsMargins(0, 0, 0, 0);
    master->setSpacing(0);

    m_top_bar = new top_command_bar(central);
    master->addWidget(m_top_bar);

    auto* body = new QWidget(central);
    auto* body_lay = new QHBoxLayout(body);
    body_lay->setContentsMargins(0, 0, 0, 0);
    body_lay->setSpacing(0);

    auto* stage = new QWidget(body);
    auto* stage_lay = new QVBoxLayout(stage);
    stage_lay->setContentsMargins(0, 0, 0, 0);
    stage_lay->setSpacing(0);

    m_canvas = new studio_canvas(stage);
    m_canvas->set_core(m_session, m_history, m_doc);
    stage_lay->addWidget(m_canvas, 1);

    m_filmstrip = new filmstrip_drawer(stage);
    stage_lay->addWidget(m_filmstrip);

    body_lay->addWidget(stage, 1);

    m_inspector = new inspector_panel(m_doc, body);
    m_inspector->set_engine_status(
        m_pipeline->get_loaded_models_status(), false, m_pipeline->is_backend_connected());
    body_lay->addWidget(m_inspector);

    master->addWidget(body, 1);
    setCentralWidget(central);

    m_toast = new toast_overlay(m_canvas);
    m_download_banner = new DownloadBanner(m_canvas);
    m_palette = new command_palette(this);
}

void axis_cleaner::setup_connections() {
    connect(m_telemetry, &telemetry::metrics_updated, this, [this](double ram, double vram) {
        m_top_bar->update_telemetry(ram, vram, m_gpu_active);
    });
    m_telemetry->start(1500);

    // Background Hugging Face Model Downloader <-> Non-blocking Floating Banner
    if (m_downloader && m_download_banner) {
        connect(m_downloader, &ModelDownloader::download_started, this,
                [this](const QString& /*sm*/, const QString& arch_label, int /*pack*/, int total_files) {
                    m_download_banner->show_started(arch_label, total_files);
                    m_download_banner->reposition_in_parent();
                });
        connect(m_downloader, &ModelDownloader::progress_changed, this,
                [this](const DownloadProgress& p) {
                    m_download_banner->update_progress(p);
                });
        connect(m_downloader, &ModelDownloader::file_completed, this,
                [this](const QString& filename, int completed, int total) {
                    LOG_INFO(QString("Downloaded model artifact (%1/%2): %3").arg(completed).arg(total).arg(filename));
                });
        connect(m_downloader, &ModelDownloader::download_finished, this,
                [this](bool ok, bool cancelled, const QString& message) {
                    m_download_banner->show_finished(ok && !cancelled, message);
                    if (m_pipeline && m_pipeline->backend()) {
                        m_pipeline->backend()->refresh_models();
                        if (m_inspector) {
                            m_inspector->set_engine_status(
                                m_pipeline->get_loaded_models_status(), false, m_pipeline->is_backend_connected());
                        }
                    }
                    if (ok && !cancelled) {
                        show_toast(message, theme_manager::instance().current().accent_export);
                    }
                    else if (!cancelled) {
                        show_toast(message, theme_manager::instance().current().accent_danger);
                    }
                });
        connect(m_download_banner, &DownloadBanner::cancel_requested,
                m_downloader, &ModelDownloader::cancel);
    }

    connect(m_top_bar, &top_command_bar::phase_changed, this, [this](StudioPhase p) { set_phase(p, true); });

    // File & Folder IO
    connect(m_top_bar, &top_command_bar::open_files_requested, this, [this]() { open_files_dialog(false); });
    connect(m_top_bar, &top_command_bar::add_files_requested, this, [this]() { open_files_dialog(true); });
    connect(m_top_bar, &top_command_bar::open_folder_requested, this, &axis_cleaner::open_folder_dialog);
    connect(m_top_bar, &top_command_bar::save_current_requested, this, &axis_cleaner::quick_export_active_page);
    connect(m_top_bar, &top_command_bar::export_requested, this, &axis_cleaner::open_export_dialog);
    connect(m_top_bar, &top_command_bar::clear_cache_requested, this, [this]() {
        const int n = session_data::clear_working_state();
        show_toast(QString("Cleared %1 cached file(s).").arg(n));
    });
    connect(m_top_bar, &top_command_bar::exit_requested, this, &QWidget::close);

    // Canvas signals
    connect(m_canvas, &studio_canvas::open_files_requested, this, [this]() { open_files_dialog(false); });
    connect(m_canvas, &studio_canvas::open_folder_requested, this, &axis_cleaner::open_folder_dialog);
    connect(m_canvas, &studio_canvas::files_dropped, this, [this](const QStringList& paths) {
        QStringList imgs;
        const QStringList exts = { "png", "jpg", "jpeg", "webp", "bmp" };
        for (const QString& p : paths) {
            QFileInfo fi(p);
            if (fi.isDir()) {
                QDir d(p);
                for (const QString& f : d.entryList({ "*.png", "*.jpg", "*.jpeg", "*.webp", "*.bmp" }, QDir::Files)) {
                    imgs << d.absoluteFilePath(f);
                }
            }
            else if (exts.contains(fi.suffix().toLower())) {
                imgs << p;
            }
        }
        if (!imgs.isEmpty()) {
            sort_paths_naturally(imgs);
            m_files = imgs;
            m_filmstrip->set_files(m_files, 0);
            load_page_index(0);
            show_toast(QString("Loaded %1 page(s).").arg(imgs.size()), theme_manager::instance().current().accent_export);
        }
    });
    connect(m_canvas, &studio_canvas::eyedropper_picked, this, [this](const QColor& c) {
        show_toast("Color " + c.name().toUpper(), c);
    });

    // HUD & Filmstrip navigation
    connect(m_canvas->hud(), &canvas_hud::prev_page_requested, this, [this]() { navigate_page(-1); });
    connect(m_canvas->hud(), &canvas_hud::next_page_requested, this, [this]() { navigate_page(+1); });
    connect(m_canvas->hud(), &canvas_hud::filmstrip_toggled, this, [this](bool open) {
        m_filmstrip->set_expanded(open, true);
        m_canvas->set_filmstrip_pinned(open);
    });
    connect(m_filmstrip, &filmstrip_drawer::page_selected, this, &axis_cleaner::load_page_index);
    connect(m_filmstrip, &filmstrip_drawer::add_pages_requested, this, [this]() { open_files_dialog(true); });
    connect(m_filmstrip, &filmstrip_drawer::clear_chapter_requested, this, [this]() {
        m_files.clear();
        m_active_index = -1;
        m_session->clear_session();
        m_history->clear();
        m_doc->clear_all_pages();
        m_canvas->clear_page();
        m_filmstrip->set_files({}, -1);
        m_filmstrip->set_expanded(false, true);
        m_canvas->set_filmstrip_pinned(false);
        save_workspace_state(true);
        show_toast("Chapter cleared.");
    });

    // Edit & View menus
    connect(m_top_bar, &top_command_bar::undo_mask_requested, this, [this]() { if (m_history->undo_selection(m_session)) m_canvas->update(); });
    connect(m_top_bar, &top_command_bar::redo_mask_requested, this, [this]() { if (m_history->redo_selection(m_session)) m_canvas->update(); });
    connect(m_top_bar, &top_command_bar::undo_image_requested, this, [this]() { if (m_history->undo_inpaint(m_session)) m_canvas->update(); });
    connect(m_top_bar, &top_command_bar::redo_image_requested, this, [this]() { if (m_history->redo_inpaint(m_session)) m_canvas->update(); });
    connect(m_top_bar, &top_command_bar::delete_mask_requested, this, &axis_cleaner::clear_active_mask);
    connect(m_top_bar, &top_command_bar::scan_transparency_requested, this, &axis_cleaner::scan_transparency_local);

    connect(m_top_bar, &top_command_bar::zoom_in_requested, m_canvas, &studio_canvas::zoom_in);
    connect(m_top_bar, &top_command_bar::zoom_out_requested, m_canvas, &studio_canvas::zoom_out);
    connect(m_top_bar, &top_command_bar::fit_requested, m_canvas, &studio_canvas::zoom_fit);
    connect(m_top_bar, &top_command_bar::toggle_zen_requested, this, &axis_cleaner::toggle_zen_mode);
    connect(m_top_bar, &top_command_bar::toggle_filmstrip_requested, this, [this]() {
        const bool next = !m_filmstrip->is_expanded();
        m_filmstrip->set_expanded(next, true);
        m_canvas->hud()->set_filmstrip_open(next);
        m_canvas->set_filmstrip_pinned(next);
    });

    // Theme, Palette, Font Vault, Settings, About
    connect(m_top_bar, &top_command_bar::theme_cycle_requested, this, [this]() {
        theme_manager::instance().cycle_theme();
        const StudioTheme& th = theme_manager::instance().current();
        AppSettings s = config_mgr::instance().get_settings();
        s.theme_id = th.id;
        config_mgr::instance().update_settings(s);
        show_toast("Theme: " + th.name, th.accent_redraw);
    });
    connect(m_top_bar, &top_command_bar::command_palette_requested, this, [this]() {
        rebuild_command_palette();
        m_palette->open_palette();
    });
    connect(m_top_bar, &top_command_bar::font_vault_requested, this, &axis_cleaner::open_font_vault);
    connect(m_top_bar, &top_command_bar::settings_requested, this, [this]() { open_settings_dialog(0); });
    connect(m_top_bar, &top_command_bar::about_requested, this, &axis_cleaner::open_about_dialog);

    // Inspector actions
    connect(m_inspector, &inspector_panel::clear_all_requested, this, &axis_cleaner::clear_all_workspace);
    connect(m_inspector, &inspector_panel::free_vram_requested, this, [this]() {
        m_pipeline->free_all_vram();
    });
    connect(m_inspector, &inspector_panel::stop_requested, m_pipeline, &pipeline_manager::request_cancel);

    connect(m_inspector->translate(), &translate_panel::translate_page_requested,
            this, &axis_cleaner::request_translate_active_page);
    connect(m_inspector->translate(), &translate_panel::copy_script_requested, this, [this](const QString&) {
        show_toast("Script copied to clipboard.", theme_manager::instance().current().accent_export);
    });
    connect(m_inspector->translate(), &translate_panel::translation_clipboard_changed, this,
            [this](const QStringList& lines) {
                m_inspector->typeset()->set_external_script_lines(lines);
                save_workspace_state(false);
            });
    connect(m_inspector->translate(), &translate_panel::ocr_clipboard_changed, this,
            [this](const QStringList&) {
                save_workspace_state(false);
            });

    connect(m_inspector->redraw(), &redraw_panel::detect_mask_requested,
            this, &axis_cleaner::request_detect_active_page);
    connect(m_inspector->redraw(), &redraw_panel::auto_redraw_page_requested,
            this, &axis_cleaner::request_clean_active_page);
    connect(m_inspector->redraw(), &redraw_panel::redraw_chapter_requested, this, [this]() {
        request_chapter_job(/*clean=*/true, /*translate=*/false, /*typeset=*/false);
    });
    connect(m_inspector->redraw(), &redraw_panel::transparency_scan_requested, this, &axis_cleaner::scan_transparency_local);
    connect(m_inspector->redraw(), &redraw_panel::clear_mask_requested, this, &axis_cleaner::clear_active_mask);

    connect(m_inspector->typeset(), &typeset_panel::paste_to_next_mask_requested,
            this, &axis_cleaner::paste_script_to_next_mask);
    connect(m_inspector->typeset(), &typeset_panel::script_line_edited, this,
            [this](int line_index, const QString& new_text) {
                if (line_index < 0) return;
                QStringList tr_lines = m_inspector->translate()->translation_lines();
                while (tr_lines.size() <= line_index) tr_lines << QString();
                tr_lines[line_index] = new_text;
                m_inspector->translate()->set_translation_lines(tr_lines, false);
                save_workspace_state(false);
            });
    connect(m_inspector->typeset(), &typeset_panel::auto_typeset_page_requested,
            this, &axis_cleaner::request_auto_typeset_active_page);
    connect(m_inspector->typeset(), &typeset_panel::typeset_chapter_requested, this, [this]() {
        request_chapter_job(/*clean=*/true, /*translate=*/true, /*typeset=*/true);
    });
    connect(m_inspector->typeset(), &typeset_panel::open_font_vault_requested, this, &axis_cleaner::open_font_vault);

    connect(m_canvas, &studio_canvas::bubble_deleted, this, [this](int) {
        save_workspace_state(false);
        show_toast("Removed text box.");
    });
    connect(m_doc, &scanlation_doc::items_changed, this, [this]() {
        save_workspace_state(false);
    });

    // Pipeline Manager feedback
    connect(m_pipeline, &pipeline_manager::backend_notice, this, [this](const QString& msg) {
        m_inspector->set_engine_status(
            m_pipeline->is_backend_connected() ? "Ready" : "Standby",
            false, m_pipeline->is_backend_connected());
        show_toast(msg);
    });
    connect(m_pipeline, &pipeline_manager::memory_cleared, this, [this](bool ok, const QString& msg) {
        m_inspector->set_engine_status(
            m_pipeline->is_backend_connected() ? "Ready" : "Standby",
            false, m_pipeline->is_backend_connected());
        show_toast(
            ok ? QStringLiteral("Workspace, RAM cache, and VRAM cleared.") : msg,
            ok ? theme_manager::instance().current().accent_export
               : theme_manager::instance().current().accent_danger);
    });
    connect(m_pipeline, &pipeline_manager::global_status_changed, this, [this](const QString& msg) {
        m_inspector->set_engine_status(msg, true, m_pipeline->is_backend_connected());
    });
    connect(m_pipeline, &pipeline_manager::global_progress_updated, m_inspector, &inspector_panel::set_progress);
    connect(m_pipeline, &pipeline_manager::global_error_occurred, this, [this](const QString& err) {
        m_inspector->set_engine_status(
            m_pipeline->is_backend_connected() ? "Ready" : "Standby",
            false, m_pipeline->is_backend_connected());
        show_toast(err, theme_manager::instance().current().accent_danger);
    });
    connect(m_pipeline, &pipeline_manager::page_analysis_ready, this,
            [this](const QString& page_key, const QVector<DetectedBubbleMeta>& bubbles, int wm_count) {
                apply_detected_bubbles_to_doc(page_key, bubbles, nullptr, false);
                if (m_doc && m_doc->active_page() == page_key) {
                    m_canvas->set_show_mask(true);
                    m_canvas->set_show_boxes(true);
                    m_canvas->update();
                }
                save_workspace_state(false);
                QString msg = QString("Detected %1 text mask(s)").arg(bubbles.size());
                if (wm_count > 0) msg += QString(" + %1 watermark(s)").arg(wm_count);
                show_toast(msg + ".", theme_manager::instance().current().accent_export);
            });
    connect(m_pipeline, &pipeline_manager::page_cleaned_bubbles_ready, this,
            [this](const QString& page_key, const QVector<DetectedBubbleMeta>& bubbles) {
                if (!bubbles.isEmpty() && m_doc) {
                    QVector<BubbleItem> existing = m_doc->items_for_page(page_key);
                    if (existing.size() == bubbles.size()) {
                        for (int i = 0; i < bubbles.size(); ++i) {
                            const DetectedBubbleMeta& m = bubbles[i];
                            if (m.placement_rect.isValid() && m.placement_rect.width() >= 8.0 && m.placement_rect.height() >= 8.0) {
                                existing[i].rect = m.placement_rect;
                            }
                            if (m.clean_tier > 0) {
                                existing[i].clean_tier = static_cast<CleanTier>(std::clamp(m.clean_tier, 0, 5));
                                existing[i].variance_score = m.variance_score;
                            }
                            if (m.ref_font_px > 0.5f) {
                                existing[i].style.ref_font_px = static_cast<double>(m.ref_font_px);
                            }
                            existing[i].cleaned = true;
                        }
                        m_doc->set_page_items(page_key, std::move(existing));
                    }
                    else {
                        apply_detected_bubbles_to_doc(page_key, bubbles, nullptr, true);
                    }
                }
                if (m_doc && m_doc->active_page() == page_key) {
                    m_canvas->update();
                }
                save_workspace_state(false);
                show_toast("Page cleaned.", theme_manager::instance().current().accent_export);
            });
    connect(m_pipeline, &pipeline_manager::page_ocr_typeset_ready, this,
            [this](const QString& page_key, const QVector<DetectedBubbleMeta>& bubbles) {
                const bool on_active_page = (m_doc && m_doc->active_page() == page_key);
                const QStringList tr_clip = m_inspector->translate()->translation_lines();
                bool has_any_tr = false;
                for (const QString& s : tr_clip) {
                    if (!s.trimmed().isEmpty()) { has_any_tr = true; break; }
                }
                apply_detected_bubbles_to_doc(page_key, bubbles, (on_active_page && has_any_tr) ? &tr_clip : nullptr, false);

                QStringList ocr_lines;
                ocr_lines.reserve(bubbles.size());
                for (const DetectedBubbleMeta& b : bubbles) {
                    ocr_lines << b.ocr_text.simplified();
                }
                if (on_active_page && !ocr_lines.isEmpty()) {
                    m_inspector->translate()->set_ocr_lines(ocr_lines, false);
                }
                if (on_active_page && has_any_tr) {
                    m_inspector->typeset()->set_external_script_lines(tr_clip);
                }
                if (on_active_page) {
                    m_canvas->set_show_text(true);
                    m_canvas->update();
                }
                save_workspace_state(false);
                show_toast(QString("Read & typeset %1 region(s).").arg(bubbles.size()),
                           theme_manager::instance().current().accent_export);
            });
    connect(m_pipeline, &pipeline_manager::clipboard_translations_ready, this,
            [this](const QStringList& translations) {
                m_inspector->translate()->set_translation_lines(translations, false);
                m_inspector->typeset()->set_external_script_lines(translations);
                if (m_doc && !m_doc->active_page().isEmpty()) {
                    QVector<BubbleItem> items = m_doc->items();
                    int tr_idx = 0;
                    bool changed = false;
                    for (BubbleItem& b : items) {
                        if (b.region_class == RegionClass::Watermark) continue;
                        if (tr_idx < translations.size() && !translations[tr_idx].trimmed().isEmpty()) {
                            b.translated_text = translations[tr_idx];
                            changed = true;
                        }
                        ++tr_idx;
                    }
                    if (changed) {
                        m_doc->set_page_items(m_doc->active_page(), std::move(items));
                    }
                }
                m_canvas->update();
                save_workspace_state(false);
                show_toast(QString("Translated %1 line(s).").arg(translations.size()),
                           theme_manager::instance().current().accent_export);
            });
    connect(m_pipeline, &pipeline_manager::page_translations_ready, this,
            [this](const QString& page_key, const QVector<DetectedBubbleMeta>& bubbles, const QStringList& translations) {
                apply_detected_bubbles_to_doc(page_key, bubbles, &translations, false);
                m_inspector->translate()->set_translation_lines(translations, false);
                m_inspector->typeset()->set_external_script_lines(translations);
                if (m_phase == StudioPhase::Typeset) {
                    m_canvas->set_show_text(true);
                }
                m_canvas->update();
                save_workspace_state(false);
                show_toast(QString("Updated %1 script line(s).").arg(translations.size()),
                           theme_manager::instance().current().accent_export);
            });
    connect(m_pipeline, &pipeline_manager::chapter_scanlate_ready, this,
            [this](const QVector<ChapterPageOutput>& pages, bool show_text) {
                int ok_pages = 0;
                QStringList chapter_ocr;
                QStringList chapter_tr;
                for (const ChapterPageOutput& p : pages) {
                    if (!p.ok) continue;
                    ++ok_pages;
                    QVector<DetectedBubbleMeta> qbubbles;
                    qbubbles.reserve(static_cast<int>(p.bubbles.size()));
                    for (const auto& b : p.bubbles) {
                        qbubbles.push_back(b);
                        if (!b.ocr_text.trimmed().isEmpty()) chapter_ocr << b.ocr_text.simplified();
                    }
                    for (const QString& tl : p.translated_lines) chapter_tr << tl;
                    const QStringList* tr_ptr = p.translated_lines.isEmpty() ? nullptr : &p.translated_lines;
                    apply_detected_bubbles_to_doc(p.filepath, qbubbles, tr_ptr, true);
                }
                if (!chapter_ocr.isEmpty()) m_inspector->translate()->set_ocr_lines(chapter_ocr, false);
                if (!chapter_tr.isEmpty()) {
                    m_inspector->translate()->set_translation_lines(chapter_tr, false);
                    m_inspector->typeset()->set_external_script_lines(chapter_tr);
                }
                if (show_text) m_canvas->set_show_text(true);
                m_canvas->update();
                save_workspace_state(false);
                show_toast(QString("Chapter complete (%1 / %2 pages).").arg(ok_pages).arg(pages.size()),
                           theme_manager::instance().current().accent_export);
            });
    connect(m_pipeline, &pipeline_manager::studio_task_finished, this, [this](bool ok) {
        m_inspector->set_engine_status(
            m_pipeline->is_backend_connected() ? "Ready" : "Standby",
            false, m_pipeline->is_backend_connected());
        if (ok) {
            m_canvas->update();
        }
    });
    connect(m_pipeline, &pipeline_manager::batch_job_finished, this, [this](bool ok) {
        m_inspector->set_engine_status(
            m_pipeline->is_backend_connected() ? "Ready" : "Standby",
            false, m_pipeline->is_backend_connected());
        if (ok) show_toast("Export completed.", theme_manager::instance().current().accent_export);
    });

    // Global Shortcuts
    connect(m_shortcuts, &shortcut_mgr::sig_command_palette, this, [this]() {
        rebuild_command_palette();
        m_palette->open_palette();
    });
    connect(m_shortcuts, &shortcut_mgr::sig_undo_mask, this, [this]() { if (m_history->undo_selection(m_session)) m_canvas->update(); });
    connect(m_shortcuts, &shortcut_mgr::sig_redo_mask, this, [this]() { if (m_history->redo_selection(m_session)) m_canvas->update(); });
    connect(m_shortcuts, &shortcut_mgr::sig_undo_image, this, [this]() { if (m_history->undo_inpaint(m_session)) m_canvas->update(); });
    connect(m_shortcuts, &shortcut_mgr::sig_redo_image, this, [this]() { if (m_history->redo_inpaint(m_session)) m_canvas->update(); });

    auto switch_action_mode_keep_shape = [this](ToolActionMode mode) {
        auto* rail = m_canvas->tool_rail();
        rail->set_action_mode(mode, true);
        const StudioTool cur = rail->current_tool();
        if (cur != StudioTool::Brush && cur != StudioTool::Rect
            && cur != StudioTool::Lasso && cur != StudioTool::Wand) {
            rail->set_tool(StudioTool::Brush, true);
        }
    };
    connect(m_shortcuts, &shortcut_mgr::sig_tool_select, this, [this]() { m_canvas->tool_rail()->set_tool(StudioTool::Select); });
    connect(m_shortcuts, &shortcut_mgr::sig_tool_move, this, [this]() { m_canvas->tool_rail()->set_tool(StudioTool::Hand); });
    connect(m_shortcuts, &shortcut_mgr::sig_tool_brush, this, [this]() { m_canvas->tool_rail()->set_tool(StudioTool::Brush); });
    connect(m_shortcuts, &shortcut_mgr::sig_mode_mask, this, [switch_action_mode_keep_shape]() { switch_action_mode_keep_shape(ToolActionMode::Mask); });
    connect(m_shortcuts, &shortcut_mgr::sig_mode_erase, this, [switch_action_mode_keep_shape]() { switch_action_mode_keep_shape(ToolActionMode::Erase); });
    connect(m_shortcuts, &shortcut_mgr::sig_mode_paint, this, [switch_action_mode_keep_shape]() { switch_action_mode_keep_shape(ToolActionMode::Paint); });
    connect(m_shortcuts, &shortcut_mgr::sig_tool_rect, this, [this]() { m_canvas->tool_rail()->set_tool(StudioTool::Rect); });
    connect(m_shortcuts, &shortcut_mgr::sig_tool_lasso, this, [this]() { m_canvas->tool_rail()->set_tool(StudioTool::Lasso); });
    connect(m_shortcuts, &shortcut_mgr::sig_tool_wand, this, [this]() { m_canvas->tool_rail()->set_tool(StudioTool::Wand); });
    connect(m_shortcuts, &shortcut_mgr::sig_tool_pipette, this, [this]() { m_canvas->tool_rail()->set_tool(StudioTool::Pipette); });
    connect(m_shortcuts, &shortcut_mgr::sig_tool_add_box, this, [this]() { m_canvas->tool_rail()->set_tool(StudioTool::AddBox); });
    connect(m_shortcuts, &shortcut_mgr::sig_decrease_value, this, [this]() { m_canvas->tool_rail()->adjust_brush_size(-5); });
    connect(m_shortcuts, &shortcut_mgr::sig_increase_value, this, [this]() { m_canvas->tool_rail()->adjust_brush_size(5); });
    connect(m_shortcuts, &shortcut_mgr::sig_pan_started, this, [this]() { m_canvas->set_temp_hand(true); });
    connect(m_shortcuts, &shortcut_mgr::sig_pan_ended, this, [this]() { m_canvas->set_temp_hand(false); });

    connect(m_shortcuts, &shortcut_mgr::sig_zoom_in, m_canvas, &studio_canvas::zoom_in);
    connect(m_shortcuts, &shortcut_mgr::sig_zoom_out, m_canvas, &studio_canvas::zoom_out);
    connect(m_shortcuts, &shortcut_mgr::sig_zoom_fit, m_canvas, &studio_canvas::zoom_fit);
    connect(m_shortcuts, &shortcut_mgr::sig_toggle_ui, this, &axis_cleaner::toggle_zen_mode);
    connect(m_shortcuts, &shortcut_mgr::sig_toggle_filmstrip, this, [this]() {
        const bool next = !m_filmstrip->is_expanded();
        m_filmstrip->set_expanded(next, true);
        m_canvas->hud()->set_filmstrip_open(next);
        m_canvas->set_filmstrip_pinned(next);
    });
    connect(m_shortcuts, &shortcut_mgr::sig_page_next, this, [this]() { navigate_page(+1); });
    connect(m_shortcuts, &shortcut_mgr::sig_page_prev, this, [this]() { navigate_page(-1); });
    connect(m_shortcuts, &shortcut_mgr::sig_open, this, [this]() { open_files_dialog(false); });
    connect(m_shortcuts, &shortcut_mgr::sig_open_folder, this, &axis_cleaner::open_folder_dialog);
    connect(m_shortcuts, &shortcut_mgr::sig_export, this, &axis_cleaner::quick_export_active_page);
    connect(m_shortcuts, &shortcut_mgr::sig_run_ocr, this, &axis_cleaner::request_detect_active_page);
    connect(m_shortcuts, &shortcut_mgr::sig_run_inpaint, this, &axis_cleaner::request_clean_active_page);
}

void axis_cleaner::resizeEvent(QResizeEvent* event) {
    QMainWindow::resizeEvent(event);
    if (m_toast) m_toast->reposition();
    if (m_download_banner) m_download_banner->reposition_in_parent();
}

void axis_cleaner::set_phase(StudioPhase phase, bool animate) {
    m_phase = phase;
    m_top_bar->set_phase(phase, animate);
    m_inspector->set_phase(phase);
    m_canvas->set_phase(phase);
}

void axis_cleaner::show_toast(const QString& msg, const QColor& accent) {
    if (m_toast) m_toast->show_toast(msg, accent);
}

void axis_cleaner::toggle_zen_mode() {
    m_zen_mode = !m_zen_mode;
    m_top_bar->setVisible(!m_zen_mode);
    m_inspector->setVisible(!m_zen_mode);
    m_canvas->set_hud_visible(!m_zen_mode);
    if (m_zen_mode) {
        m_filmstrip->set_expanded(false, false);
        m_canvas->set_filmstrip_pinned(false);
    }
}

// === FILE IO & PAGE NAVIGATION ===

void axis_cleaner::open_files_dialog(bool append_mode) {
    QStringList paths = QFileDialog::getOpenFileNames(
        this, append_mode ? "Add Pages" : "Import Images", QString(),
        "Images (*.png *.jpg *.jpeg *.webp *.bmp)");
    if (paths.isEmpty()) return;

    sort_paths_naturally(paths);
    if (append_mode) {
        int added = 0;
        for (const QString& p : paths) {
            if (!m_files.contains(p, Qt::CaseInsensitive)) {
                m_files.append(p);
                ++added;
            }
        }
        m_filmstrip->set_files(m_files, m_active_index);
        if (m_active_index < 0 && !m_files.isEmpty()) load_page_index(0);
        else if (added > 0) save_workspace_state(false);
    }
    else {
        m_files = paths;
        m_filmstrip->set_files(m_files, 0);
        load_page_index(0);
    }
}

void axis_cleaner::open_folder_dialog() {
    const QString dir_path = QFileDialog::getExistingDirectory(this, "Import Folder");
    if (dir_path.isEmpty()) return;

    QDir dir(dir_path);
    const QStringList names = dir.entryList({ "*.png", "*.jpg", "*.jpeg", "*.webp", "*.bmp" }, QDir::Files | QDir::NoSymLinks);
    QStringList full;
    for (const QString& f : names) full << dir.absoluteFilePath(f);
    if (full.isEmpty()) {
        show_toast("Selected folder contains no supported images.", theme_manager::instance().current().accent_danger);
        return;
    }

    sort_paths_naturally(full);
    m_files = full;
    m_filmstrip->set_files(m_files, 0);
    load_page_index(0);
    show_toast(QString("Opened folder (%1 pages).").arg(full.size()), theme_manager::instance().current().accent_export);
}

void axis_cleaner::load_page_index(int index) {
    if (index < 0 || index >= m_files.size()) return;
    const QString path = m_files.at(index);
    if (!m_session->load_image(path)) {
        show_toast("Could not decode " + QFileInfo(path).fileName(), theme_manager::instance().current().accent_danger);
        return;
    }
    m_active_index = index;
    m_history->clear();
    m_doc->set_active_page(path);
    m_filmstrip->set_active_index(index);
    m_canvas->on_page_loaded(index + 1, m_files.size());
    save_workspace_state(false);
}

void axis_cleaner::navigate_page(int delta) {
    if (m_files.isEmpty()) return;
    const int target = m_active_index + delta;
    if (target >= 0 && target < m_files.size()) load_page_index(target);
}

// === LOCAL TOOLS & EXPORT ===

void axis_cleaner::scan_transparency_local() {
    if (!m_session || !m_session->has_active_image()) {
        show_toast("Open a page first.");
        return;
    }
    cv::Mat img = m_session->get_current_image();
    if (img.channels() != 4) img = m_session->get_original_image();
    if (img.empty() || img.channels() != 4) {
        show_toast("Active page has no alpha channel.");
        return;
    }

    std::vector<cv::Mat> ch;
    cv::split(img, ch);
    cv::Mat trans = (ch[3] == 0);
    const int n = cv::countNonZero(trans);
    if (n > 0) {
        cv::Mat old_m = m_session->get_current_mask();
        cv::Mat next_m = old_m.empty() ? trans.clone() : cv::Mat();
        if (next_m.empty()) cv::bitwise_or(old_m, trans, next_m);
        m_session->set_mask(next_m);
        m_history->commit_mask_state(old_m, next_m);
        m_canvas->update();
        show_toast(QString("Masked %1 transparent pixels.").arg(n), theme_manager::instance().current().accent_export);
    }
    else {
        show_toast("No transparent pixels found.");
    }
}

void axis_cleaner::clear_active_mask() {
    if (!m_session || !m_session->has_active_image()) return;
    cv::Mat old_m = m_session->get_current_mask();
    if (old_m.empty()) return;
    cv::Mat zero = cv::Mat::zeros(old_m.size(), CV_8UC1);
    m_session->set_mask(zero);
    m_history->commit_mask_state(old_m, zero);
    m_canvas->update();
    show_toast("Mask cleared.");
}

void axis_cleaner::clear_all_workspace() {
    if ((m_pipeline && m_pipeline->is_busy()) || (m_inspector && m_inspector->is_busy())) {
        show_toast("Stop active task before clearing workspace.",
                   theme_manager::instance().current().accent_danger);
        return;
    }

    m_files.clear();
    m_active_index = -1;

    if (m_filmstrip) m_filmstrip->clear();
    if (m_session) m_session->clear_session();
    session_data::clear_working_state();
    if (m_history) m_history->clear();
    if (m_doc) m_doc->clear_all_pages();

    if (m_inspector) {
        if (m_inspector->translate()) m_inspector->translate()->clear();
        if (m_inspector->typeset()) m_inspector->typeset()->clear();
    }

    if (m_canvas) {
        m_canvas->set_wipe_curtain(false);
        m_canvas->set_filmstrip_pinned(false);
        if (m_canvas->hud()) {
            m_canvas->hud()->set_filmstrip_open(false);
            m_canvas->hud()->set_page_info(0, 0, QSize());
        }
        m_canvas->clear_page();
    }

    setWindowTitle("Axis Studio");
    save_workspace_state(true);

    if (m_pipeline) {
        m_pipeline->request_clear_all_memory();
    }
    else {
        show_toast("Workspace, RAM cache, and VRAM cleared.",
                   theme_manager::instance().current().accent_export);
    }
}

void axis_cleaner::paste_script_to_next_mask(const QString& text, int source_bubble_id) {
    if (!m_session || !m_session->has_active_image() || !m_doc) {
        show_toast("Open a page first.");
        return;
    }

    QString clean_text = text.trimmed();
    if (clean_text.isEmpty() && QApplication::clipboard()) {
        clean_text = QApplication::clipboard()->text().trimmed();
    }
    if (clean_text.isEmpty()) {
        show_toast("Select a translated script line first.");
        return;
    }

    int source_line_num = (m_inspector && m_inspector->typeset())
        ? m_inspector->typeset()->active_script_line_number()
        : 1;
    if (source_bubble_id >= 0 && (!m_inspector || !m_inspector->typeset() || m_inspector->typeset()->external_script_lines().isEmpty())) {
        if (const BubbleItem* src = m_doc->find(source_bubble_id)) {
            source_line_num = src->order_index;
        }
    }

    const bool narrator = m_inspector->typeset()->is_narrator_style();
    const QString active_cls = m_inspector->typeset()->active_class_id();
    const QString style_id = active_cls.isEmpty()
        ? (narrator ? QString("narration") : QString("speech"))
        : active_cls;
    auto apply_active_style = [&](BubbleItem& b) {
        b.bubble_type_id = style_id;
        b.style = scanlation_doc::style_for_bubble_type(style_id);
        b.style.shape_mode = narrator ? TextShapeMode::Rectangle : TextShapeMode::Diamond;
    };

    // 1. Extract connected mask components from the active page mask (independent of AI models)
    cv::Mat mask = m_session->get_current_mask();
    QVector<QRectF> mask_rects;
    if (!mask.empty()) {
        cv::Mat gray;
        if (mask.channels() == 1) {
            gray = mask;
        }
        else if (mask.channels() == 4) {
            cv::cvtColor(mask, gray, cv::COLOR_RGBA2GRAY);
        }
        else {
            cv::cvtColor(mask, gray, cv::COLOR_BGR2GRAY);
        }

        cv::Mat bin;
        cv::threshold(gray, bin, 127, 255, cv::THRESH_BINARY);

        cv::Mat labels, stats, centroids;
        const int num_labels = cv::connectedComponentsWithStats(bin, labels, stats, centroids, 8, CV_32S);
        for (int i = 1; i < num_labels; ++i) {
            const int area = stats.at<int>(i, cv::CC_STAT_AREA);
            if (area < 64) continue;
            const int x = stats.at<int>(i, cv::CC_STAT_LEFT);
            const int y = stats.at<int>(i, cv::CC_STAT_TOP);
            const int w = stats.at<int>(i, cv::CC_STAT_WIDTH);
            const int h = stats.at<int>(i, cv::CC_STAT_HEIGHT);
            if (w < 4 || h < 4) continue;
            mask_rects.push_back(QRectF(x, y, w, h));
        }

        // Sort all mask rects in true manga Right-to-Left, Top-to-Bottom order
        mask_rects = scanlation_doc::sort_rects_rtl_ttb(std::move(mask_rects));
    }

    auto rects_overlap_match = [](const QRectF& a, const QRectF& b) -> bool {
        const QRectF inter = a.intersected(b);
        if (inter.isEmpty()) return false;
        const qreal inter_area = inter.width() * inter.height();
        const qreal area_a = std::max<qreal>(1.0, a.width() * a.height());
        const qreal area_b = std::max<qreal>(1.0, b.width() * b.height());
        const qreal union_area = area_a + area_b - inter_area;
        const qreal iou = inter_area / std::max<qreal>(1.0, union_area);
        const bool center_in = a.contains(b.center()) || b.contains(a.center());
        return (iou >= 0.25) || (center_in && inter_area >= 0.25 * std::min(area_a, area_b));
    };

    const QVector<BubbleItem> existing = m_doc->items();

    // 2 & 3. If binary masks exist on the page, place onto the first unoccupied mask in RTL-TTB order
    if (!mask_rects.isEmpty()) {
        for (const QRectF& mask_r : mask_rects) {
            bool occupied_with_typeset = false;
            int matching_empty_id = -1;

            for (const BubbleItem& b : existing) {
                if (b.region_class == RegionClass::Watermark) continue;
                if (!rects_overlap_match(mask_r, b.rect)) continue;

                const bool has_typeset = !b.translated_text.trimmed().isEmpty();
                if (has_typeset) {
                    occupied_with_typeset = true;
                    break;
                }
                if (matching_empty_id < 0) {
                    matching_empty_id = b.id;
                }
            }

            if (occupied_with_typeset) continue;

            int target_id = -1;
            if (matching_empty_id >= 0) {
                if (const BubbleItem* cur = m_doc->find(matching_empty_id)) {
                    BubbleItem upd = *cur;
                    upd.translated_text = clean_text;
                    upd.cleaned = true;
                    upd.visible = true;
                    apply_active_style(upd);
                    m_doc->update_item(upd);
                    target_id = upd.id;
                }
            }
            else {
                BubbleItem item;
                item.rect = mask_r;
                item.region_class = RegionClass::TextBubble;
                item.translated_text = clean_text;
                item.cleaned = true;
                item.visible = true;
                apply_active_style(item);
                target_id = m_doc->add_item(item);
            }

            m_canvas->set_show_text(true);
            if (target_id >= 0) {
                m_doc->select_item(target_id, true);
            }
            m_canvas->update();
            m_inspector->typeset()->advance_script_cursor(source_bubble_id, target_id);
            show_toast(QString("Pasted line #%1 onto mask (RTL)").arg(source_line_num),
                       theme_manager::instance().current().accent_export);
            return;
        }

        show_toast("No remaining masks on page");
        return;
    }

    // 4. Fallback when no raw binary mask is painted: find next empty bubble (or cycle next in RTL-TTB order)
    QVector<BubbleItem> candidates;
    candidates.reserve(existing.size());
    for (const BubbleItem& b : existing) {
        if (b.region_class != RegionClass::Watermark) {
            candidates.push_back(b);
        }
    }
    if (candidates.isEmpty()) {
        show_toast("No masks or bubbles on page yet.");
        return;
    }

    int target_idx = -1;
    for (int i = 0; i < candidates.size(); ++i) {
        if (candidates[i].translated_text.trimmed().isEmpty()) {
            target_idx = i;
            break;
        }
    }
    if (target_idx < 0) {
        const int anchor_id = (m_doc->selected_id() >= 0) ? m_doc->selected_id() : source_bubble_id;
        int cur_idx = -1;
        for (int i = 0; i < candidates.size(); ++i) {
            if (candidates[i].id == anchor_id) {
                cur_idx = i;
                break;
            }
        }
        target_idx = (cur_idx >= 0) ? ((cur_idx + 1) % candidates.size()) : 0;
    }

    BubbleItem upd = candidates[target_idx];
    upd.translated_text = clean_text;
    upd.cleaned = true;
    upd.visible = true;
    apply_active_style(upd);
    m_doc->update_item(upd);

    m_canvas->set_show_text(true);
    m_doc->select_item(upd.id, true);
    m_canvas->update();
    m_inspector->typeset()->advance_script_cursor(source_bubble_id, upd.id);
    show_toast(QString("Pasted line #%1 onto bubble #%2 (RTL)")
                   .arg(source_line_num)
                   .arg(upd.order_index),
               theme_manager::instance().current().accent_redraw);
}

void axis_cleaner::open_export_dialog() {
    export_dialog dlg(m_files.size(), m_session && m_session->has_active_image(), this);
    if (dlg.exec() != QDialog::Accepted) return;

    const ExportRequest req = dlg.request();
    QStringList targets;
    if (req.all_pages) targets = m_files;
    else if (m_session && m_session->has_active_image()) targets << m_session->get_current_filepath();

    const QString dest = req.all_pages
        ? (req.batch_output_dir.isEmpty() ? req.output_dir : req.batch_output_dir)
        : req.output_dir;

    export_page_list(dest, req.format, targets, req.include_text_layer, req.create_zip);
}

void axis_cleaner::quick_export_active_page() {
    if (!m_session || !m_session->has_active_image()) {
        show_toast("No active page to export.");
        return;
    }
    const AppSettings s = config_mgr::instance().get_settings();
    const QStringList fmts = { "JPG", "PNG", "WEBP", "PSD" };
    const QString fmt = fmts.value(s.export_format_idx, "PSD");
    const QString dir = s.export_path.isEmpty() ? s.wiz_batch_export_path : s.export_path;
    export_page_list(dir, fmt, { m_session->get_current_filepath() }, s.psd_include_text_layer, false);
}

void axis_cleaner::export_page_list(
    const QString& output_dir,
    const QString& format,
    const QStringList& files,
    bool include_layer3,
    bool create_zip)
{
    if (files.isEmpty()) {
        show_toast("No pages loaded to export.", theme_manager::instance().current().accent_danger);
        return;
    }

    QString resolved_dir = output_dir.trimmed();
    if (resolved_dir.isEmpty()) {
        resolved_dir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) + "/AxisStudio/Exports";
    }

    if (m_session && m_session->has_active_image()) {
        m_session->flush_active_working_state();
    }

    if (format.toUpper() == "PSD" && files.size() == 1 && m_session && files.first() == m_session->get_current_filepath()) {
        QDir().mkpath(resolved_dir);
        const QFileInfo fi(files.first());
        const QString out_path = QDir(resolved_dir).filePath(fi.completeBaseName() + ".psd");

        const cv::Mat orig = m_session->get_original_image();
        const cv::Mat clean = m_session->get_current_image();
        const cv::Mat clean_mask = m_session->get_cleaned_mask();
        const QVector<BubbleItem> items = (include_layer3 && m_doc)
            ? m_doc->items()
            : QVector<BubbleItem>();

        if (psd_exporter::save_layered_psd(out_path, orig, clean, clean_mask, items)) {
            show_toast("Saved " + QFileInfo(out_path).fileName(), theme_manager::instance().current().accent_export);
        }
        else {
            show_toast("Export failed.", theme_manager::instance().current().accent_danger);
        }
        return;
    }

    BatchConfig cfg;
    cfg.input_files = files;
    cfg.output_dir = resolved_dir;
    cfg.export_format = format;
    cfg.use_session_state = true;
    cfg.include_text_layer = include_layer3;
    cfg.create_zip = create_zip;
    if (include_layer3 && m_doc) {
        // Pre-resolve every text layer's font family on the UI thread before spawning
        // batch_worker so QFontDatabase::addApplicationFont is never invoked off-thread.
        for (const QString& f : files) {
            QVector<BubbleItem> items = m_doc->items_for_page(f);
            for (BubbleItem& b : items) {
                const QString display = b.display_text().trimmed();
                if (display.isEmpty()) continue;
                const bool rtl = text_shaper::is_rtl_text(display);
                b.style.font_family = text_shaper::resolve_font_family(b, rtl);
            }
            if (!items.isEmpty()) cfg.page_bubbles.insert(f, std::move(items));
        }
    }
    m_pipeline->start_batch_job(cfg);
}

// === AI PIPELINE DISPATCHERS & DOC SYNCHRONIZATION ===

namespace {

std::vector<DetectedBubbleMeta> snapshot_doc_bubbles(const QVector<BubbleItem>& items) {
    std::vector<DetectedBubbleMeta> out;
    out.reserve(static_cast<size_t>(items.size()));
    for (const BubbleItem& b : items) {
        if (b.region_class == RegionClass::Watermark) continue;
        DetectedBubbleMeta m;
        m.tight_rect = b.rect;
        m.placement_rect = b.rect;
        m.is_sfx = (b.region_class == RegionClass::SFX);
        m.is_borderless = (b.region_class == RegionClass::OffBubbleText);
        m.ocr_text = b.ocr_text;
        m.vault_class_id = b.bubble_type_id;
        m.ocr_btype_id = (b.region_class == RegionClass::SFX) ? 8
                       : (b.region_class == RegionClass::OffBubbleText) ? 16
                       : (b.bubble_type_id == "narration") ? 5
                       : (b.bubble_type_id == "system") ? 9 : 0;
        m.tilt_deg = static_cast<float>(b.style.tilt_deg);
        m.ref_font_px = static_cast<float>(b.style.ref_font_px);
        m.is_vertical = b.style.is_vertical_source;
        m.ocr_valid = !b.ocr_text.trimmed().isEmpty();
        out.push_back(std::move(m));
    }
    return out;
}

QStringList snapshot_doc_translations(const QVector<BubbleItem>& items) {
    QStringList out;
    for (const BubbleItem& b : items) {
        if (b.region_class == RegionClass::Watermark) continue;
        out << b.translated_text;
    }
    return out;
}

} // namespace

void axis_cleaner::request_detect_active_page() {
    if (!m_session || !m_session->has_active_image()) {
        show_toast("Open a page first.");
        return;
    }
    AI_Task task;
    task.type = AI_TaskType::RunOCR;
    task.page_key = m_session->get_current_filepath();
    m_pipeline->request_studio_task(std::move(task));
}

void axis_cleaner::request_clean_active_page() {
    if (!m_session || !m_session->has_active_image()) {
        show_toast("Open a page first.");
        return;
    }
    AI_Task task;
    task.type = AI_TaskType::RunClean;
    task.page_key = m_session->get_current_filepath();
    if (m_doc) {
        task.existing_bubbles = snapshot_doc_bubbles(m_doc->items());
    }
    m_pipeline->request_studio_task(std::move(task));
}

void axis_cleaner::request_translate_active_page() {
    QStringList src_lines = m_inspector->translate()->ocr_lines();
    QStringList existing_tr = m_inspector->translate()->translation_lines();

    bool has_src = false;
    for (const QString& ln : src_lines) {
        if (!ln.trimmed().isEmpty()) { has_src = true; break; }
    }
    if (!has_src && m_doc) {
        for (const BubbleItem& b : m_doc->items()) {
            if (b.region_class == RegionClass::Watermark) continue;
            src_lines << b.ocr_text.simplified();
            if (!b.ocr_text.trimmed().isEmpty()) has_src = true;
        }
        if (has_src) {
            m_inspector->translate()->set_ocr_lines(src_lines, false);
        }
    }
    if (!has_src) {
        show_toast("Paste or extract OCR lines on the left side first.");
        return;
    }

    AI_Task task;
    task.type = AI_TaskType::RunTranslatePage;
    if (m_session && m_session->has_active_image()) {
        task.page_key = m_session->get_current_filepath();
    }
    task.clipboard_ocr_lines = std::move(src_lines);
    task.existing_translations = std::move(existing_tr);
    m_pipeline->request_studio_task(std::move(task));
}

void axis_cleaner::request_auto_typeset_active_page() {
    if (!m_session || !m_session->has_active_image()) {
        show_toast("Open a page first.");
        return;
    }

    AI_Task task;
    task.type = AI_TaskType::RunAutoTypesetPage;
    task.page_key = m_session->get_current_filepath();
    task.existing_translations = m_inspector->translate()->translation_lines();
    if (m_doc) {
        task.existing_bubbles = snapshot_doc_bubbles(m_doc->items());
    }
    m_pipeline->request_studio_task(std::move(task));
}

void axis_cleaner::request_chapter_job(bool run_clean, bool run_translate, bool run_typeset) {
    if (m_files.isEmpty()) {
        show_toast("Import a folder or multiple pages first.");
        return;
    }
    AI_Task task;
    task.type = AI_TaskType::RunChapterScanlate;
    task.chapter_files = m_files;
    task.chapter_clean = run_clean;
    task.chapter_translate = run_translate;
    task.chapter_typeset = run_typeset;
    if (m_doc) {
        for (const QString& f : m_files) {
            const QStringList trs = snapshot_doc_translations(m_doc->items_for_page(f));
            if (!trs.isEmpty()) task.chapter_existing_translations.insert(f, trs);
        }
    }
    m_pipeline->request_studio_task(std::move(task));
}

void axis_cleaner::apply_detected_bubbles_to_doc(
    const QString& page_key,
    const QVector<DetectedBubbleMeta>& bubbles,
    const QStringList* translations_opt,
    bool mark_cleaned)
{
    if (!m_doc || page_key.isEmpty()) return;

    const AppSettings cfg = config_mgr::instance().get_settings();
    const QVector<BubbleItem> prev_items = m_doc->items_for_page(page_key);

    auto find_preserved_translation = [&](const QRectF& rect, int idx) -> QString {
        // 1. Prefer best spatial IoU match from previous bubbles on the same page
        double best_iou = 0.25;
        QString best_tr;
        for (const BubbleItem& old : prev_items) {
            if (old.translated_text.trimmed().isEmpty()) continue;
            const QRectF inter = rect.intersected(old.rect);
            if (inter.isEmpty()) continue;
            const double ia = inter.width() * inter.height();
            const double ua = rect.width() * rect.height() + old.rect.width() * old.rect.height() - ia;
            const double iou = ia / std::max(1.0, ua);
            if (iou > best_iou) {
                best_iou = iou;
                best_tr = old.translated_text;
            }
        }
        if (!best_tr.isEmpty()) return best_tr;
        // 2. Fallback to same index when counts align
        if (idx >= 0 && idx < prev_items.size() && !prev_items[idx].translated_text.trimmed().isEmpty()) {
            return prev_items[idx].translated_text;
        }
        return QString();
    };

    QVector<BubbleItem> built;
    built.reserve(bubbles.size());
    for (int i = 0; i < bubbles.size(); ++i) {
        const DetectedBubbleMeta& m = bubbles[i];
        BubbleItem b;
        b.rect = m.placement_rect.isValid() && m.placement_rect.width() >= 8.0 && m.placement_rect.height() >= 8.0
            ? m.placement_rect
            : m.tight_rect;
        b.region_class = m.is_watermark ? RegionClass::Watermark
                       : m.is_sfx ? RegionClass::SFX
                       : m.is_borderless ? RegionClass::OffBubbleText
                       : RegionClass::TextBubble;
        b.clean_tier = static_cast<CleanTier>(std::clamp(m.clean_tier, 0, 5));
        b.variance_score = m.variance_score;
        b.bubble_type_id = m.vault_class_id.isEmpty() ? QString("speech") : m.vault_class_id;
        b.ocr_text = m.ocr_text;
        if (b.ocr_text.trimmed().isEmpty() && !m.ocr_valid && i < prev_items.size() && !prev_items[i].ocr_text.trimmed().isEmpty()) {
            b.ocr_text = prev_items[i].ocr_text;
        }
        b.cleaned = mark_cleaned || (i < prev_items.size() && prev_items[i].cleaned);

        // Respect Settings > Redraw > Clean SFX: "Just Clean" (1) cleans SFX without rendering typeset text.
        if (b.region_class == RegionClass::SFX && cfg.sfx_mode == 1) {
            b.visible = false;
        }

        // Preserve any manual user translation; otherwise apply new translation if provided
        QString tr = (translations_opt && i < translations_opt->size())
            ? translations_opt->at(i)
            : QString();
        if (tr.trimmed().isEmpty()) {
            tr = find_preserved_translation(b.rect, i);
        }
        b.translated_text = tr;

        // Start with active-language Font Vault defaults for this bubble class, then layer OCR styling!
        b.style = scanlation_doc::style_for_bubble_type(b.bubble_type_id);
        if (m.ref_font_px > 0.5f) {
            b.style.ref_font_px = static_cast<double>(m.ref_font_px);
        }
        else if (i < prev_items.size() && prev_items[i].style.ref_font_px > 0.5) {
            b.style.ref_font_px = prev_items[i].style.ref_font_px;
        }
        if (m.ocr_valid) {
            b.style.text_color = m.fill_c1;
            b.style.gradient_enabled = m.fill_gradient;
            if (m.fill_gradient) {
                b.style.gradient_color = m.fill_c2;
                b.style.gradient_angle = static_cast<int>(std::round(m.fill_grad_angle));
            }
            b.style.stroke_enabled = (m.stroke_mode > 0 && m.stroke_px >= 0.4f);
            if (b.style.stroke_enabled) {
                b.style.stroke_width = std::clamp(static_cast<int>(std::round(m.stroke_px)), 1, 24);
                b.style.stroke_color = m.stroke_c1;
                b.style.stroke_gradient_enabled = (m.stroke_mode == 2);
                if (m.stroke_mode == 2) {
                    b.style.stroke_gradient_color = m.stroke_c2;
                    b.style.stroke_gradient_angle = static_cast<int>(std::round(m.stroke_grad_angle));
                }
            }
            b.style.glow_enabled = (m.glow_on && m.glow_px >= 0.5f);
            if (b.style.glow_enabled) {
                b.style.glow_size = std::clamp(static_cast<int>(std::round(m.glow_px)), 1, 32);
                b.style.glow_color = m.glow_color;
            }
            b.style.shadow_enabled = (m.shadow_on && m.shadow_opacity >= 0.05f);
            if (b.style.shadow_enabled) {
                b.style.shadow_color = m.shadow_color;
                b.style.shadow_opacity = std::clamp(static_cast<int>(std::round(m.shadow_opacity * 100.0f)), 5, 100);
                b.style.shadow_distance = std::clamp(
                    static_cast<int>(std::round(std::hypot(m.shadow_dx, m.shadow_dy))), 0, 40);
                const double ang = std::atan2(static_cast<double>(m.shadow_dy), static_cast<double>(m.shadow_dx)) * 180.0 / 3.14159265;
                b.style.shadow_angle = static_cast<int>(std::round(ang));
                b.style.shadow_blur = std::clamp(static_cast<int>(std::round(m.shadow_blur)), 0, 32);
            }
            b.style.tilt_deg = static_cast<double>(m.tilt_deg);
            b.style.is_vertical_source = m.is_vertical;
        }
        built.push_back(std::move(b));
    }

    m_doc->set_page_items(page_key, std::move(built));
}

// === DIALOGS & COMMAND PALETTE ===

void axis_cleaner::open_settings_dialog(int initial_tab) {
    settings_dialog dlg(this, m_pipeline->backend(), initial_tab);
    connect(&dlg, &settings_dialog::settings_applied, this, [this]() {
        const AppSettings s = config_mgr::instance().get_settings();
        m_canvas->set_screentone_grid(s.canvas_screentone_grid);
        if (m_pipeline && m_pipeline->backend()) {
            m_pipeline->backend()->apply_hardware_settings();
            if (m_inspector) {
                m_inspector->set_engine_status(
                    m_pipeline->get_loaded_models_status(), false, m_pipeline->is_backend_connected());
            }
        }
        m_inspector->reload_settings();
    });
    connect(&dlg, &settings_dialog::shortcuts_changed, this, [this]() {
        m_shortcuts->reload_from_config();
    });
    connect(&dlg, &settings_dialog::download_models_requested,
            this, &axis_cleaner::start_model_pack_download);
    dlg.exec();
}

void axis_cleaner::open_font_vault() {
    font_vault_dialog dlg(this);
    dlg.exec();
    m_canvas->update();
}

void axis_cleaner::open_about_dialog() {
    about_dialog dlg(this);
    dlg.exec();
}

void axis_cleaner::rebuild_command_palette() {
    QVector<PaletteCommand> cmds = {
        { "Switch to Translate", "Phase", "", "translate", [this]() { set_phase(StudioPhase::Translate); } },
        { "Switch to Redraw",    "Phase", "", "paint-roller", [this]() { set_phase(StudioPhase::Redraw); } },
        { "Switch to Typeset",   "Phase", "", "type", [this]() { set_phase(StudioPhase::Typeset); } },
        { "Import Image...",     "File", shortcut_mgr::active_sequence_for("open"), "images", [this]() { open_files_dialog(false); } },
        { "Import Folder...",    "File", shortcut_mgr::active_sequence_for("open_folder"), "folder", [this]() { open_folder_dialog(); } },
        { "Open Font Vault",     "Typeset", "", "notebook", [this]() { open_font_vault(); } },
        { "Toggle Before / After Split", "View", "", "split-view", [this]() { m_canvas->set_wipe_curtain(!m_canvas->wipe_curtain_active()); } },
        { "Fit View",            "View", shortcut_mgr::active_sequence_for("zoom_fit"), "fit-page", [this]() { m_canvas->zoom_fit(); } },
        { "Toggle Filmstrip",    "View", shortcut_mgr::active_sequence_for("toggle_filmstrip"), "film", [this]() {
            const bool next = !m_filmstrip->is_expanded();
            m_filmstrip->set_expanded(next, true);
            m_canvas->hud()->set_filmstrip_open(next);
            m_canvas->set_filmstrip_pinned(next);
        } },
        { "Toggle Zen Focus Mode", "View", shortcut_mgr::active_sequence_for("toggle_ui"), "eye-off", [this]() { toggle_zen_mode(); } },
        { "Export...",           "File", shortcut_mgr::active_sequence_for("export"), "export", [this]() { open_export_dialog(); } },
        { "Clear All (Purge RAM & VRAM)", "System", "", "trash", [this]() { clear_all_workspace(); } },
        { "Settings",            "System", "", "settings", [this]() { open_settings_dialog(0); } },
        { "Toggle Screentone Grid", "View", "", "wand-sparkles", [this]() {
            AppSettings s = config_mgr::instance().get_settings();
            s.canvas_screentone_grid = !s.canvas_screentone_grid;
            config_mgr::instance().update_settings(s);
            m_canvas->set_screentone_grid(s.canvas_screentone_grid);
        } }
    };

    for (const StudioTheme& th : theme_manager::instance().themes()) {
        const QString id = th.id;
        const QString name = th.name;
        cmds.push_back({ "Theme: " + name, "Appearance", "", "palette", [this, id, name]() {
            theme_manager::instance().set_theme(id);
            AppSettings s = config_mgr::instance().get_settings();
            s.theme_id = id;
            config_mgr::instance().update_settings(s);
            show_toast("Theme: " + name, theme_manager::instance().current().accent_redraw);
        } });
    }

    for (const BubbleItem& b : m_doc->items()) {
        const int bid = b.id;
        QString txt = b.display_text().simplified();
        if (txt.size() > 36) txt = txt.left(35) + "…";
        cmds.push_back({ QString("Jump to #%1: %2").arg(b.order_index).arg(txt.isEmpty() ? region_class_label(b.region_class) : txt),
                         "Jump", "", "scan-box", [this, bid]() { m_doc->select_item(bid, true); } });
    }

    m_palette->set_commands(cmds);
}

// === UNIFIED APP STATE WORKSPACE PERSISTENCE ===
void axis_cleaner::save_workspace_state(bool save_now) {
    if (m_restoring_state || m_headless_cli) return;

    if (save_now) {
        if (m_workspace_save_timer && m_workspace_save_timer->isActive()) {
            m_workspace_save_timer->stop();
        }
        flush_workspace_state(true);
        return;
    }

    if (m_workspace_save_timer) {
        m_workspace_save_timer->start();
    }
    else {
        flush_workspace_state(false);
    }
}

void axis_cleaner::flush_workspace_state(bool save_now) {
    if (m_restoring_state || m_headless_cli) return;

    QJsonObject ws;
    QJsonArray files_arr;
    for (const QString& f : m_files) {
        files_arr.append(f);
    }
    ws["open_files"] = files_arr;
    ws["active_index"] = m_active_index;
    ws["phase"] = static_cast<int>(m_phase);

    if (m_inspector && m_inspector->translate()) {
        ws["clipboard_ocr"] = m_inspector->translate()->ocr_text();
        ws["clipboard_translation"] = m_inspector->translate()->translation_text();
    }

    if (m_doc) {
        QJsonObject pages_obj;
        for (const QString& page_key : m_files) {
            const QVector<BubbleItem> items = m_doc->items_for_page(page_key);
            if (items.isEmpty()) continue;
            QJsonArray arr;
            for (const BubbleItem& b : items) {
                QJsonObject bo;
                bo["x"] = b.rect.x();
                bo["y"] = b.rect.y();
                bo["w"] = b.rect.width();
                bo["h"] = b.rect.height();
                bo["region_class"] = static_cast<int>(b.region_class);
                bo["clean_tier"] = static_cast<int>(b.clean_tier);
                bo["variance_score"] = static_cast<double>(b.variance_score);
                bo["bubble_type_id"] = b.bubble_type_id;
                bo["ocr_text"] = b.ocr_text;
                bo["translated_text"] = b.translated_text;
                bo["visible"] = b.visible;
                bo["locked"] = b.locked;
                bo["cleaned"] = b.cleaned;

                QJsonObject so;
                so["font_family"] = b.style.font_family;
                so["text_color"] = b.style.text_color.name(QColor::HexArgb);
                so["uppercase"] = b.style.uppercase;
                so["bold"] = b.style.bold;
                so["italic"] = b.style.italic;
                so["stroke_enabled"] = b.style.stroke_enabled;
                so["stroke_color"] = b.style.stroke_color.name(QColor::HexArgb);
                so["stroke_width"] = b.style.stroke_width;
                so["stroke_gradient_enabled"] = b.style.stroke_gradient_enabled;
                so["stroke_gradient_color"] = b.style.stroke_gradient_color.name(QColor::HexArgb);
                so["stroke_gradient_angle"] = b.style.stroke_gradient_angle;
                so["glow_enabled"] = b.style.glow_enabled;
                so["glow_color"] = b.style.glow_color.name(QColor::HexArgb);
                so["glow_size"] = b.style.glow_size;
                so["gradient_enabled"] = b.style.gradient_enabled;
                so["gradient_color"] = b.style.gradient_color.name(QColor::HexArgb);
                so["gradient_angle"] = b.style.gradient_angle;
                so["shadow_enabled"] = b.style.shadow_enabled;
                so["shadow_color"] = b.style.shadow_color.name(QColor::HexArgb);
                so["shadow_opacity"] = b.style.shadow_opacity;
                so["shadow_distance"] = b.style.shadow_distance;
                so["shadow_angle"] = b.style.shadow_angle;
                so["shadow_blur"] = b.style.shadow_blur;
                so["shape_mode"] = static_cast<int>(b.style.shape_mode);
                so["target_fill"] = b.style.target_fill;
                so["line_spacing"] = b.style.line_spacing;
                so["tilt_deg"] = b.style.tilt_deg;
                so["is_vertical_source"] = b.style.is_vertical_source;
                so["ref_font_px"] = b.style.ref_font_px;
                bo["style"] = so;
                arr.append(bo);
            }
            pages_obj[page_key] = arr;
        }
        ws["pages"] = pages_obj;
    }

    config_mgr::instance().set_section(QStringLiteral("workspace"), ws, save_now);
}

void axis_cleaner::restore_workspace_state() {
    if (m_headless_cli) return;
    const QJsonObject ws = config_mgr::instance().get_section(QStringLiteral("workspace"));
    if (ws.isEmpty()) return;

    m_restoring_state = true;
    struct RestoreGuard {
        bool& flag;
        ~RestoreGuard() { flag = false; }
    } guard{ m_restoring_state };

    if (m_inspector && m_inspector->translate()) {
        const QString ocr_txt = ws.value("clipboard_ocr").toString();
        const QString tr_txt  = ws.value("clipboard_translation").toString();
        if (!ocr_txt.isEmpty()) {
            m_inspector->translate()->set_ocr_text(ocr_txt, false);
        }
        if (!tr_txt.isEmpty()) {
            m_inspector->translate()->set_translation_text(tr_txt, false);
            if (m_inspector->typeset()) {
                m_inspector->typeset()->set_external_script_lines(m_inspector->translate()->translation_lines());
            }
        }
    }

    const QJsonArray files_arr = ws.value("open_files").toArray();
    QStringList valid_files;
    valid_files.reserve(files_arr.size());
    for (const QJsonValue& v : files_arr) {
        const QString p = v.toString();
        if (!p.isEmpty() && QFileInfo::exists(p)) {
            valid_files.push_back(p);
        }
    }

    const QJsonObject pages_obj = ws.value("pages").toObject();
    if (m_doc && !pages_obj.isEmpty()) {
        for (const QString& page_key : valid_files) {
            const QJsonArray arr = pages_obj.value(page_key).toArray();
            if (arr.isEmpty()) continue;
            QVector<BubbleItem> items;
            items.reserve(arr.size());
            for (const QJsonValue& iv : arr) {
                const QJsonObject bo = iv.toObject();
                BubbleItem b;
                b.rect = QRectF(bo.value("x").toDouble(), bo.value("y").toDouble(),
                                bo.value("w").toDouble(120.0), bo.value("h").toDouble(60.0));
                b.region_class = static_cast<RegionClass>(std::clamp(bo.value("region_class").toInt(0), 0, 3));
                b.clean_tier = static_cast<CleanTier>(std::clamp(bo.value("clean_tier").toInt(0), 0, 5));
                b.variance_score = static_cast<float>(bo.value("variance_score").toDouble(0.15));
                b.bubble_type_id = bo.value("bubble_type_id").toString("speech");
                b.ocr_text = bo.value("ocr_text").toString();
                b.translated_text = bo.value("translated_text").toString();
                b.visible = bo.value("visible").toBool(true);
                b.locked = bo.value("locked").toBool(false);
                b.cleaned = bo.value("cleaned").toBool(false);

                b.style = scanlation_doc::style_for_bubble_type(b.bubble_type_id);
                const QJsonObject so = bo.value("style").toObject();
                if (!so.isEmpty()) {
                    b.style.font_family = so.value("font_family").toString(b.style.font_family);
                    if (so.contains("text_color")) b.style.text_color = QColor(so.value("text_color").toString());
                    b.style.uppercase = so.value("uppercase").toBool(b.style.uppercase);
                    b.style.bold = so.value("bold").toBool(b.style.bold);
                    b.style.italic = so.value("italic").toBool(b.style.italic);
                    b.style.stroke_enabled = so.value("stroke_enabled").toBool(b.style.stroke_enabled);
                    if (so.contains("stroke_color")) b.style.stroke_color = QColor(so.value("stroke_color").toString());
                    b.style.stroke_width = so.value("stroke_width").toInt(b.style.stroke_width);
                    b.style.stroke_gradient_enabled = so.value("stroke_gradient_enabled").toBool(false);
                    if (so.contains("stroke_gradient_color")) b.style.stroke_gradient_color = QColor(so.value("stroke_gradient_color").toString());
                    b.style.stroke_gradient_angle = so.value("stroke_gradient_angle").toInt(90);
                    b.style.glow_enabled = so.value("glow_enabled").toBool(false);
                    if (so.contains("glow_color")) b.style.glow_color = QColor(so.value("glow_color").toString());
                    b.style.glow_size = so.value("glow_size").toInt(6);
                    b.style.gradient_enabled = so.value("gradient_enabled").toBool(false);
                    if (so.contains("gradient_color")) b.style.gradient_color = QColor(so.value("gradient_color").toString());
                    b.style.gradient_angle = so.value("gradient_angle").toInt(90);
                    b.style.shadow_enabled = so.value("shadow_enabled").toBool(false);
                    if (so.contains("shadow_color")) b.style.shadow_color = QColor(so.value("shadow_color").toString());
                    b.style.shadow_opacity = so.value("shadow_opacity").toInt(65);
                    b.style.shadow_distance = so.value("shadow_distance").toInt(4);
                    b.style.shadow_angle = so.value("shadow_angle").toInt(135);
                    b.style.shadow_blur = so.value("shadow_blur").toInt(6);
                    b.style.shape_mode = static_cast<TextShapeMode>(std::clamp(so.value("shape_mode").toInt(0), 0, 3));
                    b.style.target_fill = so.value("target_fill").toDouble(0.75);
                    b.style.line_spacing = so.value("line_spacing").toDouble(1.12);
                    b.style.tilt_deg = so.value("tilt_deg").toDouble(0.0);
                    b.style.is_vertical_source = so.value("is_vertical_source").toBool(false);
                    b.style.ref_font_px = so.value("ref_font_px").toDouble(0.0);
                }
                items.push_back(std::move(b));
            }
            m_doc->set_page_items(page_key, std::move(items));
        }
    }

    if (!valid_files.isEmpty()) {
        m_files = valid_files;
        const int target_idx = std::clamp(ws.value("active_index").toInt(0), 0, static_cast<int>(m_files.size()) - 1);
        m_filmstrip->set_files(m_files, target_idx);
        load_page_index(target_idx);
    }

    if (ws.contains("phase")) {
        const int ph = std::clamp(ws.value("phase").toInt(static_cast<int>(StudioPhase::Redraw)), 0, 2);
        set_phase(static_cast<StudioPhase>(ph), false);
    }
}

// === VISUAL VERIFICATION SNAPSHOT GENERATOR (--ui-snapshot <dir> [--showcase-dir <dir>]) ===
int axis_cleaner::capture_ui_showcase(const QString& output_dir, const QString& showcase_dir) {
    m_headless_cli = true;
    QDir().mkpath(output_dir);
    auto pump = []() {
        for (int i = 0; i < 8; ++i) QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
    };
    auto wait_pump = [](int ms) {
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < ms) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 16);
            QThread::msleep(10);
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 16);
    };
    auto snap = [&](QWidget* w, const QString& filename) {
        pump();
        w->grab().save(QDir(output_dir).filePath(filename), "PNG");
    };

    const QString prev_lang = font_vault::instance().active_language_code();

    resize(1440, 900);
    show();
    pump();

    // 1. 3D Rotating Welcome Screen + Corner Import Buttons + Screentone Grid (Carbon)
    theme_manager::instance().set_theme("carbon");
    m_canvas->set_screentone_grid(true);
    wait_pump(180);
    snap(this, "01_welcome_3d_carbon.png");

    // 1g. Live 3D Stage with Non-Blocking Floating Model Download Banner (play with 2B while downloading!)
    if (m_download_banner) {
        m_download_banner->set_preview_state_for_snapshot();
        m_download_banner->reposition_in_parent();
        wait_pump(80);
        snap(this, "01g_welcome_3d_downloading.png");
        m_download_banner->hide();
    }

    // Capture live OpenGL showcase frames of 2B's Grab-Push, Sprint, Katana Slash, and Meadow Rest states
    if (welcome_3d_widget* stage = m_canvas->welcome_stage()) {
        if (stage->is_gl_ready()) {
            stage->set_preview_showcase_state(1);
            wait_pump(80);
            stage->capture_frame().save(QDir(output_dir).filePath("01b_3d_grab_struggle.png"));

            stage->set_preview_showcase_state(2);
            wait_pump(80);
            stage->capture_frame().save(QDir(output_dir).filePath("01c_3d_sprint.png"));

            stage->set_preview_showcase_state(3);
            wait_pump(80);
            stage->capture_frame().save(QDir(output_dir).filePath("01d_3d_katana_slash.png"));

            stage->set_preview_showcase_state(4);
            wait_pump(120);
            stage->capture_frame().save(QDir(output_dir).filePath("01e_3d_meadow_rest.png"));

            stage->set_preview_showcase_state(5);
            wait_pump(100);
            stage->capture_frame().save(QDir(output_dir).filePath("01f_3d_perfect_evade.png"));

            stage->set_preview_showcase_state(0);
            wait_pump(60);
        }
    }

    // Load real showcase pages when --showcase-dir is provided; otherwise fall back to built-in fixture.
    const QString tmp_dir = QDir(output_dir).filePath("_fixture");
    bool using_external_showcase = false;
    QString raw_p;
    QString clean_p;
    QStringList showcase_files;
    QStringList sample_ocr;
    QStringList sample_tr;

    if (!showcase_dir.isEmpty()) {
        const QDir sc(showcase_dir);
        const QString ext_raw = sc.filePath(QStringLiteral("page_01_orig.png"));
        const QString ext_clean = sc.filePath(QStringLiteral("page_01_clean.png"));
        if (QFileInfo::exists(ext_raw)) {
            using_external_showcase = true;
            raw_p = QFileInfo(ext_raw).absoluteFilePath();
            clean_p = QFileInfo::exists(ext_clean) ? QFileInfo(ext_clean).absoluteFilePath() : QString();

            const QStringList candidates = sc.entryList({ QStringLiteral("page_*_orig.png") }, QDir::Files, QDir::Name);
            for (const QString& fn : candidates) {
                showcase_files << QFileInfo(sc.filePath(fn)).absoluteFilePath();
            }
            if (showcase_files.isEmpty()) showcase_files << raw_p;
        }
    }

    if (!using_external_showcase) {
        QDir().mkpath(tmp_dir);
        raw_p = QDir(tmp_dir).filePath("page_01.png");
        clean_p = QDir(tmp_dir).filePath("page_01_clean.png");
        create_snapshot_fixture(raw_p, clean_p);
        showcase_files = { raw_p };
    }

    m_files = showcase_files;
    m_filmstrip->set_files(m_files, 0);
    load_page_index(0);
    if (!clean_p.isEmpty()) {
        QImage clean_qimg(clean_p);
        if (!clean_qimg.isNull()) {
            QImage rgb = clean_qimg.convertToFormat(QImage::Format_RGB888);
            cv::Mat mat(rgb.height(), rgb.width(), CV_8UC3, const_cast<uchar*>(rgb.constBits()),
                        static_cast<size_t>(rgb.bytesPerLine()));
            m_session->replace_image_keep_mask(mat.clone());
        }
    }

    bool loaded_json_bubbles = false;
    if (using_external_showcase) {
        QFile jf(QDir(showcase_dir).filePath(QStringLiteral("showcase_bubbles.json")));
        if (jf.open(QIODevice::ReadOnly)) {
            const QJsonObject root = QJsonDocument::fromJson(jf.readAll()).object();
            const QString lang = root.value(QStringLiteral("language")).toString();
            if (!lang.isEmpty()) {
                font_vault::instance().set_active_language(lang);
            }
            for (const QJsonValue& v : root.value(QStringLiteral("ocr_lines")).toArray()) {
                sample_ocr << v.toString();
            }
            for (const QJsonValue& v : root.value(QStringLiteral("translation_lines")).toArray()) {
                sample_tr << v.toString();
            }
            QVector<BubbleItem> items;
            const QJsonArray arr = root.value(QStringLiteral("bubbles")).toArray();
            items.reserve(arr.size());
            for (const QJsonValue& iv : arr) {
                const QJsonObject bo = iv.toObject();
                BubbleItem b;
                b.rect = QRectF(
                    bo.value(QStringLiteral("x")).toDouble(),
                    bo.value(QStringLiteral("y")).toDouble(),
                    bo.value(QStringLiteral("w")).toDouble(160.0),
                    bo.value(QStringLiteral("h")).toDouble(90.0));
                b.region_class = static_cast<RegionClass>(std::clamp(bo.value(QStringLiteral("region_class")).toInt(0), 0, 3));
                b.clean_tier = static_cast<CleanTier>(std::clamp(bo.value(QStringLiteral("clean_tier")).toInt(1), 0, 5));
                b.bubble_type_id = bo.value(QStringLiteral("bubble_type_id")).toString(QStringLiteral("speech"));
                b.ocr_text = bo.value(QStringLiteral("ocr_text")).toString();
                b.translated_text = bo.value(QStringLiteral("translated_text")).toString();
                b.cleaned = bo.value(QStringLiteral("cleaned")).toBool(true);
                b.visible = bo.value(QStringLiteral("visible")).toBool(true);

                b.style = scanlation_doc::style_for_bubble_type(b.bubble_type_id);
                if (bo.contains(QStringLiteral("font_family"))) {
                    b.style.font_family = bo.value(QStringLiteral("font_family")).toString(b.style.font_family);
                }
                if (bo.contains(QStringLiteral("text_color"))) {
                    b.style.text_color = QColor(bo.value(QStringLiteral("text_color")).toString());
                }
                if (bo.contains(QStringLiteral("stroke_enabled"))) {
                    b.style.stroke_enabled = bo.value(QStringLiteral("stroke_enabled")).toBool(b.style.stroke_enabled);
                }
                if (bo.contains(QStringLiteral("stroke_width"))) {
                    b.style.stroke_width = bo.value(QStringLiteral("stroke_width")).toInt(b.style.stroke_width);
                }
                if (bo.contains(QStringLiteral("shape_mode"))) {
                    b.style.shape_mode = static_cast<TextShapeMode>(std::clamp(bo.value(QStringLiteral("shape_mode")).toInt(0), 0, 3));
                }
                if (bo.contains(QStringLiteral("target_fill"))) {
                    b.style.target_fill = bo.value(QStringLiteral("target_fill")).toDouble(0.75);
                }
                if (bo.contains(QStringLiteral("uppercase"))) {
                    b.style.uppercase = bo.value(QStringLiteral("uppercase")).toBool(b.style.uppercase);
                }
                items.push_back(std::move(b));
            }
            if (!items.isEmpty()) {
                m_doc->set_page_items(raw_p, std::move(items));
                loaded_json_bubbles = true;
            }
        }
    }

    if (!loaded_json_bubbles) {
        m_doc->populate_sample_manga(raw_p);
        sample_ocr = {
            "やっとここまで辿り着いたな…",
            "この先には何があるんだろう",
            "その瞬間、街の灯りがすべて消えた。",
            "止まれ!! 今すぐ下がれ!!",
            "未翻訳のセリフ #1",
            "未翻訳のセリフ #2",
            "未翻訳のセリフ #3",
            "未翻訳のセリフ #4"
        };
        sample_tr = {
            "We finally made it all the way here...",
            "I wonder what waits ahead of us.",
            "In that instant, every light in the city went out.",
            "STOP!! GET BACK RIGHT NOW!!",
            "", "", "", ""
        };
    }

    m_inspector->translate()->set_ocr_lines(sample_ocr, false);
    m_inspector->translate()->set_translation_lines(sample_tr, false);
    m_inspector->typeset()->set_external_script_lines(sample_tr);

    if (!m_doc->items().isEmpty()) {
        m_doc->select_item(m_doc->items().first().id, false);
    }
    m_canvas->zoom_fit();

    // 2. Phase 1: Translation continuous two-sided clipboard + auto-hidden floating bars
    m_canvas->set_show_boxes(true);
    m_canvas->set_show_text(true);
    m_canvas->set_bars_force_visible(false);
    set_phase(StudioPhase::Translate, false);
    snap(this, "02_translate_dotted_clipboard.png");

    // 3. Phase 2: Redraw + Wipe Curtain (Original vs Spotless Cleaned) + revealed 3-group floating tool rail & bottom HUD
    m_canvas->set_bars_force_visible(true);
    set_phase(StudioPhase::Redraw, false);
    m_canvas->set_show_text(false);
    m_canvas->set_show_boxes(true);
    m_canvas->set_wipe_curtain(true);
    snap(this, "03_redraw_bars_revealed.png");
    m_canvas->set_wipe_curtain(false);
    m_canvas->set_show_text(true);

    // 4. Phase 3: Typeset (Normal/Narrator + Drop Shadow) + Filmstrip showing top of image
    set_phase(StudioPhase::Typeset, false);
    m_canvas->set_show_text(true);
    m_canvas->set_show_boxes(true);
    m_filmstrip->set_expanded(true, false);
    m_canvas->hud()->set_filmstrip_open(true);
    m_canvas->set_filmstrip_pinned(true);
    snap(this, "04_typeset_effects_filmstrip.png");
    m_filmstrip->set_expanded(false, false);
    m_canvas->hud()->set_filmstrip_open(false);
    m_canvas->set_filmstrip_pinned(false);

    // 5-7. Other 3 Human Themes (Slate, Graphite, Paper)
    theme_manager::instance().set_theme("slate");
    set_phase(StudioPhase::Typeset, false);
    m_canvas->set_show_text(true);
    snap(this, "05_theme_slate.png");

    theme_manager::instance().set_theme("graphite");
    set_phase(StudioPhase::Redraw, false);
    m_canvas->set_show_text(false);
    m_canvas->set_wipe_curtain(true);
    snap(this, "06_theme_graphite.png");
    m_canvas->set_wipe_curtain(false);
    m_canvas->set_show_text(true);

    theme_manager::instance().set_theme("paper");
    set_phase(StudioPhase::Translate, false);
    snap(this, "07_theme_paper_light.png");

    // Restore Carbon for modals
    theme_manager::instance().set_theme("carbon");

    // 8. Multi-language Font Vault (Real scanlation fonts)
    {
        font_vault_dialog vault(this);
        vault.show();
        snap(&vault, "08_font_vault_multilang.png");
    }

    // 9. Settings — Models (Active backend + OpenVINO live preview)
    {
        settings_dialog sd(this, m_pipeline->backend(), 1);
        sd.show();
        snap(&sd, "09_settings_models.png");
    }
    if (m_pipeline && m_pipeline->backend()) {
        ai_backend* be = m_pipeline->backend();
        be->set_runtime_override(2, 1); // OpenVINO Intel iGPU
        settings_dialog sd_ov(this, be, 1);
        sd_ov.show();
        snap(&sd_ov, "09b_settings_models_openvino.png");
        be->clear_runtime_override();
    }

    // 10. Settings — Redraw (Clean SFX + Remove Watermarks)
    {
        settings_dialog sd(this, m_pipeline->backend(), 2);
        sd.show();
        snap(&sd, "10_settings_redraw.png");
    }

    // 10b. Settings — Translation (Clean provider dropdown, zero Cloud API key / chatter)
    {
        settings_dialog sd(this, m_pipeline->backend(), 3);
        sd.show();
        snap(&sd, "10b_settings_translation.png");
    }

    // 11. Settings — Export
    {
        settings_dialog sd(this, m_pipeline->backend(), 4);
        sd.show();
        snap(&sd, "11_settings_export.png");
    }

    // 12. Settings — Hidden 3-click Advanced Options unlocked (3-tier tuning)
    {
        settings_dialog sd(this, m_pipeline->backend(), 0);
        sd.show();
        sd.unlock_advanced_and_show();
        snap(&sd, "12_settings_advanced.png");
    }

    // 13. Settings — Editable Shortcuts + Snowfall Mini-Game
    {
        settings_dialog sd(this, m_pipeline->backend(), 5);
        sd.show();
        sd.select_mini_game(0);
        snap(&sd, "13_settings_shortcuts_snowfall.png");

        // 14. Ramadan Mini-Game
        sd.select_mini_game(1);
        snap(&sd, "14_settings_ramadan_game.png");
    }

    // 15. Export Dialog
    {
        export_dialog ed(3, true, this);
        ed.show();
        snap(&ed, "15_export_dialog.png");
    }

    // 16. About Dialog + 16b Hidden Mangaka's Ink Atelier Easter Egg
    {
        about_dialog ad(this);
        ad.show();
        snap(&ad, "16_about_dialog.png");
        ad.open_atelier_for_preview();
        wait_pump(80);
        snap(&ad, "16b_about_ink_atelier.png");
    }

    // 17. First-Run SM Detection & Model Pack Setup Wizard + Missing Models Page
    {
        model_setup_dialog wiz(model_setup_dialog::Mode::FirstRunSetup, m_pipeline->backend(), this);
        wiz.show();
        snap(&wiz, "17_model_setup_wizard.png");
    }
    {
        model_setup_dialog wiz_missing(model_setup_dialog::Mode::MissingModelsAlert, m_pipeline->backend(), this);
        wiz_missing.show();
        snap(&wiz_missing, "17b_model_setup_missing.png");
    }

    if (!prev_lang.isEmpty()) {
        font_vault::instance().set_active_language(prev_lang);
    }

    // Clean up temporary fixture folder
    if (!using_external_showcase) {
        QDir(tmp_dir).removeRecursively();
    }
    return 0;
}

// === LIVE HUGGING FACE DOWNLOADER VERIFICATION (--test-hf-download <sm_folder> <dest_dir>) ===
int axis_cleaner::run_hf_download_test(const QString& sm_folder, const QString& dest_dir) {
    m_headless_cli = true;
    QDir().mkpath(dest_dir);

    ModelDownloader dl(this);
    QEventLoop loop;
    bool finished_ok = false;
    bool finished_cancelled = false;
    QString finished_msg;
    int progress_events = 0;

    QFile log_f(QDir(dest_dir).filePath("hf_download_test.log"));
    if (!log_f.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate)) {
        return 1;
    }
    QTextStream log(&log_f);

    connect(&dl, &ModelDownloader::download_started, this,
            [&](const QString& sm, const QString& arch, int pack, int total) {
                log << QString("STARTED sm=%1 arch=%2 pack=%3 total=%4\n").arg(sm, arch).arg(pack).arg(total);
            });
    connect(&dl, &ModelDownloader::progress_changed, this,
            [&](const DownloadProgress& p) {
                ++progress_events;
                log << QString("PROGRESS file=%1/%2 %3 (%4/%5 B) overall=%6/%7 B speed=%8 KB/s eta=%9s\n")
                           .arg(p.file_index).arg(p.total_files).arg(p.current_filename)
                           .arg(p.file_bytes).arg(p.file_total)
                           .arg(p.overall_bytes).arg(p.overall_total)
                           .arg(p.speed_bps / 1024.0, 0, 'f', 1).arg(p.eta_seconds);
            });
    connect(&dl, &ModelDownloader::file_completed, this,
            [&](const QString& fn, int done, int total) {
                log << QString("FILE_OK %1 (%2/%3)\n").arg(fn).arg(done).arg(total);
            });
    connect(&dl, &ModelDownloader::download_finished, this,
            [&](bool ok, bool cancelled, const QString& msg) {
                finished_ok = ok;
                finished_cancelled = cancelled;
                finished_msg = msg;
                log << QString("FINISHED ok=%1 cancelled=%2 progress_events=%3 msg=%4\n")
                           .arg(ok ? "true" : "false")
                           .arg(cancelled ? "true" : "false")
                           .arg(progress_events)
                           .arg(msg);
                loop.quit();
            });

    const QStringList test_files = { QStringLiteral("manifest.json"), QStringLiteral("ocr_vocab_16384.json") };
    if (!dl.start_specific_files_download(sm_folder, sm_folder, dest_dir, test_files)) {
        log << "ERROR: start_specific_files_download returned false\n";
        return 1;
    }

    QTimer::singleShot(45000, &loop, [&]() {
        log << "TIMEOUT after 45s\n";
        dl.cancel();
        loop.quit();
    });
    loop.exec();

    log.flush();
    return (finished_ok && !finished_cancelled) ? 0 : 2;
}

void axis_cleaner::apply_cli_backend_override(const QString& backend_name, const QString& ov_device_name) {
    if (!m_pipeline || !m_pipeline->backend()) return;

    int vendor = 0;
    if (backend_name == QLatin1String("openvino") || backend_name == QLatin1String("ov")
        || backend_name == QLatin1String("intel") || backend_name == QLatin1String("cpu")
        || (!ov_device_name.isEmpty() && backend_name.isEmpty())) {
        vendor = 2;
    }
    else if (backend_name == QLatin1String("amd")) {
        vendor = 1;
    }

    int intel_dev = 0; // Auto GPU (Arc -> iGPU -> CPU)
    if (ov_device_name == QLatin1String("igpu") || ov_device_name == QLatin1String("integrated")) {
        intel_dev = 1;
    }
    else if (ov_device_name == QLatin1String("cpu") || backend_name == QLatin1String("cpu")) {
        intel_dev = 2;
    }

    m_pipeline->backend()->set_runtime_override(vendor, intel_dev);
    if (m_inspector) {
        m_inspector->set_engine_status(
            m_pipeline->get_loaded_models_status(), false, m_pipeline->is_backend_connected());
    }
}

// === LIVE END-TO-END PIPELINE VERIFICATION (--e2e-test <img_path> <out_dir>) ===
int axis_cleaner::run_e2e_verification(
    const QString& input_image,
    const QString& output_dir,
    InpaintEngine mode)
{
    m_headless_cli = true;
    QDir().mkpath(output_dir);
    QFile report(QDir(output_dir).filePath("e2e_report.txt"));
    if (!report.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate)) return 10;
    QTextStream log(&report);

    ai_backend* be = m_pipeline ? m_pipeline->backend() : nullptr;
    if (!be) {
        log << "ERROR: No backend installed.\n";
        return 11;
    }

    const BackendStatus st = be->status();
    size_t peak_dxgi_bytes = 0;
    size_t peak_ram_bytes = 0;
    auto log_vram = [&](const QString& stage_tag) {
        size_t ram_b = 0;
#ifdef _WIN32
        PROCESS_MEMORY_COUNTERS pmc{};
        if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
            ram_b = static_cast<size_t>(pmc.WorkingSetSize);
            if (ram_b > peak_ram_bytes) peak_ram_bytes = ram_b;
        }
#endif
        if (st.is_openvino) {
            log << QString("  [MEM %1] Process_RAM=%2 MiB (peak=%3 MiB) | Resident=%4\n")
                       .arg(stage_tag)
                       .arg(ram_b / (1024.0 * 1024.0), 0, 'f', 1)
                       .arg(peak_ram_bytes / (1024.0 * 1024.0), 0, 'f', 1)
                       .arg(be->status_bar_text());
            return;
        }
        size_t proc_b = 0;
        const bool dxgi_ok = axis_engine::TrtRtxRuntime::query_process_vram_bytes(proc_b);
        if (dxgi_ok && proc_b > peak_dxgi_bytes) peak_dxgi_bytes = proc_b;
        size_t free_b = 0, total_b = 0;
        const bool cuda_ok = axis_engine::TrtRtxRuntime::query_vram(free_b, total_b);
        log << QString("  [VRAM %1] DXGI_Process=%2 MiB (peak=%3 MiB) | CUDA_Free=%4/%5 MiB | Resident=%6\n")
                   .arg(stage_tag)
                   .arg(dxgi_ok ? QString::number(proc_b / (1024.0 * 1024.0), 'f', 1) : QString("n/a"))
                   .arg(QString::number(peak_dxgi_bytes / (1024.0 * 1024.0), 'f', 1))
                   .arg(cuda_ok ? QString::number(free_b / (1024.0 * 1024.0), 'f', 1) : QString("n/a"))
                   .arg(cuda_ok ? QString::number(total_b / (1024.0 * 1024.0), 'f', 1) : QString("n/a"))
                   .arg(be->status_bar_text());
    };

    log << "Runtime: " << st.runtime_name
        << " | is_openvino=" << (st.is_openvino ? "true" : "false")
        << " | device=" << st.active_device_name
        << " | folder=" << st.active_model_folder
        << " | connected=" << (st.connected ? "true" : "false") << "\n";
    log << "Summary: " << st.summary << "\n";
    for (const auto& m : st.models) {
        log << "  Slot [" << m.id << "] (pack=" << m.min_pack_tier << ") " << m.role
            << ": " << (m.available ? "FOUND" : "MISSING") << "\n";
    }
    log_vram("BASELINE");
    if (!st.connected) return 12;

    if (!m_session->load_image(input_image)) {
        log << "ERROR: Could not load input image: " << input_image << "\n";
        return 13;
    }
    m_doc->set_active_page(input_image);

    cv::Mat orig = m_session->get_original_image();
    cv::Mat orig_rgb;
    if (orig.channels() == 4) cv::cvtColor(orig, orig_rgb, cv::COLOR_RGBA2RGB);
    else if (orig.channels() == 1) cv::cvtColor(orig, orig_rgb, cv::COLOR_GRAY2RGB);
    else orig_rgb = orig.clone();

    log << "Image: " << input_image << " (" << orig_rgb.cols << "x" << orig_rgb.rows << ")\n";

    auto save_rgb_png = [&](const cv::Mat& rgb, const QString& name) {
        cv::Mat bgr;
        cv::cvtColor(rgb, bgr, cv::COLOR_RGB2BGR);
        cv::imwrite(QDir(output_dir).filePath(name).toStdString(), bgr);
    };

    // 1. Decoupled Detect Masks ONLY (RF-DETR + Hi-SAM + Universal FP prune & merge, NO OCR)
    QElapsedTimer t_det;
    t_det.start();
    PageAnalysisResult analysis;
    const BackendCallResult det_res = be->detect_masks_only(orig_rgb, input_image, analysis, nullptr);
    const qint64 det_ms = t_det.elapsed();
    log << "\n[STAGE 1: DECOUPLED DETECT MASKS (RF-DETR + Hi-SAM, NO OCR)] ok=" << det_res.ok
        << " time=" << det_ms << " ms | bubbles=" << analysis.bubbles.size()
        << " watermarks=" << analysis.watermarks_detected << " | msg=" << det_res.message << "\n";
    log_vram("AFTER_DETECT");
    if (!det_res.ok) return 14;

    if (!analysis.dilated_mask.empty()) {
        cv::imwrite(QDir(output_dir).filePath("01_mask.png").toStdString(), analysis.dilated_mask);
    }

    // 2. Decoupled Clean Page ONLY (PatchWiper + 3-tier Solid || LaMa -> Staged Moebius, keeps LaMa resident!)
    QElapsedTimer t_cln;
    t_cln.start();
    cv::Mat cleaned_rgb = orig_rgb.clone();
    cv::Mat applied_mask;
    std::vector<DetectedBubbleMeta> bubbles = analysis.bubbles;
    const BackendCallResult cln_res = be->clean_page_full(
        cleaned_rgb, analysis.dilated_mask, input_image, mode, bubbles, nullptr, &applied_mask);
    const qint64 cln_ms = t_cln.elapsed();
    log << "\n[STAGE 2: DECOUPLED CLEAN PAGE (PatchWiper + 3-Tier Solid||LaMa->Moebius)] ok=" << cln_res.ok
        << " time=" << cln_ms << " ms | applied_mask_px=" << (applied_mask.empty() ? 0 : cv::countNonZero(applied_mask))
        << " | msg=" << cln_res.message << "\n";
    log_vram("AFTER_CLEAN_IDLE_LAMA");
    if (!cln_res.ok) return 15;

    save_rgb_png(cleaned_rgb, "02_cleaned.png");
    if (!applied_mask.empty()) {
        cv::imwrite(QDir(output_dir).filePath("02_applied_mask.png").toStdString(), applied_mask);
    }

    // 3. Decoupled Auto-Typeset (Unified OCR + Merged-Bubble-Proof Geometry on cleaned_rgb)
    QElapsedTimer t_ocr;
    t_ocr.start();
    std::vector<DetectedBubbleMeta> ocr_bubbles;
    const BackendCallResult ocr_res = be->run_ocr_and_geometry(
        orig_rgb, cleaned_rgb, input_image, ocr_bubbles, nullptr);
    const qint64 ocr_ms = t_ocr.elapsed();
    log << "\n[STAGE 3: DECOUPLED AUTO-TYPESET (Unified OCR + Inscribed Bubble Geometry)] ok=" << ocr_res.ok
        << " time=" << ocr_ms << " ms | bubbles=" << ocr_bubbles.size()
        << " | msg=" << ocr_res.message << "\n";
    log_vram("AFTER_OCR_GEOMETRY");
    if (!ocr_res.ok) return 16;

    // Carry forward clean_tier / variance_score from Stage 2 into ocr_bubbles for logging
    for (size_t i = 0; i < ocr_bubbles.size() && i < bubbles.size(); ++i) {
        ocr_bubbles[i].clean_tier = bubbles[i].clean_tier;
        ocr_bubbles[i].variance_score = bubbles[i].variance_score;
    }

    // Visual geometry overlay: RF-DETR tight (red) vs inscribed bubble interior (green)
    {
        cv::Mat geo_vis = cleaned_rgb.clone();
        for (const auto& b : ocr_bubbles) {
            const cv::Rect tr(int(b.tight_rect.x()), int(b.tight_rect.y()), int(b.tight_rect.width()), int(b.tight_rect.height()));
            const cv::Rect pr(int(b.placement_rect.x()), int(b.placement_rect.y()), int(b.placement_rect.width()), int(b.placement_rect.height()));
            cv::rectangle(geo_vis, tr, cv::Scalar(220, 60, 60), 2);
            cv::rectangle(geo_vis, pr, cv::Scalar(40, 210, 90), 2);
        }
        save_rgb_png(geo_vis, "03_geometry_overlay.png");
    }

    // 4. Live Google Translate (EN + AR Kashida + Placeholder) + Native Editable PSD Export!
    QStringList src_lines;
    for (const auto& b : ocr_bubbles) src_lines << b.ocr_text;

    auto run_tr_render = [&](const QString& target_lang, int provider_mode, const QString& tag) {
        AppSettings s = config_mgr::instance().get_settings();
        const QString saved_tl = s.trans_target_lang;
        const int saved_prov = s.trans_provider;
        s.trans_source_lang = "auto";
        s.trans_target_lang = target_lang;
        s.trans_provider = provider_mode;
        config_mgr::instance().update_settings(s);

        QStringList existing;
        QElapsedTimer t_tr;
        t_tr.start();
        QStringList tr_out;
        const BackendCallResult tr_res = be->translate_lines(src_lines, existing, tr_out, nullptr);
        const qint64 tr_ms = t_tr.elapsed();
        log << "\n[STAGE 4 TRANSLATE " << tag << " (mode=" << provider_mode << ")] ok=" << tr_res.ok
            << " time=" << tr_ms << " ms | " << tr_res.message << "\n";

        if (target_lang == "ar") font_vault::instance().set_active_language("ar");
        else font_vault::instance().set_active_language("en");

        QVector<DetectedBubbleMeta> qbubbles;
        for (const auto& b : ocr_bubbles) qbubbles.push_back(b);
        apply_detected_bubbles_to_doc(input_image, qbubbles, tr_res.ok ? &tr_out : nullptr, true);

        const QVector<BubbleItem> items = m_doc->items_for_page(input_image);
        for (const BubbleItem& bi : items) {
            const text_shaper::ShapedLayout sl = text_shaper::layout_item(bi);
            log << QString("  #%1 [%2 | font=%3 | tier=%4 | var=%5 | rect=%6x%7 | lines=%8] OCR=\"%9\" -> TR=\"%10\"\n")
                       .arg(bi.order_index)
                       .arg(bi.bubble_type_id)
                       .arg(sl.resolved_font_family)
                       .arg(clean_tier_label(bi.clean_tier))
                       .arg(bi.variance_score, 0, 'f', 2)
                       .arg(int(bi.rect.width()))
                       .arg(int(bi.rect.height()))
                       .arg(sl.lines.join(" / "))
                       .arg(bi.ocr_text)
                       .arg(bi.translated_text);
        }

        // Render text layer + composite preview + Native Editable PSD (5-arg overload!)
        const cv::Mat layer3 = text_shaper::render_page_text_layer_rgba(cleaned_rgb.size(), items);
        if (!layer3.empty()) {
            cv::Mat comp = cleaned_rgb.clone();
            for (int y = 0; y < comp.rows; ++y) {
                cv::Vec3b* dst = comp.ptr<cv::Vec3b>(y);
                const cv::Vec4b* src = layer3.ptr<cv::Vec4b>(y);
                for (int x = 0; x < comp.cols; ++x) {
                    const float a = src[x][3] / 255.0f;
                    if (a <= 0.001f) continue;
                    const float inv = 1.0f - a;
                    dst[x][0] = static_cast<uchar>(src[x][0] * a + dst[x][0] * inv);
                    dst[x][1] = static_cast<uchar>(src[x][1] * a + dst[x][1] * inv);
                    dst[x][2] = static_cast<uchar>(src[x][2] * a + dst[x][2] * inv);
                }
            }
            save_rgb_png(comp, QString("04_typeset_%1.png").arg(tag));
        }

        if (tag == "en" || tag == "ar") {
            const QString psd_name = (tag == "en") ? QString("05_output_editable.psd") : QString("05_output_editable_ar.psd");
            const bool psd_ok = psd_exporter::save_layered_psd(
                QDir(output_dir).filePath(psd_name), orig_rgb, cleaned_rgb, applied_mask, items);
            log << "[NATIVE EDITABLE PSD EXPORT (" << tag << ")] ok=" << psd_ok << "\n";
        }

        // Restore user settings
        s.trans_target_lang = saved_tl;
        s.trans_provider = saved_prov;
        config_mgr::instance().update_settings(s);
        font_vault::instance().set_active_language("en");
    };

    run_tr_render("en", 0, "en");
    run_tr_render("ar", 0, "ar");
    run_tr_render("en", 1, "placeholder");

    const BackendCallResult fv = be->free_vram();
    log << "\n[STAGE 5: FREE VRAM] " << fv.message << "\n";
    log_vram("AFTER_FREE_VRAM");
    log << QString("PEAK_DXGI_VRAM_MIB=%1\n").arg(peak_dxgi_bytes / (1024.0 * 1024.0), 0, 'f', 1);
    log << QString("PEAK_PROCESS_RAM_MIB=%1\n").arg(peak_ram_bytes / (1024.0 * 1024.0), 0, 'f', 1);
    report.close();
    return 0;
}

// === FULL-CHAPTER STAGED BENCHMARK & VERIFICATION (--chapter-test <dir> <out_dir>) ===
int axis_cleaner::run_chapter_verification(
    const QString& chapter_dir,
    const QString& output_dir,
    bool include_sfx,
    const QString& lang,
    bool use_translate,
    InpaintEngine mode)
{
    m_headless_cli = true;
    QDir().mkpath(output_dir);

    ai_backend* be = m_pipeline ? m_pipeline->backend() : nullptr;
    if (!be || !be->is_connected()) {
        std::fprintf(stderr, "[CHAPTER-TEST] ERROR: AI backend not connected.\n");
        return 20;
    }
    const BackendStatus be_status = be->status();

    QDir src_dir(chapter_dir);
    if (!src_dir.exists()) {
        std::fprintf(stderr, "[CHAPTER-TEST] ERROR: Chapter dir not found: %s\n",
                     chapter_dir.toUtf8().constData());
        return 21;
    }

    const QStringList names = src_dir.entryList(
        { "*.webp", "*.png", "*.jpg", "*.jpeg" },
        QDir::Files | QDir::NoSymLinks);
    QStringList files;
    files.reserve(names.size());
    for (const QString& fn : names) {
        files << src_dir.absoluteFilePath(fn);
    }
    sort_paths_naturally(files);
    if (files.isEmpty()) {
        std::fprintf(stderr, "[CHAPTER-TEST] ERROR: No supported images found in %s\n",
                     chapter_dir.toUtf8().constData());
        return 22;
    }

    // Preserve user settings & active language so benchmark never mutates persistent state
    const AppSettings saved_settings = config_mgr::instance().get_settings();
    const QString saved_lang = font_vault::instance().active_language_code();
    const QString norm_lang = lang.trimmed().isEmpty() ? QStringLiteral("en") : lang.trimmed().toLower();

    struct SettingsGuard {
        AppSettings prev_settings;
        QString prev_lang;
        ~SettingsGuard() {
            config_mgr::instance().update_settings(prev_settings);
            font_vault::instance().set_active_language(prev_lang);
        }
    } settings_guard{ saved_settings, saved_lang };

    AppSettings bench_cfg = saved_settings;
    bench_cfg.clean_sfx = include_sfx;
    bench_cfg.sfx_mode = include_sfx ? 2 : 0;
    bench_cfg.typeset_sfx = include_sfx;
    bench_cfg.remove_watermarks = true;
    bench_cfg.inpaint_engine = 0; // Auto
    bench_cfg.trans_source_lang = QStringLiteral("auto");
    bench_cfg.trans_target_lang = norm_lang;
    bench_cfg.trans_provider = use_translate ? 0 : 1; // 0=Google Translate, 1=Placeholder
    config_mgr::instance().update_settings(bench_cfg);
    font_vault::instance().set_active_language(norm_lang);

    // Lightweight 100ms DXGI dedicated process VRAM peak sampler
    std::atomic<uint64_t> peak_dxgi_bytes{ 0 };
    std::atomic<bool> stop_sampler{ false };
    auto sample_vram_once = [&]() -> uint64_t {
        size_t proc_b = 0;
        if (axis_engine::TrtRtxRuntime::query_process_vram_bytes(proc_b)) {
            const uint64_t cur = static_cast<uint64_t>(proc_b);
            uint64_t prev = peak_dxgi_bytes.load(std::memory_order_relaxed);
            while (cur > prev && !peak_dxgi_bytes.compare_exchange_weak(prev, cur, std::memory_order_relaxed)) {}
            return cur;
        }
        return 0;
    };

    const uint64_t baseline_vram_bytes = sample_vram_once();
    std::thread vram_sampler([&]() {
        while (!stop_sampler.load(std::memory_order_relaxed)) {
            sample_vram_once();
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        sample_vram_once();
    });
    struct SamplerGuard {
        std::atomic<bool>& stop_flag;
        std::thread& th;
        ~SamplerGuard() {
            stop_flag.store(true, std::memory_order_relaxed);
            if (th.joinable()) th.join();
        }
    } sampler_guard{ stop_sampler, vram_sampler };

    // Per-stage transition telemetry
    struct StageTiming {
        QString label;
        qint64 start_ms = 0;
        qint64 end_ms = 0;
        double vram_mb = 0.0;
    };
    QVector<StageTiming> stage_timings;
    std::mutex stage_mtx;

    QElapsedTimer wall_timer;
    wall_timer.start();

    LOG_INFO(QString("[CHAPTER-TEST] Starting staged chapter benchmark: %1 pages | sfx=%2 | lang=%3 | translate=%4")
                 .arg(files.size())
                 .arg(include_sfx ? "ON" : "OFF")
                 .arg(norm_lang)
                 .arg(use_translate ? "Google" : "Placeholder"));

    auto stage_bucket_for = [](const QString& status) -> QString {
        const QString s = status.trimmed();
        if (s.contains("RF-DETR", Qt::CaseInsensitive) || s.contains("Detect", Qt::CaseInsensitive)) return QStringLiteral("Detect (RF-DETR)");
        if (s.contains("Hi-SAM", Qt::CaseInsensitive) || s.contains("Mask", Qt::CaseInsensitive)) return QStringLiteral("Segment (Hi-SAM)");
        if (s.contains("PatchWiper", Qt::CaseInsensitive) || s.contains("Watermark", Qt::CaseInsensitive)) return QStringLiteral("Watermark (PatchWiper)");
        if (s.contains("LaMa", Qt::CaseInsensitive)) return QStringLiteral("Clean (CPU Solid || LaMa)");
        if (s.contains("Moebius", Qt::CaseInsensitive)) return QStringLiteral("Clean (Moebius Diffusion)");
        if (s.contains("OCR", Qt::CaseInsensitive) || s.contains("Read", Qt::CaseInsensitive)) return QStringLiteral("OCR & Geometry");
        if (s.contains("Translat", Qt::CaseInsensitive)) return QStringLiteral("Translate");
        if (s.contains("Typeset", Qt::CaseInsensitive)) return QStringLiteral("Typeset");
        return s.isEmpty() ? QStringLiteral("Processing") : s.left(40);
    };

    std::vector<ChapterPageOutput> pages;
    const BackendCallResult res = be->process_chapter_staged(
        files,
        {},
        /*run_clean=*/true,
        /*run_translate=*/true,
        /*run_typeset=*/true,
        mode,
        pages,
        [&](int pct, const QString& status) {
            const qint64 now_ms = wall_timer.elapsed();
            const uint64_t cur_v = sample_vram_once();
            const QString bucket = stage_bucket_for(status);
            std::lock_guard<std::mutex> lk(stage_mtx);
            if (stage_timings.isEmpty() || stage_timings.back().label != bucket) {
                if (!stage_timings.isEmpty()) {
                    stage_timings.back().end_ms = now_ms;
                    LOG_INFO(QString("[CHAPTER-TEST] Stage finished: %1 (%2s)")
                                 .arg(stage_timings.back().label)
                                 .arg((stage_timings.back().end_ms - stage_timings.back().start_ms) / 1000.0, 0, 'f', 2));
                }
                stage_timings.push_back({ bucket, now_ms, now_ms, cur_v / (1024.0 * 1024.0) });
                LOG_INFO(QString("[CHAPTER-TEST] Stage started [%1%]: %2 (DXGI VRAM=%3 MiB)")
                             .arg(pct)
                             .arg(bucket)
                             .arg(cur_v / (1024.0 * 1024.0), 0, 'f', 1));
            }
            else {
                stage_timings.back().end_ms = now_ms;
                stage_timings.back().vram_mb = std::max(stage_timings.back().vram_mb, cur_v / (1024.0 * 1024.0));
            }
        });

    const qint64 total_ms = wall_timer.elapsed();
    {
        std::lock_guard<std::mutex> lk(stage_mtx);
        if (!stage_timings.isEmpty()) {
            stage_timings.back().end_ms = total_ms;
        }
    }

    stop_sampler.store(true, std::memory_order_relaxed);
    if (vram_sampler.joinable()) vram_sampler.join();

    const double total_sec = total_ms / 1000.0;
    const double peak_vram_mb = static_cast<double>(peak_dxgi_bytes.load(std::memory_order_relaxed)) / (1024.0 * 1024.0);
    const double idle_post_run_vram_mb = static_cast<double>(sample_vram_once()) / (1024.0 * 1024.0);

    // Aggregate per-page and per-tier metrics
    int ok_pages = 0;
    int failed_pages = 0;
    int total_bubbles = 0;
    int sfx_bubbles = 0;
    int borderless_bubbles = 0;
    int watermarks_count = 0;
    int tier_cpu_solid = 0;
    int tier_cpu_gradient = 0;
    int tier_lama = 0;
    int tier_moebius = 0;
    int tier_patchwiper = 0;
    int tier_other = 0;
    QHash<QString, int> resolved_font_counts;

    for (const ChapterPageOutput& p : pages) {
        if (!p.ok) {
            ++failed_pages;
            continue;
        }
        ++ok_pages;
        total_bubbles += static_cast<int>(p.bubbles.size());
        for (const DetectedBubbleMeta& b : p.bubbles) {
            if (b.is_sfx) ++sfx_bubbles;
            if (b.is_borderless) ++borderless_bubbles;
            if (b.is_watermark) ++watermarks_count;
            switch (static_cast<CleanTier>(std::clamp(b.clean_tier, 0, 5))) {
            case CleanTier::CpuSolid:    ++tier_cpu_solid; break;
            case CleanTier::CpuGradient: ++tier_cpu_gradient; break;
            case CleanTier::Lama:        ++tier_lama; break;
            case CleanTier::Moebius:     ++tier_moebius; break;
            case CleanTier::PatchWiper:  ++tier_patchwiper; break;
            default:                     ++tier_other; break;
            }
        }
    }

    auto decode_rgb_from_disk = [](const QString& filepath) -> cv::Mat {
        QFile f(filepath);
        if (!f.open(QIODevice::ReadOnly)) return cv::Mat();
        const QByteArray raw = f.readAll();
        f.close();
        if (raw.isEmpty()) return cv::Mat();
        const std::vector<uchar> buf(raw.cbegin(), raw.cend());
        cv::Mat dec = cv::imdecode(buf, cv::IMREAD_UNCHANGED);
        if (dec.empty()) return cv::Mat();
        cv::Mat rgb;
        if (dec.channels() == 4) cv::cvtColor(dec, rgb, cv::COLOR_BGRA2RGB);
        else if (dec.channels() == 3) cv::cvtColor(dec, rgb, cv::COLOR_BGR2RGB);
        else cv::cvtColor(dec, rgb, cv::COLOR_GRAY2RGB);
        return rgb;
    };

    auto save_rgb_png = [&](const cv::Mat& rgb, const QString& filename) -> bool {
        if (rgb.empty()) return false;
        cv::Mat bgr;
        cv::cvtColor(rgb, bgr, cv::COLOR_RGB2BGR);
        return cv::imwrite(QDir(output_dir).filePath(filename).toStdString(), bgr);
    };

    auto save_comparison_strip = [&](const cv::Mat& orig, const cv::Mat& clean, const cv::Mat& typeset,
                                     int y0, int slice_h, const QString& filename) -> bool {
        if (orig.empty() || clean.empty() || typeset.empty()) return false;
        const int h = std::min({ orig.rows, clean.rows, typeset.rows });
        const int w = std::min({ orig.cols, clean.cols, typeset.cols });
        if (h <= 0 || w <= 0) return false;
        const int safe_h = std::clamp(slice_h, 1, h);
        const int safe_y = std::clamp(y0, 0, h - safe_h);
        const cv::Rect roi(0, safe_y, w, safe_h);
        constexpr int kGap = 4;
        cv::Mat strip(safe_h, w * 3 + kGap * 2, CV_8UC3, cv::Scalar(24, 24, 30));
        orig(roi).copyTo(strip(cv::Rect(0, 0, w, safe_h)));
        clean(roi).copyTo(strip(cv::Rect(w + kGap, 0, w, safe_h)));
        typeset(roi).copyTo(strip(cv::Rect(w * 2 + kGap * 2, 0, w, safe_h)));
        return save_rgb_png(strip, filename);
    };

    // Select representative sample pages: first, middle, last (deduplicated)
    QVector<int> sample_indices;
    if (!pages.empty()) {
        const int last = static_cast<int>(pages.size()) - 1;
        const int mid = last / 2;
        for (int idx : { 0, mid, last }) {
            if (idx >= 0 && idx <= last && !sample_indices.contains(idx)) {
                sample_indices.push_back(idx);
            }
        }
    }

    QJsonArray samples_json;
    int exported_psd_count = 0;

    for (int p_idx : sample_indices) {
        const ChapterPageOutput& p = pages[static_cast<size_t>(p_idx)];
        if (!p.ok) continue;

        const cv::Mat orig_rgb = decode_rgb_from_disk(p.filepath);
        const cv::Mat cleaned_rgb = p.cleaned_rgb.empty() ? orig_rgb.clone() : p.cleaned_rgb;
        if (orig_rgb.empty() || cleaned_rgb.empty()) continue;

        QVector<DetectedBubbleMeta> qbubbles;
        qbubbles.reserve(static_cast<int>(p.bubbles.size()));
        for (const auto& b : p.bubbles) qbubbles.push_back(b);
        const QStringList* tr_ptr = p.translated_lines.isEmpty() ? nullptr : &p.translated_lines;
        apply_detected_bubbles_to_doc(p.filepath, qbubbles, tr_ptr, true);
        const QVector<BubbleItem> items = m_doc->items_for_page(p.filepath);

        for (const BubbleItem& bi : items) {
            const text_shaper::ShapedLayout sl = text_shaper::layout_item(bi);
            if (!sl.resolved_font_family.isEmpty()) {
                resolved_font_counts[sl.resolved_font_family] += 1;
            }
        }

        // Composite Layer 3 typeset overlay onto cleaned_rgb
        cv::Mat typeset_rgb = cleaned_rgb.clone();
        const cv::Mat layer3 = text_shaper::render_page_text_layer_rgba(cleaned_rgb.size(), items);
        if (!layer3.empty() && layer3.size() == typeset_rgb.size()) {
            for (int y = 0; y < typeset_rgb.rows; ++y) {
                cv::Vec3b* dst = typeset_rgb.ptr<cv::Vec3b>(y);
                const cv::Vec4b* src = layer3.ptr<cv::Vec4b>(y);
                for (int x = 0; x < typeset_rgb.cols; ++x) {
                    const float a = src[x][3] / 255.0f;
                    if (a <= 0.001f) continue;
                    const float inv = 1.0f - a;
                    dst[x][0] = static_cast<uchar>(src[x][0] * a + dst[x][0] * inv);
                    dst[x][1] = static_cast<uchar>(src[x][1] * a + dst[x][1] * inv);
                    dst[x][2] = static_cast<uchar>(src[x][2] * a + dst[x][2] * inv);
                }
            }
        }

        const QString tag = QString("sample_p%1").arg(p_idx + 1, 2, 10, QLatin1Char('0'));
        const QString fn_clean = tag + "_cleaned.png";
        const QString fn_type  = tag + "_typeset.png";
        save_rgb_png(cleaned_rgb, fn_clean);
        save_rgb_png(typeset_rgb, fn_type);

        // Top, middle, and bottom side-by-side comparison strips (orig | cleaned | typeset)
        const int h = cleaned_rgb.rows;
        const int slice_h = std::min(h, (h > 2400) ? 1400 : std::max(600, h / 2));
        const int y_top = 0;
        const int y_mid = std::max(0, (h - slice_h) / 2);
        const int y_bot = std::max(0, h - slice_h);
        const QString fn_top = tag + "_cmp_top.png";
        const QString fn_mid = tag + "_cmp_mid.png";
        const QString fn_bot = tag + "_cmp_bot.png";
        save_comparison_strip(orig_rgb, cleaned_rgb, typeset_rgb, y_top, slice_h, fn_top);
        save_comparison_strip(orig_rgb, cleaned_rgb, typeset_rgb, y_mid, slice_h, fn_mid);
        save_comparison_strip(orig_rgb, cleaned_rgb, typeset_rgb, y_bot, slice_h, fn_bot);

        QJsonObject so;
        so["page_index"] = p_idx + 1;
        so["source_file"] = QFileInfo(p.filepath).fileName();
        so["width"] = cleaned_rgb.cols;
        so["height"] = cleaned_rgb.rows;
        so["bubbles"] = static_cast<int>(items.size());
        so["cleaned_png"] = fn_clean;
        so["typeset_png"] = fn_type;
        so["cmp_top_png"] = fn_top;
        so["cmp_mid_png"] = fn_mid;
        so["cmp_bot_png"] = fn_bot;

        // Export editable layered PSD for first & middle sample pages
        if (exported_psd_count < 2) {
            const QString fn_psd = tag + "_editable.psd";
            const bool psd_ok = psd_exporter::save_layered_psd(
                QDir(output_dir).filePath(fn_psd), orig_rgb, cleaned_rgb, p.final_mask, items);
            so["psd_file"] = fn_psd;
            so["psd_ok"] = psd_ok;
            if (psd_ok) ++exported_psd_count;
        }
        samples_json.append(so);
    }

    // Free backend RAM cache + VRAM and record post-cleanup idle VRAM
    be->clear_page_cache();
    const BackendCallResult fv = be->free_vram();
    const double post_free_vram_mb = static_cast<double>(sample_vram_once()) / (1024.0 * 1024.0);

    const bool pass_time = (total_sec < 180.0);
    const bool pass_vram = (peak_vram_mb < 4096.0);

    // Build summary.json
    QJsonObject tiers_obj;
    tiers_obj["cpu_solid"] = tier_cpu_solid;
    tiers_obj["cpu_gradient"] = tier_cpu_gradient;
    tiers_obj["lama"] = tier_lama;
    tiers_obj["moebius"] = tier_moebius;
    tiers_obj["patchwiper"] = tier_patchwiper;
    tiers_obj["other"] = tier_other;

    QJsonArray stages_arr;
    for (const StageTiming& st : stage_timings) {
        QJsonObject o;
        o["stage"] = st.label;
        o["start_sec"] = st.start_ms / 1000.0;
        o["end_sec"] = st.end_ms / 1000.0;
        o["duration_sec"] = std::max<qint64>(0, st.end_ms - st.start_ms) / 1000.0;
        o["peak_vram_mb"] = st.vram_mb;
        stages_arr.append(o);
    }

    QJsonObject fonts_obj;
    for (auto it = resolved_font_counts.constBegin(); it != resolved_font_counts.constEnd(); ++it) {
        fonts_obj[it.key()] = it.value();
    }

    QJsonObject root;
    root["ok"] = res.ok;
    root["runtime"] = be_status.runtime_name;
    root["is_openvino"] = be_status.is_openvino;
    root["active_device"] = be_status.active_device_name;
    root["message"] = res.message;
    root["chapter_dir"] = chapter_dir;
    root["include_sfx"] = include_sfx;
    root["language"] = norm_lang;
    root["translate_provider"] = use_translate ? QStringLiteral("google") : QStringLiteral("placeholder");
    root["total_elapsed_sec"] = total_sec;
    root["pass_under_180s"] = pass_time;
    root["baseline_vram_mb"] = static_cast<double>(baseline_vram_bytes) / (1024.0 * 1024.0);
    root["peak_vram_mb"] = peak_vram_mb;
    root["pass_under_4096mb"] = pass_vram;
    root["idle_post_run_vram_mb"] = idle_post_run_vram_mb;
    root["post_free_vram_mb"] = post_free_vram_mb;
    root["free_vram_message"] = fv.message;
    root["total_pages"] = static_cast<int>(files.size());
    root["ok_pages"] = ok_pages;
    root["failed_pages"] = failed_pages;
    root["total_bubbles"] = total_bubbles;
    root["sfx_bubbles"] = sfx_bubbles;
    root["borderless_bubbles"] = borderless_bubbles;
    root["watermarks_count"] = watermarks_count;
    root["tier_breakdown"] = tiers_obj;
    root["stage_timings"] = stages_arr;
    root["resolved_fonts"] = fonts_obj;
    root["sample_outputs"] = samples_json;

    {
        QFile jf(QDir(output_dir).filePath("summary.json"));
        if (jf.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate)) {
            jf.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
            jf.close();
        }
    }

    // Build human-readable summary.txt
    {
        QFile tf(QDir(output_dir).filePath("summary.txt"));
        if (tf.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate)) {
            QTextStream out(&tf);
            out << "=== AXIS STUDIO CHAPTER BENCHMARK SUMMARY ===\n";
            out << "Chapter Dir:       " << chapter_dir << "\n";
            out << "Options:           SFX=" << (include_sfx ? "ON" : "OFF")
                << " | Lang=" << norm_lang
                << " | Translate=" << (use_translate ? "Google" : "Placeholder") << "\n";
            out << "Result:            " << (res.ok ? "OK" : "FAILED") << " (" << res.message << ")\n";
            out << QString("Total Wall Time:   %1 s  [< 180s: %2]\n")
                       .arg(total_sec, 0, 'f', 2)
                       .arg(pass_time ? "PASS" : "FAIL");
            out << QString("Peak DXGI VRAM:    %1 MiB  [< 4096 MiB: %2]\n")
                       .arg(peak_vram_mb, 0, 'f', 1)
                       .arg(pass_vram ? "PASS" : "FAIL");
            out << QString("Idle Post-Run VRAM:%1 MiB | Post-Free VRAM: %2 MiB\n")
                       .arg(idle_post_run_vram_mb, 0, 'f', 1)
                       .arg(post_free_vram_mb, 0, 'f', 1);
            out << QString("Pages:             %1 ok / %2 total (%3 failed)\n")
                       .arg(ok_pages).arg(files.size()).arg(failed_pages);
            out << QString("Bubbles:           %1 total (SFX=%2, OffBubble=%3, Watermarks=%4)\n")
                       .arg(total_bubbles).arg(sfx_bubbles).arg(borderless_bubbles).arg(watermarks_count);
            out << QString("Tier Breakdown:    CPU Solid=%1 | CPU Gradient=%2 | LaMa=%3 | Moebius=%4 | PatchWiper=%5 | Other=%6\n")
                       .arg(tier_cpu_solid).arg(tier_cpu_gradient).arg(tier_lama)
                       .arg(tier_moebius).arg(tier_patchwiper).arg(tier_other);
            out << "\n--- Stage Timings ---\n";
            for (const StageTiming& st : stage_timings) {
                out << QString("  %1: %2s (peak %3 MiB)\n")
                           .arg(st.label, -28)
                           .arg(std::max<qint64>(0, st.end_ms - st.start_ms) / 1000.0, 6, 'f', 2)
                           .arg(st.vram_mb, 0, 'f', 1);
            }
            out << "\n--- Resolved Sample Fonts ---\n";
            for (auto it = resolved_font_counts.constBegin(); it != resolved_font_counts.constEnd(); ++it) {
                out << QString("  %1: %2\n").arg(it.key()).arg(it.value());
            }
            tf.close();
        }
    }

    const QString headline = QString("[CHAPTER-TEST] ok=%1 | pages=%2/%3 | bubbles=%4 | elapsed=%5s (<180s:%6) | peak_vram=%7 MiB (<4096MiB:%8) | psds=%9")
        .arg(res.ok ? "true" : "false")
        .arg(ok_pages).arg(files.size())
        .arg(total_bubbles)
        .arg(total_sec, 0, 'f', 2).arg(pass_time ? "PASS" : "FAIL")
        .arg(peak_vram_mb, 0, 'f', 1).arg(pass_vram ? "PASS" : "FAIL")
        .arg(exported_psd_count);
    LOG_INFO(headline);
    std::fprintf(stdout, "%s\n", headline.toUtf8().constData());
    std::fflush(stdout);

    return (res.ok && ok_pages > 0) ? 0 : 23;
}
