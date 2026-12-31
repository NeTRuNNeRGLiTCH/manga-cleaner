#ifndef CORE_INPUT_SHORTCUT_MGR_H
#define CORE_INPUT_SHORTCUT_MGR_H

#include <QHash>
#include <QObject>
#include <QPointer>
#include <QShortcut>
#include <QString>
#include <QVector>
#include <QWidget>

struct ShortcutBindingInfo {
    QString id;
    QString label;
    QString default_key;
};

class shortcut_mgr : public QObject {
    Q_OBJECT

public:
    explicit shortcut_mgr(QWidget* main_window);
    ~shortcut_mgr() override;

    // Registry of user-editable shortcuts shown in Settings
    static QVector<ShortcutBindingInfo> editable_bindings();
    static QString active_sequence_for(const QString& action_id);

    // Live-reloads all QShortcut key sequences from config_mgr
    void reload_from_config();

signals:
    // === HISTORY ===
    void sig_undo_image();
    void sig_redo_image();
    void sig_undo_mask();
    void sig_redo_mask();

    // === EXECUTION ===
    void sig_run_ocr();
    void sig_run_inpaint();

    // === TOOLS & MODES ===
    void sig_tool_select();
    void sig_tool_move();
    void sig_tool_brush();
    void sig_tool_rect();
    void sig_tool_lasso();
    void sig_tool_wand();
    void sig_tool_pipette();
    void sig_tool_add_box();
    void sig_mode_mask();
    void sig_mode_paint();
    void sig_mode_erase();

    // === MODIFIERS ===
    void sig_decrease_value();
    void sig_increase_value();
    void sig_pan_started();
    void sig_pan_ended();

    // === NAVIGATION & SYSTEM ===
    void sig_command_palette();
    void sig_toggle_filmstrip();
    void sig_export();
    void sig_open();
    void sig_open_folder();
    void sig_zoom_in();
    void sig_zoom_out();
    void sig_zoom_fit();
    void sig_toggle_ui();
    void sig_page_next();
    void sig_page_prev();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void register_shortcuts(QWidget* parent);
    QShortcut* create_shortcut(const QString& id, const QString& default_seq, QWidget* parent,
        Qt::ShortcutContext context = Qt::WindowShortcut, bool text_conflicting = false);
    bool is_editable_control(QWidget* widget) const;
    void update_focus_shortcut_gates(QWidget* focus_widget);
    void end_space_pan();

    QPointer<QWidget> m_main_window;
    QHash<QString, QShortcut*> m_shortcuts;
    QVector<QString> m_text_conflicting_ids;
    bool m_space_pressed = false;
};

#endif // CORE_INPUT_SHORTCUT_MGR_H
