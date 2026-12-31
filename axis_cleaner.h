#ifndef AXIS_CLEANER_H
#define AXIS_CLEANER_H

#include <QMainWindow>
#include <QStringList>
#include <QVector>

#include "src/core/pipeline/ai_backend.h"
#include "src/ui/theme/theme_manager.h"

class top_command_bar;
class studio_canvas;
class inspector_panel;
class filmstrip_drawer;
class toast_overlay;
class command_palette;
class scanlation_doc;

class QTimer;
class telemetry;
class session_data;
class history_stack;
class pipeline_manager;
class shortcut_mgr;
class ModelDownloader;
class DownloadBanner;

class axis_cleaner : public QMainWindow {
    Q_OBJECT

public:
    explicit axis_cleaner(QWidget* parent = nullptr);
    ~axis_cleaner() override;

    // CLI visual-verification hook (--ui-snapshot <dir> [--showcase-dir <dir>])
    int capture_ui_showcase(const QString& output_dir, const QString& showcase_dir = QString());

    // CLI live Hugging Face model downloader test (--test-hf-download <sm_folder> <dest_dir>)
    int run_hf_download_test(const QString& sm_folder, const QString& dest_dir);

    // CLI headless runtime override (--backend trt|openvino --ov-device gpu|igpu|cpu)
    void apply_cli_backend_override(const QString& backend_name, const QString& ov_device_name);

    // CLI live end-to-end pipeline verification hook (--e2e-test <img_path> <out_dir>)
    int run_e2e_verification(
        const QString& input_image,
        const QString& output_dir,
        InpaintEngine mode = InpaintEngine::Auto);

    // CLI full-chapter staged benchmark & verification hook (--chapter-test <chapter_dir> <out_dir>)
    int run_chapter_verification(
        const QString& chapter_dir,
        const QString& output_dir,
        bool include_sfx = true,
        const QString& lang = QStringLiteral("en"),
        bool use_translate = true,
        InpaintEngine mode = InpaintEngine::Auto);

    // Interactive startup hook: restores unified workspace state and runs SM model setup / missing check.
    void schedule_startup_checks();

protected:
    void resizeEvent(QResizeEvent* event) override;
    void closeEvent(QCloseEvent* event) override;

private:
    void setup_core();
    void setup_layout();
    void setup_connections();
    void rebuild_command_palette();

    void open_files_dialog(bool append_mode);
    void open_folder_dialog();
    void load_page_index(int index);
    void navigate_page(int delta);

    void open_export_dialog();
    void quick_export_active_page();
    void export_page_list(const QString& output_dir, const QString& format,
                          const QStringList& files, bool include_layer3, bool create_zip);

    void scan_transparency_local();
    void clear_active_mask();
    void clear_all_workspace();
    void paste_script_to_next_mask(const QString& text, int source_bubble_id);
    void request_detect_active_page();
    void request_clean_active_page();
    void request_translate_active_page();
    void request_auto_typeset_active_page();
    void request_chapter_job(bool run_clean, bool run_translate, bool run_typeset);
    void apply_detected_bubbles_to_doc(
        const QString& page_key,
        const QVector<DetectedBubbleMeta>& bubbles,
        const QStringList* translations_opt,
        bool mark_cleaned);
    void toggle_zen_mode();
    void set_phase(StudioPhase phase, bool animate = true);
    void show_toast(const QString& msg, const QColor& accent = QColor());

    void open_settings_dialog(int initial_tab = 0);
    void open_font_vault();
    void open_about_dialog();
    void run_startup_model_check();
    void start_model_pack_download(
        int pack_id,
        const QString& sm_folder,
        const QString& arch_label,
        const QString& models_dir);
    void save_workspace_state(bool save_now = false);
    void flush_workspace_state(bool save_now);
    void restore_workspace_state();

    // Core
    session_data* m_session = nullptr;
    history_stack* m_history = nullptr;
    scanlation_doc* m_doc = nullptr;
    pipeline_manager* m_pipeline = nullptr;
    shortcut_mgr* m_shortcuts = nullptr;
    telemetry* m_telemetry = nullptr;
    ModelDownloader* m_downloader = nullptr;
    QTimer* m_workspace_save_timer = nullptr;

    // UI
    top_command_bar* m_top_bar = nullptr;
    studio_canvas* m_canvas = nullptr;
    inspector_panel* m_inspector = nullptr;
    filmstrip_drawer* m_filmstrip = nullptr;
    toast_overlay* m_toast = nullptr;
    DownloadBanner* m_download_banner = nullptr;
    command_palette* m_palette = nullptr;

    // Workspace state
    QStringList m_files;
    int m_active_index = -1;
    StudioPhase m_phase = StudioPhase::Redraw;
    bool m_zen_mode = false;
    bool m_gpu_active = true;
    bool m_restoring_state = false;
    bool m_headless_cli = false;
};

#endif // AXIS_CLEANER_H
