#ifndef CORE_IMAGE_OPS_BUBBLE_GEOMETRY_H
#define CORE_IMAGE_OPS_BUBBLE_GEOMETRY_H

#include <QPointF>
#include <QRectF>
#include <opencv2/opencv.hpp>
#include <vector>

// ==========================================================
// Speech Bubble Interior & Placement Geometry Engine
//
// Computes exact lettering placement rectangles on a cleaned
// manga/manhwa page:
//   - Case A (Free / Off-Bubble / SFX / Side-Dia):
//       Voronoi-gated Hi-SAM mask centroid + axis-projected span
//       (supports tilted axes when |tilt_deg| > 10 deg).
//   - Case B (All Speech / Thought / Shout / Narration / System / ...):
//       Edge-stopped perceptual CIELab gradient-aware interior flood
//       with exact float priority-queue watershed neck splitting for
//       merged figure-8 bubbles and empty adjacent lobes, tail pruning,
//       exact O(HW) maximum-area inscribed rectangle for boxy types,
//       and pole-of-inaccessibility chord-envelope fitting for ovals.
// ==========================================================
namespace bubble_geometry {

struct RegionGeoInput {
    int id = 0;
    cv::Rect rfdetr_box;
    cv::Mat local_hisam_mask; // optional page-coords or ROI-coords binary CV_8UC1
    int ocr_btype_id = 0;
    float tilt_deg = 0.0f;
    bool is_free_class = false; // true for SFX(8), free_text(16), side_dia(4)
    bool is_vertical_source = false;
};

struct RegionGeoResult {
    int id = 0;
    QRectF placement_rect;
    QPointF center;
    bool used_bubble_interior = false;
    bool split_merged_bubble = false;
    float ref_font_px = 0.0f;
};

// Estimates the original lettering pixel size (QFont::setPixelSize equivalent)
// from a pre-dilation Voronoi-gated binary Hi-SAM stroke mask.
// Returns 0.0f when insufficient strokes are present; otherwise clamped to [11.0f, 96.0f].
float estimate_original_font_px(const cv::Mat& gated_hisam_mask, bool is_vertical_source);

std::vector<RegionGeoResult> compute_page_placements(
    const cv::Mat& cleaned_page_rgb,
    const cv::Mat& page_hisam_mask,
    const std::vector<RegionGeoInput>& regions,
    bool mask_out_hisam_text = false);

} // namespace bubble_geometry

#endif // CORE_IMAGE_OPS_BUBBLE_GEOMETRY_H
