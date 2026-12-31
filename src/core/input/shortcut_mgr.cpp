#include "shortcut_mgr.h"
#include "src/storage/config_mgr.h"
#include <QApplication>
#include <QKeyEvent>
#include <QKeySequence>

shortcut_mgr::shortcut_mgr(QWidget* main_window) : QObject(main_window), m_main_window(main_window) {
    if (m_main_window) m_main_window->installEventFilter(this);
    register_shortcuts(main_window);
    reload_from_config();
    if (qApp) {
        connect(qApp, &QApplication::focusChanged, this, [this](QWidget*, QWidget* now) {
            update_focus_shortcut_gates(now);
        });
        update_focus_shortcut_gates(QApplication::focusWidget());
    }
}

shortcut_mgr::~shortcut_mgr() {
    end_space_pan();
}

QVector<ShortcutBindingInfo> shortcut_mgr::editable_bindings() {
    return {
        { "command_palette", "Command Palette",    "Ctrl+K" },
        { "open",            "Import Image",       "Ctrl+O" },
        { "open_folder",     "Import Folder",      "Ctrl+Shift+O" },
        { "export",          "Export Page",        "Ctrl+S" },
        { "undo_mask",       "Undo Mask",          "Ctrl+Z" },
        { "redo_mask",       "Redo Mask",          "Ctrl+Q" },
        { "undo_image",      "Undo Clean / Paint", "Shift+Z" },
        { "redo_image",      "Redo Clean / Paint", "Shift+Q" },
        { "tool_select",     "Select Tool",        "V" },
        { "tool_hand",       "Hand Pan Tool",      "H" },
        { "tool_brush",      "Brush Tool",         "B" },
        { "tool_rect",       "Rectangle Tool",     "M" },
        { "tool_lasso",      "Lasso Tool",         "L" },
        { "tool_wand",       "Magic Wand",         "W" },
        { "mode_mask",       "Mask Mode",          "A" },
        { "tool_eraser",     "Erase Mode",         "E" },
        { "mode_paint",      "Paint Mode",         "P" },
        { "tool_pipette",    "Eyedropper",         "I" },
        { "tool_add_box",    "New Text Box",       "N" },
        { "brush_dec",       "Decrease Brush",     "[" },
        { "brush_inc",       "Increase Brush",     "]" },
        { "toggle_filmstrip","Toggle Filmstrip",   "G" },
        { "toggle_ui",       "Zen Focus Mode",     "Tab" },
        { "zoom_fit",        "Fit View",           "Ctrl+0" },
        { "page_prev",       "Previous Page",      "PgUp" },
        { "page_next",       "Next Page",          "PgDown" }
    };
}

QString shortcut_mgr::active_sequence_for(const QString& action_id) {
    const AppSettings s = config_mgr::instance().get_settings();
    if (s.shortcuts.contains(action_id) && !s.shortcuts.value(action_id).trimmed().isEmpty()) {
        return s.shortcuts.value(action_id);
    }
    for (const ShortcutBindingInfo& b : editable_bindings()) {
        if (b.id == action_id) return b.default_key;
    }
    return QString();
}

void shortcut_mgr::reload_from_config() {
    for (const ShortcutBindingInfo& b : editable_bindings()) {
        if (QShortcut* sc = m_shortcuts.value(b.id, nullptr)) {
            sc->setKey(QKeySequence(active_sequence_for(b.id)));
        }
    }
}

bool shortcut_mgr::is_editable_control(QWidget* widget) const {
    if (!widget) return false;
    if (widget->property("capturing").toBool()) return true;
    return widget->inherits("QLineEdit") ||
           widget->inherits("QTextEdit") ||
           widget->inherits("QPlainTextEdit") ||
           widget->inherits("QSpinBox") ||
           widget->inherits("QDoubleSpinBox") ||
           widget->inherits("QKeySequenceEdit") ||
           widget->inherits("QTableWidget");
}

void shortcut_mgr::update_focus_shortcut_gates(QWidget* focus_widget) {
    const bool in_modal = (QApplication::activeModalWidget() != nullptr);
    const bool suppress_text = in_modal || is_editable_control(focus_widget);
    for (const QString& id : m_text_conflicting_ids) {
        if (QShortcut* sc = m_shortcuts.value(id, nullptr)) {
            sc->setEnabled(!suppress_text);
        }
    }
    if (suppress_text) {
        end_space_pan();
    }
}

void shortcut_mgr::end_space_pan() {
    if (m_space_pressed) {
        m_space_pressed = false;
        emit sig_pan_ended();
    }
}

bool shortcut_mgr::eventFilter(QObject* watched, QEvent* event) {
    if (event->type() == QEvent::KeyPress) {
        auto* ke = static_cast<QKeyEvent*>(event);
        if (!is_editable_control(QApplication::focusWidget())) {
            if (ke->key() == Qt::Key_Space && !ke->isAutoRepeat()) {
                m_space_pressed = true;
                emit sig_pan_started();
            }
        }
    }
    else if (event->type() == QEvent::KeyRelease) {
        auto* ke = static_cast<QKeyEvent*>(event);
        if (ke->key() == Qt::Key_Space && !ke->isAutoRepeat()) {
            end_space_pan();
        }
    }
    return QObject::eventFilter(watched, event);
}

void shortcut_mgr::register_shortcuts(QWidget* parent) {
    // Text-conflicting shortcuts are dynamically disabled whenever an editable widget
    // (Translation clipboard, Typeset editor, search input, spinbox, or modal dialog) has focus,
    // so typing uppercase 'Z' (Shift+Z), 'Q' (Shift+Q), Ctrl+Z, Tab, PgUp/PgDown, or letters
    // is NEVER stolen by canvas shortcuts.
    connect(create_shortcut("undo_mask",  "Ctrl+Z",  parent, Qt::WindowShortcut, true), &QShortcut::activated, this, [this]() {
        if (!is_editable_control(QApplication::focusWidget())) emit sig_undo_mask();
    });
    connect(create_shortcut("redo_mask",  "Ctrl+Q",  parent, Qt::WindowShortcut, true), &QShortcut::activated, this, [this]() {
        if (!is_editable_control(QApplication::focusWidget())) emit sig_redo_mask();
    });
    connect(create_shortcut("undo_image", "Shift+Z", parent, Qt::WindowShortcut, true), &QShortcut::activated, this, [this]() {
        if (!is_editable_control(QApplication::focusWidget())) emit sig_undo_image();
    });
    connect(create_shortcut("redo_image", "Shift+Q", parent, Qt::WindowShortcut, true), &QShortcut::activated, this, [this]() {
        if (!is_editable_control(QApplication::focusWidget())) emit sig_redo_image();
    });

    connect(create_shortcut("command_palette", "Ctrl+K", parent), &QShortcut::activated, this, &shortcut_mgr::sig_command_palette);

    connect(create_shortcut("run_detect", "1", parent, Qt::WindowShortcut, true), &QShortcut::activated, this, [this]() {
        if (!is_editable_control(QApplication::focusWidget())) emit sig_run_ocr();
    });
    connect(create_shortcut("run_clean", "2", parent, Qt::WindowShortcut, true), &QShortcut::activated, this, [this]() {
        if (!is_editable_control(QApplication::focusWidget())) emit sig_run_inpaint();
    });

    connect(create_shortcut("tool_select", "V", parent, Qt::WindowShortcut, true), &QShortcut::activated, this, [this]() {
        if (!is_editable_control(QApplication::focusWidget())) emit sig_tool_select();
    });
    connect(create_shortcut("tool_brush", "B", parent, Qt::WindowShortcut, true), &QShortcut::activated, this, [this]() {
        if (!is_editable_control(QApplication::focusWidget())) emit sig_tool_brush();
    });
    connect(create_shortcut("mode_mask", "A", parent, Qt::WindowShortcut, true), &QShortcut::activated, this, [this]() {
        if (!is_editable_control(QApplication::focusWidget())) emit sig_mode_mask();
    });
    connect(create_shortcut("tool_eraser", "E", parent, Qt::WindowShortcut, true), &QShortcut::activated, this, [this]() {
        if (!is_editable_control(QApplication::focusWidget())) emit sig_mode_erase();
    });
    connect(create_shortcut("mode_paint", "P", parent, Qt::WindowShortcut, true), &QShortcut::activated, this, [this]() {
        if (!is_editable_control(QApplication::focusWidget())) emit sig_mode_paint();
    });
    connect(create_shortcut("tool_rect", "M", parent, Qt::WindowShortcut, true), &QShortcut::activated, this, [this]() {
        if (!is_editable_control(QApplication::focusWidget())) emit sig_tool_rect();
    });
    connect(create_shortcut("tool_lasso", "L", parent, Qt::WindowShortcut, true), &QShortcut::activated, this, [this]() {
        if (!is_editable_control(QApplication::focusWidget())) emit sig_tool_lasso();
    });
    connect(create_shortcut("tool_wand", "W", parent, Qt::WindowShortcut, true), &QShortcut::activated, this, [this]() {
        if (!is_editable_control(QApplication::focusWidget())) emit sig_tool_wand();
    });
    connect(create_shortcut("tool_hand", "H", parent, Qt::WindowShortcut, true), &QShortcut::activated, this, [this]() {
        if (!is_editable_control(QApplication::focusWidget())) emit sig_tool_move();
    });
    connect(create_shortcut("tool_pipette", "I", parent, Qt::WindowShortcut, true), &QShortcut::activated, this, [this]() {
        if (!is_editable_control(QApplication::focusWidget())) emit sig_tool_pipette();
    });
    connect(create_shortcut("tool_add_box", "N", parent, Qt::WindowShortcut, true), &QShortcut::activated, this, [this]() {
        if (!is_editable_control(QApplication::focusWidget())) emit sig_tool_add_box();
    });
    connect(create_shortcut("toggle_filmstrip", "G", parent, Qt::WindowShortcut, true), &QShortcut::activated, this, [this]() {
        if (!is_editable_control(QApplication::focusWidget())) emit sig_toggle_filmstrip();
    });

    connect(create_shortcut("brush_dec", "[", parent, Qt::WindowShortcut, true), &QShortcut::activated, this, [this]() {
        if (!is_editable_control(QApplication::focusWidget())) emit sig_decrease_value();
    });
    connect(create_shortcut("brush_inc", "]", parent, Qt::WindowShortcut, true), &QShortcut::activated, this, [this]() {
        if (!is_editable_control(QApplication::focusWidget())) emit sig_increase_value();
    });

    connect(create_shortcut("export",      "Ctrl+S",       parent), &QShortcut::activated, this, &shortcut_mgr::sig_export);
    connect(create_shortcut("open",        "Ctrl+O",       parent), &QShortcut::activated, this, &shortcut_mgr::sig_open);
    connect(create_shortcut("open_folder", "Ctrl+Shift+O", parent), &QShortcut::activated, this, &shortcut_mgr::sig_open_folder);
    connect(create_shortcut("zoom_in",     "Ctrl+=",       parent), &QShortcut::activated, this, &shortcut_mgr::sig_zoom_in);
    connect(create_shortcut("zoom_out",    "Ctrl+-",       parent), &QShortcut::activated, this, &shortcut_mgr::sig_zoom_out);
    connect(create_shortcut("zoom_fit",    "Ctrl+0",       parent), &QShortcut::activated, this, &shortcut_mgr::sig_zoom_fit);
    connect(create_shortcut("toggle_ui",   "Tab",          parent, Qt::WindowShortcut, true), &QShortcut::activated, this, [this]() {
        if (!is_editable_control(QApplication::focusWidget())) emit sig_toggle_ui();
    });
    connect(create_shortcut("page_next",   "PgDown",       parent, Qt::WindowShortcut, true), &QShortcut::activated, this, [this]() {
        if (!is_editable_control(QApplication::focusWidget())) emit sig_page_next();
    });
    connect(create_shortcut("page_prev",   "PgUp",         parent, Qt::WindowShortcut, true), &QShortcut::activated, this, [this]() {
        if (!is_editable_control(QApplication::focusWidget())) emit sig_page_prev();
    });
}

QShortcut* shortcut_mgr::create_shortcut(const QString& id, const QString& default_seq, QWidget* parent, Qt::ShortcutContext context, bool text_conflicting) {
    auto* sc = new QShortcut(QKeySequence(default_seq), parent);
    sc->setContext(context);
    m_shortcuts.insert(id, sc);
    if (text_conflicting) {
        m_text_conflicting_ids.push_back(id);
    }
    return sc;
}
