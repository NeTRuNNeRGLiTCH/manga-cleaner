#ifndef UI_MODELS_TEXT_SHAPER_H
#define UI_MODELS_TEXT_SHAPER_H

#include <QFont>
#include <QImage>
#include <QPainter>
#include <QPixmap>
#include <QSize>
#include <QStringList>
#include <QVector>
#include <opencv2/opencv.hpp>

#include "scanlation_doc.h"

// ==========================================================
// Scanlation Typesetting Layout & Renderer
//
// Shapes text into authentic manga/manhwa typography:
//   - Diamond shaping: short symmetric top & bottom lines, widest middle
//     (standard speech, thought, shout, sad/whisper bubbles)
//   - Rectangle shaping: balanced uniform line lengths
//     (narration boxes, captions, system panels, titles)
//   - Authentic Arabic Kashida (U+0640) justification for RTL Diamond & Rectangle
//   - Auto-fits font size to cover ~70-80% of the bubble rect
//   - Renders drop shadow, outer glow, stroke (solid/gradient), and fill (solid/gradient)
//   - Exports transparent Layer 3 RGBA image for raster preview / PSD fallback
// ==========================================================
namespace text_shaper {

struct ShapedLayout {
    QStringList lines;
    int pixel_size = 18;
    double line_height = 20.0;
    QRectF bounds;
    QString resolved_font_family;
};

// Detects RTL scripts (Arabic, Hebrew, Syriac, Thaana, N'Ko, Persian & presentation forms).
bool is_rtl_text(const QString& text);

// Resolves TextShapeMode::Auto using the bubble class from font_vault.
TextShapeMode effective_shape(const BubbleItem& item);

// Resolves the actual installed font family to render/export for an item.
QString resolve_font_family(const BubbleItem& item, bool rtl);

// Justifies a single Arabic/RTL line to target_width by inserting calligraphic
// Kashida / Tatweel (U+0640) at valid dual-joining Arabic letter sites.
QString justify_arabic_kashida_line(const QString& line, double target_width, const QFont& font);

// Computes shaped lines + fitted font size covering target_fill (0.70-0.80) of item.rect.
ShapedLayout layout_item(const BubbleItem& item);

// Paints a single typeset bubble onto a QPainter in image coordinates.
void paint_item(QPainter& painter, const BubbleItem& item);

// Renders a compact live preview pixmap (used in Font Vault & Inspector).
QPixmap render_preview(const BubbleItem& item, const QSize& size, const QColor& bg_color);

// Composites every visible non-watermark text item into a full-page RGBA cv::Mat
// for Layer 3 of legacy 3-Layer PSD output.
cv::Mat render_page_text_layer_rgba(const cv::Size& page_size, const QVector<BubbleItem>& items);

} // namespace text_shaper

#endif // UI_MODELS_TEXT_SHAPER_H
