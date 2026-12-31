#include "theme_manager.h"
#include <QApplication>
#include <QPalette>

theme_manager& theme_manager::instance() {
    static theme_manager inst;
    return inst;
}

theme_manager::theme_manager() {
    register_themes();
}

void theme_manager::register_themes() {
    m_themes.clear();

    // 1. Carbon — Neutral pro creative dark (Affinity / DaVinci / Figma ergonomics)
    {
        StudioTheme t;
        t.id                = "carbon";
        t.name              = "Carbon";
        t.tagline           = "Neutral dark charcoal with calm studio blue";
        t.is_light          = false;
        t.canvas_bg         = QColor("#121315");
        t.canvas_grid       = QColor(255, 255, 255, 16);
        t.bg_base           = QColor("#18191C");
        t.bg_surface        = QColor("#1F2024");
        t.bg_elevated       = QColor("#282A2F");
        t.bg_hover          = QColor("#32353C");
        t.bg_pressed        = QColor("#3C4048");
        t.border            = QColor("#2E3138");
        t.border_strong     = QColor("#454954");
        t.text_primary      = QColor("#ECEEF2");
        t.text_secondary    = QColor("#A9B0BC");
        t.text_muted        = QColor("#747C89");
        t.text_on_accent    = QColor("#FFFFFF");
        t.accent_translate  = QColor("#4B83D4");
        t.accent_redraw     = QColor("#4B83D4");
        t.accent_redraw_alt = QColor("#3E72BE");
        t.accent_typeset    = QColor("#4B83D4");
        t.accent_export     = QColor("#3F8F6B");
        t.accent_sfx        = QColor("#B96B77");
        t.accent_watermark  = QColor("#539491");
        t.accent_danger     = QColor("#C65B5B");
        m_themes.push_back(t);
    }

    // 2. Slate — Cool dark blue-gray (Blender / Linear restraint)
    {
        StudioTheme t;
        t.id                = "slate";
        t.name              = "Slate";
        t.tagline           = "Cool slate surfaces with desaturated steel accent";
        t.is_light          = false;
        t.canvas_bg         = QColor("#11151B");
        t.canvas_grid       = QColor(200, 215, 235, 15);
        t.bg_base           = QColor("#161B22");
        t.bg_surface        = QColor("#1D242D");
        t.bg_elevated       = QColor("#252E3A");
        t.bg_hover          = QColor("#2F3A49");
        t.bg_pressed        = QColor("#394658");
        t.border            = QColor("#2C3542");
        t.border_strong     = QColor("#435064");
        t.text_primary      = QColor("#E6EDF5");
        t.text_secondary    = QColor("#9FAAB9");
        t.text_muted        = QColor("#6E7B8C");
        t.text_on_accent    = QColor("#FFFFFF");
        t.accent_translate  = QColor("#5A8FB8");
        t.accent_redraw     = QColor("#5A8FB8");
        t.accent_redraw_alt = QColor("#4C7FA6");
        t.accent_typeset    = QColor("#5A8FB8");
        t.accent_export     = QColor("#4A9276");
        t.accent_sfx        = QColor("#B5737E");
        t.accent_watermark  = QColor("#58969A");
        t.accent_danger     = QColor("#C26060");
        m_themes.push_back(t);
    }

    // 3. Graphite — True color-neutral studio gray for color-accurate redrawing
    {
        StudioTheme t;
        t.id                = "graphite";
        t.name              = "Graphite";
        t.tagline           = "True neutral gray built for color-accurate redrawing";
        t.is_light          = false;
        t.canvas_bg         = QColor("#1A1A1A");
        t.canvas_grid       = QColor(255, 255, 255, 14);
        t.bg_base           = QColor("#222222");
        t.bg_surface        = QColor("#2A2A2A");
        t.bg_elevated       = QColor("#333333");
        t.bg_hover          = QColor("#3D3D3D");
        t.bg_pressed        = QColor("#484848");
        t.border            = QColor("#3B3B3B");
        t.border_strong     = QColor("#555555");
        t.text_primary      = QColor("#EBEBEB");
        t.text_secondary    = QColor("#AEAEAE");
        t.text_muted        = QColor("#7C7C7C");
        t.text_on_accent    = QColor("#FFFFFF");
        t.accent_translate  = QColor("#6E8EB0");
        t.accent_redraw     = QColor("#6E8EB0");
        t.accent_redraw_alt = QColor("#5D7D9E");
        t.accent_typeset    = QColor("#6E8EB0");
        t.accent_export     = QColor("#4F9272");
        t.accent_sfx        = QColor("#B8747A");
        t.accent_watermark  = QColor("#5E9490");
        t.accent_danger     = QColor("#C46262");
        m_themes.push_back(t);
    }

    // 4. Paper — Warm archival off-white daylight studio
    {
        StudioTheme t;
        t.id                = "paper";
        t.name              = "Paper";
        t.tagline           = "Warm off-white studio with crisp charcoal ink";
        t.is_light          = true;
        t.canvas_bg         = QColor("#E4E1DA");
        t.canvas_grid       = QColor(30, 30, 34, 20);
        t.bg_base           = QColor("#F3F1EC");
        t.bg_surface        = QColor("#ECEAE3");
        t.bg_elevated       = QColor("#FAF9F6");
        t.bg_hover          = QColor("#E2DFD7");
        t.bg_pressed        = QColor("#D5D1C7");
        t.border            = QColor("#D4D0C6");
        t.border_strong     = QColor("#B4AFA3");
        t.text_primary      = QColor("#1E1F22");
        t.text_secondary    = QColor("#52555C");
        t.text_muted        = QColor("#7E828A");
        t.text_on_accent    = QColor("#FFFFFF");
        t.accent_translate  = QColor("#2F6BB0");
        t.accent_redraw     = QColor("#2F6BB0");
        t.accent_redraw_alt = QColor("#255A96");
        t.accent_typeset    = QColor("#2F6BB0");
        t.accent_export     = QColor("#2D7A58");
        t.accent_sfx        = QColor("#A64C5A");
        t.accent_watermark  = QColor("#2F7B78");
        t.accent_danger     = QColor("#B44343");
        m_themes.push_back(t);
    }
}

QColor theme_manager::phase_accent(StudioPhase phase) const {
    const StudioTheme& t = current();
    switch (phase) {
    case StudioPhase::Translate: return t.accent_translate;
    case StudioPhase::Redraw:    return t.accent_redraw;
    case StudioPhase::Typeset:   return t.accent_typeset;
    }
    return t.accent_redraw;
}

QString theme_manager::phase_name(StudioPhase phase) const {
    switch (phase) {
    case StudioPhase::Translate: return "Translate";
    case StudioPhase::Redraw:    return "Redraw";
    case StudioPhase::Typeset:   return "Typeset";
    }
    return "Redraw";
}

void theme_manager::set_theme(const QString& theme_id) {
    QString resolved = theme_id;
    if (resolved == "obsidian") resolved = "carbon";
    else if (resolved == "sakuga") resolved = "slate";
    else if (resolved == "washi") resolved = "paper";

    int target = 0;
    for (int i = 0; i < m_themes.size(); ++i) {
        if (m_themes[i].id == resolved) {
            target = i;
            break;
        }
    }
    m_current_index = target;
    if (qApp) {
        const StudioTheme& t = m_themes[m_current_index];
        QPalette pal = qApp->palette();
        pal.setColor(QPalette::Window, t.bg_base);
        pal.setColor(QPalette::WindowText, t.text_primary);
        pal.setColor(QPalette::Base, t.bg_elevated);
        pal.setColor(QPalette::AlternateBase, t.bg_surface);
        pal.setColor(QPalette::Text, t.text_primary);
        pal.setColor(QPalette::Button, t.bg_elevated);
        pal.setColor(QPalette::ButtonText, t.text_primary);
        pal.setColor(QPalette::Highlight, t.accent_redraw);
        pal.setColor(QPalette::HighlightedText, t.text_on_accent);
        qApp->setPalette(pal);
        qApp->setStyleSheet(build_app_stylesheet());
    }
    emit theme_changed(m_themes[m_current_index]);
}

void theme_manager::cycle_theme() {
    const int next = (m_current_index + 1) % m_themes.size();
    set_theme(m_themes[next].id);
}

QString theme_manager::build_app_stylesheet() const {
    const StudioTheme& t = current();

    return QString(R"(
        QMainWindow, QDialog {
            background-color: %1;
            color: %2;
            font-family: "Segoe UI Variable", "Segoe UI", "Inter", sans-serif;
            font-size: 12px;
        }
        QWidget {
            color: %2;
            font-family: "Segoe UI Variable", "Segoe UI", "Inter", sans-serif;
        }
        QToolTip {
            background-color: %4;
            color: %2;
            border: 1px solid %7;
            border-radius: 5px;
            padding: 5px 9px;
            font-size: 11px;
        }
        QMenu {
            background-color: %3;
            color: %2;
            border: 1px solid %7;
            border-radius: 7px;
            padding: 5px 4px;
        }
        QMenu::item {
            padding: 6px 26px 6px 12px;
            border-radius: 4px;
            margin: 1px 4px;
            background: transparent;
        }
        QMenu::item:selected {
            background-color: %5;
            color: %2;
        }
        QMenu::separator {
            height: 1px;
            background: %6;
            margin: 4px 10px;
        }
        QScrollArea, QScrollArea > QWidget > QWidget {
            background: transparent;
            border: none;
        }
        QScrollBar:vertical {
            background: transparent;
            width: 6px;
            margin: 2px 0;
        }
        QScrollBar::handle:vertical {
            background: %7;
            border-radius: 3px;
            min-height: 28px;
        }
        QScrollBar::handle:vertical:hover {
            background: %8;
        }
        QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical,
        QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical {
            background: transparent;
            height: 0px;
        }
        QScrollBar:horizontal {
            background: transparent;
            height: 6px;
            margin: 0 2px;
        }
        QScrollBar::handle:horizontal {
            background: %7;
            border-radius: 3px;
            min-width: 28px;
        }
        QScrollBar::handle:horizontal:hover {
            background: %8;
        }
        QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal,
        QScrollBar::add-page:horizontal, QScrollBar::sub-page:horizontal {
            background: transparent;
            width: 0px;
        }
        QComboBox {
            background-color: %4;
            color: %2;
            border: 1px solid %6;
            border-radius: 6px;
            padding: 4px 22px 4px 9px;
            font-size: 12px;
            min-height: 20px;
        }
        QComboBox:hover {
            border-color: %7;
            background-color: %5;
        }
        QComboBox:focus {
            border-color: %10;
        }
        QComboBox:disabled {
            color: %9;
            background-color: %3;
        }
        QComboBox::drop-down {
            subcontrol-origin: padding;
            subcontrol-position: top right;
            border: none;
            width: 22px;
        }
        QComboBox::down-arrow {
            image: url(%12);
            width: 12px;
            height: 12px;
        }
        QComboBox QAbstractItemView {
            background-color: %3;
            color: %2;
            border: 1px solid %7;
            border-radius: 6px;
            selection-background-color: %5;
            selection-color: %2;
            padding: 4px;
            outline: none;
        }
        QLineEdit, QPlainTextEdit, QTextEdit, QSpinBox, QDoubleSpinBox {
            background-color: %4;
            color: %2;
            border: 1px solid %6;
            border-radius: 6px;
            padding: 4px 8px;
            font-size: 12px;
            selection-background-color: %10;
            selection-color: %11;
        }
        QLineEdit:hover, QPlainTextEdit:hover, QSpinBox:hover, QDoubleSpinBox:hover {
            border-color: %7;
        }
        QLineEdit:focus, QPlainTextEdit:focus, QSpinBox:focus, QDoubleSpinBox:focus {
            border-color: %10;
        }
        QSpinBox::up-button, QSpinBox::down-button,
        QDoubleSpinBox::up-button, QDoubleSpinBox::down-button {
            background: transparent;
            border: none;
            width: 16px;
        }
        QSlider::groove:horizontal {
            height: 3px;
            background: %6;
            border-radius: 1px;
        }
        QSlider::sub-page:horizontal {
            background: %10;
            border-radius: 1px;
        }
        QSlider::handle:horizontal {
            background: %2;
            border: 1.5px solid %10;
            width: 11px;
            height: 11px;
            margin: -5px 0;
            border-radius: 6px;
        }
        QSlider::handle:horizontal:hover {
            background: %10;
        }
        QRadioButton {
            spacing: 7px;
            color: %2;
        }
        QRadioButton::indicator {
            width: 14px;
            height: 14px;
            border-radius: 8px;
            border: 1.5px solid %7;
            background-color: %4;
        }
        QRadioButton::indicator:hover {
            border-color: %10;
        }
        QRadioButton::indicator:checked {
            width: 8px;
            height: 8px;
            border: 4px solid %10;
            border-radius: 8px;
            background-color: %11;
        }
        QMessageBox {
            background-color: %3;
            color: %2;
        }
        QMessageBox QPushButton {
            background-color: %4;
            color: %2;
            border: 1px solid %7;
            border-radius: 6px;
            padding: 6px 16px;
            font-weight: 600;
            min-width: 72px;
        }
        QMessageBox QPushButton:hover {
            background-color: %5;
        }
    )")
        .arg(t.bg_base.name())          // %1
        .arg(t.text_primary.name())     // %2
        .arg(t.bg_surface.name())       // %3
        .arg(t.bg_elevated.name())      // %4
        .arg(t.bg_hover.name())         // %5
        .arg(t.border.name())           // %6
        .arg(t.border_strong.name())    // %7
        .arg(t.text_secondary.name())   // %8
        .arg(t.text_muted.name())       // %9
        .arg(t.accent_redraw.name())    // %10
        .arg(t.text_on_accent.name())   // %11
        .arg(t.is_light ? ":/axis_cleaner/assets/icons/chevron-down-dark.svg"
                        : ":/axis_cleaner/assets/icons/chevron-down-light.svg"); // %12
}
