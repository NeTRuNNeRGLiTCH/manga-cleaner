#include "top_command_bar.h"
#include "src/ui/theme/icons.h"

#include <QFrame>
#include <QHBoxLayout>
#include <QPixmap>

top_command_bar::top_command_bar(QWidget* parent) : QWidget(parent) {
    setAttribute(Qt::WA_StyledBackground, true);
    setFixedHeight(48);
    build_ui();
    connect(&theme_manager::instance(), &theme_manager::theme_changed, this, [this]() { apply_theme(); });
    apply_theme();
}

void top_command_bar::build_ui() {
    auto* lay = new QHBoxLayout(this);
    lay->setContentsMargins(14, 0, 14, 0);
    lay->setSpacing(6);

    // Left: App emblem + title + menus
    m_logo_lbl = new QLabel(this);
    m_logo_lbl->setFixedSize(24, 24);
    m_logo_lbl->setAlignment(Qt::AlignCenter);
    const QPixmap logo(":/axis_cleaner/assets/axis_cleaner.png");
    if (!logo.isNull()) {
        m_logo_lbl->setPixmap(logo.scaled(22, 22, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    }
    lay->addWidget(m_logo_lbl);

    m_brand_lbl = new QLabel("Axis", this);
    lay->addWidget(m_brand_lbl);

    auto* sep = new QFrame(this);
    sep->setObjectName("TopSep");
    sep->setFixedSize(1, 18);
    lay->addWidget(sep);

    // File menu
    auto* file_menu = new QMenu(this);
    file_menu->addAction("Import Image...\tCtrl+O", this, &top_command_bar::open_files_requested);
    file_menu->addAction("Import Folder...\tCtrl+Shift+O", this, &top_command_bar::open_folder_requested);
    file_menu->addAction("Add Pages...", this, &top_command_bar::add_files_requested);
    file_menu->addSeparator();
    file_menu->addAction("Export Active Page\tCtrl+S", this, &top_command_bar::save_current_requested);
    file_menu->addAction("Export...", this, &top_command_bar::export_requested);
    file_menu->addAction("Clear Cached Edits", this, &top_command_bar::clear_cache_requested);
    file_menu->addSeparator();
    file_menu->addAction("Exit", this, &top_command_bar::exit_requested);
    lay->addWidget(make_menu_btn("File", file_menu));

    // Edit menu
    auto* edit_menu = new QMenu(this);
    edit_menu->addAction("Undo Mask\tCtrl+Z", this, &top_command_bar::undo_mask_requested);
    edit_menu->addAction("Redo Mask\tCtrl+Q", this, &top_command_bar::redo_mask_requested);
    edit_menu->addSeparator();
    edit_menu->addAction("Undo Clean / Paint\tShift+Z", this, &top_command_bar::undo_image_requested);
    edit_menu->addAction("Redo Clean / Paint\tShift+Q", this, &top_command_bar::redo_image_requested);
    edit_menu->addSeparator();
    edit_menu->addAction("Clear Active Mask", this, &top_command_bar::delete_mask_requested);
    edit_menu->addAction("Scan Transparency Pixels", this, &top_command_bar::scan_transparency_requested);
    edit_menu->addSeparator();
    edit_menu->addAction("Font Vault...", this, &top_command_bar::font_vault_requested);
    lay->addWidget(make_menu_btn("Edit", edit_menu));

    // View menu
    auto* view_menu = new QMenu(this);
    view_menu->addAction("Fit View\tCtrl+0", this, &top_command_bar::fit_requested);
    view_menu->addAction("Zoom In\tCtrl+=", this, &top_command_bar::zoom_in_requested);
    view_menu->addAction("Zoom Out\tCtrl+-", this, &top_command_bar::zoom_out_requested);
    view_menu->addSeparator();
    view_menu->addAction("Chapter Filmstrip\tG", this, &top_command_bar::toggle_filmstrip_requested);
    view_menu->addAction("Zen Focus Mode\tTab", this, &top_command_bar::toggle_zen_requested);
    view_menu->addSeparator();
    view_menu->addAction("Switch Theme", this, &top_command_bar::theme_cycle_requested);
    view_menu->addAction("About Axis Studio", this, &top_command_bar::about_requested);
    lay->addWidget(make_menu_btn("View", view_menu));

    lay->addStretch(1);

    // Center: Phase switcher
    m_switcher = new phase_switcher(this);
    connect(m_switcher, &phase_switcher::phase_changed, this, &top_command_bar::phase_changed);
    lay->addWidget(m_switcher, 0, Qt::AlignCenter);

    lay->addStretch(1);

    // Right: Telemetry, Theme, Command Palette, Settings, Export
    m_telemetry_pill = new QWidget(this);
    m_telemetry_pill->setObjectName("TelemetryPill");
    m_telemetry_pill->setFixedHeight(28);
    auto* tel_lay = new QHBoxLayout(m_telemetry_pill);
    tel_lay->setContentsMargins(10, 0, 10, 0);
    tel_lay->setSpacing(6);

    m_gpu_dot = new QLabel(m_telemetry_pill);
    m_gpu_dot->setFixedSize(6, 6);
    tel_lay->addWidget(m_gpu_dot);

    m_telemetry_lbl = new QLabel("RAM 0.0G · VRAM 0.0G", m_telemetry_pill);
    tel_lay->addWidget(m_telemetry_lbl);
    lay->addWidget(m_telemetry_pill);

    m_btn_theme = make_icon_btn("Switch Theme (Carbon / Slate / Graphite / Paper)");
    connect(m_btn_theme, &QPushButton::clicked, this, &top_command_bar::theme_cycle_requested);
    lay->addWidget(m_btn_theme);

    m_btn_cmd = new QPushButton("  Ctrl+K", this);
    m_btn_cmd->setObjectName("CmdPaletteBtn");
    m_btn_cmd->setFixedHeight(28);
    m_btn_cmd->setCursor(Qt::PointingHandCursor);
    m_btn_cmd->setToolTip("Command Palette (Ctrl+K)");
    connect(m_btn_cmd, &QPushButton::clicked, this, &top_command_bar::command_palette_requested);
    lay->addWidget(m_btn_cmd);

    m_btn_settings = make_icon_btn("Settings");
    connect(m_btn_settings, &QPushButton::clicked, this, &top_command_bar::settings_requested);
    lay->addWidget(m_btn_settings);

    m_btn_export = new QPushButton("  Export", this);
    m_btn_export->setObjectName("ExportCtaBtn");
    m_btn_export->setFixedHeight(28);
    m_btn_export->setCursor(Qt::PointingHandCursor);
    m_btn_export->setToolTip("Export Pages");
    connect(m_btn_export, &QPushButton::clicked, this, &top_command_bar::export_requested);
    lay->addWidget(m_btn_export);
}

QPushButton* top_command_bar::make_menu_btn(const QString& title, QMenu* menu) {
    auto* b = new QPushButton(title, this);
    b->setObjectName("TopMenuBtn");
    b->setFixedHeight(28);
    b->setCursor(Qt::PointingHandCursor);
    b->setMenu(menu);
    m_menu_btns.push_back(b);
    return b;
}

QPushButton* top_command_bar::make_icon_btn(const QString& tip) {
    auto* b = new QPushButton(this);
    b->setObjectName("TopIconBtn");
    b->setFixedSize(30, 28);
    b->setCursor(Qt::PointingHandCursor);
    b->setToolTip(tip);
    b->setIconSize(QSize(15, 15));
    return b;
}

void top_command_bar::set_phase(StudioPhase phase, bool animate) {
    m_switcher->set_phase(phase, animate);
}

void top_command_bar::update_telemetry(double ram_gb, double vram_gb, bool gpu_active) {
    m_ram_gb = ram_gb;
    m_vram_gb = vram_gb;
    m_gpu_active = gpu_active;
    m_telemetry_lbl->setText(QString("RAM %1G · VRAM %2G")
        .arg(ram_gb, 0, 'f', 1).arg(vram_gb, 0, 'f', 1));
    const StudioTheme& t = theme_manager::instance().current();
    m_gpu_dot->setStyleSheet(QString("background: %1; border-radius: 3px;")
        .arg(gpu_active ? t.accent_export.name() : t.text_muted.name()));
}

void top_command_bar::apply_theme() {
    const StudioTheme& t = theme_manager::instance().current();
    const QColor export_border = t.accent_export.darker(118);
    const QColor export_hover = t.is_light ? t.accent_export.darker(108) : t.accent_export.lighter(110);

    setStyleSheet(QString(
        "top_command_bar { background-color: %1; border-bottom: 1px solid %2; }"
        "QFrame#TopSep { background: %2; margin: 0 4px; }"
        "QPushButton#TopMenuBtn { background: transparent; color: %3; border: 1px solid transparent; border-radius: 6px; padding: 0 9px; font-size: 12px; font-weight: 500; }"
        "QPushButton#TopMenuBtn:hover, QPushButton#TopMenuBtn:open { background: %4; color: %5; border-color: %2; }"
        "QPushButton#TopMenuBtn::menu-indicator { image: none; width: 0px; }"
        "QPushButton#TopIconBtn { background: %6; border: 1px solid %2; border-radius: 7px; }"
        "QPushButton#TopIconBtn:hover { background: %4; border-color: %7; }"
        "QWidget#TelemetryPill { background: %8; border: 1px solid %2; border-radius: 7px; }"
        "QPushButton#CmdPaletteBtn { background: %6; color: %3; border: 1px solid %2; border-radius: 7px; padding: 0 9px; font-family: 'Cascadia Mono', Consolas, monospace; font-size: 11px; font-weight: 500; }"
        "QPushButton#CmdPaletteBtn:hover { background: %4; color: %5; border-color: %7; }"
        "QPushButton#ExportCtaBtn { background: %9; color: %10; border: 1px solid %11; border-radius: 7px; padding: 0 12px; font-size: 12px; font-weight: 600; }"
        "QPushButton#ExportCtaBtn:hover { background: %12; }")
        .arg(t.bg_base.name())
        .arg(t.border.name())
        .arg(t.text_secondary.name())
        .arg(t.bg_hover.name())
        .arg(t.text_primary.name())
        .arg(t.bg_elevated.name())
        .arg(t.border_strong.name())
        .arg(t.bg_surface.name())
        .arg(t.accent_export.name())
        .arg(t.text_on_accent.name())
        .arg(export_border.name())
        .arg(export_hover.name()));

    m_brand_lbl->setStyleSheet(QString(
        "color: %1; font-size: 13px; font-weight: 600; background: transparent; padding-right: 4px;")
        .arg(t.text_primary.name()));

    m_telemetry_lbl->setStyleSheet(QString(
        "color: %1; font-family: 'Cascadia Mono', Consolas, monospace; font-size: 10px; font-weight: 500; background: transparent;")
        .arg(t.text_secondary.name()));

    m_btn_theme->setIcon(ui_icons::icon("palette", t.text_secondary, 15));
    m_btn_cmd->setIcon(ui_icons::icon("command", t.text_secondary, 13));
    m_btn_cmd->setIconSize(QSize(13, 13));
    m_btn_settings->setIcon(ui_icons::icon("settings", t.text_secondary, 15));
    m_btn_export->setIcon(ui_icons::icon("export", t.text_on_accent, 14));
    m_btn_export->setIconSize(QSize(14, 14));

    update_telemetry(m_ram_gb, m_vram_gb, m_gpu_active);
}
