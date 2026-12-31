#ifndef UI_WIDGETS_DOWNLOAD_BANNER_H
#define UI_WIDGETS_DOWNLOAD_BANNER_H

#include "src/core/network/model_downloader.h"

#include <QFrame>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QTimer>

// Non-blocking floating download progress card anchored at the bottom-center
// of the main studio window. Never steals focus or blocks interaction outside
// its compact bounds so users can play with 2B & Pod 042 or open Settings while
// TensorRT-RTX engines download in the background.
class DownloadBanner : public QFrame {
    Q_OBJECT

public:
    explicit DownloadBanner(QWidget* parent = nullptr);

    void show_started(const QString& arch_label, int total_files);
    void update_progress(const DownloadProgress& p);
    void show_finished(bool ok, const QString& summary);
    void set_preview_state_for_snapshot();
    void reposition_in_parent();

signals:
    void cancel_requested();

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    enum class BannerState {
        Active,
        Success,
        Error
    };

    void apply_theme();

    BannerState m_state = BannerState::Active;
    QWidget* m_dot_spacer = nullptr;
    QLabel* m_lbl_title = nullptr;
    QLabel* m_lbl_speed = nullptr;
    QPushButton* m_btn_action = nullptr;
    QProgressBar* m_progress = nullptr;
    QLabel* m_lbl_file = nullptr;
    QLabel* m_lbl_bytes = nullptr;

    QTimer* m_pulse_timer = nullptr;
    QTimer* m_auto_hide_timer = nullptr;
    double m_pulse_phase = 0.0;
};

#endif // UI_WIDGETS_DOWNLOAD_BANNER_H
