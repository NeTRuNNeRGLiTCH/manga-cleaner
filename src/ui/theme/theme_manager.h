#ifndef UI_THEME_MANAGER_H
#define UI_THEME_MANAGER_H

#include <QColor>
#include <QObject>
#include <QString>
#include <QVector>

enum class StudioPhase {
    Translate = 0,
    Redraw    = 1,
    Typeset   = 2
};

struct StudioTheme {
    QString id;
    QString name;
    QString tagline;
    bool is_light = false;

    // Core surfaces
    QColor canvas_bg;       // Ink desk behind manga/webtoon pages
    QColor canvas_grid;     // Subtle dot-matrix / screentone grid
    QColor bg_base;         // Window base & top command bar
    QColor bg_surface;      // Inspector & floating glass panels
    QColor bg_elevated;     // Cards, inputs, pills
    QColor bg_hover;        // Hover state
    QColor bg_pressed;      // Active/pressed state

    // Borders
    QColor border;          // Crisp 1px structural divider
    QColor border_strong;   // Focused/active outline

    // Typography
    QColor text_primary;
    QColor text_secondary;
    QColor text_muted;
    QColor text_on_accent;

    // Phase & semantic accents
    QColor accent_translate;
    QColor accent_redraw;
    QColor accent_redraw_alt;
    QColor accent_typeset;
    QColor accent_export;
    QColor accent_sfx;
    QColor accent_watermark;
    QColor accent_danger;
};

class theme_manager : public QObject {
    Q_OBJECT

public:
    static theme_manager& instance();

    const QVector<StudioTheme>& themes() const { return m_themes; }
    const StudioTheme& current() const { return m_themes[m_current_index]; }
    int current_index() const { return m_current_index; }

    QColor phase_accent(StudioPhase phase) const;
    QString phase_name(StudioPhase phase) const;

    void set_theme(const QString& theme_id);
    void cycle_theme();
    QString build_app_stylesheet() const;

signals:
    void theme_changed(const StudioTheme& theme);

private:
    theme_manager();
    void register_themes();

    QVector<StudioTheme> m_themes;
    int m_current_index = 0;
};

#endif // UI_THEME_MANAGER_H
