#ifndef UI_DIALOGS_FONT_VAULT_DIALOG_H
#define UI_DIALOGS_FONT_VAULT_DIALOG_H

#include <QButtonGroup>
#include <QComboBox>
#include <QDialog>
#include <QFontComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>

// Multi-language Font Vault & Bubble Style Manager:
// Configure per-language team font profiles, assign fonts per bubble class,
// and preview typesetting layout live.
class font_vault_dialog : public QDialog {
    Q_OBJECT

public:
    explicit font_vault_dialog(QWidget* parent = nullptr);

private:
    void build_ui();
    void apply_theme();
    void rebuild_language_bar();
    void rebuild_class_list(const QString& select_id = QString());
    void load_selected_class();
    void update_live_preview();
    void sync_sample_text_for_language(const QString& lang_code);

    QHBoxLayout* m_lang_pills_layout = nullptr;
    QButtonGroup* m_lang_group = nullptr;
    QPushButton* m_btn_add_lang = nullptr;
    QPushButton* m_btn_rem_lang = nullptr;

    QListWidget* m_class_list = nullptr;
    QLabel* m_class_count = nullptr;
    QPushButton* m_btn_rem_class = nullptr;

    QLabel* m_header_name = nullptr;
    QLabel* m_profile_tag = nullptr;
    QLineEdit* m_desc_edit = nullptr;
    QComboBox* m_shape_combo = nullptr;
    QPushButton* m_btn_upper = nullptr;
    QPushButton* m_btn_bold = nullptr;
    QPushButton* m_btn_italic = nullptr;

    QListWidget* m_fonts_list = nullptr;
    QFontComboBox* m_font_picker = nullptr;
    QPushButton* m_btn_promote_font = nullptr;
    QLineEdit* m_preview_text = nullptr;
    QLabel* m_preview_canvas = nullptr;

    QString m_active_id;
    bool m_loading = false;
};

#endif // UI_DIALOGS_FONT_VAULT_DIALOG_H
