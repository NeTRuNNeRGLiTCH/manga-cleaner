#ifndef CORE_IMAGE_OPS_ADAPTIVE_CLEANER_H
#define CORE_IMAGE_OPS_ADAPTIVE_CLEANER_H

#include <opencv2/opencv.hpp>
#include <vector>

#include "src/core/pipeline/ai_types.h"
#include "src/storage/config_mgr.h"

namespace axis_cleaner_ops {

enum class RegionCleanTier {
    CpuSolid = 0,
    CpuGradient = 1, // Deprecated / unused in 3-tier mode (never assigned by classify_regions)
    Lama = 2,
    Moebius = 3
};

struct CleanRegionPlan {
    int id = 0;
    cv::Rect bbox;
    cv::Mat local_mask; // CV_8UC1 (0 or 255), size == bbox.size()
    RegionCleanTier tier = RegionCleanTier::Lama;
    float variance_score = 0.0f;
    int moebius_steps = 20;
    cv::Scalar solid_rgb; // Robust dominant-cluster inlier RGB (R, G, B, 0)
};

// Optional semantic hint for a detected text region (from RF-DETR / Unified OCR).
// Allows the cleaning router to distinguish enclosed speech bubbles from borderless/SFX text
// while remaining 100% compatible with hintless manual-mask calls.
struct RegionHint {
    cv::Rect bbox;
    int ocr_btype_id = -1; // -1 = unknown, 0..19 Unified OCR slot (4=side_dia, 8=SFX, 16=free_text)
    bool is_sfx = false;
    bool is_borderless = false;
};

// Self-contained output of a CPU-tier clean pass on one region.
// Designed so CPU tiers can run asynchronously in parallel with GPU tiers
// against an immutable snapshot of page_rgb, then composite cleanly back.
struct CpuCleanedPatch {
    cv::Rect roi;          // ROI in page coordinates (padded context around plan.bbox)
    cv::Mat patch_rgb;     // CV_8UC3 cleaned RGB patch
    cv::Mat blend_mask;    // CV_8UC1 (0..255) exact affected mask to copy/blend onto page_rgb
    int region_id = 0;
    RegionCleanTier tier = RegionCleanTier::CpuSolid;
};

// Classifies masked text regions on a 3-channel RGB page into 3 adaptive tiers:
//   Tier 0 (CpuSolid): flat single-color bubbles (tight inner-halo dominant CIELAB mode +
//                      plane-span gradient guard + directional boundary-crossing edge guard)
//   Tier 1 (Lama):     smooth linear/radial gradients, screentones, 2-tone UI boxes, small text,
//                      and enclosed bubbles with glow/shadow halos
//   Tier 2 (Moebius):  complex multi-color / high-structure artwork directly crossing the mask
std::vector<CleanRegionPlan> classify_regions(
    const cv::Mat& page_rgb,
    const cv::Mat& page_mask,
    InpaintEngine mode,
    const AppSettings& settings,
    const std::vector<cv::Rect>& hint_boxes = {},
    const std::vector<RegionHint>& region_hints = {});

// Tier 0: Robust dominant-cluster RGB solid fill with edge-aware 1.5 px anti-aliased feather.
// roi_rgb: CV_8UC3 RGB modified in-place.
// roi_mask: CV_8UC1 binary target mask (> 127 = fill).
// exclude_mask: optional CV_8UC1 mask of all masked regions in this ROI to exclude from ring sampling.
// hint_rgb: optional fallback RGB color if border ring is degenerate.
bool apply_cpu_solid(
    cv::Mat& roi_rgb,
    const cv::Mat& roi_mask,
    const cv::Mat& exclude_mask = cv::Mat(),
    const cv::Scalar* hint_rgb = nullptr);

// Tier 1: Huber-IRLS 2D linear gradient plane + multi-scale Red-Black SOR harmonic residual
// diffusion (handles both linear and curved/radial gradients seamlessly) + 1.5 px edge-aware feather.
// roi_rgb: CV_8UC3 RGB modified in-place.
// roi_mask: CV_8UC1 binary target mask (> 127 = fill).
// exclude_mask: optional CV_8UC1 mask of all masked regions in this ROI to exclude from boundary sampling.
bool apply_cpu_gradient(
    cv::Mat& roi_rgb,
    const cv::Mat& roi_mask,
    const cv::Mat& exclude_mask = cv::Mat());

// Executes the CPU tier (CpuSolid) for a single CleanRegionPlan onto an
// isolated padded patch extracted from page_rgb. Safe to run on a background thread
// concurrently with GPU inference on other regions.
CpuCleanedPatch apply_cpu_tiers_to_patch(
    const cv::Mat& page_rgb,
    const cv::Mat& page_mask,
    const CleanRegionPlan& plan);

// Lightweight isolated ROI job so chapter-level parallel CPU Solid never needs
// to clone entire 15,000 px pages before launching GPU LaMa/Moebius.
struct IsolatedCpuSolidJob {
    cv::Rect roi;           // Padded ROI in page coordinates
    cv::Mat roi_rgb;        // Cloned CV_8UC3 RGB slice of page_rgb(roi)
    cv::Mat roi_target;     // CV_8UC1 binary target mask inside roi
    cv::Mat roi_exclude;    // CV_8UC1 binary mask of OTHER masked regions inside roi
    int region_id = 0;
    cv::Scalar solid_rgb;
};

// Extracts compact isolated ROI jobs for all CpuSolid plans in `plans` (touching only
// the small padded bounding boxes instead of cloning the full page).
std::vector<IsolatedCpuSolidJob> prepare_cpu_solid_jobs(
    const cv::Mat& page_rgb,
    const cv::Mat& page_mask,
    const std::vector<CleanRegionPlan>& plans);

// Executes prepared isolated CPU Solid jobs on any worker thread.
std::vector<CpuCleanedPatch> run_isolated_cpu_solid_jobs(
    const std::vector<IsolatedCpuSolidJob>& jobs);

// Convenience helper: executes all CpuSolid plans from `plans` onto
// disjoint patches (polling task_cancel_requested() between regions).
std::vector<CpuCleanedPatch> run_cpu_tiers_patches(
    const cv::Mat& page_rgb,
    const cv::Mat& page_mask,
    const std::vector<CleanRegionPlan>& plans);

// Composites completed CPU-cleaned patches onto page_rgb strictly within each patch's blend_mask.
void composite_cpu_patches(
    cv::Mat& page_rgb,
    const std::vector<CpuCleanedPatch>& patches);

} // namespace axis_cleaner_ops

#endif // CORE_IMAGE_OPS_ADAPTIVE_CLEANER_H
