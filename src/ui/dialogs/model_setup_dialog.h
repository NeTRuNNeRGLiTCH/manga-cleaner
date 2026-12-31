#ifndef UI_DIALOGS_MODEL_SETUP_DIALOG_H
#define UI_DIALOGS_MODEL_SETUP_DIALOG_H

#include <QButtonGroup>
#include <QDialog>
#include <QFrame>
#include <QLabel>
#include <QPushButton>
#include <QStackedWidget>
#include <QString>
#include <QVBoxLayout>
#include <QVector>

class ai_backend;
struct BackendStatus;

struct ModelCatalogEntry {
    QString id;           // Machine identifier matching manifest / backend slot
    QString role;         // Human-facing role label
    QString filename;     // Engine/model filename inside assets/<sm>/ or assets/models_openvino/
    double size_mib = 0.0;
    int min_pack = 3;     // 1 = Cleaning (4), 2 = Detecting & Cleaning (8), 3 = Full Scanlation (10)
};

struct DetectedGpuArch {
    QString gpu_name;
    QString vram_text;
    QString compute_cap;  // e.g. "SM 8.9" or "OpenVINO"
    QString arch_label;   // e.g. "SM 8.9 Ada" or "OpenVINO · Intel GPU"
    QString sm_folder;    // e.g. "sm89_ada" or "openvino" (empty if unsupported)
    QString models_dir;   // Resolved absolute path to assets/<sm_folder> or OpenVINO folder
    bool supported_nvidia = false;
    bool is_openvino = false;

    bool can_download() const {
        return (supported_nvidia || is_openvino) && !sm_folder.isEmpty() && !models_dir.isEmpty();
    }
};

// First-run Model Pack Setup Wizard & Missing-Models Startup Alert.
// Supports both NVIDIA TensorRT-RTX and OpenVINO (Intel GPU / iGPU / CPU) while
// keeping zero TensorRT / CUDA / OpenVINO header dependencies.
class model_setup_dialog : public QDialog {
    Q_OBJECT

public:
    enum class Mode {
        FirstRunSetup = 0,
        MissingModelsAlert = 1
    };

    explicit model_setup_dialog(Mode mode, ai_backend* backend = nullptr, QWidget* parent = nullptr);

    int selected_pack() const { return m_selected_pack; }
    QString detected_sm_folder() const { return m_arch.sm_folder; }
    QString models_dir() const { return m_arch.models_dir; }

    static const QVector<ModelCatalogEntry>& model_catalog();
    static const QVector<ModelCatalogEntry>& openvino_model_catalog();
    static const QVector<ModelCatalogEntry>& catalog_for_folder(const QString& folder);
    static QString pack_display_name(int pack_id);
    static QString huggingface_repo_url();
    static QString huggingface_download_url(const QString& sm_folder);
    static DetectedGpuArch detect_gpu_and_models_dir(ai_backend* backend);
    static bool is_model_available(
        const ModelCatalogEntry& entry,
        const DetectedGpuArch& arch,
        const BackendStatus* status_opt);
    static QVector<ModelCatalogEntry> missing_models_for_pack(
        ai_backend* backend,
        int pack_id,
        DetectedGpuArch* out_arch = nullptr);
    static bool has_missing_models_for_pack(ai_backend* backend, int pack_id);

signals:
    void pack_confirmed(int pack_id, const QString& sm_folder);
    void download_requested(int pack_id, const QString& sm_folder, const QString& arch_label, const QString& models_dir);

private:
    void build_ui();
    QWidget* build_setup_page();
    QWidget* build_missing_page();
    void apply_theme();
    void rescan_models(bool refresh_backend);
    void open_download_page();
    void open_models_folder();
    void select_pack(int pack_id);
    void switch_to_mode(Mode mode);
    void confirm_setup_and_accept();

    Mode m_mode = Mode::FirstRunSetup;
    ai_backend* m_backend = nullptr;
    DetectedGpuArch m_arch;
    int m_selected_pack = 3;

    QStackedWidget* m_stack = nullptr;

    // Setup page widgets
    QLabel* m_lbl_setup_subtitle = nullptr;
    QLabel* m_lbl_hw_kicker = nullptr;
    QLabel* m_lbl_gpu_name = nullptr;
    QLabel* m_lbl_gpu_vram = nullptr;
    QLabel* m_lbl_arch_pill = nullptr;
    QLabel* m_lbl_folder_path = nullptr;
    QLabel* m_lbl_fallback_warn = nullptr;
    QButtonGroup* m_pack_group = nullptr;

    struct PackCardRef {
        int pack_id = 1;
        QPushButton* card = nullptr;
        QLabel* radio_dot = nullptr;
        QLabel* meta_label = nullptr;
        QLabel* status_pill = nullptr;
        bool all_found = false;
    };
    QVector<PackCardRef> m_pack_cards;

    // Missing alert page widgets
    QLabel* m_lbl_missing_sub = nullptr;
    QLabel* m_lbl_missing_folder = nullptr;
    QVBoxLayout* m_missing_list_layout = nullptr;
    QPushButton* m_btn_download_setup = nullptr;
    QPushButton* m_btn_download_missing = nullptr;
    QPushButton* m_btn_continue_missing = nullptr;
};

#endif // UI_DIALOGS_MODEL_SETUP_DIALOG_H
