#include "download_banner.h"

#include "src/ui/theme/theme_manager.h"

#include <QFontMetrics>
#include <QHBoxLayout>
#include <QLocale>
#include <QPainter>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace {

constexpr double kTwoPi = 6.28318530717958647692;
constexpr int kDefaultWidth = 508;
constexpr int kCardHeight   = 86;
constexpr int kBottomMargin = 24;

QString format_speed(double bps) {
    if (bps <= 0.0) return {};
    if (bps >= 1024.0 * 1024.0) {
        return QString("%1 MB/s").arg(bps / (1024.0 * 1024.0), 0, 'f', 1);
    }
    if (bps >= 1024.0) {
        return QString("%1 KB/s").arg(bps / 1024.0, 0, 'f', 0);
    }
    return QString("%1 B/s").arg(static_cast<qint64>(std::llround(bps)));
}

QString format_eta(int seconds) {
    if (seconds < 0) return {};
    if (seconds >= 3600) {
        const int h = seconds / 3600;
        const int m = (seconds % 3600) / 60;
        const int s = seconds % 60;
        return QString("%1:%2:%3 left")
            .arg(h)
            .arg(m, 2, 10, QChar('0'))
            .arg(s, 2, 10, QChar('0'));
    }
    const int m = seconds / 60;
    const int s = seconds % 60;
    return QString("%1:%2 left")
        .arg(m, 2, 10, QChar('0'))
        .arg(s, 2, 10, QChar('0'));
}

QString format_int_grouped(qint64 v) {
    static const QLocale kEnLocale(QLocale::English, QLocale::UnitedStates);
    return kEnLocale.toString(v);
}

QString format_progress_bytes(qint64 done_bytes, qint64 total_bytes, int pct) {
    const QString dot = QString(QChar(0x00B7));
    if (total_bytes <= 0) {
        if (done_bytes <= 0) return QStringLiteral("Preparing...");
        if (done_bytes >= 1024 * 1024) {
            const qint64 done_mib = static_cast<qint64>(std::llround(static_cast<double>(done_bytes) / (1024.0 * 1024.0)));
            return QString("%1 MiB").arg(format_int_grouped(done_mib));
        }
        const qint64 done_kib = std::max<qint64>(1, done_bytes / 1024);
        return QString("%1 KiB").arg(format_int_grouped(done_kib));
    }

    if (total_bytes < 1024 * 1024) {
        const qint64 done_kib = static_cast<qint64>(std::llround(static_cast<double>(done_bytes) / 1024.0));
        const qint64 tot_kib  = std::max<qint64>(1, static_cast<qint64>(std::llround(static_cast<double>(total_bytes) / 1024.0)));
        return QString("%1 / %2 KiB %3 %4%")
            .arg(format_int_grouped(done_kib), format_int_grouped(tot_kib), dot)
            .arg(pct);
    }

    const qint64 done_mib = static_cast<qint64>(std::llround(static_cast<double>(done_bytes) / (1024.0 * 1024.0)));
    const qint64 tot_mib  = std::max<qint64>(1, static_cast<qint64>(std::llround(static_cast<double>(total_bytes) / (1024.0 * 1024.0))));
    return QString("%1 / %2 MiB %3 %4%")
        .arg(format_int_grouped(done_mib), format_int_grouped(tot_mib), dot)
        .arg(pct);
}

} // namespace

DownloadBanner::DownloadBanner(QWidget* parent) : QFrame(parent) {
    setObjectName(QStringLiteral("DownloadBanner"));
    setFrameShape(QFrame::NoFrame);
    setFocusPolicy(Qt::NoFocus);
    setAttribute(Qt::WA_ShowWithoutActivating, true);
    setAttribute(Qt::WA_TranslucentBackground, true);
    setFixedSize(kDefaultWidth, kCardHeight);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(16, 12, 14, 11);
    root->setSpacing(7);

    // Row 1: pulsing accent dot spacer + title | live speed & ETA + compact Cancel/Dismiss button
    auto* row1 = new QHBoxLayout();
    row1->setContentsMargins(0, 0, 0, 0);
    row1->setSpacing(8);

    m_dot_spacer = new QWidget(this);
    m_dot_spacer->setFixedSize(10, 10);
    m_dot_spacer->setAttribute(Qt::WA_TransparentForMouseEvents, true);

    m_lbl_title = new QLabel(QStringLiteral("Downloading AI Models"), this);
    m_lbl_title->setObjectName(QStringLiteral("DlBannerTitle"));
    m_lbl_title->setAttribute(Qt::WA_TransparentForMouseEvents, true);

    m_lbl_speed = new QLabel(this);
    m_lbl_speed->setObjectName(QStringLiteral("DlBannerMono"));
    m_lbl_speed->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    m_lbl_speed->setAttribute(Qt::WA_TransparentForMouseEvents, true);

    m_btn_action = new QPushButton(QStringLiteral("Cancel"), this);
    m_btn_action->setObjectName(QStringLiteral("DlBannerBtn"));
    m_btn_action->setFocusPolicy(Qt::NoFocus);
    m_btn_action->setCursor(Qt::PointingHandCursor);
    m_btn_action->setFixedHeight(22);
    m_btn_action->setMinimumWidth(56);
    connect(m_btn_action, &QPushButton::clicked, this, [this]() {
        if (m_state == BannerState::Active) {
            m_btn_action->setEnabled(false);
            m_btn_action->setText(QStringLiteral("Stopping..."));
            emit cancel_requested();
        }
        else {
            m_auto_hide_timer->stop();
            hide();
        }
    });

    row1->addWidget(m_dot_spacer, 0, Qt::AlignVCenter);
    row1->addWidget(m_lbl_title, 1);
    row1->addWidget(m_lbl_speed, 0, Qt::AlignVCenter);
    row1->addWidget(m_btn_action, 0, Qt::AlignVCenter);
    root->addLayout(row1);

    // Row 2: Crisp 6px rounded progress bar (solid studio accent fill)
    m_progress = new QProgressBar(this);
    m_progress->setObjectName(QStringLiteral("DlBannerBar"));
    m_progress->setFixedHeight(6);
    m_progress->setRange(0, 1000);
    m_progress->setValue(0);
    m_progress->setTextVisible(false);
    m_progress->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    root->addWidget(m_progress);

    // Row 3: Current file (left) | bytes & percentage (right)
    auto* row3 = new QHBoxLayout();
    row3->setContentsMargins(0, 0, 0, 0);
    row3->setSpacing(10);

    m_lbl_file = new QLabel(QStringLiteral("Connecting to Hugging Face..."), this);
    m_lbl_file->setObjectName(QStringLiteral("DlBannerSub"));
    m_lbl_file->setAttribute(Qt::WA_TransparentForMouseEvents, true);

    m_lbl_bytes = new QLabel(this);
    m_lbl_bytes->setObjectName(QStringLiteral("DlBannerMonoMuted"));
    m_lbl_bytes->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    m_lbl_bytes->setAttribute(Qt::WA_TransparentForMouseEvents, true);

    row3->addWidget(m_lbl_file, 1);
    row3->addWidget(m_lbl_bytes, 0, Qt::AlignVCenter);
    root->addLayout(row3);

    m_pulse_timer = new QTimer(this);
    m_pulse_timer->setInterval(50);
    connect(m_pulse_timer, &QTimer::timeout, this, [this]() {
        m_pulse_phase += 0.14;
        if (m_pulse_phase >= kTwoPi) m_pulse_phase -= kTwoPi;
        update();
    });

    m_auto_hide_timer = new QTimer(this);
    m_auto_hide_timer->setSingleShot(true);
    connect(m_auto_hide_timer, &QTimer::timeout, this, [this]() {
        hide();
    });

    connect(&theme_manager::instance(), &theme_manager::theme_changed, this, [this]() {
        apply_theme();
    });

    apply_theme();
    hide();
}

void DownloadBanner::show_started(const QString& arch_label, int total_files) {
    m_auto_hide_timer->stop();
    m_state = BannerState::Active;
    m_pulse_phase = 0.0;

    const QString dot = QString(QChar(0x00B7));
    const QString arch = arch_label.trimmed().isEmpty() ? QStringLiteral("AI Models") : arch_label.trimmed();
    m_lbl_title->setText(total_files > 0
        ? QString("Downloading %1 %2 1/%3").arg(arch, dot).arg(total_files)
        : QString("Downloading %1").arg(arch));
    m_lbl_speed->setText(QStringLiteral("Connecting..."));
    m_lbl_file->setText(QStringLiteral("Fetching manifest from Hugging Face..."));
    m_lbl_bytes->setText(QString());

    m_progress->setRange(0, 1000);
    m_progress->setValue(0);

    m_btn_action->setEnabled(true);
    m_btn_action->setText(QStringLiteral("Cancel"));

    apply_theme();
    reposition_in_parent();
    show();
    raise();
    m_pulse_timer->start();
}

void DownloadBanner::update_progress(const DownloadProgress& p) {
    if (m_state != BannerState::Active) {
        m_auto_hide_timer->stop();
        m_state = BannerState::Active;
        m_btn_action->setEnabled(true);
        m_btn_action->setText(QStringLiteral("Cancel"));
        apply_theme();
    }

    const QString dot = QString(QChar(0x00B7));
    const QString arch = p.arch_label.trimmed().isEmpty() ? p.sm_folder : p.arch_label.trimmed();
    if (p.total_files > 0) {
        m_lbl_title->setText(QString("Downloading %1 %2 %3/%4")
            .arg(arch, dot)
            .arg(std::clamp(p.file_index, 1, p.total_files))
            .arg(p.total_files));
    }
    else {
        m_lbl_title->setText(QString("Downloading %1").arg(arch));
    }

    const QString spd = format_speed(p.speed_bps);
    const QString eta = format_eta(p.eta_seconds);
    if (!spd.isEmpty() && !eta.isEmpty()) {
        m_lbl_speed->setText(QString("%1 %2 %3").arg(spd, dot, eta));
    }
    else if (!spd.isEmpty()) {
        m_lbl_speed->setText(spd);
    }
    else {
        m_lbl_speed->setText(QStringLiteral("Connecting..."));
    }

    const QString file_desc = (!p.current_role.isEmpty() && p.current_role != p.current_filename)
        ? QString("%1 %2 %3").arg(p.current_role, dot, p.current_filename)
        : p.current_filename;
    const QFontMetrics fm(m_lbl_file->font());
    const int max_file_w = std::max(140, width() - 210);
    m_lbl_file->setText(fm.elidedText(file_desc, Qt::ElideMiddle, max_file_w));

    double ratio = 0.0;
    if (p.overall_total > 0) {
        ratio = std::clamp(static_cast<double>(p.overall_bytes) / static_cast<double>(p.overall_total), 0.0, 1.0);
    }
    else if (p.file_total > 0) {
        ratio = std::clamp(static_cast<double>(p.file_bytes) / static_cast<double>(p.file_total), 0.0, 1.0);
    }

    const int permille = static_cast<int>(std::llround(ratio * 1000.0));
    const int pct = static_cast<int>(std::llround(ratio * 100.0));
    m_progress->setValue(std::clamp(permille, 0, 1000));
    m_lbl_bytes->setText(format_progress_bytes(p.overall_bytes, p.overall_total, pct));

    if (!isVisible()) {
        reposition_in_parent();
        show();
        raise();
    }
    if (!m_pulse_timer->isActive()) {
        m_pulse_timer->start();
    }
}

void DownloadBanner::show_finished(bool ok, const QString& summary) {
    m_pulse_timer->stop();
    m_auto_hide_timer->stop();
    m_pulse_phase = 0.0;

    m_state = ok ? BannerState::Success : BannerState::Error;

    const bool is_cancelled = !ok && summary.contains(QLatin1String("cancel"), Qt::CaseInsensitive);
    if (ok) {
        m_lbl_title->setText(QStringLiteral("Models Ready"));
        m_lbl_speed->setText(QStringLiteral("Complete"));
        m_progress->setValue(1000);
        m_lbl_bytes->setText(QStringLiteral("100%"));
    }
    else if (is_cancelled) {
        m_lbl_title->setText(QStringLiteral("Download Paused"));
        m_lbl_speed->setText(QStringLiteral("Cancelled"));
    }
    else {
        m_lbl_title->setText(QStringLiteral("Model Download Failed"));
        m_lbl_speed->setText(QStringLiteral("Error"));
    }

    const QFontMetrics fm(m_lbl_file->font());
    const int max_sum_w = std::max(180, width() - 120);
    m_lbl_file->setText(fm.elidedText(summary, Qt::ElideRight, max_sum_w));
    if (!ok) {
        m_lbl_bytes->setText(QString());
    }

    m_btn_action->setEnabled(true);
    m_btn_action->setText(QStringLiteral("Dismiss"));

    apply_theme();
    reposition_in_parent();
    show();
    raise();
    update();

    if (ok) {
        m_auto_hide_timer->start(3500);
    }
    else if (is_cancelled) {
        m_auto_hide_timer->start(3000);
    }
}

void DownloadBanner::set_preview_state_for_snapshot() {
    DownloadProgress p;
    p.sm_folder = QStringLiteral("sm89_ada");
    p.arch_label = QStringLiteral("SM 8.9 Ada");
    p.pack_tier = 3;
    p.file_index = 4;
    p.total_files = 11;
    p.current_role = QStringLiteral("Heavy Cleaner (Denoiser)");
    p.current_filename = QStringLiteral("moebius_unet.trt");
    p.file_bytes = static_cast<qint64>(220.0 * 1024.0 * 1024.0);
    p.file_total = static_cast<qint64>(451.42 * 1024.0 * 1024.0);
    p.overall_bytes = static_cast<qint64>(742.0 * 1024.0 * 1024.0);
    p.overall_total = static_cast<qint64>(1735.12 * 1024.0 * 1024.0);
    p.speed_bps = 18.4 * 1024.0 * 1024.0;
    p.eta_seconds = 72;

    show_started(p.arch_label, p.total_files);
    update_progress(p);
    m_pulse_timer->stop();
    m_pulse_phase = 0.0;
    update();
}

void DownloadBanner::reposition_in_parent() {
    QWidget* p = parentWidget();
    if (!p) return;

    const int target_w = std::min(kDefaultWidth, std::max(320, p->width() - 320));
    if (width() != target_w) {
        setFixedWidth(target_w);
    }
    const int x = (p->width() - width()) / 2;
    const int y = 18;
    move(x, y);
}

void DownloadBanner::apply_theme() {
    const StudioTheme& t = theme_manager::instance().current();

    QColor bar_fill = t.accent_redraw;
    if (m_state == BannerState::Success) {
        bar_fill = t.accent_export;
    }
    else if (m_state == BannerState::Error) {
        bar_fill = t.accent_danger;
    }

    QColor track_bg = t.bg_base;
    if (t.is_light) {
        track_bg = t.border;
    }

    QColor danger_hover_bg = t.accent_danger;
    danger_hover_bg.setAlpha(t.is_light ? 24 : 34);
    QColor danger_hover_border = t.accent_danger;
    danger_hover_border.setAlpha(t.is_light ? 130 : 140);

    const QString btn_hover_bg = (m_state == BannerState::Active)
        ? danger_hover_bg.name(QColor::HexArgb)
        : t.bg_hover.name();
    const QString btn_hover_border = (m_state == BannerState::Active)
        ? danger_hover_border.name(QColor::HexArgb)
        : t.border_strong.name();
    const QString btn_hover_fg = (m_state == BannerState::Active)
        ? t.accent_danger.name()
        : t.text_primary.name();

    setStyleSheet(QString(
        "QFrame#DownloadBanner { background: transparent; border: none; }"
        "QLabel#DlBannerTitle { color: %1; font-size: 12px; font-weight: 600; background: transparent; border: none; }"
        "QLabel#DlBannerSub { color: %2; font-size: 11px; font-weight: 500; background: transparent; border: none; }"
        "QLabel#DlBannerMono { color: %2; font-family: 'Cascadia Mono', Consolas, monospace; font-size: 10px; font-weight: 600; background: transparent; border: none; }"
        "QLabel#DlBannerMonoMuted { color: %3; font-family: 'Cascadia Mono', Consolas, monospace; font-size: 10px; font-weight: 500; background: transparent; border: none; }"
        "QProgressBar#DlBannerBar { background: %4; border: none; border-radius: 3px; }"
        "QProgressBar#DlBannerBar::chunk { background: %5; border-radius: 3px; }"
        "QPushButton#DlBannerBtn { background: %6; color: %2; border: 1px solid %7; border-radius: 5px; padding: 0 9px; font-size: 10px; font-weight: 600; }"
        "QPushButton#DlBannerBtn:hover { background: %8; border-color: %9; color: %10; }"
        "QPushButton#DlBannerBtn:disabled { color: %3; background: %6; border-color: %7; }")
        .arg(t.text_primary.name())       // %1
        .arg(t.text_secondary.name())     // %2
        .arg(t.text_muted.name())         // %3
        .arg(track_bg.name())             // %4
        .arg(bar_fill.name())             // %5
        .arg(t.bg_surface.name())         // %6
        .arg(t.border.name())             // %7
        .arg(btn_hover_bg)                // %8
        .arg(btn_hover_border)            // %9
        .arg(btn_hover_fg));              // %10

    update();
}

void DownloadBanner::paintEvent(QPaintEvent*) {
    const StudioTheme& t = theme_manager::instance().current();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    // Crisp translucent elevated studio card with 1px hairline border
    QColor bg = t.bg_elevated;
    bg.setAlpha(t.is_light ? 248 : 242);
    const QRectF card(0.5, 0.5, width() - 1.0, height() - 1.0);

    p.setBrush(bg);
    p.setPen(QPen(t.border_strong, 1.0));
    p.drawRoundedRect(card, 10.0, 10.0);

    // Subtle animated status dot aligned to m_dot_spacer center
    if (m_dot_spacer) {
        const QPointF c = m_dot_spacer->geometry().center() + QPointF(0.5, 0.5);
        QColor dot_c = t.accent_redraw;
        if (m_state == BannerState::Success) {
            dot_c = t.accent_export;
        }
        else if (m_state == BannerState::Error) {
            dot_c = t.accent_danger;
        }

        if (m_state == BannerState::Active) {
            const double pulse = 0.5 + 0.5 * std::cos(m_pulse_phase);
            QColor halo = dot_c;
            halo.setAlpha(static_cast<int>(28.0 + 48.0 * pulse));
            p.setPen(Qt::NoPen);
            p.setBrush(halo);
            p.drawEllipse(c, 5.2, 5.2);

            dot_c.setAlpha(static_cast<int>(175.0 + 80.0 * pulse));
        }

        p.setPen(Qt::NoPen);
        p.setBrush(dot_c);
        p.drawEllipse(c, 3.2, 3.2);
    }
}
