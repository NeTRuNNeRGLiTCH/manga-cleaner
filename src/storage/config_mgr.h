#ifndef STORAGE_CONFIG_MGR_H
#define STORAGE_CONFIG_MGR_H

#include <QJsonObject>
#include <QMap>
#include <QString>
#include <chrono>
#include <mutex>

struct AppSettings {
    // --- 0. First-Run Setup & Model Pack ---
    bool first_run_completed = false;
    int selected_model_pack = 3;     // 1 = Cleaning Set (4), 2 = Detecting & Cleaning (8), 3 = Full Scanlation (10)
    QString detected_sm_folder = ""; // e.g. "sm89_ada"

    // --- 1. Appearance ---
    QString theme_id = "carbon";     // "carbon", "slate", "graphite", "paper"
    bool canvas_screentone_grid = true; // Screentone grid enabled by default

    // --- 2. Compute Backend ---
    int gpu_vendor = 0;              // 0 = NVIDIA (TensorRT-RTX), 1 = AMD, 2 = Intel
    int intel_device = 0;            // 0 = GPU, 1 = iGPU, 2 = CPU

    // --- 3. Redraw Policy ---
    int inpaint_engine = 0;          // 0 = Auto, 1 = Fast, 2 = Heavy
    int sfx_mode = 2;                // 0 = Off, 1 = Clean Only, 2 = Clean & Typeset
    bool clean_sfx = true;           // Kept synced with sfx_mode > 0
    bool typeset_sfx = true;         // Kept synced with sfx_mode == 2
    bool remove_watermarks = true;

    // --- 4. Translation ---
    QString trans_source_lang = "auto";
    QString trans_target_lang = "en";
    int trans_provider = 0;          // 0 = Google Translate API, 1 = Exclude (Placeholder), 2 = Local Model
    QString google_api_key = "";

    // --- 5. Export ---
    int export_format_idx = 3;       // 0=JPG, 1=PNG, 2=WEBP, 3=PSD
    int jpg_quality = 95;
    bool psd_include_text_layer = true;
    QString export_path = "";
    QString wiz_batch_export_path = "";
    int wiz_batch_format_idx = 3;
    int wiz_error_handling_idx = 0;
    bool wiz_create_zip = false;
    bool save_in_src = false;

    // --- 6. Advanced Options (Hidden dev/power-user tab) ---
    int moebius_default_steps = 20;
    int random_seed = -1;            // -1 = random
    double var_solid_thresh = 0.04;
    double var_grad_thresh = 0.14;   // Legacy field retained for source compatibility
    double var_heavy_thresh = 0.55;
    int mask_dilation_px = 4;
    bool cpu_solid_fill = true;
    bool cpu_gradient_fill = false;  // Legacy field retained for source compatibility
    bool trt_rtx_jit_cache = true;
    bool fp16_precision = true;
    int target_bubble_fill_pct = 75;
    bool auto_diamond_shaping = true;

    // --- 7. Custom Keyboard Shortcuts (action_id -> QKeySequence text) ---
    QMap<QString, QString> shortcuts;
};

class config_mgr {
public:
    static config_mgr& instance();

    void init(const QString& app_root_dir);

    AppSettings get_settings() const;
    void update_settings(const AppSettings& new_settings);

    // Unified app-state JSON sections (stored in axis_studio_state.json).
    // Supports "settings", "setup", "font_vault", "workspace", or custom keys.
    QJsonObject get_section(const QString& key) const;
    void set_section(const QString& key, const QJsonObject& obj, bool save_now = false);
    QString state_file_path() const;

    void save();
    void flush();
    void reset_to_defaults();
    AppSettings default_settings() const;

    QString config_dir() const;

private:
    config_mgr() = default;
    ~config_mgr() = default;
    config_mgr(const config_mgr&) = delete;
    config_mgr& operator=(const config_mgr&) = delete;

    QString m_config_path;
    QString m_config_dir;
    AppSettings m_current_settings;
    QMap<QString, QJsonObject> m_sections;

    mutable std::mutex m_mutex;
    bool m_dirty = false;
    bool m_flush_scheduled = false;
    std::chrono::steady_clock::time_point m_last_save = std::chrono::steady_clock::now();

    void load_from_disk();
    void apply_root_json_locked(const QJsonObject& root);
    void apply_settings_json_locked(const QJsonObject& settings_obj);
    void apply_setup_json_locked(const QJsonObject& setup_obj);
    QJsonObject serialize_settings_locked() const;
    QJsonObject serialize_setup_locked() const;
    QJsonObject build_root_json_locked() const;
    void save_locked();
};

#endif // STORAGE_CONFIG_MGR_H
