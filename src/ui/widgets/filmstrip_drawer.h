#ifndef UI_WIDGETS_FILMSTRIP_DRAWER_H
#define UI_WIDGETS_FILMSTRIP_DRAWER_H

#include <QHash>
#include <QHBoxLayout>
#include <QPixmap>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QScrollArea>
#include <QStringList>
#include <QWidget>

// Collapsible bottom chapter page strip with crisp thumbnails, index numbers,
// and active-page highlighting.
class filmstrip_drawer : public QWidget {
    Q_OBJECT

public:
    explicit filmstrip_drawer(QWidget* parent = nullptr);

    void set_files(const QStringList& files, int active_index);
    void set_active_index(int active_index);
    void set_expanded(bool expanded, bool animate = true);
    bool is_expanded() const { return m_expanded; }
    void clear();

signals:
    void page_selected(int index);
    void add_pages_requested();
    void clear_chapter_requested();

private:
    void rebuild();
    void apply_theme();
    QPixmap thumbnail_for(const QString& path);

    QStringList m_files;
    int m_active_index = -1;
    bool m_expanded = false;

    QScrollArea* m_scroll = nullptr;
    QWidget* m_strip_host = nullptr;
    QHBoxLayout* m_strip_layout = nullptr;
    QVector<QPushButton*> m_cards;
    QHash<QString, QPixmap> m_thumb_cache;
    QPropertyAnimation* m_height_anim = nullptr;
};

#endif // UI_WIDGETS_FILMSTRIP_DRAWER_H
