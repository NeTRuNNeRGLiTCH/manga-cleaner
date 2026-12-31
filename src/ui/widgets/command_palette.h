#ifndef UI_WIDGETS_COMMAND_PALETTE_H
#define UI_WIDGETS_COMMAND_PALETTE_H

#include <QDialog>
#include <QLineEdit>
#include <QListWidget>
#include <QVector>
#include <functional>

struct PaletteCommand {
    QString title;
    QString category;
    QString shortcut;
    QString icon_name;
    std::function<void()> action;
};

// Raycast / Linear-style Ctrl+K fuzzy command palette.
class command_palette : public QDialog {
    Q_OBJECT

public:
    explicit command_palette(QWidget* parent = nullptr);

    void set_commands(const QVector<PaletteCommand>& cmds);
    void open_palette();

protected:
    bool eventFilter(QObject* obj, QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;

private:
    void rebuild_list(const QString& query);
    void run_selected();
    void apply_theme();

    QLineEdit* m_search = nullptr;
    QListWidget* m_list = nullptr;
    QVector<PaletteCommand> m_commands;
    QVector<int> m_filtered_indices;
};

#endif // UI_WIDGETS_COMMAND_PALETTE_H
