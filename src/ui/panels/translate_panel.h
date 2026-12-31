#ifndef UI_PANELS_TRANSLATE_PANEL_H
#define UI_PANELS_TRANSLATE_PANEL_H

#include <QComboBox>
#include <QLabel>
#include <QPushButton>
#include <QScrollBar>
#include <QSplitter>
#include <QStringList>
#include <QWidget>

#include "src/ui/models/scanlation_doc.h"

class ClipboardLineGutter;
class ClipboardPaneEdit;

// Phase 1 Inspector: Translation Studio
// Continuous two-sided chapter scanlator clipboard (OCR | Translation) separated by
// newlines, with a synced read-only line-number gutter and subtle dotted line guides.
class translate_panel : public QWidget {
    Q_OBJECT

public:
    explicit translate_panel(scanlation_doc* doc, QWidget* parent = nullptr);

    void reload_settings();

    QString ocr_text() const;
    QString translation_text() const;
    QStringList ocr_lines() const;
    QStringList translation_lines() const;

    void set_ocr_text(const QString& text, bool emit_change = false);
    void set_translation_text(const QString& text, bool emit_change = false);
    void set_ocr_lines(const QStringList& lines, bool emit_change = false);
    void set_translation_lines(const QStringList& lines, bool emit_change = false);
    void append_ocr_lines(const QStringList& lines);
    void clear();

signals:
    void translate_page_requested();
    void translate_chapter_requested(); // Retained for API compatibility
    void copy_script_requested(const QString& script_text);
    void translation_clipboard_changed(const QStringList& translation_lines);
    void ocr_clipboard_changed(const QStringList& ocr_lines);

protected:
    void resizeEvent(QResizeEvent* event) override;
    void showEvent(QShowEvent* event) override;

private:
    void build_ui();
    void apply_theme();
    void update_counts_and_scroll();
    void apply_shared_scroll(int top_line);
    void sync_from_doc_items();
    void sync_selection_from_doc();
    void push_translations_to_active_doc(const QStringList& tr_lines);
    void on_line_focused(int line_zero_based);

    scanlation_doc* m_doc = nullptr;
    bool m_programmatic = false;
    bool m_syncing_doc = false;
    bool m_syncing_scroll = false;
    int m_active_line = -1;

    QComboBox* m_src_lang = nullptr;
    QComboBox* m_dst_lang = nullptr;
    QPushButton* m_btn_translate = nullptr;
    QPushButton* m_btn_copy = nullptr;
    QLabel* m_lbl_count = nullptr;

    QWidget* m_col_header = nullptr;
    QSplitter* m_splitter = nullptr;
    ClipboardLineGutter* m_gutter = nullptr;
    ClipboardPaneEdit* m_ocr_edit = nullptr;
    ClipboardPaneEdit* m_tr_edit = nullptr;
    QScrollBar* m_shared_vscroll = nullptr;
};

#endif // UI_PANELS_TRANSLATE_PANEL_H
