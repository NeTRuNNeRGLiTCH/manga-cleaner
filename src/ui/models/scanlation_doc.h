#ifndef UI_MODELS_SCANLATION_DOC_H
#define UI_MODELS_SCANLATION_DOC_H

#include <QColor>
#include <QHash>
#include <QObject>
#include <QRectF>
#include <QString>
#include <QVector>

#include "font_vault.h"

// Matches RF-DETR's domain classes:
//   TextBubble / OffBubbleText -> Hi-SAM + OCR+Metadata + Adaptive Cleaning + Typesetting
//   SFX                        -> Policy-gated cleaning & typesetting
//   Watermark ("others")       -> Direct PatchWiper (bypasses Hi-SAM)
enum class RegionClass {
    TextBubble    = 0,
    OffBubbleText = 1,
    SFX           = 2,
    Watermark     = 3
};

// Matches the 4-Tier Adaptive Cleaning pipeline + PatchWiper
enum class CleanTier {
    Auto        = 0,
    CpuSolid    = 1, // Tier 0: Uniform surrounding color
    CpuGradient = 2, // Tier 1: Smooth gradient reconstruction
    Lama        = 3, // Tier 2: Low/medium variance crop
    Moebius     = 4, // Tier 3: High variance crop (adaptive diffusion steps)
    PatchWiper  = 5  // Transparent watermark removal (no Hi-SAM)
};

struct TextStyleMeta {
    QString font_family = "Comic Sans MS";
    QColor text_color = QColor("#121216");
    bool uppercase = true;
    bool bold = false;
    bool italic = false;

    bool stroke_enabled = true;
    QColor stroke_color = QColor("#FFFFFF");
    int stroke_width = 3;

    bool glow_enabled = false;
    QColor glow_color = QColor("#FFFFFF");
    int glow_size = 6;

    bool gradient_enabled = false;
    QColor gradient_color = QColor("#4B83D4");
    int gradient_angle = 90;

    bool shadow_enabled = false;
    QColor shadow_color = QColor("#000000");
    int shadow_opacity = 65;   // 0..100%
    int shadow_distance = 4;   // px
    int shadow_angle = 135;    // degrees
    int shadow_blur = 6;       // px

    TextShapeMode shape_mode = TextShapeMode::Auto;
    double target_fill = 0.75;
    double line_spacing = 1.12;

    double tilt_deg = 0.0;

    bool stroke_gradient_enabled = false;
    QColor stroke_gradient_color = QColor("#FFFFFF");
    int stroke_gradient_angle = 90;

    bool is_vertical_source = false;
    double ref_font_px = 0.0;
};

struct BubbleItem {
    int id = 0;
    int order_index = 1;       // 1-based manga/webtoon reading order
    QRectF rect;               // Image coordinates
    RegionClass region_class = RegionClass::TextBubble;
    CleanTier clean_tier = CleanTier::Auto;
    QString bubble_type_id = "speech";

    QString ocr_text;          // Source text extracted by custom OCR+Metadata model
    QString translated_text;   // Translated lettering text
    TextStyleMeta style;

    float variance_score = 0.15f; // 0.0 (flat) -> 1.0 (complex line art)
    bool visible = true;
    bool locked = false;
    bool cleaned = false;

    QString display_text() const {
        return translated_text.trimmed().isEmpty() ? ocr_text : translated_text;
    }
};

QString region_class_label(RegionClass cls);
QString clean_tier_label(CleanTier tier);

// Per-page scanlation state synced across Canvas, Minimap, Translate Script,
// Redraw Region Inspector, Typeset Layer Stack, and 3-Layer PSD Export.
class scanlation_doc : public QObject {
    Q_OBJECT

public:
    explicit scanlation_doc(QObject* parent = nullptr);

    void set_active_page(const QString& filepath);
    QString active_page() const { return m_active_page; }

    QVector<BubbleItem> items() const;
    QVector<BubbleItem> items_for_page(const QString& filepath) const;
    const BubbleItem* find(int id) const;
    int selected_id() const { return m_selected_id; }

    int add_item(BubbleItem item);
    void update_item(const BubbleItem& item);
    void remove_item(int id);
    void clear_page();
    void clear_all_pages();
    void set_page_items(const QString& filepath, QVector<BubbleItem> items);
    void select_item(int id, bool request_focus_canvas = false);

    // Populate realistic showcase bubbles (used by Demo Mode & UI inspection)
    void populate_sample_manga(const QString& filepath);
    void populate_sample_webtoon(const QString& filepath);

    // Pure geometric manga reading order: Right-to-Left, Top-to-Bottom (band-grouped).
    static QVector<QRectF> sort_rects_rtl_ttb(QVector<QRectF> rects);

    static TextStyleMeta style_for_bubble_type(const QString& bubble_type_id);

signals:
    void page_changed(const QString& filepath);
    void items_changed();
    void selection_changed(int id);
    void focus_item_requested(int id);

private:
    void reindex_active_page();
    void reindex_page(const QString& filepath);

    QString m_active_page;
    QHash<QString, QVector<BubbleItem>> m_pages;
    int m_selected_id = -1;
    int m_next_id = 1;
};

#endif // UI_MODELS_SCANLATION_DOC_H
