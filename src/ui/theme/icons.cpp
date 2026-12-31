#include "icons.h"
#include <QFile>
#include <QPainter>
#include <QSvgRenderer>
#include <QHash>

namespace ui_icons {

namespace {

// Lightweight in-memory cache keyed by "name|rgba|size"
QHash<QString, QPixmap>& cache() {
    static QHash<QString, QPixmap> map;
    return map;
}

} // namespace

QPixmap pixmap(const QString& icon_name, const QColor& color, int logical_px) {
    const QString key = QString("%1|%2|%3").arg(icon_name, color.name(QColor::HexArgb)).arg(logical_px);
    auto it = cache().constFind(key);
    if (it != cache().constEnd()) return it.value();

    const QString res_path = icon_name.startsWith(":/")
        ? icon_name
        : QString(":/axis_cleaner/assets/icons/%1.svg").arg(icon_name);

    QFile f(res_path);
    if (!f.open(QIODevice::ReadOnly)) return QPixmap();
    QByteArray svg = f.readAll();
    f.close();

    // Replace currentColor and black strokes/fills so monochrome icons tint cleanly
    const QByteArray hex = color.name(QColor::HexRgb).toUtf8();
    svg.replace("currentColor", hex);
    svg.replace("stroke=\"#000000\"", "stroke=\"" + hex + "\"");
    svg.replace("stroke=\"black\"", "stroke=\"" + hex + "\"");

    constexpr qreal kDpr = 2.0;
    const int px = static_cast<int>(logical_px * kDpr);
    QPixmap pm(px, px);
    pm.setDevicePixelRatio(kDpr);
    pm.fill(Qt::transparent);

    QSvgRenderer renderer(svg);
    if (renderer.isValid()) {
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
        renderer.render(&p, QRectF(0, 0, logical_px, logical_px));
        p.end();
    }

    // Re-tint via SourceIn in case the SVG used hardcoded fill/stroke colors
    QPixmap tinted(px, px);
    tinted.setDevicePixelRatio(kDpr);
    tinted.fill(Qt::transparent);
    {
        QPainter p(&tinted);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.drawPixmap(0, 0, pm);
        p.setCompositionMode(QPainter::CompositionMode_SourceIn);
        p.fillRect(QRectF(0, 0, logical_px, logical_px), color);
        p.end();
    }

    if (cache().size() > 512) cache().clear();
    cache().insert(key, tinted);
    return tinted;
}

QIcon icon(const QString& icon_name, const QColor& color, int logical_px) {
    QIcon ic;
    ic.addPixmap(pixmap(icon_name, color, logical_px));
    return ic;
}

QIcon stateful_icon(const QString& icon_name, const QColor& off_color, const QColor& on_color, int logical_px) {
    QIcon ic;
    ic.addPixmap(pixmap(icon_name, off_color, logical_px), QIcon::Normal, QIcon::Off);
    ic.addPixmap(pixmap(icon_name, on_color, logical_px), QIcon::Normal, QIcon::On);
    ic.addPixmap(pixmap(icon_name, on_color, logical_px), QIcon::Active, QIcon::On);
    return ic;
}

} // namespace ui_icons
