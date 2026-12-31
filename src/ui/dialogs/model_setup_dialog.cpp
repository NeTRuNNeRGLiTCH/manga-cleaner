#include "model_setup_dialog.h"

#include "src/core/hardware/system_scanner.h"
#include "src/core/pipeline/ai_backend.h"
#include "src/storage/config_mgr.h"
#include "src/ui/theme/icons.h"
#include "src/ui/theme/theme_manager.h"

#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QRegularExpression>
#include <QScrollArea>
#include <QStyle>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>

namespace {

bool is_known_sm_folder(const QString& f) {
    return f == QLatin1String("sm75_turing")
        || f == QLatin1String("sm86_ampere")
        || f == QLatin1String("sm89_ada")
        || f == QLatin1String("sm120_blackwell");
}

bool is_openvino_folder(const QString& f) {
    return f.compare(QLatin1String("openvino"), Qt::CaseInsensitive) == 0;
}

QString extract_sm_from_text(const QString& text) {
    static const QStringList kKnown = {
        QStringLiteral("sm120_blackwell"),
        QStringLiteral("sm89_ada"),
        QStringLiteral("sm86_ampere"),
        QStringLiteral("sm75_turing")
    };
    for (const QString& s : kKnown) {
        if (text.contains(s, Qt::CaseInsensitive)) return s;
    }
    return {};
}

QString infer_sm_folder_from_gpu_name(const QString& name) {
    const QString u = name.toUpper();
    if (u.contains("RTX 50") || u.contains("RTX PRO 6000") || u.contains("BLACKWELL")
        || u.contains("B100") || u.contains("B200") || u.contains("GB200")) {
        return QStringLiteral("sm120_blackwell");
    }
    if (u.contains("RTX 40") || u.contains("ADA") || u.contains("L40") || u.contains("NVIDIA L4")) {
        return QStringLiteral("sm89_ada");
    }
    if (u.contains("RTX 30") || u.contains("AMPERE")
        || u.contains("RTX A2000") || u.contains("RTX A3000") || u.contains("RTX A4000")
        || u.contains("RTX A4500") || u.contains("RTX A5000") || u.contains("RTX A5500")
        || u.contains("RTX A6000") || u.contains("NVIDIA A10") || u.contains("NVIDIA A16")
        || u.contains("NVIDIA A40")) {
        return QStringLiteral("sm86_ampere");
    }
    if (u.contains("RTX 20") || u.contains("GTX 16") || u.contains("TURING")
        || u.contains("QUADRO RTX") || u.contains("TESLA T4") || u.contains("NVIDIA T4")
        || u.contains("T1000") || u.contains("T2000")) {
        return QStringLiteral("sm75_turing");
    }
    return {};
}

QStringList search_base_dirs() {
    QStringList bases;
    const QString app_dir = QCoreApplication::applicationDirPath();
    auto add_unique = [&bases](const QString& p) {
        const QString clean = QDir::cleanPath(p);
        if (!clean.isEmpty() && !bases.contains(clean, Qt::CaseInsensitive)) {
            bases << clean;
        }
    };
    if (!app_dir.isEmpty()) {
        add_unique(app_dir);
        add_unique(QDir(app_dir).filePath(QStringLiteral("..")));
        add_unique(QDir(app_dir).filePath(QStringLiteral("../..")));
        add_unique(QDir(app_dir).filePath(QStringLiteral("../../..")));
    }
    add_unique(QDir::currentPath());
    return bases;
}

QString resolve_assets_openvino_dir() {
    const QStringList bases = search_base_dirs();
    static const QStringList kRelCandidates = {
        QStringLiteral("assets/models_openvino"),
        QStringLiteral("assets/openvino")
    };

    // 1. Prefer an existing directory containing manifest.json or *.xml files
    QString existing_empty_models_ov;
    QString existing_empty_ov;
    for (const QString& base : bases) {
        for (const QString& rel : kRelCandidates) {
            const QDir cand(QDir(base).filePath(rel));
            if (!cand.exists()) continue;
            if (QFileInfo::exists(cand.filePath(QStringLiteral("manifest.json")))
                || !cand.entryList({ QStringLiteral("*.xml") }, QDir::Files).isEmpty()) {
                return QDir::cleanPath(cand.absolutePath());
            }
            if (rel == QLatin1String("assets/models_openvino") && existing_empty_models_ov.isEmpty()) {
                existing_empty_models_ov = QDir::cleanPath(cand.absolutePath());
            }
            else if (rel == QLatin1String("assets/openvino") && existing_empty_ov.isEmpty()) {
                existing_empty_ov = QDir::cleanPath(cand.absolutePath());
            }
        }
    }
    if (!existing_empty_models_ov.isEmpty()) return existing_empty_models_ov;
    if (!existing_empty_ov.isEmpty()) return existing_empty_ov;

    // 2. Otherwise default to assets/openvino inside an existing assets/ root directory
    for (const QString& base : bases) {
        const QDir assets_dir(QDir(base).filePath(QStringLiteral("assets")));
        if (assets_dir.exists()) {
            return QDir::cleanPath(assets_dir.filePath(QStringLiteral("openvino")));
        }
    }

    // 3. Fallback under application directory
    const QString root = QCoreApplication::applicationDirPath().isEmpty()
        ? QDir::currentPath()
        : QCoreApplication::applicationDirPath();
    return QDir::cleanPath(QDir(root).filePath(QStringLiteral("assets/openvino")));
}

QString resolve_assets_sm_dir(const QString& sm_folder) {
    if (sm_folder.isEmpty()) {
        return {};
    }
    if (is_openvino_folder(sm_folder)) {
        return resolve_assets_openvino_dir();
    }
    const QString folder = sm_folder;
    const QString rel = QStringLiteral("assets/") + folder;
    const QStringList bases = search_base_dirs();

    // 1. Prefer an existing assets/<sm> directory (especially one with manifest or .trt files)
    QString existing_empty;
    for (const QString& base : bases) {
        const QDir cand(QDir(base).filePath(rel));
        if (!cand.exists()) continue;
        if (QFileInfo::exists(cand.filePath(QStringLiteral("manifest.json")))
            || !cand.entryList({ QStringLiteral("*.trt") }, QDir::Files).isEmpty()) {
            return QDir::cleanPath(cand.absolutePath());
        }
        if (existing_empty.isEmpty()) existing_empty = QDir::cleanPath(cand.absolutePath());
    }
    if (!existing_empty.isEmpty()) return existing_empty;

    // 2. Otherwise place inside an existing assets/ root directory
    for (const QString& base : bases) {
        const QDir assets_dir(QDir(base).filePath(QStringLiteral("assets")));
        if (assets_dir.exists()) {
            return QDir::cleanPath(assets_dir.filePath(folder));
        }
    }

    // 3. Fallback under application directory
    const QString root = QCoreApplication::applicationDirPath().isEmpty()
        ? QDir::currentPath()
        : QCoreApplication::applicationDirPath();
    return QDir::cleanPath(QDir(root).filePath(rel));
}

QString folder_display_hint(const DetectedGpuArch& arch) {
    if (arch.models_dir.isEmpty()) {
        return arch.sm_folder.isEmpty()
            ? QStringLiteral("N/A (Switch to NVIDIA or OpenVINO in Settings)")
            : QString("assets/%1/").arg(arch.sm_folder);
    }
    const QString leaf = QFileInfo(arch.models_dir).fileName();
    if (!leaf.isEmpty()) {
        return QString("assets/%1/").arg(leaf);
    }
    return QDir::toNativeSeparators(arch.models_dir);
}

QString pack_meta_text(int pack_id, bool is_openvino) {
    const QString dot = QString(QChar(0x00B7));
    if (is_openvino) {
        switch (std::clamp(pack_id, 1, 3)) {
        case 1: return QString("4 models  %1  696 MiB").arg(dot);
        case 2: return QString("8 models  %1  1,025 MiB (~1.00 GiB)").arg(dot);
        default: return QString("10 models  %1  1,547 MiB (~1.51 GiB)").arg(dot);
        }
    }
    switch (std::clamp(pack_id, 1, 3)) {
    case 1: return QString("4 models  %1  720 MiB").arg(dot);
    case 2: return QString("8 models  %1  1,091 MiB (~1.07 GiB)").arg(dot);
    default: return QString("10 models  %1  1,735 MiB (~1.69 GiB)").arg(dot);
    }
}

void populate_openvino_arch(DetectedGpuArch& out, const AppSettings& cfg, const BackendStatus* st_ptr) {
    out.is_openvino = true;
    out.supported_nvidia = false;
    out.sm_folder = QStringLiteral("openvino");
    out.compute_cap = QStringLiteral("OpenVINO");

    const QString dot = QString(QChar(0x00B7));
    const auto all_devices = system_scanner::get_all_devices();

    const ComputeDevice* intel_dgpu = nullptr;
    const ComputeDevice* intel_igpu = nullptr;
    for (const ComputeDevice& dev : all_devices) {
        if (dev.vendor != Vendor::Intel) continue;
        if (dev.type == DeviceType::DiscreteGPU && !intel_dgpu) {
            intel_dgpu = &dev;
        }
        else if (dev.type == DeviceType::IntegratedGPU && !intel_igpu) {
            intel_igpu = &dev;
        }
    }
    const ComputeDevice* preferred_intel = (cfg.gpu_vendor == 2 && cfg.intel_device == 1)
        ? (intel_igpu ? intel_igpu : intel_dgpu)
        : (intel_dgpu ? intel_dgpu : intel_igpu);

    const QString backend_dev = (st_ptr && st_ptr->is_openvino)
        ? st_ptr->active_device_name.trimmed()
        : QString();

    if (!backend_dev.isEmpty()) {
        out.gpu_name = backend_dev;
        if (backend_dev.contains(QLatin1String("CPU"), Qt::CaseInsensitive)
            || backend_dev.contains(QLatin1String("Core("), Qt::CaseInsensitive)
            || backend_dev.contains(QLatin1String("Ryzen"), Qt::CaseInsensitive)
            || backend_dev.contains(QLatin1String("Xeon"), Qt::CaseInsensitive)
            || backend_dev.contains(QLatin1String("Processor"), Qt::CaseInsensitive)) {
            out.arch_label = QString("OpenVINO %1 CPU").arg(dot);
            out.vram_text = QStringLiteral("System RAM");
        }
        else if (backend_dev.contains(QLatin1String("GPU"), Qt::CaseInsensitive)
            || backend_dev.contains(QLatin1String("Graphics"), Qt::CaseInsensitive)
            || backend_dev.contains(QLatin1String("Arc"), Qt::CaseInsensitive)
            || backend_dev.contains(QLatin1String("Iris"), Qt::CaseInsensitive)
            || backend_dev.contains(QLatin1String("UHD"), Qt::CaseInsensitive)) {
            out.arch_label = QString("OpenVINO %1 Intel GPU").arg(dot);
            if (intel_dgpu && backend_dev.contains(QLatin1String("Arc"), Qt::CaseInsensitive)) {
                out.vram_text = intel_dgpu->get_vram_string();
            }
            else {
                out.vram_text = QStringLiteral("Shared Memory");
            }
        }
        else {
            out.arch_label = QStringLiteral("OpenVINO (Intel GPU / CPU)");
            out.vram_text = QStringLiteral("Shared Memory");
        }
    }
    else if (cfg.gpu_vendor == 2 && cfg.intel_device == 2) {
        out.gpu_name = system_scanner::get_cpu_name();
        out.vram_text = QStringLiteral("System RAM");
        out.arch_label = QString("OpenVINO %1 CPU").arg(dot);
    }
    else if (preferred_intel) {
        out.gpu_name = preferred_intel->name;
        out.vram_text = (preferred_intel->type == DeviceType::DiscreteGPU)
            ? preferred_intel->get_vram_string()
            : QStringLiteral("Shared Memory");
        out.arch_label = QString("OpenVINO %1 Intel GPU").arg(dot);
    }
    else {
        out.gpu_name = system_scanner::get_cpu_name();
        out.vram_text = QStringLiteral("System RAM");
        out.arch_label = QStringLiteral("OpenVINO (Intel GPU / CPU)");
    }

    if (st_ptr && st_ptr->is_openvino && !st_ptr->models_dir.trimmed().isEmpty()) {
        out.models_dir = QDir::cleanPath(st_ptr->models_dir.trimmed());
    }
    else {
        out.models_dir = resolve_assets_openvino_dir();
    }
}

QString probe_any_existing_sm_folder() {
    static const QStringList kFolders = {
        QStringLiteral("sm89_ada"),
        QStringLiteral("sm86_ampere"),
        QStringLiteral("sm120_blackwell"),
        QStringLiteral("sm75_turing")
    };
    const QStringList bases = search_base_dirs();
    for (const QString& base : bases) {
        for (const QString& f : kFolders) {
            const QDir cand(QDir(base).filePath(QStringLiteral("assets/") + f));
            if (cand.exists()) return f;
        }
    }
    return {};
}

QFrame* make_hdiv(QWidget* parent) {
    auto* d = new QFrame(parent);
    d->setObjectName("WizDiv");
    d->setFixedHeight(1);
    return d;
}

} // namespace

// ============================================================================
// Static Model Catalog & Detection Helpers
// ============================================================================

const QVector<ModelCatalogEntry>& model_setup_dialog::model_catalog() {
    static const QVector<ModelCatalogEntry> kCatalog = {
        { "rfdetr",              "Detector",                 "rfdetr_bubble_14cls_fp16.trt",  73.45, 2 },
        { "hisam",               "Mask Generator",           "hisam_fp16.trt",               213.90, 2 },
        { "patchwiper_wln",      "Watermark Detector",       "patchwiper_wln.trt",            38.28, 2 },
        { "patchwiper_rgn",      "Watermark Remover",        "patchwiper_rgn.trt",            45.50, 2 },
        { "lama",                "Fast Cleaner",             "lama_fp16.trt",                103.38, 1 },
        { "moebius_vae_encoder", "Heavy Cleaner (Encoder)",  "vae_encoder.trt",               67.85, 1 },
        { "moebius_unet",        "Heavy Cleaner (Denoiser)", "moebius_unet.trt",             451.42, 1 },
        { "moebius_vae_decoder", "Heavy Cleaner (Decoder)",  "vae_decoder.trt",               97.11, 1 },
        { "ocr_encoder",         "OCR & Style Encoder",      "ocr_encoder.trt",              533.77, 3 },
        { "ocr_decoder",         "OCR & Style Decoder",      "ocr_decoder.trt",              110.46, 3 }
    };
    return kCatalog;
}

const QVector<ModelCatalogEntry>& model_setup_dialog::openvino_model_catalog() {
    static const QVector<ModelCatalogEntry> kOpenVinoCatalog = {
        { "rfdetr",              "Detector",                 "rfdetr_bubble_14cls_fp16.xml",  59.61, 2 },
        { "hisam",               "Mask Generator",           "hisam_fp16.xml",               200.50, 2 },
        { "patchwiper_wln",      "Watermark Detector",       "patchwiper_wln.xml",            32.71, 2 },
        { "patchwiper_rgn",      "Watermark Remover",        "patchwiper_rgn.xml",            35.96, 2 },
        { "lama",                "Fast Cleaner",             "lama_fp16.xml",                102.75, 1 },
        { "moebius_vae_encoder", "Heavy Cleaner (Encoder)",  "vae_encoder.xml",               65.36, 1 },
        { "moebius_unet",        "Heavy Cleaner (Denoiser)", "moebius_unet.xml",             433.42, 1 },
        { "moebius_vae_decoder", "Heavy Cleaner (Decoder)",  "vae_decoder.xml",               94.65, 1 },
        { "ocr_encoder",         "OCR & Style Encoder",      "ocr_encoder.xml",              420.43, 3 },
        { "ocr_decoder",         "OCR & Style Decoder",      "ocr_decoder.xml",              101.92, 3 }
    };
    return kOpenVinoCatalog;
}

const QVector<ModelCatalogEntry>& model_setup_dialog::catalog_for_folder(const QString& folder) {
    if (is_openvino_folder(folder)) {
        return openvino_model_catalog();
    }
    return model_catalog();
}

QString model_setup_dialog::pack_display_name(int pack_id) {
    switch (std::clamp(pack_id, 1, 3)) {
    case 1: return QStringLiteral("Cleaning Set (4 models)");
    case 2: return QStringLiteral("Detecting & Cleaning Set (8 models)");
    default: return QStringLiteral("Full Scanlation Set (10 models)");
    }
}

QString model_setup_dialog::huggingface_repo_url() {
    return QStringLiteral("https://huggingface.co/manga-cleaner-dev/axis-models");
}

QString model_setup_dialog::huggingface_download_url(const QString& sm_folder) {
    if (is_known_sm_folder(sm_folder)) {
        return huggingface_repo_url() + QStringLiteral("/tree/main/") + sm_folder;
    }
    if (is_openvino_folder(sm_folder)) {
        return huggingface_repo_url() + QStringLiteral("/tree/main/openvino");
    }
    return huggingface_repo_url();
}

DetectedGpuArch model_setup_dialog::detect_gpu_and_models_dir(ai_backend* backend) {
    DetectedGpuArch out;

    const AppSettings cfg = config_mgr::instance().get_settings();
    BackendStatus st;
    const BackendStatus* st_ptr = nullptr;
    if (backend) {
        st = backend->status();
        st_ptr = &st;
    }

    const ComputeDevice gpu = system_scanner::get_best_device();
    out.gpu_name = gpu.name.isEmpty() ? QStringLiteral("Unknown Device") : gpu.name;
    out.vram_text = gpu.get_vram_string();

    // 1. OpenVINO active in live backend OR explicitly selected in settings (gpu_vendor == 2)
    if ((st_ptr && st_ptr->is_openvino) || cfg.gpu_vendor == 2) {
        populate_openvino_arch(out, cfg, st_ptr);
        return out;
    }

    // 2. AMD selected explicitly (native ROCm/DirectML backend pending)
    if (cfg.gpu_vendor == 1) {
        out.supported_nvidia = false;
        out.is_openvino = false;
        out.sm_folder.clear();
        out.models_dir.clear();
        out.compute_cap = QStringLiteral("AMD (Coming Soon)");
        out.arch_label = QStringLiteral("AMD (Coming Soon)");
        return out;
    }

    // 3. NVIDIA TensorRT-RTX SM detection (gpu_vendor == 0)
    QString sm;
    if (st_ptr) {
        if (is_known_sm_folder(st_ptr->active_model_folder)) {
            sm = st_ptr->active_model_folder;
        }
        else {
            sm = extract_sm_from_text(st_ptr->summary);
        }
        if (!st_ptr->active_device_name.trimmed().isEmpty()) {
            out.gpu_name = st_ptr->active_device_name.trimmed();
        }
    }
    if (sm.isEmpty() && gpu.vendor == Vendor::NVIDIA) {
        if (is_known_sm_folder(cfg.detected_sm_folder)) {
            sm = cfg.detected_sm_folder;
        }
    }
    if (sm.isEmpty() && gpu.vendor == Vendor::NVIDIA) {
        sm = infer_sm_folder_from_gpu_name(gpu.name);
    }
    if (sm.isEmpty() && gpu.vendor == Vendor::NVIDIA) {
        sm = probe_any_existing_sm_folder();
    }

    out.sm_folder = sm;
    if (sm == QLatin1String("sm75_turing")) {
        out.compute_cap = QStringLiteral("SM 7.5");
        out.arch_label = QStringLiteral("SM 7.5 Turing");
        out.supported_nvidia = true;
    }
    else if (sm == QLatin1String("sm86_ampere")) {
        out.compute_cap = QStringLiteral("SM 8.6");
        out.arch_label = QStringLiteral("SM 8.6 Ampere");
        out.supported_nvidia = true;
    }
    else if (sm == QLatin1String("sm89_ada")) {
        out.compute_cap = QStringLiteral("SM 8.9");
        out.arch_label = QStringLiteral("SM 8.9 Ada");
        out.supported_nvidia = true;
    }
    else if (sm == QLatin1String("sm120_blackwell")) {
        out.compute_cap = QStringLiteral("SM 12.0");
        out.arch_label = QStringLiteral("SM 12.0 Blackwell");
        out.supported_nvidia = true;
    }
    else {
        // No supported NVIDIA TensorRT-RTX GPU detected -> automatic OpenVINO fallback
        populate_openvino_arch(out, cfg, st_ptr);
        return out;
    }

    if (st_ptr && !st_ptr->is_openvino && !st_ptr->models_dir.trimmed().isEmpty()) {
        out.models_dir = QDir::cleanPath(st_ptr->models_dir.trimmed());
    }
    else {
        out.models_dir = resolve_assets_sm_dir(out.sm_folder);
    }
    return out;
}

bool model_setup_dialog::is_model_available(
    const ModelCatalogEntry& entry,
    const DetectedGpuArch& arch,
    const BackendStatus* status_opt)
{
    const bool status_matches_backend =
        status_opt && !status_opt->models.empty() && (status_opt->is_openvino == arch.is_openvino);

    // If a live backend reports an explicit slot for this model ID matching the active runtime
    // (which also verifies companion artifacts like ocr_vocab_16384.json), trust it authoritatively.
    if (status_matches_backend) {
        for (const ModelSlotInfo& m : status_opt->models) {
            if (m.id.compare(entry.id, Qt::CaseInsensitive) == 0) {
                return m.available;
            }
        }
    }

    if (!arch.models_dir.isEmpty()) {
        const QDir dir(arch.models_dir);
        bool present = false;
        if (arch.is_openvino) {
            QString xml_name = entry.filename;
            QString bin_name = entry.filename;
            if (bin_name.endsWith(QLatin1String(".xml"), Qt::CaseInsensitive)) {
                bin_name.replace(bin_name.size() - 4, 4, QStringLiteral(".bin"));
            }
            else if (xml_name.endsWith(QLatin1String(".bin"), Qt::CaseInsensitive)) {
                xml_name.replace(xml_name.size() - 4, 4, QStringLiteral(".xml"));
            }
            else {
                xml_name += QStringLiteral(".xml");
                bin_name += QStringLiteral(".bin");
            }
            const QFileInfo fi_xml(dir.filePath(xml_name));
            const QFileInfo fi_bin(dir.filePath(bin_name));
            present = fi_xml.exists() && fi_xml.size() > 0
                   && fi_bin.exists() && fi_bin.size() > 0;
        }
        else {
            const QFileInfo fi(dir.filePath(entry.filename));
            present = fi.exists() && fi.size() > 0;
        }

        if (present) {
            if (entry.id == QLatin1String("ocr_decoder")) {
                const bool has_vocab = QFileInfo::exists(dir.filePath(QStringLiteral("ocr_vocab_16384.json")))
                    || QFileInfo::exists(dir.filePath(QStringLiteral("../ocr_vocab_16384.json")));
                return has_vocab;
            }
            return true;
        }
    }

    if (status_matches_backend) {
        for (const ModelSlotInfo& m : status_opt->models) {
            if (!m.available) continue;
            if (!m.filename.isEmpty() && m.filename.compare(entry.filename, Qt::CaseInsensitive) == 0) return true;
            if (!m.description.isEmpty() && m.description.contains(entry.filename, Qt::CaseInsensitive)) return true;
            if (m.role.compare(entry.role, Qt::CaseInsensitive) == 0) return true;
        }
    }
    return false;
}

QVector<ModelCatalogEntry> model_setup_dialog::missing_models_for_pack(
    ai_backend* backend,
    int pack_id,
    DetectedGpuArch* out_arch)
{
    const int clamped_pack = std::clamp(pack_id, 1, 3);
    const DetectedGpuArch arch = detect_gpu_and_models_dir(backend);
    if (out_arch) *out_arch = arch;

    BackendStatus st;
    const BackendStatus* st_ptr = nullptr;
    if (backend) {
        st = backend->status();
        st_ptr = &st;
    }

    QVector<ModelCatalogEntry> missing;
    for (const ModelCatalogEntry& entry : catalog_for_folder(arch.sm_folder)) {
        if (entry.min_pack > clamped_pack) continue;
        if (!is_model_available(entry, arch, st_ptr)) {
            missing.push_back(entry);
        }
    }
    return missing;
}

bool model_setup_dialog::has_missing_models_for_pack(ai_backend* backend, int pack_id) {
    DetectedGpuArch arch;
    const auto missing = missing_models_for_pack(backend, pack_id, &arch);
    if (!arch.supported_nvidia && !arch.is_openvino) return false;
    return !missing.isEmpty();
}

// ============================================================================
// model_setup_dialog UI
// ============================================================================

model_setup_dialog::model_setup_dialog(Mode mode, ai_backend* backend, QWidget* parent)
    : QDialog(parent), m_mode(mode), m_backend(backend) {
    const AppSettings s = config_mgr::instance().get_settings();
    m_selected_pack = std::clamp(s.selected_model_pack, 1, 3);
    m_arch = detect_gpu_and_models_dir(m_backend);

    setWindowTitle(mode == Mode::FirstRunSetup
        ? QStringLiteral("Axis Studio — Model Pack Setup")
        : QStringLiteral("Axis Studio — Missing AI Models"));
    setModal(true);
    setMinimumSize(690, 520);
    resize(730, 580);

    build_ui();
    connect(&theme_manager::instance(), &theme_manager::theme_changed, this, [this]() { apply_theme(); });

    switch_to_mode(mode);
    apply_theme();
    rescan_models(false);
}

void model_setup_dialog::build_ui() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    m_stack = new QStackedWidget(this);
    m_stack->addWidget(build_setup_page());
    m_stack->addWidget(build_missing_page());
    root->addWidget(m_stack, 1);
}

QWidget* model_setup_dialog::build_setup_page() {
    auto* page = new QWidget(this);
    auto* lay = new QVBoxLayout(page);
    lay->setContentsMargins(24, 22, 24, 20);
    lay->setSpacing(14);

    // Header
    auto* hdr = new QVBoxLayout();
    hdr->setSpacing(4);
    auto* title = new QLabel("Choose Your AI Model Pack", page);
    title->setObjectName("WizHeading");
    m_lbl_setup_subtitle = new QLabel(
        m_arch.is_openvino
            ? QStringLiteral("Axis Studio uses OpenVINO IR models for Intel GPUs and AVX2 CPUs. Pick the pack that matches your workflow.")
            : QStringLiteral("Axis Studio uses architecture-specific TensorRT-RTX engines. Pick the pack that matches your workflow."),
        page);
    m_lbl_setup_subtitle->setObjectName("WizMuted");
    m_lbl_setup_subtitle->setWordWrap(true);
    hdr->addWidget(title);
    hdr->addWidget(m_lbl_setup_subtitle);
    lay->addLayout(hdr);

    // Hardware & Target Folder Card
    auto* hw_card = new QFrame(page);
    hw_card->setObjectName("WizCard");
    auto* hwl = new QVBoxLayout(hw_card);
    hwl->setContentsMargins(16, 12, 16, 12);
    hwl->setSpacing(8);

    const bool ready_backend = m_arch.supported_nvidia || m_arch.is_openvino;

    auto* gpu_row = new QHBoxLayout();
    gpu_row->setSpacing(8);
    m_lbl_hw_kicker = new QLabel(m_arch.is_openvino ? "ACTIVE COMPUTE DEVICE" : "DETECTED GPU", hw_card);
    m_lbl_hw_kicker->setObjectName("WizKicker");
    m_lbl_arch_pill = new QLabel(m_arch.arch_label, hw_card);
    m_lbl_arch_pill->setObjectName(ready_backend ? "WizPillFound" : "WizPillMissing");
    m_lbl_arch_pill->setAlignment(Qt::AlignCenter);
    m_lbl_arch_pill->setFixedHeight(22);
    gpu_row->addWidget(m_lbl_hw_kicker);
    gpu_row->addStretch(1);
    gpu_row->addWidget(m_lbl_arch_pill);
    hwl->addLayout(gpu_row);

    auto* spec_row = new QHBoxLayout();
    m_lbl_gpu_name = new QLabel(m_arch.gpu_name, hw_card);
    m_lbl_gpu_name->setObjectName("WizRowTitle");
    m_lbl_gpu_vram = new QLabel(m_arch.vram_text, hw_card);
    m_lbl_gpu_vram->setObjectName("WizMonoVal");
    spec_row->addWidget(m_lbl_gpu_name, 1);
    spec_row->addWidget(m_lbl_gpu_vram);
    hwl->addLayout(spec_row);

    hwl->addWidget(make_hdiv(hw_card));

    auto* dir_row = new QHBoxLayout();
    dir_row->setSpacing(8);
    auto* dir_lbl = new QLabel("Models Folder", hw_card);
    dir_lbl->setObjectName("WizMuted");
    m_lbl_folder_path = new QLabel(folder_display_hint(m_arch), hw_card);
    m_lbl_folder_path->setObjectName("WizMonoVal");
    m_lbl_folder_path->setToolTip(m_arch.models_dir.isEmpty()
        ? m_lbl_folder_path->text()
        : QDir::toNativeSeparators(m_arch.models_dir));
    dir_row->addWidget(dir_lbl);
    dir_row->addStretch(1);
    dir_row->addWidget(m_lbl_folder_path);
    hwl->addLayout(dir_row);

    m_lbl_fallback_warn = new QLabel(
        QString("Native AMD GPU support is coming soon. Switch to Intel / CPU (OpenVINO) in Settings %1 Models for CPU inference, or use manual canvas tools.")
            .arg(QString(QChar(0x2192))),
        hw_card);
    m_lbl_fallback_warn->setObjectName("WizWarnNote");
    m_lbl_fallback_warn->setWordWrap(true);
    m_lbl_fallback_warn->setVisible(!ready_backend);
    hwl->addWidget(m_lbl_fallback_warn);

    lay->addWidget(hw_card);

    // 3 Interactive Pack Cards
    m_pack_group = new QButtonGroup(this);
    m_pack_group->setExclusive(true);
    m_pack_cards.clear();

    struct PackDef {
        int id;
        const char* title;
        const char* summary;
        const char* hint;
    };
    const PackDef packs[] = {
        {
            1,
            "Cleaning Set",
            "Fast Cleaner + Heavy Cleaner (Encoder, Denoiser, Decoder).",
            "Best if you mask manually and just want fast AI cleaning."
        },
        {
            2,
            "Detecting & Cleaning Set",
            "Detector + Mask Generator + Watermark Detector & Remover + Cleaning Set.",
            "Full automatic bubble/text/watermark detection and cleaning."
        },
        {
            3,
            "Full Scanlation Set",
            "Masking, Cleaning & Typesetting (all 10 models including OCR & auto-styling).",
            "Complete end-to-end scanlation workflow."
        }
    };

    for (const PackDef& pk : packs) {
        auto* card = new QPushButton(page);
        card->setObjectName("PackCardBtn");
        card->setCheckable(true);
        card->setCursor(Qt::PointingHandCursor);
        card->setMinimumHeight(86);

        auto* cl = new QVBoxLayout(card);
        cl->setContentsMargins(14, 11, 14, 11);
        cl->setSpacing(4);

        auto* top = new QHBoxLayout();
        top->setSpacing(8);

        auto* dot = new QLabel(card);
        dot->setFixedSize(14, 14);
        dot->setAttribute(Qt::WA_TransparentForMouseEvents, true);

        auto* ttl = new QLabel(QString::fromUtf8(pk.title), card);
        ttl->setObjectName("WizPackTitle");
        ttl->setAttribute(Qt::WA_TransparentForMouseEvents, true);

        auto* meta = new QLabel(pack_meta_text(pk.id, m_arch.is_openvino), card);
        meta->setObjectName("WizMonoMuted");
        meta->setAttribute(Qt::WA_TransparentForMouseEvents, true);

        auto* pill = new QLabel("Scanning...", card);
        pill->setObjectName("WizPillMissing");
        pill->setAlignment(Qt::AlignCenter);
        pill->setFixedHeight(21);
        pill->setMinimumWidth(78);
        pill->setAttribute(Qt::WA_TransparentForMouseEvents, true);

        top->addWidget(dot, 0, Qt::AlignVCenter);
        top->addWidget(ttl);
        top->addWidget(meta);
        top->addStretch(1);
        top->addWidget(pill);
        cl->addLayout(top);

        auto* desc = new QLabel(QString::fromUtf8(pk.summary), card);
        desc->setObjectName("WizPackDesc");
        desc->setWordWrap(true);
        desc->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        cl->addWidget(desc);

        auto* hint = new QLabel(QString::fromUtf8(pk.hint), card);
        hint->setObjectName("WizMuted");
        hint->setWordWrap(true);
        hint->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        cl->addWidget(hint);

        m_pack_group->addButton(card, pk.id);
        m_pack_cards.push_back({ pk.id, card, dot, meta, pill, false });
        lay->addWidget(card);
    }

    connect(m_pack_group, &QButtonGroup::idClicked, this, [this](int id) {
        select_pack(id);
    });

    lay->addStretch(1);
    lay->addWidget(make_hdiv(page));

    // Footer actions
    auto* foot = new QHBoxLayout();
    foot->setSpacing(8);

    m_btn_download_setup = new QPushButton("Download Models", page);
    m_btn_download_setup->setObjectName("WizGhostBtn");
    m_btn_download_setup->setFixedHeight(34);
    m_btn_download_setup->setCursor(Qt::PointingHandCursor);
    m_btn_download_setup->setToolTip(huggingface_download_url(m_arch.sm_folder));
    connect(m_btn_download_setup, &QPushButton::clicked, this, &model_setup_dialog::open_download_page);

    auto* btn_folder = new QPushButton("  Open Models Folder", page);
    btn_folder->setObjectName("WizGhostBtn");
    btn_folder->setProperty("iconName", QStringLiteral("folder"));
    btn_folder->setFixedHeight(34);
    btn_folder->setCursor(Qt::PointingHandCursor);
    connect(btn_folder, &QPushButton::clicked, this, &model_setup_dialog::open_models_folder);

    auto* btn_rescan = new QPushButton("Rescan", page);
    btn_rescan->setObjectName("WizGhostBtn");
    btn_rescan->setFixedHeight(34);
    btn_rescan->setMinimumWidth(84);
    btn_rescan->setCursor(Qt::PointingHandCursor);
    connect(btn_rescan, &QPushButton::clicked, this, [this]() { rescan_models(true); });

    auto* btn_confirm = new QPushButton("Confirm && Continue", page);
    btn_confirm->setObjectName("WizPrimaryBtn");
    btn_confirm->setFixedHeight(34);
    btn_confirm->setMinimumWidth(156);
    btn_confirm->setCursor(Qt::PointingHandCursor);
    connect(btn_confirm, &QPushButton::clicked, this, &model_setup_dialog::confirm_setup_and_accept);

    foot->addWidget(m_btn_download_setup);
    foot->addWidget(btn_folder);
    foot->addWidget(btn_rescan);
    foot->addStretch(1);
    foot->addWidget(btn_confirm);
    lay->addLayout(foot);

    return page;
}

QWidget* model_setup_dialog::build_missing_page() {
    auto* page = new QWidget(this);
    auto* lay = new QVBoxLayout(page);
    lay->setContentsMargins(24, 22, 24, 20);
    lay->setSpacing(14);

    // Header
    auto* hdr = new QVBoxLayout();
    hdr->setSpacing(4);
    auto* title = new QLabel("Missing Required Models", page);
    title->setObjectName("WizHeading");

    m_lbl_missing_sub = new QLabel(page);
    m_lbl_missing_sub->setObjectName("WizMuted");
    m_lbl_missing_sub->setWordWrap(true);

    hdr->addWidget(title);
    hdr->addWidget(m_lbl_missing_sub);
    lay->addLayout(hdr);

    // Target folder strip
    auto* path_card = new QFrame(page);
    path_card->setObjectName("WizCard");
    auto* pl = new QHBoxLayout(path_card);
    pl->setContentsMargins(14, 10, 14, 10);
    pl->setSpacing(10);
    auto* pk = new QLabel("TARGET FOLDER", path_card);
    pk->setObjectName("WizKicker");
    m_lbl_missing_folder = new QLabel(QDir::toNativeSeparators(m_arch.models_dir), path_card);
    m_lbl_missing_folder->setObjectName("WizMonoVal");
    m_lbl_missing_folder->setTextInteractionFlags(Qt::TextSelectableByMouse);
    pl->addWidget(pk);
    pl->addStretch(1);
    pl->addWidget(m_lbl_missing_folder);
    lay->addWidget(path_card);

    // Scrollable list of missing model files
    auto* list_card = new QFrame(page);
    list_card->setObjectName("WizCard");
    auto* lc = new QVBoxLayout(list_card);
    lc->setContentsMargins(0, 0, 0, 0);

    auto* scroll = new QScrollArea(list_card);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    auto* inner = new QWidget(scroll);
    m_missing_list_layout = new QVBoxLayout(inner);
    m_missing_list_layout->setContentsMargins(16, 10, 16, 10);
    m_missing_list_layout->setSpacing(0);
    scroll->setWidget(inner);
    lc->addWidget(scroll);
    lay->addWidget(list_card, 1);

    lay->addWidget(make_hdiv(page));

    // Footer buttons
    auto* foot = new QHBoxLayout();
    foot->setSpacing(8);

    m_btn_download_missing = new QPushButton("Download Models", page);
    m_btn_download_missing->setObjectName("WizGhostBtn");
    m_btn_download_missing->setFixedHeight(34);
    m_btn_download_missing->setCursor(Qt::PointingHandCursor);
    m_btn_download_missing->setToolTip(huggingface_download_url(m_arch.sm_folder));
    connect(m_btn_download_missing, &QPushButton::clicked, this, &model_setup_dialog::open_download_page);

    auto* btn_folder = new QPushButton("  Open Models Folder", page);
    btn_folder->setObjectName("WizGhostBtn");
    btn_folder->setProperty("iconName", QStringLiteral("folder"));
    btn_folder->setFixedHeight(34);
    btn_folder->setCursor(Qt::PointingHandCursor);
    connect(btn_folder, &QPushButton::clicked, this, &model_setup_dialog::open_models_folder);

    auto* btn_change = new QPushButton("Change Pack", page);
    btn_change->setObjectName("WizGhostBtn");
    btn_change->setFixedHeight(34);
    btn_change->setCursor(Qt::PointingHandCursor);
    connect(btn_change, &QPushButton::clicked, this, [this]() {
        switch_to_mode(Mode::FirstRunSetup);
        rescan_models(false);
    });

    auto* btn_rescan = new QPushButton("Rescan", page);
    btn_rescan->setObjectName("WizGhostBtn");
    btn_rescan->setFixedHeight(34);
    btn_rescan->setCursor(Qt::PointingHandCursor);
    connect(btn_rescan, &QPushButton::clicked, this, [this]() { rescan_models(true); });

    m_btn_continue_missing = new QPushButton("Continue Anyway", page);
    m_btn_continue_missing->setObjectName("WizPrimaryBtn");
    m_btn_continue_missing->setFixedHeight(34);
    m_btn_continue_missing->setMinimumWidth(134);
    m_btn_continue_missing->setCursor(Qt::PointingHandCursor);
    connect(m_btn_continue_missing, &QPushButton::clicked, this, &QDialog::accept);

    foot->addWidget(m_btn_download_missing);
    foot->addWidget(btn_folder);
    foot->addWidget(btn_change);
    foot->addWidget(btn_rescan);
    foot->addStretch(1);
    foot->addWidget(m_btn_continue_missing);
    lay->addLayout(foot);

    return page;
}

void model_setup_dialog::switch_to_mode(Mode mode) {
    m_mode = mode;
    if (m_stack) {
        m_stack->setCurrentIndex(mode == Mode::FirstRunSetup ? 0 : 1);
    }
    setWindowTitle(mode == Mode::FirstRunSetup
        ? QStringLiteral("Axis Studio — Model Pack Setup")
        : QStringLiteral("Axis Studio — Missing AI Models"));
    select_pack(m_selected_pack);
}

void model_setup_dialog::select_pack(int pack_id) {
    m_selected_pack = std::clamp(pack_id, 1, 3);
    if (m_pack_group) {
        if (QAbstractButton* b = m_pack_group->button(m_selected_pack)) {
            b->setChecked(true);
        }
    }
    apply_theme();
}

void model_setup_dialog::open_download_page() {
    if (m_arch.can_download()) {
        AppSettings st = config_mgr::instance().get_settings();
        st.first_run_completed = true;
        st.selected_model_pack = std::clamp(m_selected_pack, 1, 3);
        st.detected_sm_folder = m_arch.sm_folder;
        bool switched_to_openvino = false;
        if (m_arch.is_openvino && st.gpu_vendor == 0) {
            st.gpu_vendor = 2;
            switched_to_openvino = true;
        }
        config_mgr::instance().update_settings(st);
        config_mgr::instance().save();
        if (switched_to_openvino && m_backend) {
            m_backend->apply_hardware_settings();
        }

        emit pack_confirmed(st.selected_model_pack, m_arch.sm_folder);
        emit download_requested(st.selected_model_pack, m_arch.sm_folder, m_arch.arch_label, m_arch.models_dir);
        accept();
        return;
    }
    QDesktopServices::openUrl(QUrl(huggingface_download_url(m_arch.sm_folder)));
}

void model_setup_dialog::open_models_folder() {
    if (m_arch.models_dir.isEmpty()) return;
    QDir().mkpath(m_arch.models_dir);
    QDesktopServices::openUrl(QUrl::fromLocalFile(m_arch.models_dir));
}

void model_setup_dialog::confirm_setup_and_accept() {
    AppSettings st = config_mgr::instance().get_settings();
    st.first_run_completed = true;
    st.selected_model_pack = std::clamp(m_selected_pack, 1, 3);
    if (!m_arch.sm_folder.isEmpty()) {
        st.detected_sm_folder = m_arch.sm_folder;
    }
    bool switched_to_openvino = false;
    if (m_arch.is_openvino && st.gpu_vendor == 0) {
        st.gpu_vendor = 2;
        switched_to_openvino = true;
    }
    config_mgr::instance().update_settings(st);
    config_mgr::instance().save();
    if (switched_to_openvino && m_backend) {
        m_backend->apply_hardware_settings();
    }
    emit pack_confirmed(st.selected_model_pack, st.detected_sm_folder);
    accept();
}

void model_setup_dialog::rescan_models(bool refresh_backend) {
    BackendStatus st;
    const BackendStatus* st_ptr = nullptr;
    if (m_backend) {
        st = refresh_backend ? m_backend->refresh_models() : m_backend->status();
        st_ptr = &st;
    }
    m_arch = detect_gpu_and_models_dir(m_backend);
    const bool ready_backend = m_arch.supported_nvidia || m_arch.is_openvino;

    if (m_lbl_setup_subtitle) {
        m_lbl_setup_subtitle->setText(m_arch.is_openvino
            ? QStringLiteral("Axis Studio uses OpenVINO IR models for Intel GPUs and AVX2 CPUs. Pick the pack that matches your workflow.")
            : QStringLiteral("Axis Studio uses architecture-specific TensorRT-RTX engines. Pick the pack that matches your workflow."));
    }
    if (m_lbl_hw_kicker) {
        m_lbl_hw_kicker->setText(m_arch.is_openvino
            ? QStringLiteral("ACTIVE COMPUTE DEVICE")
            : QStringLiteral("DETECTED GPU"));
    }
    if (m_lbl_gpu_name) m_lbl_gpu_name->setText(m_arch.gpu_name);
    if (m_lbl_gpu_vram) m_lbl_gpu_vram->setText(m_arch.vram_text);
    if (m_lbl_arch_pill) {
        m_lbl_arch_pill->setText(m_arch.arch_label);
        m_lbl_arch_pill->setObjectName(ready_backend ? "WizPillFound" : "WizPillMissing");
        m_lbl_arch_pill->style()->unpolish(m_lbl_arch_pill);
        m_lbl_arch_pill->style()->polish(m_lbl_arch_pill);
    }
    if (m_lbl_folder_path) {
        const QString rel_hint = folder_display_hint(m_arch);
        m_lbl_folder_path->setText(rel_hint);
        m_lbl_folder_path->setToolTip(m_arch.models_dir.isEmpty()
            ? rel_hint
            : QDir::toNativeSeparators(m_arch.models_dir));
    }
    if (m_lbl_fallback_warn) m_lbl_fallback_warn->setVisible(!ready_backend);
    const QString dl_tip = m_arch.can_download()
        ? QString("Download %1 %2 automatically in the background from Hugging Face")
              .arg(m_arch.arch_label, m_arch.is_openvino ? QStringLiteral("models") : QStringLiteral("engines"))
        : huggingface_download_url(m_arch.sm_folder);
    if (m_btn_download_setup) m_btn_download_setup->setToolTip(dl_tip);
    if (m_btn_download_missing) m_btn_download_missing->setToolTip(dl_tip);
    if (m_lbl_missing_folder) {
        m_lbl_missing_folder->setText(m_arch.models_dir.isEmpty()
            ? QStringLiteral("N/A (Switch to NVIDIA or OpenVINO in Settings)")
            : QDir::toNativeSeparators(m_arch.models_dir));
    }

    const auto& catalog = catalog_for_folder(m_arch.sm_folder);

    // Update live pills and accurate pack sizes on all 3 Pack Cards
    for (PackCardRef& ref : m_pack_cards) {
        if (ref.meta_label) {
            ref.meta_label->setText(pack_meta_text(ref.pack_id, m_arch.is_openvino));
        }
        int total = 0;
        int found = 0;
        for (const ModelCatalogEntry& e : catalog) {
            if (e.min_pack > ref.pack_id) continue;
            ++total;
            if (is_model_available(e, m_arch, st_ptr)) ++found;
        }
        const int missing = total - found;
        ref.all_found = (missing == 0);
        if (ref.status_pill) {
            ref.status_pill->setText(missing == 0
                ? QString("%1/%2 Found").arg(found).arg(total)
                : QString("%1 Missing").arg(missing));
            ref.status_pill->setObjectName(missing == 0 ? "WizPillFound" : "WizPillMissing");
            ref.status_pill->style()->unpolish(ref.status_pill);
            ref.status_pill->style()->polish(ref.status_pill);
        }
    }

    // Rebuild Missing Models Alert list for the active selected pack
    if (m_missing_list_layout) {
        while (QLayoutItem* item = m_missing_list_layout->takeAt(0)) {
            if (QWidget* w = item->widget()) w->deleteLater();
            delete item;
        }

        QVector<ModelCatalogEntry> missing;
        for (const ModelCatalogEntry& e : catalog) {
            if (e.min_pack > m_selected_pack) continue;
            if (!is_model_available(e, m_arch, st_ptr)) missing.push_back(e);
        }

        if (m_lbl_missing_sub) {
            const QString sm_txt = m_arch.sm_folder.isEmpty()
                ? m_arch.arch_label
                : QString("%1 (%2)").arg(m_arch.arch_label, m_arch.sm_folder);
            if (missing.isEmpty()) {
                m_lbl_missing_sub->setText(
                    QString("All required models for %1 are present for %2.")
                        .arg(pack_display_name(m_selected_pack), sm_txt));
            }
            else {
                const QString ext_hint = m_arch.is_openvino
                    ? QStringLiteral(".xml + .bin")
                    : QStringLiteral(".trt");
                m_lbl_missing_sub->setText(
                    QString("%1 model(s) required by %2 are missing for %3. Click Download Models to fetch them automatically in the background, or place the %4 files in the folder below and click Rescan.")
                        .arg(missing.size())
                        .arg(pack_display_name(m_selected_pack), sm_txt, ext_hint));
            }
        }

        if (missing.isEmpty()) {
            auto* ok_row = new QWidget();
            auto* rl = new QHBoxLayout(ok_row);
            rl->setContentsMargins(0, 18, 0, 18);
            auto* lbl = new QLabel("All required models for your selected pack are installed and ready.");
            lbl->setObjectName("WizRowTitle");
            auto* pill = new QLabel("Ready");
            pill->setObjectName("WizPillFound");
            pill->setAlignment(Qt::AlignCenter);
            pill->setFixedSize(72, 22);
            rl->addWidget(lbl, 1);
            rl->addWidget(pill);
            m_missing_list_layout->addWidget(ok_row);
        }
        else {
            const QString dot = QString(QChar(0x00B7));
            for (int i = 0; i < missing.size(); ++i) {
                if (i > 0) m_missing_list_layout->addWidget(make_hdiv(m_missing_list_layout->parentWidget()));
                const ModelCatalogEntry& e = missing[i];

                auto* row = new QWidget();
                auto* rl = new QHBoxLayout(row);
                rl->setContentsMargins(0, 8, 0, 8);
                rl->setSpacing(10);

                auto* left = new QVBoxLayout();
                left->setSpacing(2);
                auto* role_lbl = new QLabel(e.role, row);
                role_lbl->setObjectName("WizRowTitle");

                const QString display_files = m_arch.is_openvino
                    ? QString("%1 + .bin").arg(e.filename)
                    : e.filename;
                const QString file_note = (e.id == QLatin1String("ocr_decoder"))
                    ? QString("%1 + ocr_vocab_16384.json  %2  %3 MiB").arg(display_files, dot).arg(e.size_mib, 0, 'f', 2)
                    : QString("%1  %2  %3 MiB").arg(display_files, dot).arg(e.size_mib, 0, 'f', 2);
                auto* file_lbl = new QLabel(file_note, row);
                file_lbl->setObjectName("WizMonoMuted");
                left->addWidget(role_lbl);
                left->addWidget(file_lbl);

                auto* pill = new QLabel("Missing", row);
                pill->setObjectName("WizPillMissing");
                pill->setAlignment(Qt::AlignCenter);
                pill->setFixedSize(72, 22);

                rl->addLayout(left, 1);
                rl->addWidget(pill, 0, Qt::AlignVCenter);
                m_missing_list_layout->addWidget(row);
            }
        }
        m_missing_list_layout->addStretch(1);

        if (m_btn_continue_missing) {
            m_btn_continue_missing->setText(missing.isEmpty() ? "Continue" : "Continue Anyway");
        }
    }
}

void model_setup_dialog::apply_theme() {
    const StudioTheme& t = theme_manager::instance().current();

    QColor found_bg = t.accent_export;
    found_bg.setAlpha(t.is_light ? 26 : 36);
    QColor found_border = t.accent_export;
    found_border.setAlpha(t.is_light ? 130 : 120);

    const QColor missing_fg = t.is_light ? QColor("#8A6228") : QColor("#D2A45A");
    QColor missing_bg = missing_fg;
    missing_bg.setAlpha(t.is_light ? 24 : 30);
    QColor missing_border = missing_fg;
    missing_border.setAlpha(t.is_light ? 110 : 100);

    QColor sel_card_bg = t.accent_redraw;
    sel_card_bg.setAlpha(t.is_light ? 18 : 26);

    const QColor primary_border = t.accent_redraw.darker(118);
    const QColor primary_hover = t.is_light ? t.accent_redraw.darker(108) : t.accent_redraw.lighter(110);

    setStyleSheet(QString(
        "QDialog { background: %1; }"
        "QFrame#WizCard { background: %2; border: 1px solid %3; border-radius: 10px; }"
        "QFrame#WizDiv { background: %3; border: none; }"
        "QLabel#WizHeading { color: %4; font-size: 17px; font-weight: 600; background: transparent; }"
        "QLabel#WizKicker { color: %5; font-size: 10px; font-weight: 700; letter-spacing: 1.0px; background: transparent; }"
        "QLabel#WizRowTitle { color: %4; font-size: 12px; font-weight: 600; background: transparent; }"
        "QLabel#WizPackTitle { color: %4; font-size: 13px; font-weight: 600; background: transparent; }"
        "QLabel#WizPackDesc { color: %12; font-size: 11px; background: transparent; }"
        "QLabel#WizMuted { color: %5; font-size: 11px; background: transparent; }"
        "QLabel#WizWarnNote { color: %9; font-size: 11px; background: transparent; }"
        "QLabel#WizMonoVal { color: %4; font-family: 'Cascadia Mono', Consolas, monospace; font-size: 11px; font-weight: 600; background: transparent; }"
        "QLabel#WizMonoMuted { color: %5; font-family: 'Cascadia Mono', Consolas, monospace; font-size: 10px; font-weight: 500; background: transparent; }"
        "QLabel#WizPillFound { color: %6; background: %7; border: 1px solid %8; border-radius: 5px; padding: 0 8px; font-size: 10px; font-weight: 600; }"
        "QLabel#WizPillMissing { color: %9; background: %10; border: 1px solid %11; border-radius: 5px; padding: 0 8px; font-size: 10px; font-weight: 600; }"
        "QPushButton#PackCardBtn { background: %2; border: 1px solid %3; border-radius: 10px; text-align: left; }"
        "QPushButton#PackCardBtn:hover { border-color: %13; background: %14; }"
        "QPushButton#PackCardBtn:checked { background: %15; border: 2px solid %16; }"
        "QPushButton#WizPrimaryBtn { background: %16; color: %17; border: 1px solid %18; border-radius: 7px; padding: 0 14px; font-size: 12px; font-weight: 600; }"
        "QPushButton#WizPrimaryBtn:hover { background: %19; }"
        "QPushButton#WizGhostBtn { background: %20; color: %4; border: 1px solid %3; border-radius: 7px; padding: 0 12px; font-size: 11px; font-weight: 600; }"
        "QPushButton#WizGhostBtn:hover { background: %14; border-color: %13; }")
        .arg(t.bg_base.name())                      // %1
        .arg(t.bg_surface.name())                   // %2
        .arg(t.border.name())                       // %3
        .arg(t.text_primary.name())                 // %4
        .arg(t.text_muted.name())                   // %5
        .arg(t.accent_export.name())                // %6
        .arg(found_bg.name(QColor::HexArgb))        // %7
        .arg(found_border.name(QColor::HexArgb))    // %8
        .arg(missing_fg.name())                     // %9
        .arg(missing_bg.name(QColor::HexArgb))      // %10
        .arg(missing_border.name(QColor::HexArgb))  // %11
        .arg(t.text_secondary.name())               // %12
        .arg(t.border_strong.name())                // %13
        .arg(t.bg_hover.name())                     // %14
        .arg(sel_card_bg.name(QColor::HexArgb))     // %15
        .arg(t.accent_redraw.name())                // %16
        .arg(t.text_on_accent.name())               // %17
        .arg(primary_border.name())                 // %18
        .arg(primary_hover.name())                  // %19
        .arg(t.bg_elevated.name()));                // %20

    // Style radio dot indicators on the 3 pack cards
    for (const PackCardRef& ref : m_pack_cards) {
        const bool sel = (ref.pack_id == m_selected_pack);
        if (ref.radio_dot) {
            ref.radio_dot->setStyleSheet(sel
                ? QString("background: %1; border: 3px solid %2; border-radius: 7px;")
                      .arg(t.accent_redraw.name(), t.bg_elevated.name())
                : QString("background: transparent; border: 1.5px solid %1; border-radius: 7px;")
                      .arg(t.border_strong.name()));
        }
    }

    for (QPushButton* btn : findChildren<QPushButton*>()) {
        const QString icon_name = btn->property("iconName").toString();
        if (!icon_name.isEmpty()) {
            btn->setIcon(ui_icons::icon(icon_name, t.text_secondary, 14));
            btn->setIconSize(QSize(14, 14));
        }
    }
}
