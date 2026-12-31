#include "export_dialog.h"
#include "src/storage/config_mgr.h"
#include "src/ui/theme/icons.h"
#include "src/ui/theme/theme_manager.h"

#include <QFileDialog>
#include <QFrame>
#include <QHBoxLayout>
#include <QPushButton>
#include <QVBoxLayout>
#include <algorithm>

export_dialog::export_dialog(int active_page_count, bool has_active_page, QWidget* parent)
    : QDialog(parent) {
    setWindowTitle("Export");
    setMinimumSize(520, 420);
    resize(540, 444);
    build_ui(active_page_count, has_active_page);
    connect(&theme_manager::instance(), &theme_manager::theme_changed, this, [this]() { apply_theme(); });
    apply_theme();
}

void export_dialog::build_ui(int active_page_count, bool has_active_page) {
    const AppSettings s = config_mgr::instance().get_settings();
    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(24, 20, 24, 20);
    lay->setSpacing(14);

    auto* title = new QLabel("Export Pages", this);
    title->setObjectName("ExpHeading");
    lay->addWidget(title);

    // Scope selector
    auto* scope_row = new QHBoxLayout();
    scope_row->setSpacing(18);
    m_rad_current = new QRadioButton("Active Page Only", this);
    m_rad_all = new QRadioButton(QString("Entire Chapter (%1 page%2)")
        .arg(active_page_count).arg(active_page_count == 1 ? "" : "s"), this);
    m_rad_current->setEnabled(has_active_page);
    m_rad_all->setChecked(active_page_count > 1 || !has_active_page);
    if (active_page_count <= 1 && has_active_page) m_rad_current->setChecked(true);
    connect(m_rad_all, &QRadioButton::toggled, this, [this](bool) { update_format_visibility(); });
    scope_row->addWidget(m_rad_current);
    scope_row->addWidget(m_rad_all);
    scope_row->addStretch();
    lay->addLayout(scope_row);

    // Main settings card
    auto* card = new QFrame(this);
    card->setObjectName("ExpCard");
    auto* cl = new QVBoxLayout(card);
    cl->setContentsMargins(16, 14, 16, 14);
    cl->setSpacing(12);

    // Format row
    auto* fmt_row = new QHBoxLayout();
    fmt_row->setSpacing(10);
    auto* fl = new QLabel("Format", card);
    fl->setObjectName("ExpLabel");
    fl->setFixedWidth(124);
    m_format = new QComboBox(card);
    m_format->addItems({ "JPG", "PNG", "WEBP", "PSD (Layered)" });
    m_format->setCurrentIndex(std::clamp(s.export_format_idx, 0, 3));
    connect(m_format, &QComboBox::currentIndexChanged, this, [this](int) {
        update_format_visibility();
    });
    fmt_row->addWidget(fl);
    fmt_row->addWidget(m_format, 1);
    cl->addLayout(fmt_row);

    // Quality slider row (shown only for JPG or PSD)
    m_quality_row = new QWidget(card);
    auto* qrow = new QHBoxLayout(m_quality_row);
    qrow->setContentsMargins(0, 0, 0, 0);
    qrow->setSpacing(10);
    auto* ql = new QLabel("Quality", m_quality_row);
    ql->setObjectName("ExpLabel");
    ql->setFixedWidth(124);
    m_slider_quality = new QSlider(Qt::Horizontal, m_quality_row);
    m_slider_quality->setRange(10, 100);
    m_slider_quality->setValue(std::clamp(s.jpg_quality, 10, 100));
    m_lbl_quality = new QLabel(QString("%1%").arg(m_slider_quality->value()), m_quality_row);
    m_lbl_quality->setObjectName("ExpMonoVal");
    m_lbl_quality->setFixedWidth(40);
    m_lbl_quality->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    connect(m_slider_quality, &QSlider::valueChanged, this, [this](int v) {
        m_lbl_quality->setText(QString("%1%").arg(v));
    });
    qrow->addWidget(ql);
    qrow->addWidget(m_slider_quality, 1);
    qrow->addWidget(m_lbl_quality);
    cl->addWidget(m_quality_row);

    // Export Destination row
    auto* dir_row = new QHBoxLayout();
    dir_row->setSpacing(8);
    auto* dl = new QLabel("Export Destination", card);
    dl->setObjectName("ExpLabel");
    dl->setFixedWidth(124);
    m_dir_edit = new QLineEdit(s.export_path, card);
    m_dir_edit->setPlaceholderText("Select destination folder...");
    auto* browse_dir = new QPushButton("Browse", card);
    browse_dir->setObjectName("ExpGhostBtn");
    browse_dir->setFixedSize(72, 30);
    browse_dir->setCursor(Qt::PointingHandCursor);
    connect(browse_dir, &QPushButton::clicked, this, [this]() {
        const QString d = QFileDialog::getExistingDirectory(this, "Export Destination", m_dir_edit->text());
        if (!d.isEmpty()) m_dir_edit->setText(d);
    });
    dir_row->addWidget(dl);
    dir_row->addWidget(m_dir_edit, 1);
    dir_row->addWidget(browse_dir);
    cl->addLayout(dir_row);

    // Batch Output row
    auto* batch_row = new QHBoxLayout();
    batch_row->setSpacing(8);
    auto* bl = new QLabel("Batch Output", card);
    bl->setObjectName("ExpLabel");
    bl->setFixedWidth(124);
    m_batch_dir_edit = new QLineEdit(s.wiz_batch_export_path, card);
    m_batch_dir_edit->setPlaceholderText("Select batch output folder...");
    auto* browse_batch = new QPushButton("Browse", card);
    browse_batch->setObjectName("ExpGhostBtn");
    browse_batch->setFixedSize(72, 30);
    browse_batch->setCursor(Qt::PointingHandCursor);
    connect(browse_batch, &QPushButton::clicked, this, [this]() {
        const QString d = QFileDialog::getExistingDirectory(this, "Batch Output", m_batch_dir_edit->text());
        if (!d.isEmpty()) m_batch_dir_edit->setText(d);
    });
    batch_row->addWidget(bl);
    batch_row->addWidget(m_batch_dir_edit, 1);
    batch_row->addWidget(browse_batch);
    cl->addLayout(batch_row);

    // Divider
    auto* sep = new QFrame(card);
    sep->setObjectName("ExpSep");
    sep->setFixedHeight(1);
    cl->addWidget(sep);

    // Include text layer toggle (PSD only)
    m_psd_text_row = new QWidget(card);
    auto* t1_row = new QHBoxLayout(m_psd_text_row);
    t1_row->setContentsMargins(0, 2, 0, 2);
    auto* t1l = new QLabel("Include text layer", m_psd_text_row);
    t1l->setObjectName("ExpLabel");
    m_tog_text_layer = new toggle_switch(s.psd_include_text_layer, m_psd_text_row);
    t1_row->addWidget(t1l, 1);
    t1_row->addWidget(m_tog_text_layer);
    cl->addWidget(m_psd_text_row);

    // Compress chapter into .zip toggle
    auto* t2_row = new QHBoxLayout();
    t2_row->setContentsMargins(0, 2, 0, 2);
    auto* t2l = new QLabel("Compress chapter into .zip", card);
    t2l->setObjectName("ExpLabel");
    m_tog_zip = new toggle_switch(s.wiz_create_zip, card);
    t2_row->addWidget(t2l, 1);
    t2_row->addWidget(m_tog_zip);
    cl->addLayout(t2_row);

    lay->addWidget(card);
    lay->addStretch();

    // Footer buttons
    auto* foot = new QHBoxLayout();
    foot->setSpacing(8);
    auto* cancel = new QPushButton("Cancel", this);
    cancel->setObjectName("ExpGhostBtn");
    cancel->setFixedSize(92, 34);
    cancel->setCursor(Qt::PointingHandCursor);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);

    m_btn_export = new QPushButton("  Export", this);
    m_btn_export->setObjectName("ExpPrimaryBtn");
    m_btn_export->setFixedSize(116, 34);
    m_btn_export->setCursor(Qt::PointingHandCursor);
    m_btn_export->setEnabled(has_active_page || active_page_count > 0);
    connect(m_btn_export, &QPushButton::clicked, this, [this]() {
        AppSettings st = config_mgr::instance().get_settings();
        st.export_format_idx = m_format->currentIndex();
        st.wiz_batch_format_idx = m_format->currentIndex();
        st.jpg_quality = m_slider_quality->value();
        st.export_path = m_dir_edit->text().trimmed();
        st.wiz_batch_export_path = m_batch_dir_edit->text().trimmed();
        st.psd_include_text_layer = m_tog_text_layer->is_checked();
        st.wiz_create_zip = m_tog_zip->is_checked();
        config_mgr::instance().update_settings(st);
        accept();
    });

    foot->addStretch();
    foot->addWidget(cancel);
    foot->addWidget(m_btn_export);
    lay->addLayout(foot);

    update_format_visibility();
}

void export_dialog::update_format_visibility() {
    const int idx = m_format->currentIndex();
    const bool show_quality = (idx != 1); // Hide only for lossless PNG (keep for JPG, WEBP, PSD)
    const bool is_psd = (idx == 3);
    if (m_quality_row) m_quality_row->setVisible(show_quality);
    if (m_psd_text_row) m_psd_text_row->setVisible(is_psd);
    if (m_tog_zip && m_rad_all) m_tog_zip->setEnabled(m_rad_all->isChecked());
}

ExportRequest export_dialog::request() const {
    ExportRequest r;
    r.output_dir = m_dir_edit->text().trimmed();
    r.batch_output_dir = m_batch_dir_edit->text().trimmed();
    const QStringList fmts = { "JPG", "PNG", "WEBP", "PSD" };
    r.format = fmts.value(m_format->currentIndex(), "PSD");
    r.quality = m_slider_quality ? m_slider_quality->value() : 95;
    r.all_pages = m_rad_all->isChecked();
    r.include_text_layer = m_tog_text_layer->is_checked();
    r.create_zip = m_tog_zip->is_checked();
    return r;
}

void export_dialog::apply_theme() {
    const StudioTheme& t = theme_manager::instance().current();
    const QColor primary_border = t.accent_export.darker(118);
    const QColor primary_hover = t.is_light ? t.accent_export.darker(108) : t.accent_export.lighter(110);

    setStyleSheet(QString(
        "QDialog { background: %1; }"
        "QFrame#ExpCard { background: %2; border: 1px solid %3; border-radius: 10px; }"
        "QFrame#ExpSep { background: %3; border: none; }"
        "QLabel#ExpHeading { color: %4; font-size: 16px; font-weight: 600; background: transparent; }"
        "QLabel#ExpLabel { color: %5; font-size: 12px; font-weight: 500; background: transparent; }"
        "QLabel#ExpMonoVal { color: %4; font-family: 'Cascadia Mono', Consolas, monospace; font-size: 11px; font-weight: 600; background: transparent; }"
        "QRadioButton { color: %4; font-size: 12px; font-weight: 500; spacing: 6px; }"
        "QPushButton#ExpPrimaryBtn { background: %6; color: %7; border: 1px solid %8; border-radius: 7px; font-size: 12px; font-weight: 600; }"
        "QPushButton#ExpPrimaryBtn:hover { background: %9; }"
        "QPushButton#ExpGhostBtn { background: %10; color: %4; border: 1px solid %3; border-radius: 7px; padding: 0 12px; font-size: 12px; font-weight: 500; }"
        "QPushButton#ExpGhostBtn:hover { background: %11; border-color: %12; }")
        .arg(t.bg_base.name())
        .arg(t.bg_surface.name())
        .arg(t.border.name())
        .arg(t.text_primary.name())
        .arg(t.text_secondary.name())
        .arg(t.accent_export.name())
        .arg(t.text_on_accent.name())
        .arg(primary_border.name())
        .arg(primary_hover.name())
        .arg(t.bg_elevated.name())
        .arg(t.bg_hover.name())
        .arg(t.border_strong.name()));

    if (m_btn_export) {
        m_btn_export->setIcon(ui_icons::icon("export", t.text_on_accent, 14));
        m_btn_export->setIconSize(QSize(14, 14));
    }
    if (m_tog_text_layer) m_tog_text_layer->set_accent(t.accent_redraw);
    if (m_tog_zip) m_tog_zip->set_accent(t.accent_redraw);
}
