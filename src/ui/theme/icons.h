#ifndef UI_THEME_ICONS_H
#define UI_THEME_ICONS_H

#include <QColor>
#include <QIcon>
#include <QPixmap>
#include <QString>

namespace ui_icons {

// Renders a crisp HiDPI-aware tinted SVG pixmap from :/axis_cleaner/assets/icons/<name>.svg
QPixmap pixmap(const QString& icon_name, const QColor& color, int logical_px = 18);

// Convenience QIcon with normal + active/checked states.
QIcon icon(const QString& icon_name, const QColor& color, int logical_px = 18);
QIcon stateful_icon(const QString& icon_name, const QColor& off_color, const QColor& on_color, int logical_px = 18);

} // namespace ui_icons

#endif // UI_THEME_ICONS_H
