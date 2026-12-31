#ifndef STORAGE_PSD_EXPORTER_H
#define STORAGE_PSD_EXPORTER_H

#include <QString>
#include <QVector>
#include <opencv2/opencv.hpp>

#include "src/ui/models/scanlation_doc.h"

// ==========================================================
// Pure C++ Adobe Photoshop (8BPS) Native Editable PSD Writer
//
// Zero external ImageMagick dependency. Writes spec-compliant
// Big-Endian 8-bit RGB PSD files with PackBits RLE channels:
//   - Layer 1 (bottom): Original raw scan ("<base>", opaque RGBA, unlocked)
//   - Layer 2 (middle): Cleaned patch ONLY inside cleaning mask
//                       ("C_<base>", tightly cropped RGBA, alpha=0 outside mask)
//   - Layers 3..N:      Native editable Photoshop Type Layers (TySh + ATE v7 Txt2
//                       global text engine + per-paragraph runs + World-Ready RTL
//                       + lfx2 live layer styles + clean unstyled glyph channels)
// ==========================================================
class psd_exporter {
public:
    // Primary rich overload: exports Original + Masked Cleaned Patch + Native Editable Text Layers.
    static bool save_layered_psd(
        const QString& save_path,
        const cv::Mat& original_img_rgb,
        const cv::Mat& cleaned_img_rgb,
        const cv::Mat& cleaning_mask_u8,
        const QVector<BubbleItem>& text_items
    );

    // Backward-compatible overload: exports Original + Diff-Masked Cleaned Patch + optional Raster Text Layer.
    static bool save_layered_psd(
        const QString& save_path,
        const cv::Mat& original_img_rgb,
        const cv::Mat& cleaned_img_rgb,
        const cv::Mat& text_layer_rgba = cv::Mat()
    );
};

#endif // STORAGE_PSD_EXPORTER_H
