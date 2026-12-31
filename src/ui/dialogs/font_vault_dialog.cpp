#include "font_vault_dialog.h"
#include "src/ui/models/font_vault.h"
#include "src/ui/models/scanlation_doc.h"
#include "src/ui/models/text_shaper.h"
#include "src/ui/theme/icons.h"
#include "src/ui/theme/theme_manager.h"

#include <QFrame>
#include <QInputDialog>
#include <QMessageBox>
#include <QRegularExpression>
#include <QScrollArea>
#include <QVBoxLayout>

namespace {

const QString kSampleEn = "We finally made it past the outer barrier, right on schedule!";
const QString kSampleAr = "لقد وصلنا أخيراً إلى ما وراء الحاجز الخارجي في الموعد المحدد!";
const QString kSampleEs = "¡Por fin logramos cruzar la barrera exterior justo a tiempo!";

bool is_builtin_sample(const QString& text) {
    return text.isEmpty() || text == kSampleEn || text == kSampleAr || text == kSampleEs;
}

QString make_language_code(const QString& name) {
    QString base = name.trimmed().toLower();
    base.replace(QRegularExpression("[^a-z0-9]+"), "_");
    base.remove(QRegularExpression("^_+|_+$"));
    if (base.isEmpty()) base = "profile";

    const auto& langs = font_vault::instance().languages();
    auto exists = [&](const QString& candidate) {
        for (const FontLanguageProfile& lp : langs) {
            if (lp.code == candidate) return true;
        }
        return false;
    };

    if (!exists(base)) return base;
    for (int n = 2; n < 100; ++n) {
        const QString cand = QString("%1_%2").arg(base).arg(n);
        if (!exists(cand)) return cand;
    }
    return base + "_custom";
}

} // namespace

font_vault_dialog::font_vault_dialog(QWidget* parent) : QDialog(parent) {
    setWindowTitle("Font Vault");
    setMinimumSize(880, 600);
    resize(960, 650);
    setWindowFlag(Qt::WindowMaximizeButtonHint, true);

    build_ui();
    connect(&theme_manager::instance(), &theme_manager::theme_changed, this, [this]() { apply_theme(); });

    apply_theme();
    rebuild_language_bar();
    sync_sample_text_for_language(font_vault::instance().active_language_code());
    rebuild_class_list("speech");
}

void font_vault_dialog::build_ui() {
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    // === TOP BAR: MULTI-LANGUAGE / TEAM FONT PROFILE SWITCHER ===
    auto* lang_bar = new QFrame(this);
    lang_bar->setObjectName("VaultLangBar");
    lang_bar->setFixedHeight(48);
    auto* lbl_lay = new QHBoxLayout(lang_bar);
    lbl_lay->setContentsMargins(16, 0, 16, 0);
    lbl_lay->setSpacing(10);

    auto* lk = new QLabel("PROFILE", lang_bar);
    lk->setObjectName("VaultKicker");
    lbl_lay->addWidget(lk);

    auto* pills_scroll = new QScrollArea(lang_bar);
    pills_scroll->setFrameShape(QFrame::NoFrame);
    pills_scroll->setWidgetResizable(true);
    pills_scroll->setFixedHeight(32);
    pills_scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    pills_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    pills_scroll->setStyleSheet("QScrollArea { background: transparent; border: none; }");

    auto* pills_host = new QWidget(pills_scroll);
    pills_host->setStyleSheet("background: transparent;");
    m_lang_pills_layout = new QHBoxLayout(pills_host);
    m_lang_pills_layout->setContentsMargins(0, 2, 0, 2);
    m_lang_pills_layout->setSpacing(6);
    pills_scroll->setWidget(pills_host);
    lbl_lay->addWidget(pills_scroll, 1);

    m_lang_group = new QButtonGroup(this);
    m_lang_group->setExclusive(true);

    m_btn_add_lang = new QPushButton("+ Add Language", lang_bar);
    m_btn_add_lang->setObjectName("VaultTactileBtn");
    m_btn_add_lang->setFixedHeight(28);
    m_btn_add_lang->setCursor(Qt::PointingHandCursor);
    connect(m_btn_add_lang, &QPushButton::clicked, this, [this]() {
        bool ok = false;
        const QString name = QInputDialog::getText(
            this,
            "Add Language Profile",
            "Language or team profile name (e.g. French, Indonesian, Team B Arabic):",
            QLineEdit::Normal,
            "",
            &ok);
        if (!ok || name.trimmed().isEmpty()) return;
        const QString code = make_language_code(name);
        if (font_vault::instance().add_language(code, name.trimmed())) {
            rebuild_language_bar();
            sync_sample_text_for_language(code);
            rebuild_class_list(m_active_id.isEmpty() ? QString("speech") : m_active_id);
        }
    });
    lbl_lay->addWidget(m_btn_add_lang);

    m_btn_rem_lang = new QPushButton(lang_bar);
    m_btn_rem_lang->setObjectName("VaultIconBtn");
    m_btn_rem_lang->setFixedSize(28, 28);
    m_btn_rem_lang->setCursor(Qt::PointingHandCursor);
    m_btn_rem_lang->setToolTip("Remove active language profile");
    connect(m_btn_rem_lang, &QPushButton::clicked, this, [this]() {
        const FontLanguageProfile* active = font_vault::instance().active_language();
        if (!active || font_vault::instance().languages().size() <= 1) return;
        const auto ans = QMessageBox::question(
            this,
            "Remove Language Profile",
            QString("Remove the \"%1\" font profile?").arg(active->name),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No);
        if (ans != QMessageBox::Yes) return;
        if (font_vault::instance().remove_language(active->code)) {
            rebuild_language_bar();
            sync_sample_text_for_language(font_vault::instance().active_language_code());
            rebuild_class_list(m_active_id.isEmpty() ? QString("speech") : m_active_id);
        }
    });
    lbl_lay->addWidget(m_btn_rem_lang);

    outer->addWidget(lang_bar);

    // === MAIN SPLIT: LEFT BUBBLE CLASSES | RIGHT FONT POOL & PREVIEW ===
    auto* body = new QWidget(this);
    auto* root = new QHBoxLayout(body);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // Left Sidebar: Bubble Classes
    auto* left = new QFrame(body);
    left->setObjectName("VaultSidebar");
    left->setFixedWidth(262);
    auto* ll = new QVBoxLayout(left);
    ll->setContentsMargins(14, 14, 14, 14);
    ll->setSpacing(10);

    auto* lhdr = new QHBoxLayout();
    auto* ltitle = new QLabel("BUBBLE CLASSES", left);
    ltitle->setObjectName("VaultKicker");
    m_class_count = new QLabel("16", left);
    m_class_count->setObjectName("VaultBadge");
    lhdr->addWidget(ltitle);
    lhdr->addStretch(1);
    lhdr->addWidget(m_class_count);
    ll->addLayout(lhdr);

    auto* lsub = new QLabel("Assign fonts per class for each language profile.", left);
    lsub->setObjectName("VaultMuted");
    lsub->setWordWrap(true);
    ll->addWidget(lsub);

    m_class_list = new QListWidget(left);
    m_class_list->setObjectName("VaultList");
    m_class_list->setFrameShape(QFrame::NoFrame);
    m_class_list->setSpacing(2);
    connect(m_class_list, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row < 0) return;
        m_active_id = m_class_list->item(row)->data(Qt::UserRole).toString();
        load_selected_class();
    });
    ll->addWidget(m_class_list, 1);

    auto* cls_btn_row = new QHBoxLayout();
    cls_btn_row->setSpacing(6);

    auto* add_cls = new QPushButton("+ Add Class", left);
    add_cls->setObjectName("VaultTactileBtn");
    add_cls->setFixedHeight(32);
    add_cls->setCursor(Qt::PointingHandCursor);
    connect(add_cls, &QPushButton::clicked, this, [this]() {
        bool ok = false;
        const QString name = QInputDialog::getText(
            this,
            "New Bubble Class",
            "Class name (e.g. Demon Voice, Whisper Box, Footnote):",
            QLineEdit::Normal,
            "",
            &ok);
        if (!ok || name.trimmed().isEmpty()) return;
        QString base_id = name.trimmed().toLower();
        base_id.replace(QRegularExpression("[^a-z0-9]+"), "_");
        base_id.remove(QRegularExpression("^_+|_+$"));
        if (base_id.isEmpty()) base_id = "custom_class";
        QString id = base_id;
        auto id_exists = [](const QString& cand) {
            for (const BubbleStyleClass& existing : font_vault::instance().classes()) {
                if (existing.id == cand) return true;
            }
            return false;
        };
        for (int n = 2; id_exists(id) && n < 1000; ++n) {
            id = QString("%1_%2").arg(base_id).arg(n);
        }

        const bool is_ar = (font_vault::instance().active_language_code() == "ar");
        BubbleStyleClass cls;
        cls.id = id;
        cls.name = name.trimmed();
        cls.description = "Custom bubble style class";
        cls.default_shape = TextShapeMode::Diamond;
        cls.badge_color = theme_manager::instance().current().accent_redraw;
        cls.uppercase = !is_ar;
        cls.fonts = { is_ar ? QStringLiteral("Tahoma") : QStringLiteral("Comic Sans MS") };
        if (font_vault::instance().add_custom_class(cls)) {
            rebuild_class_list(cls.id);
        }
    });

    m_btn_rem_class = new QPushButton(left);
    m_btn_rem_class->setObjectName("VaultIconBtn");
    m_btn_rem_class->setFixedSize(32, 32);
    m_btn_rem_class->setCursor(Qt::PointingHandCursor);
    m_btn_rem_class->setToolTip("Remove selected bubble class");
    connect(m_btn_rem_class, &QPushButton::clicked, this, [this]() {
        if (m_active_id.isEmpty() || font_vault::instance().classes().size() <= 1) return;
        if (font_vault::instance().remove_class(m_active_id)) {
            rebuild_class_list();
        }
    });

    cls_btn_row->addWidget(add_cls, 1);
    cls_btn_row->addWidget(m_btn_rem_class);
    ll->addLayout(cls_btn_row);

    root->addWidget(left);

    // Right Studio: Class Config + Font Pool + Live Preview
    auto* right = new QWidget(body);
    auto* rl = new QVBoxLayout(right);
    rl->setContentsMargins(22, 18, 22, 16);
    rl->setSpacing(12);

    auto* hdr_row = new QHBoxLayout();
    m_header_name = new QLabel("Standard Speech", right);
    m_header_name->setObjectName("VaultHeading");
    m_profile_tag = new QLabel("English", right);
    m_profile_tag->setObjectName("VaultBadge");
    hdr_row->addWidget(m_header_name);
    hdr_row->addStretch(1);
    hdr_row->addWidget(m_profile_tag);
    rl->addLayout(hdr_row);

    m_desc_edit = new QLineEdit(right);
    m_desc_edit->setPlaceholderText("Class description...");
    connect(m_desc_edit, &QLineEdit::editingFinished, this, [this]() {
        if (m_loading) return;
        if (const BubbleStyleClass* c = font_vault::instance().find(m_active_id)) {
            BubbleStyleClass upd = *c;
            upd.description = m_desc_edit->text();
            font_vault::instance().update_class(upd);
        }
    });
    rl->addWidget(m_desc_edit);

    // Default shaping & typography flags
    auto* rule_row = new QHBoxLayout();
    rule_row->setSpacing(8);
    auto* slbl = new QLabel("Default Shaping", right);
    slbl->setObjectName("VaultLabel");

    m_shape_combo = new QComboBox(right);
    m_shape_combo->addItems({
        "Diamond (Speech / Thought / Shout)",
        "Rectangle (Narration / System)",
        "Free Wrap (SFX / Floating)"
    });
    m_shape_combo->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    connect(m_shape_combo, &QComboBox::currentIndexChanged, this, [this](int idx) {
        if (m_loading) return;
        if (const BubbleStyleClass* c = font_vault::instance().find(m_active_id)) {
            BubbleStyleClass upd = *c;
            upd.default_shape = (idx == 0)
                ? TextShapeMode::Diamond
                : (idx == 1 ? TextShapeMode::Rectangle : TextShapeMode::Free);
            font_vault::instance().update_class(upd);
            update_live_preview();
        }
    });

    auto make_flag = [&](const QString& txt, const QString& tip) {
        auto* b = new QPushButton(txt, right);
        b->setObjectName("VaultFlagBtn");
        b->setCheckable(true);
        b->setFixedSize(34, 28);
        b->setCursor(Qt::PointingHandCursor);
        b->setToolTip(tip);
        return b;
    };
    m_btn_upper  = make_flag("AA", "Uppercase");
    m_btn_bold   = make_flag("B",  "Bold");
    m_btn_italic = make_flag("I",  "Italic");

    auto save_flags = [this]() {
        if (m_loading) return;
        if (const BubbleStyleClass* c = font_vault::instance().find(m_active_id)) {
            BubbleStyleClass upd = *c;
            upd.uppercase = m_btn_upper->isChecked();
            upd.bold = m_btn_bold->isChecked();
            upd.italic = m_btn_italic->isChecked();
            font_vault::instance().update_class(upd);
            update_live_preview();
        }
    };
    connect(m_btn_upper, &QPushButton::toggled, this, save_flags);
    connect(m_btn_bold, &QPushButton::toggled, this, save_flags);
    connect(m_btn_italic, &QPushButton::toggled, this, save_flags);

    rule_row->addWidget(slbl);
    rule_row->addWidget(m_shape_combo, 1);
    rule_row->addWidget(m_btn_upper);
    rule_row->addWidget(m_btn_bold);
    rule_row->addWidget(m_btn_italic);
    rl->addLayout(rule_row);

    // Split: Font Pool (left) | Live Preview (right)
    auto* split = new QHBoxLayout();
    split->setSpacing(14);

    auto* pool_card = new QFrame(right);
    pool_card->setObjectName("VaultCard");
    auto* pl = new QVBoxLayout(pool_card);
    pl->setContentsMargins(12, 12, 12, 12);
    pl->setSpacing(8);

    auto* pk_row = new QHBoxLayout();
    auto* pk = new QLabel("ASSIGNED FONTS (FIRST = PRIMARY)", pool_card);
    pk->setObjectName("VaultKicker");
    m_btn_promote_font = new QPushButton(pool_card);
    m_btn_promote_font->setObjectName("VaultIconBtn");
    m_btn_promote_font->setFixedSize(24, 22);
    m_btn_promote_font->setCursor(Qt::PointingHandCursor);
    m_btn_promote_font->setToolTip("Set selected font as primary");
    connect(m_btn_promote_font, &QPushButton::clicked, this, [this]() {
        const int row = m_fonts_list->currentRow();
        if (row <= 0) return;
        const BubbleStyleClass* c = font_vault::instance().find(m_active_id);
        if (!c || row >= c->fonts.size()) return;
        QStringList reordered = c->fonts;
        const QString fam = reordered.takeAt(row);
        reordered.prepend(fam);
        font_vault::instance().set_fonts_for(m_active_id, reordered);
        load_selected_class();
    });
    pk_row->addWidget(pk);
    pk_row->addStretch(1);
    pk_row->addWidget(m_btn_promote_font);
    pl->addLayout(pk_row);

    m_fonts_list = new QListWidget(pool_card);
    m_fonts_list->setObjectName("VaultList");
    m_fonts_list->setFrameShape(QFrame::NoFrame);
    connect(m_fonts_list, &QListWidget::currentRowChanged, this, [this](int) { update_live_preview(); });
    pl->addWidget(m_fonts_list, 1);

    auto* add_row = new QHBoxLayout();
    add_row->setSpacing(6);
    m_font_picker = new QFontComboBox(pool_card);
    m_font_picker->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);

    auto* btn_add_f = new QPushButton("Add", pool_card);
    btn_add_f->setObjectName("VaultPrimaryBtn");
    btn_add_f->setFixedSize(54, 28);
    btn_add_f->setCursor(Qt::PointingHandCursor);
    connect(btn_add_f, &QPushButton::clicked, this, [this]() {
        font_vault::instance().add_font_to(m_active_id, m_font_picker->currentFont().family());
        rebuild_class_list(m_active_id);
    });

    auto* btn_rem_f = new QPushButton("Remove", pool_card);
    btn_rem_f->setObjectName("VaultTactileBtn");
    btn_rem_f->setFixedSize(66, 28);
    btn_rem_f->setCursor(Qt::PointingHandCursor);
    connect(btn_rem_f, &QPushButton::clicked, this, [this]() {
        if (auto* cur = m_fonts_list->currentItem()) {
            font_vault::instance().remove_font_from(m_active_id, cur->text());
            rebuild_class_list(m_active_id);
        }
    });

    add_row->addWidget(m_font_picker, 1);
    add_row->addWidget(btn_add_f);
    add_row->addWidget(btn_rem_f);
    pl->addLayout(add_row);

    split->addWidget(pool_card, 1);

    // Live Preview Card
    auto* prev_card = new QFrame(right);
    prev_card->setObjectName("VaultCard");
    auto* pvl = new QVBoxLayout(prev_card);
    pvl->setContentsMargins(12, 12, 12, 12);
    pvl->setSpacing(10);

    auto* pvk = new QLabel("LIVE PREVIEW", prev_card);
    pvk->setObjectName("VaultKicker");
    pvl->addWidget(pvk);

    m_preview_canvas = new QLabel(prev_card);
    m_preview_canvas->setFixedHeight(216);
    m_preview_canvas->setAlignment(Qt::AlignCenter);
    pvl->addWidget(m_preview_canvas, 1);

    m_preview_text = new QLineEdit(kSampleEn, prev_card);
    m_preview_text->setCursorPosition(0);
    m_preview_text->setPlaceholderText("Type sample dialogue...");
    connect(m_preview_text, &QLineEdit::textChanged, this, [this](const QString&) { update_live_preview(); });
    pvl->addWidget(m_preview_text);

    split->addWidget(prev_card, 1);
    rl->addLayout(split, 1);

    // Footer
    auto* foot = new QHBoxLayout();
    auto* btn_reset = new QPushButton("Reset Defaults", right);
    btn_reset->setObjectName("VaultTactileBtn");
    btn_reset->setFixedHeight(32);
    btn_reset->setCursor(Qt::PointingHandCursor);
    connect(btn_reset, &QPushButton::clicked, this, [this]() {
        const auto ans = QMessageBox::question(
            this,
            "Reset Font Vault",
            "Restore all default language profiles and bubble class font lists?",
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No);
        if (ans != QMessageBox::Yes) return;
        font_vault::instance().reset_defaults();
        rebuild_language_bar();
        sync_sample_text_for_language(font_vault::instance().active_language_code());
        rebuild_class_list("speech");
    });

    auto* btn_close = new QPushButton("Done", right);
    btn_close->setObjectName("VaultPrimaryBtn");
    btn_close->setFixedSize(104, 32);
    btn_close->setCursor(Qt::PointingHandCursor);
    connect(btn_close, &QPushButton::clicked, this, &QDialog::accept);

    foot->addWidget(btn_reset);
    foot->addStretch(1);
    foot->addWidget(btn_close);
    rl->addLayout(foot);

    root->addWidget(right, 1);
    outer->addWidget(body, 1);
}

void font_vault_dialog::sync_sample_text_for_language(const QString& lang_code) {
    if (!m_preview_text) return;
    if (!is_builtin_sample(m_preview_text->text())) return;

    if (lang_code == "ar")      m_preview_text->setText(kSampleAr);
    else if (lang_code == "es") m_preview_text->setText(kSampleEs);
    else                        m_preview_text->setText(kSampleEn);
    m_preview_text->setCursorPosition(0);
}

void font_vault_dialog::rebuild_language_bar() {
    while (QLayoutItem* it = m_lang_pills_layout->takeAt(0)) {
        if (QWidget* w = it->widget()) {
            if (auto* btn = qobject_cast<QAbstractButton*>(w)) {
                m_lang_group->removeButton(btn);
            }
            w->hide();
            w->deleteLater();
        }
        delete it;
    }

    const auto& langs = font_vault::instance().languages();
    const QString active_code = font_vault::instance().active_language_code();

    for (int i = 0; i < langs.size(); ++i) {
        const FontLanguageProfile& lp = langs[i];
        auto* pill = new QPushButton(lp.name, m_lang_pills_layout->parentWidget());
        pill->setObjectName("LangPillBtn");
        pill->setCheckable(true);
        pill->setChecked(lp.code == active_code);
        pill->setFixedHeight(26);
        pill->setCursor(Qt::PointingHandCursor);
        m_lang_group->addButton(pill, i);

        const QString code = lp.code;
        connect(pill, &QPushButton::clicked, this, [this, code]() {
            if (font_vault::instance().active_language_code() == code) return;
            font_vault::instance().set_active_language(code);
            rebuild_language_bar();
            sync_sample_text_for_language(code);
            rebuild_class_list(m_active_id.isEmpty() ? QString("speech") : m_active_id);
        });

        m_lang_pills_layout->addWidget(pill);
    }
    m_lang_pills_layout->addStretch(1);

    const FontLanguageProfile* active = font_vault::instance().active_language();
    if (m_profile_tag) {
        m_profile_tag->setText(active ? active->name : QString("English"));
    }
    if (m_btn_rem_lang) {
        m_btn_rem_lang->setVisible(langs.size() > 1);
    }
}

void font_vault_dialog::rebuild_class_list(const QString& select_id) {
    m_class_list->clear();
    const auto& classes = font_vault::instance().classes();
    m_class_count->setText(QString::number(classes.size()));
    if (m_btn_rem_class) {
        m_btn_rem_class->setEnabled(classes.size() > 1);
    }

    int target_row = 0;
    for (int i = 0; i < classes.size(); ++i) {
        const BubbleStyleClass& c = classes[i];
        auto* item = new QListWidgetItem(QString("%1  (%2)").arg(c.name).arg(c.fonts.size()), m_class_list);
        item->setData(Qt::UserRole, c.id);
        item->setSizeHint(QSize(0, 30));
        if (c.id == select_id) target_row = i;
    }
    if (m_class_list->count() > 0) {
        m_class_list->setCurrentRow(target_row);
    }
}

void font_vault_dialog::load_selected_class() {
    const BubbleStyleClass* c = font_vault::instance().find(m_active_id);
    if (!c) return;

    m_loading = true;
    m_header_name->setText(c->name);
    m_desc_edit->setText(c->description);
    m_shape_combo->setCurrentIndex(
        c->default_shape == TextShapeMode::Diamond
            ? 0
            : (c->default_shape == TextShapeMode::Rectangle ? 1 : 2));
    m_btn_upper->setChecked(c->uppercase);
    m_btn_bold->setChecked(c->bold);
    m_btn_italic->setChecked(c->italic);

    m_fonts_list->clear();
    const StudioTheme& th = theme_manager::instance().current();
    for (const QString& f : c->fonts) {
        const QString resolved = font_vault::instance().resolve_installed_family(f);
        auto* item = new QListWidgetItem(f, m_fonts_list);
        item->setFont(QFont(resolved.isEmpty() ? f : resolved, 11));
        item->setSizeHint(QSize(0, 28));
        if (resolved.isEmpty()) {
            item->setForeground(th.text_muted);
            item->setToolTip("Not installed on this PC — will fall back to the next installed font.");
        }
        else {
            item->setToolTip(QString("Installed (%1)").arg(resolved));
        }
    }
    if (m_fonts_list->count() > 0) m_fonts_list->setCurrentRow(0);
    m_loading = false;

    update_live_preview();
}

void font_vault_dialog::update_live_preview() {
    const BubbleStyleClass* c = font_vault::instance().find(m_active_id);
    if (!c) return;

    BubbleItem sample;
    sample.bubble_type_id = c->id;
    sample.translated_text = m_preview_text->text();
    sample.style = scanlation_doc::style_for_bubble_type(c->id);
    if (auto* cur = m_fonts_list->currentItem()) {
        sample.style.font_family = cur->text();
    }
    sample.style.shape_mode = c->default_shape;
    sample.style.uppercase = c->uppercase;
    sample.style.bold = c->bold;
    sample.style.italic = c->italic;

    const QColor bubble_bg = (c->id == "system") ? QColor("#121926") : QColor("#FAF9F6");
    const QPixmap pm = text_shaper::render_preview(sample, QSize(270, 200), bubble_bg);
    m_preview_canvas->setPixmap(pm);
}

void font_vault_dialog::apply_theme() {
    const StudioTheme& t = theme_manager::instance().current();
    QColor pill_bg = t.accent_redraw;
    pill_bg.setAlpha(t.is_light ? 28 : 40);
    const QColor pill_fg = t.is_light ? t.accent_redraw : t.text_primary;
    const QColor primary_bottom = t.accent_redraw_alt.darker(118);

    setStyleSheet(QString(
        "QDialog { background: %1; }"
        "QFrame#VaultLangBar { background: %2; border-bottom: 1px solid %3; }"
        "QFrame#VaultSidebar { background: %2; border-right: 1px solid %3; }"
        "QFrame#VaultCard { background: %2; border: 1px solid %3; border-radius: 8px; }"
        "QLabel#VaultHeading { color: %4; font-size: 16px; font-weight: 700; background: transparent; }"
        "QLabel#VaultKicker { color: %5; font-size: 10px; font-weight: 700; letter-spacing: 1.0px; background: transparent; }"
        "QLabel#VaultLabel { color: %6; font-size: 11px; font-weight: 600; background: transparent; }"
        "QLabel#VaultMuted { color: %5; font-size: 11px; background: transparent; }"
        "QLabel#VaultBadge { color: %6; background: %7; border: 1px solid %3; border-radius: 5px; padding: 1px 7px; font-family: 'Cascadia Mono', Consolas, monospace; font-size: 10px; font-weight: 600; }"
        "QListWidget#VaultList { background: transparent; color: %4; outline: none; font-size: 12px; }"
        "QListWidget#VaultList::item { border-radius: 6px; padding: 4px 9px; }"
        "QListWidget#VaultList::item:selected { background: %8; color: %9; font-weight: 600; }"
        "QListWidget#VaultList::item:hover { background: %10; }"
        "QPushButton#LangPillBtn { background: %7; color: %6; border: 1px solid %3; border-radius: 6px; padding: 0 11px; font-size: 11px; font-weight: 600; }"
        "QPushButton#LangPillBtn:hover { color: %4; background: %10; border-color: %11; }"
        "QPushButton#LangPillBtn:checked { background: %8; color: %9; border-color: %12; }"
        "QPushButton#VaultPrimaryBtn { background: %12; color: %13; border: 1px solid %14; border-bottom: 2px solid %15; border-radius: 6px; font-size: 12px; font-weight: 600; padding: 0 10px; }"
        "QPushButton#VaultPrimaryBtn:hover { background: %16; }"
        "QPushButton#VaultPrimaryBtn:pressed { background: %14; border-bottom: 1px solid %14; padding-top: 1px; }"
        "QPushButton#VaultTactileBtn { background: %7; color: %4; border: 1px solid %3; border-bottom: 2px solid %11; border-radius: 6px; padding: 0 11px; font-size: 11px; font-weight: 600; }"
        "QPushButton#VaultTactileBtn:hover { background: %10; border-color: %11; }"
        "QPushButton#VaultTactileBtn:pressed { background: %17; border-bottom: 1px solid %3; padding-top: 1px; }"
        "QPushButton#VaultIconBtn { background: %7; color: %6; border: 1px solid %3; border-radius: 6px; }"
        "QPushButton#VaultIconBtn:hover { background: %10; border-color: %11; }"
        "QPushButton#VaultIconBtn:disabled { background: %2; color: %5; border-color: %3; }"
        "QPushButton#VaultFlagBtn { background: %7; color: %6; border: 1px solid %3; border-radius: 6px; font-size: 11px; font-weight: 700; }"
        "QPushButton#VaultFlagBtn:hover { color: %4; border-color: %11; }"
        "QPushButton#VaultFlagBtn:checked { background: %8; color: %9; border-color: %12; }")
        .arg(t.bg_base.name(),                     // %1
             t.bg_surface.name(),                  // %2
             t.border.name(),                      // %3
             t.text_primary.name(),                // %4
             t.text_muted.name(),                  // %5
             t.text_secondary.name(),              // %6
             t.bg_elevated.name(),                 // %7
             pill_bg.name(QColor::HexArgb),        // %8
             pill_fg.name(),                       // %9
             t.bg_hover.name(),                    // %10
             t.border_strong.name(),               // %11
             t.accent_redraw.name(),               // %12
             t.text_on_accent.name(),              // %13
             t.accent_redraw_alt.name(),           // %14
             primary_bottom.name(),                // %15
             t.accent_redraw.lighter(108).name(),  // %16
             t.bg_pressed.name()));                // %17

    if (m_btn_rem_lang) {
        m_btn_rem_lang->setIcon(ui_icons::icon("trash", t.text_secondary, 13));
        m_btn_rem_lang->setIconSize(QSize(13, 13));
    }
    if (m_btn_rem_class) {
        m_btn_rem_class->setIcon(ui_icons::icon("trash", t.text_secondary, 13));
        m_btn_rem_class->setIconSize(QSize(13, 13));
    }
    if (m_btn_promote_font) {
        m_btn_promote_font->setIcon(ui_icons::icon("chevron-up", t.text_secondary, 13));
        m_btn_promote_font->setIconSize(QSize(13, 13));
    }
}
