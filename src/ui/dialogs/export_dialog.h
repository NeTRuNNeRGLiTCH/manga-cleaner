#ifndef UI_DIALOGS_EXPORT_DIALOG_H
#define UI_DIALOGS_EXPORT_DIALOG_H

#include <QComboBox>
#include <QDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QSlider>

#include "src/ui/widgets/toggle_switch.h"

struct ExportRequest {
    QString output_dir;
    QString batch_output_dir;
    QString format;
    int quality = 95;
    bool all_pages = false;
    bool include_text_layer = true;
    bool create_zip = false;
};

class export_dialog : public QDialog {
    Q_OBJECT

public:
    explicit export_dialog(int active_page_count, bool has_active_page, QWidget* parent = nullptr);

    ExportRequest request() const;

private:
    void build_ui(int active_page_count, bool has_active_page);
    void update_format_visibility();
    void apply_theme();

    QRadioButton* m_rad_current = nullptr;
    QRadioButton* m_rad_all = nullptr;
    QComboBox* m_format = nullptr;

    QWidget* m_quality_row = nullptr;
    QSlider* m_slider_quality = nullptr;
    QLabel* m_lbl_quality = nullptr;

    QLineEdit* m_dir_edit = nullptr;
    QLineEdit* m_batch_dir_edit = nullptr;

    QWidget* m_psd_text_row = nullptr;
    toggle_switch* m_tog_text_layer = nullptr;
    toggle_switch* m_tog_zip = nullptr;

    QPushButton* m_btn_export = nullptr;
};

#endif // UI_DIALOGS_EXPORT_DIALOG_H
