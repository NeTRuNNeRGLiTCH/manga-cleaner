#include "filmstrip_drawer.h"
#include "src/ui/theme/icons.h"
#include "src/ui/theme/theme_manager.h"

#include <QEasingCurve>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QLabel>
#include <QPainter>
#include <QVBoxLayout>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <cmath>
#include <vector>

filmstrip_drawer::filmstrip_drawer(QWidget* parent) : QWidget(parent) {
    setAttribute(Qt::WA_StyledBackground, true);
    setMaximumHeight(0);
    setMinimumHeight(0);

    auto* root = new QHBoxLayout(this);
    root->setContentsMargins(12, 8, 12, 8);
    root->setSpacing(10);

    // Quick page action column
    auto* actions = new QVBoxLayout();
    actions->setSpacing(6);
    auto* btn_add = new QPushButton("Add", this);
    btn_add->setObjectName("FilmstripAddBtn");
    btn_add->setFixedSize(64, 34);
    btn_add->setCursor(Qt::PointingHandCursor);
    connect(btn_add, &QPushButton::clicked, this, &filmstrip_drawer::add_pages_requested);

    auto* btn_clear = new QPushButton("Clear", this);
    btn_clear->setObjectName("FilmstripClearBtn");
    btn_clear->setFixedSize(64, 34);
    btn_clear->setCursor(Qt::PointingHandCursor);
    connect(btn_clear, &QPushButton::clicked, this, &filmstrip_drawer::clear_chapter_requested);

    actions->addWidget(btn_add);
    actions->addWidget(btn_clear);
    actions->addStretch();
    root->addLayout(actions);

    m_scroll = new QScrollArea(this);
    m_scroll->setWidgetResizable(true);
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);

    m_strip_host = new QWidget(m_scroll);
    m_strip_layout = new QHBoxLayout(m_strip_host);
    m_strip_layout->setContentsMargins(0, 0, 0, 0);
    m_strip_layout->setSpacing(8);
    m_strip_layout->addStretch();
    m_scroll->setWidget(m_strip_host);
    root->addWidget(m_scroll, 1);

    m_height_anim = new QPropertyAnimation(this, "maximumHeight", this);
    m_height_anim->setDuration(200);
    m_height_anim->setEasingCurve(QEasingCurve::OutCubic);
    connect(m_height_anim, &QPropertyAnimation::valueChanged, this, [this](const QVariant& v) {
        setMinimumHeight(v.toInt());
    });

    connect(&theme_manager::instance(), &theme_manager::theme_changed, this, [this]() {
        apply_theme();
        rebuild();
    });
    apply_theme();
}

void filmstrip_drawer::apply_theme() {
    const StudioTheme& t = theme_manager::instance().current();
    setStyleSheet(QString(
        "filmstrip_drawer { background-color: %1; border-top: 1px solid %2; }"
        "QPushButton#FilmstripAddBtn, QPushButton#FilmstripClearBtn {"
        "  background: %3; color: %4; border: 1px solid %2; border-radius: 7px; font-size: 11px; font-weight: 600;"
        "}"
        "QPushButton#FilmstripAddBtn:hover { background: %5; border-color: %6; }"
        "QPushButton#FilmstripClearBtn:hover { background: %5; border-color: %7; color: %7; }")
        .arg(t.bg_surface.name(), t.border.name(), t.bg_elevated.name(),
             t.text_primary.name(), t.bg_hover.name(), t.border_strong.name(), t.accent_danger.name()));
}

void filmstrip_drawer::set_expanded(bool expanded, bool animate) {
    m_expanded = expanded;
    const int target = expanded ? 116 : 0;
    m_height_anim->stop();
    if (animate) {
        m_height_anim->setStartValue(height());
        m_height_anim->setEndValue(target);
        m_height_anim->start();
    }
    else {
        setMinimumHeight(target);
        setMaximumHeight(target);
    }
}

void filmstrip_drawer::set_files(const QStringList& files, int active_index) {
    m_files = files;
    m_active_index = active_index;
    if (m_files.isEmpty()) {
        m_thumb_cache.clear();
        m_thumb_cache.squeeze();
    }
    rebuild();
}

void filmstrip_drawer::clear() {
    m_files.clear();
    m_active_index = -1;
    m_thumb_cache.clear();
    m_thumb_cache.squeeze();
    rebuild();
    set_expanded(false, true);
}

void filmstrip_drawer::set_active_index(int active_index) {
    m_active_index = active_index;
    const StudioTheme& t = theme_manager::instance().current();
    for (int i = 0; i < m_cards.size(); ++i) {
        const bool active = (i == m_active_index);
        m_cards[i]->setStyleSheet(QString(
            "QPushButton { background: %1; border: %2px solid %3; border-radius: 8px; padding: 3px; }"
            "QPushButton:hover { border-color: %4; }")
            .arg(t.bg_elevated.name())
            .arg(active ? 2 : 1)
            .arg(active ? t.accent_redraw.name() : t.border.name(), t.border_strong.name()));
    }
    if (m_scroll && m_active_index >= 0 && m_active_index < m_cards.size()) {
        m_scroll->ensureWidgetVisible(m_cards[m_active_index], 24, 0);
    }
}

QPixmap filmstrip_drawer::thumbnail_for(const QString& path) {
    auto it = m_thumb_cache.constFind(path);
    if (it != m_thumb_cache.constEnd()) return it.value();

    constexpr int kLogicalW = 64;
    constexpr int kLogicalH = 74;
    constexpr qreal kDpr = 2.0;
    const int target_w = static_cast<int>(kLogicalW * kDpr); // 128
    const int target_h = static_cast<int>(kLogicalH * kDpr); // 148

    QImageReader reader(path);
    reader.setAutoTransform(true);
    const QSize sz = reader.size();
    if (sz.isValid() && sz.width() > 0 && sz.height() > 0) {
        const int crop_h = std::min(sz.height(), std::max(1, static_cast<int>(std::round(sz.width() * 1.18))));
        reader.setClipRect(QRect(0, 0, sz.width(), crop_h));
    }

    QImage img = reader.read();
    if (img.isNull()) {
        // Fallback via OpenCV so .webp chapters render crisp top-anchored filmstrip
        // thumbnails even when Qt's optional qwebp imageformat plugin is not installed.
        QFile f(path);
        if (f.open(QIODevice::ReadOnly)) {
            const QByteArray bytes = f.readAll();
            if (!bytes.isEmpty()) {
                const std::vector<uchar> buf(bytes.begin(), bytes.end());
                cv::Mat decoded = cv::imdecode(buf, cv::IMREAD_COLOR);
                if (!decoded.empty() && decoded.cols > 0 && decoded.rows > 0) {
                    const int crop_h = std::min(decoded.rows, std::max(1, static_cast<int>(std::round(decoded.cols * 1.18))));
                    cv::Mat top_bgr = decoded(cv::Rect(0, 0, decoded.cols, crop_h));
                    cv::Mat top_rgb;
                    cv::cvtColor(top_bgr, top_rgb, cv::COLOR_BGR2RGB);
                    img = QImage(top_rgb.data, top_rgb.cols, top_rgb.rows,
                                 static_cast<int>(top_rgb.step), QImage::Format_RGB888).copy();
                }
            }
        }
    }
    QPixmap pm;
    if (!img.isNull() && img.width() > 0 && img.height() > 0) {
        // Fallback top-crop if the image format plugin ignored setClipRect
        const int max_h = std::min(img.height(), std::max(1, static_cast<int>(std::round(img.width() * 1.18))));
        if (img.height() > max_h) {
            img = img.copy(0, 0, img.width(), max_h);
        }

        const QImage scaled = img.scaled(target_w, target_h, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
        const int crop_x = std::max(0, (scaled.width() - target_w) / 2);
        const int crop_y = 0; // Always anchor strictly at the top of the image
        const QImage top_crop = scaled.copy(
            crop_x, crop_y,
            std::min(target_w, scaled.width()),
            std::min(target_h, scaled.height()));
        pm = QPixmap::fromImage(top_crop);
        pm.setDevicePixelRatio(kDpr);
    }

    if (m_thumb_cache.size() > 160) m_thumb_cache.clear();
    m_thumb_cache.insert(path, pm);
    return pm;
}

void filmstrip_drawer::rebuild() {
    m_cards.clear();
    while (m_strip_layout->count() > 0) {
        QLayoutItem* item = m_strip_layout->takeAt(0);
        if (QWidget* w = item->widget()) {
            w->hide();
            w->deleteLater();
        }
        delete item;
    }

    const StudioTheme& t = theme_manager::instance().current();
    if (m_files.isEmpty()) {
        auto* empty = new QLabel("No pages loaded", m_strip_host);
        empty->setStyleSheet(QString("color: %1; font-size: 12px;").arg(t.text_muted.name()));
        m_strip_layout->addWidget(empty);
        m_strip_layout->addStretch();
        return;
    }

    for (int i = 0; i < m_files.size(); ++i) {
        auto* btn = new QPushButton(m_strip_host);
        btn->setFixedSize(74, 96);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setToolTip(QFileInfo(m_files[i]).fileName());

        auto* v = new QVBoxLayout(btn);
        v->setContentsMargins(3, 3, 3, 2);
        v->setSpacing(2);

        auto* img_lbl = new QLabel(btn);
        img_lbl->setFixedSize(64, 74);
        img_lbl->setAlignment(Qt::AlignCenter);
        img_lbl->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        img_lbl->setStyleSheet("background: transparent; border: none;");
        const QPixmap pm = thumbnail_for(m_files[i]);
        if (!pm.isNull()) img_lbl->setPixmap(pm);
        else img_lbl->setText("IMG");

        auto* num_lbl = new QLabel(QString("#%1").arg(i + 1), btn);
        num_lbl->setAlignment(Qt::AlignCenter);
        num_lbl->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        num_lbl->setStyleSheet(QString("color: %1; font-size: 10px; font-weight: 600; background: transparent; border: none;")
            .arg(t.text_secondary.name()));

        v->addWidget(img_lbl, 0, Qt::AlignHCenter);
        v->addWidget(num_lbl);

        connect(btn, &QPushButton::clicked, this, [this, i]() { emit page_selected(i); });
        m_cards.push_back(btn);
        m_strip_layout->addWidget(btn);
    }

    m_strip_layout->addStretch();
    set_active_index(m_active_index);
}
