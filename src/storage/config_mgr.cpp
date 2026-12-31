#include "config_mgr.h"
#include "src/diagnostics/logger.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QStandardPaths>
#include <QTimer>
#include <algorithm>

namespace {

constexpr int kStateSchemaVersion = 4;

QJsonObject default_workspace_section() {
    QJsonObject ws;
    ws["open_files"] = QJsonArray();
    ws["active_index"] = -1;
    ws["clipboard_ocr"] = QString();
    ws["clipboard_translation"] = QString();
    ws["pages"] = QJsonObject();
    return ws;
}

bool read_json_object_file(const QString& path, QJsonObject& out_obj, QByteArray* out_raw = nullptr) {
    QFile f(path);
    if (!f.exists() || !f.open(QIODevice::ReadOnly | QIODevice::Text)) return false;
    const QByteArray raw = f.readAll();
    f.close();
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) return false;
    out_obj = doc.object();
    if (out_raw) *out_raw = raw;
    return true;
}

} // namespace

config_mgr& config_mgr::instance() {
    static config_mgr _instance;
    return _instance;
}

void config_mgr::init(const QString& app_root_dir) {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_config_dir = app_root_dir;
        m_config_path = QDir(app_root_dir).filePath(QStringLiteral("axis_studio_state.json"));
        m_sections.clear();

        const QString docs = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
        m_current_settings.export_path = docs + "/AxisStudio/Exports";
        m_current_settings.wiz_batch_export_path = docs + "/AxisStudio/Batches";
    }

    load_from_disk();
}

QString config_mgr::config_dir() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_config_dir;
}

QString config_mgr::state_file_path() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_config_path;
}

AppSettings config_mgr::get_settings() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_current_settings;
}

void config_mgr::update_settings(const AppSettings& new_settings) {
    bool schedule = false;
    bool write_now = false;

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_current_settings = new_settings;
        m_current_settings.selected_model_pack = std::clamp(m_current_settings.selected_model_pack, 1, 3);
        m_current_settings.clean_sfx = (m_current_settings.sfx_mode >= 1);
        m_current_settings.typeset_sfx = (m_current_settings.sfx_mode == 2);
        m_dirty = true;

        if (!QCoreApplication::instance()) {
            write_now = true;
        }
        else if (!m_flush_scheduled) {
            m_flush_scheduled = true;
            schedule = true;
        }
    }

    if (write_now) {
        save();
        return;
    }

    if (schedule) {
        QTimer::singleShot(400, QCoreApplication::instance(), []() { config_mgr::instance().flush(); });
    }
}

QJsonObject config_mgr::get_section(const QString& key) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (key == QLatin1String("settings")) {
        return serialize_settings_locked();
    }
    if (key == QLatin1String("setup")) {
        return serialize_setup_locked();
    }
    return m_sections.value(key);
}

void config_mgr::set_section(const QString& key, const QJsonObject& obj, bool save_now) {
    if (key.isEmpty()) return;

    bool schedule = false;

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (key == QLatin1String("settings")) {
            apply_settings_json_locked(obj);
        }
        else if (key == QLatin1String("setup")) {
            apply_setup_json_locked(obj);
        }
        else {
            m_sections.insert(key, obj);
        }
        m_dirty = true;

        if (save_now || !QCoreApplication::instance()) {
            save_locked();
            return;
        }

        if (!m_flush_scheduled) {
            m_flush_scheduled = true;
            schedule = true;
        }
    }

    if (schedule) {
        QTimer::singleShot(400, QCoreApplication::instance(), []() { config_mgr::instance().flush(); });
    }
}

void config_mgr::flush() {
    bool dirty = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        dirty = m_dirty;
        m_flush_scheduled = false;
    }
    if (dirty) save();
}

AppSettings config_mgr::default_settings() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    AppSettings s;
    s.export_path = m_current_settings.export_path;
    s.wiz_batch_export_path = m_current_settings.wiz_batch_export_path;
    s.first_run_completed = m_current_settings.first_run_completed;
    s.detected_sm_folder = m_current_settings.detected_sm_folder;
    return s;
}

void config_mgr::reset_to_defaults() {
    const AppSettings defaults = default_settings();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_current_settings = defaults;
        m_dirty = true;
        save_locked();
    }
    LOG_INFO("Settings reset to defaults.");
}

void config_mgr::load_from_disk() {
    std::lock_guard<std::mutex> lock(m_mutex);

    QJsonObject root;
    QByteArray raw;

    // 1. Primary unified state file: axis_studio_state.json (with .bak recovery)
    if (QFileInfo::exists(m_config_path)) {
        if (read_json_object_file(m_config_path, root, &raw)) {
            apply_root_json_locked(root);

            QFile backup(m_config_path + QStringLiteral(".bak"));
            QByteArray existing_bak;
            if (backup.exists() && backup.open(QIODevice::ReadOnly | QIODevice::Text)) {
                existing_bak = backup.readAll();
                backup.close();
            }
            if (existing_bak != raw) {
                if (backup.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate)) {
                    backup.write(raw);
                    backup.close();
                }
            }
            return;
        }

        if (read_json_object_file(m_config_path + QStringLiteral(".bak"), root)) {
            LOG_WARN("Recovered axis_studio_state.json from backup.");
            apply_root_json_locked(root);
            save_locked();
            return;
        }

        LOG_ERROR("Failed to parse axis_studio_state.json; keeping defaults.");
        return;
    }

    // 2. Automatic one-time migration from legacy config.json or settings.json
    const QString legacy_config = QDir(m_config_dir).filePath(QStringLiteral("config.json"));
    const QString legacy_settings = QDir(m_config_dir).filePath(QStringLiteral("settings.json"));
    bool migrated = false;

    if (read_json_object_file(legacy_config, root)) {
        apply_root_json_locked(root);
        migrated = true;
        LOG_INFO("Migrated legacy config.json -> axis_studio_state.json.");
    }
    else if (read_json_object_file(legacy_settings, root)) {
        apply_root_json_locked(root);
        migrated = true;
        LOG_INFO("Migrated legacy settings.json -> axis_studio_state.json.");
    }

    // 3. Also opportunistically migrate legacy font_vault.json if font_vault section is empty
    if (!m_sections.contains(QStringLiteral("font_vault"))
        || m_sections.value(QStringLiteral("font_vault")).isEmpty()) {
        const QString legacy_vault = QDir(m_config_dir).filePath(QStringLiteral("font_vault.json"));
        QJsonObject vault_obj;
        if (read_json_object_file(legacy_vault, vault_obj) && !vault_obj.isEmpty()) {
            m_sections.insert(QStringLiteral("font_vault"), vault_obj);
            migrated = true;
            LOG_INFO("Migrated legacy font_vault.json -> axis_studio_state.json.");
        }
    }

    if (migrated) {
        save_locked();
    }
    else {
        save_locked();
    }
}

void config_mgr::apply_root_json_locked(const QJsonObject& root) {
    // Support unified v4 layout ("settings", "setup", "font_vault", "workspace")
    // as well as legacy flat top-level keys ("appearance", "system", "pipeline", ...).
    if (root.contains(QStringLiteral("settings")) && root[QStringLiteral("settings")].isObject()) {
        apply_settings_json_locked(root[QStringLiteral("settings")].toObject());
    }
    else {
        apply_settings_json_locked(root);
    }

    if (root.contains(QStringLiteral("setup")) && root[QStringLiteral("setup")].isObject()) {
        apply_setup_json_locked(root[QStringLiteral("setup")].toObject());
    }

    // Preserve all other top-level object sections (e.g. "font_vault", "workspace", custom sections)
    static const QStringList kReserved = {
        QStringLiteral("version"),
        QStringLiteral("settings"),
        QStringLiteral("setup"),
        QStringLiteral("appearance"),
        QStringLiteral("system"),
        QStringLiteral("pipeline"),
        QStringLiteral("translation"),
        QStringLiteral("image"),
        QStringLiteral("wizard"),
        QStringLiteral("shortcuts")
    };

    for (auto it = root.constBegin(); it != root.constEnd(); ++it) {
        if (kReserved.contains(it.key())) continue;
        if (it.value().isObject()) {
            m_sections.insert(it.key(), it.value().toObject());
        }
    }
}

void config_mgr::apply_setup_json_locked(const QJsonObject& setup) {
    if (setup.contains(QStringLiteral("first_run_completed"))) {
        m_current_settings.first_run_completed = setup[QStringLiteral("first_run_completed")].toBool(false);
    }
    if (setup.contains(QStringLiteral("selected_model_pack"))) {
        m_current_settings.selected_model_pack = std::clamp(setup[QStringLiteral("selected_model_pack")].toInt(3), 1, 3);
    }
    if (setup.contains(QStringLiteral("detected_sm_folder"))) {
        m_current_settings.detected_sm_folder = setup[QStringLiteral("detected_sm_folder")].toString();
    }
}

void config_mgr::apply_settings_json_locked(const QJsonObject& root) {
    if (root.contains("appearance")) {
        const QJsonObject app = root["appearance"].toObject();
        if (app.contains("theme_id")) {
            QString id = app["theme_id"].toString("carbon");
            if (id == "obsidian") id = "carbon";
            else if (id == "sakuga") id = "slate";
            else if (id == "washi") id = "paper";
            m_current_settings.theme_id = id;
        }
        if (app.contains("canvas_screentone_grid")) {
            m_current_settings.canvas_screentone_grid = app["canvas_screentone_grid"].toBool(true);
        }
    }

    if (root.contains("system")) {
        const QJsonObject sys = root["system"].toObject();
        if (sys.contains("gpu_vendor")) m_current_settings.gpu_vendor = std::clamp(sys["gpu_vendor"].toInt(), 0, 2);
        if (sys.contains("intel_device")) m_current_settings.intel_device = std::clamp(sys["intel_device"].toInt(), 0, 2);
        if (sys.contains("trt_rtx_jit_cache")) m_current_settings.trt_rtx_jit_cache = sys["trt_rtx_jit_cache"].toBool(true);
        if (sys.contains("fp16_precision")) m_current_settings.fp16_precision = sys["fp16_precision"].toBool(true);
    }

    if (root.contains("pipeline")) {
        const QJsonObject p = root["pipeline"].toObject();
        if (p.contains("inpaint_engine")) m_current_settings.inpaint_engine = std::clamp(p["inpaint_engine"].toInt(), 0, 2);
        if (p.contains("sfx_mode")) {
            m_current_settings.sfx_mode = std::clamp(p["sfx_mode"].toInt(), 0, 2);
        }
        else if (p.contains("clean_sfx")) {
            const bool clean = p["clean_sfx"].toBool(true);
            const bool typeset = p["typeset_sfx"].toBool(true);
            m_current_settings.sfx_mode = !clean ? 0 : (typeset ? 2 : 1);
        }
        m_current_settings.clean_sfx = (m_current_settings.sfx_mode >= 1);
        m_current_settings.typeset_sfx = (m_current_settings.sfx_mode == 2);

        if (p.contains("remove_watermarks")) m_current_settings.remove_watermarks = p["remove_watermarks"].toBool(true);
        if (p.contains("cpu_solid_fill")) m_current_settings.cpu_solid_fill = p["cpu_solid_fill"].toBool(true);
        if (p.contains("cpu_gradient_fill")) m_current_settings.cpu_gradient_fill = p["cpu_gradient_fill"].toBool(false);
        if (p.contains("moebius_default_steps")) m_current_settings.moebius_default_steps = std::clamp(p["moebius_default_steps"].toInt(), 4, 80);
        if (p.contains("random_seed")) m_current_settings.random_seed = p["random_seed"].toInt(-1);
        if (p.contains("var_solid_thresh")) m_current_settings.var_solid_thresh = std::clamp(p["var_solid_thresh"].toDouble(0.04), 0.0, 1.0);
        if (p.contains("var_grad_thresh")) m_current_settings.var_grad_thresh = std::clamp(p["var_grad_thresh"].toDouble(0.14), 0.0, 1.0);
        if (p.contains("var_heavy_thresh")) m_current_settings.var_heavy_thresh = std::clamp(p["var_heavy_thresh"].toDouble(0.55), 0.0, 1.0);
        if (p.contains("mask_dilation_px")) m_current_settings.mask_dilation_px = std::clamp(p["mask_dilation_px"].toInt(4), 0, 48);
    }

    if (root.contains("translation")) {
        const QJsonObject tr = root["translation"].toObject();
        if (tr.contains("source_lang")) m_current_settings.trans_source_lang = tr["source_lang"].toString("auto");
        if (tr.contains("target_lang")) m_current_settings.trans_target_lang = tr["target_lang"].toString("en");
        if (tr.contains("provider")) m_current_settings.trans_provider = std::clamp(tr["provider"].toInt(), 0, 2);
        if (tr.contains("google_api_key")) m_current_settings.google_api_key = tr["google_api_key"].toString();
    }

    if (root.contains("image")) {
        const QJsonObject img = root["image"].toObject();
        if (img.contains("export_format_idx")) m_current_settings.export_format_idx = std::clamp(img["export_format_idx"].toInt(), 0, 3);
        if (img.contains("jpg_quality")) m_current_settings.jpg_quality = std::clamp(img["jpg_quality"].toInt(), 10, 100);
        if (img.contains("psd_include_text_layer")) m_current_settings.psd_include_text_layer = img["psd_include_text_layer"].toBool(true);
        if (img.contains("export_path")) m_current_settings.export_path = img["export_path"].toString();
        if (img.contains("save_in_src")) m_current_settings.save_in_src = img["save_in_src"].toBool();
    }

    if (root.contains("wizard")) {
        const QJsonObject wiz = root["wizard"].toObject();
        if (wiz.contains("wiz_batch_export_path")) m_current_settings.wiz_batch_export_path = wiz["wiz_batch_export_path"].toString();
        if (wiz.contains("wiz_batch_format_idx")) m_current_settings.wiz_batch_format_idx = std::clamp(wiz["wiz_batch_format_idx"].toInt(), 0, 3);
        if (wiz.contains("wiz_error_handling_idx")) m_current_settings.wiz_error_handling_idx = std::clamp(wiz["wiz_error_handling_idx"].toInt(), 0, 1);
        if (wiz.contains("wiz_create_zip")) m_current_settings.wiz_create_zip = wiz["wiz_create_zip"].toBool();
    }

    if (root.contains("shortcuts")) {
        const QJsonObject sc = root["shortcuts"].toObject();
        m_current_settings.shortcuts.clear();
        for (auto it = sc.begin(); it != sc.end(); ++it) {
            m_current_settings.shortcuts.insert(it.key(), it.value().toString());
        }
    }
}

QJsonObject config_mgr::serialize_settings_locked() const {
    QJsonObject settings;

    QJsonObject app;
    app["theme_id"] = m_current_settings.theme_id;
    app["canvas_screentone_grid"] = m_current_settings.canvas_screentone_grid;
    settings["appearance"] = app;

    QJsonObject sys;
    sys["gpu_vendor"] = m_current_settings.gpu_vendor;
    sys["intel_device"] = m_current_settings.intel_device;
    sys["trt_rtx_jit_cache"] = m_current_settings.trt_rtx_jit_cache;
    sys["fp16_precision"] = m_current_settings.fp16_precision;
    settings["system"] = sys;

    QJsonObject pipe;
    pipe["inpaint_engine"] = m_current_settings.inpaint_engine;
    pipe["sfx_mode"] = m_current_settings.sfx_mode;
    pipe["clean_sfx"] = m_current_settings.clean_sfx;
    pipe["typeset_sfx"] = m_current_settings.typeset_sfx;
    pipe["remove_watermarks"] = m_current_settings.remove_watermarks;
    pipe["cpu_solid_fill"] = m_current_settings.cpu_solid_fill;
    pipe["moebius_default_steps"] = m_current_settings.moebius_default_steps;
    pipe["random_seed"] = m_current_settings.random_seed;
    pipe["var_solid_thresh"] = m_current_settings.var_solid_thresh;
    pipe["var_heavy_thresh"] = m_current_settings.var_heavy_thresh;
    pipe["mask_dilation_px"] = m_current_settings.mask_dilation_px;
    settings["pipeline"] = pipe;

    QJsonObject tr;
    tr["source_lang"] = m_current_settings.trans_source_lang;
    tr["target_lang"] = m_current_settings.trans_target_lang;
    tr["provider"] = m_current_settings.trans_provider;
    tr["google_api_key"] = m_current_settings.google_api_key;
    settings["translation"] = tr;

    QJsonObject img;
    img["export_format_idx"] = m_current_settings.export_format_idx;
    img["jpg_quality"] = m_current_settings.jpg_quality;
    img["psd_include_text_layer"] = m_current_settings.psd_include_text_layer;
    img["export_path"] = m_current_settings.export_path;
    img["save_in_src"] = m_current_settings.save_in_src;
    settings["image"] = img;

    QJsonObject wiz;
    wiz["wiz_batch_export_path"] = m_current_settings.wiz_batch_export_path;
    wiz["wiz_batch_format_idx"] = m_current_settings.wiz_batch_format_idx;
    wiz["wiz_error_handling_idx"] = m_current_settings.wiz_error_handling_idx;
    wiz["wiz_create_zip"] = m_current_settings.wiz_create_zip;
    settings["wizard"] = wiz;

    QJsonObject sc;
    for (auto it = m_current_settings.shortcuts.constBegin(); it != m_current_settings.shortcuts.constEnd(); ++it) {
        sc[it.key()] = it.value();
    }
    settings["shortcuts"] = sc;

    return settings;
}

QJsonObject config_mgr::serialize_setup_locked() const {
    QJsonObject setup;
    setup["first_run_completed"] = m_current_settings.first_run_completed;
    setup["selected_model_pack"] = std::clamp(m_current_settings.selected_model_pack, 1, 3);
    setup["detected_sm_folder"] = m_current_settings.detected_sm_folder;
    return setup;
}

QJsonObject config_mgr::build_root_json_locked() const {
    QJsonObject root;
    root["version"] = kStateSchemaVersion;
    root["settings"] = serialize_settings_locked();
    root["setup"] = serialize_setup_locked();
    root["font_vault"] = m_sections.value(QStringLiteral("font_vault"));
    root["workspace"] = m_sections.contains(QStringLiteral("workspace"))
        ? m_sections.value(QStringLiteral("workspace"))
        : default_workspace_section();

    for (auto it = m_sections.constBegin(); it != m_sections.constEnd(); ++it) {
        if (it.key() == QLatin1String("font_vault") || it.key() == QLatin1String("workspace")) continue;
        root[it.key()] = it.value();
    }
    return root;
}

void config_mgr::save() {
    std::lock_guard<std::mutex> lock(m_mutex);
    save_locked();
}

void config_mgr::save_locked() {
    if (m_config_path.isEmpty()) return;

    const QByteArray payload = QJsonDocument(build_root_json_locked()).toJson(QJsonDocument::Indented);
    const QString tmp_path = m_config_path + QStringLiteral(".tmp");

    QFile tmp(tmp_path);
    if (tmp.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate)) {
        const qint64 written = tmp.write(payload);
        tmp.flush();
        tmp.close();
        if (written == payload.size()) {
            QFile::remove(m_config_path);
            if (!QFile::rename(tmp_path, m_config_path)) {
                // Fallback direct write if rename fails on locked filesystem
                QFile direct(m_config_path);
                if (direct.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate)) {
                    direct.write(payload);
                    direct.close();
                }
                QFile::remove(tmp_path);
            }
            m_dirty = false;
            m_last_save = std::chrono::steady_clock::now();
            return;
        }
        QFile::remove(tmp_path);
    }

    QFile file(m_config_path);
    if (file.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate)) {
        file.write(payload);
        file.close();
        m_dirty = false;
        m_last_save = std::chrono::steady_clock::now();
    }
}
