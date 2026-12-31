#ifndef CORE_NETWORK_MODEL_DOWNLOADER_H
#define CORE_NETWORK_MODEL_DOWNLOADER_H

#include <QMetaType>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>

#include <atomic>
#include <thread>

struct DownloadProgress {
    QString sm_folder;
    QString arch_label;
    int pack_tier = 3;
    int file_index = 0;        // 1-based current file
    int total_files = 0;
    QString current_role;      // e.g. "Heavy Cleaner (Denoiser)"
    QString current_filename;  // e.g. "moebius_unet.trt" or "moebius_unet.bin"
    qint64 file_bytes = 0;
    qint64 file_total = 0;
    qint64 overall_bytes = 0;
    qint64 overall_total = 0;
    double speed_bps = 0.0;    // smoothed bytes/sec
    int eta_seconds = -1;      // -1 if unknown
};

Q_DECLARE_METATYPE(DownloadProgress)

// Native WinHTTP resumable Hugging Face model downloader for Axis Studio
// (supports both TensorRT-RTX SM engines and OpenVINO IR .xml/.bin models).
// Runs on a dedicated background std::thread with manual cross-host redirect
// handling, .part resume via HTTP Range, atomic MoveFileExW finalization, and
// cooperative chunk-level cancellation.
class ModelDownloader : public QObject {
    Q_OBJECT

public:
    explicit ModelDownloader(QObject* parent = nullptr);
    ~ModelDownloader() override;

    bool is_running() const;
    bool start_pack_download(
        const QString& sm_folder,
        const QString& arch_label,
        const QString& dest_dir,
        int pack_tier);
    bool start_specific_files_download(
        const QString& sm_folder,
        const QString& arch_label,
        const QString& dest_dir,
        const QStringList& filenames);
    void cancel();

signals:
    void download_started(const QString& sm_folder, const QString& arch_label, int pack_tier, int total_files);
    void progress_changed(const DownloadProgress& progress);
    void file_completed(const QString& filename, int completed_count, int total_files);
    void download_finished(bool ok, bool cancelled, const QString& message);

private:
    struct FileJob {
        QString role;
        QString filename;
        qint64 expected_bytes = 0;
        bool is_manifest = false;
        bool is_json = false;
    };

    bool launch_worker(
        const QString& sm_folder,
        const QString& arch_label,
        const QString& dest_dir,
        int pack_tier,
        QVector<FileJob> jobs);

    void worker_main(
        QString sm_folder,
        QString arch_label,
        QString dest_dir,
        int pack_tier,
        QVector<FileJob> jobs);

    void join_previous_thread();

    std::atomic<bool> m_running{ false };
    std::atomic<bool> m_cancel{ false };
    std::thread m_worker;
};

#endif // CORE_NETWORK_MODEL_DOWNLOADER_H
