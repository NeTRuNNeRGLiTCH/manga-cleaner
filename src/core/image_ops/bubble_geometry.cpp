#include "bubble_geometry.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <queue>
#include <utility>
#include <vector>

namespace bubble_geometry {

namespace {

constexpr double kPi = 3.14159265358979323846;

bool is_free_region(const RegionGeoInput& reg) {
    if (reg.is_free_class) return true;
    return reg.ocr_btype_id == 4   // side_dia
        || reg.ocr_btype_id == 8   // SFX
        || reg.ocr_btype_id == 16; // free_text
}

bool is_rectangular_bubble(int ocr_btype_id) {
    return ocr_btype_id == 5   // narrator
        || ocr_btype_id == 9   // system
        || ocr_btype_id == 12  // titles
        || ocr_btype_id == 13  // electronic
        || ocr_btype_id == 15; // paper
}

cv::Rect clamp_rect_to_page(const cv::Rect& r, int page_w, int page_h) {
    if (page_w <= 0 || page_h <= 0) return cv::Rect();
    const int x1 = std::clamp(r.x, 0, page_w - 1);
    const int y1 = std::clamp(r.y, 0, page_h - 1);
    const int x2 = std::clamp(r.x + std::max(1, r.width), x1 + 1, page_w);
    const int y2 = std::clamp(r.y + std::max(1, r.height), y1 + 1, page_h);
    return cv::Rect(x1, y1, x2 - x1, y2 - y1);
}

QRectF clamp_qrect_to_page(QRectF r, double page_w, double page_h) {
    if (page_w <= 0.0 || page_h <= 0.0) return r;
    const double w = std::min(std::max(1.0, r.width()), page_w);
    const double h = std::min(std::max(1.0, r.height()), page_h);
    double left = r.left();
    double top = r.top();
    if (left < 0.0) left = 0.0;
    if (top < 0.0) top = 0.0;
    if (left + w > page_w) left = std::max(0.0, page_w - w);
    if (top + h > page_h) top = std::max(0.0, page_h - h);
    return QRectF(left, top, w, h);
}

// Medial spine segment for a box (capsule/stadium Voronoi primitive).
// Prevents wide/tall boxes from having their ends stolen by nearby smaller boxes
// while preserving exact Euclidean bisection between adjacent similar-sized boxes.
struct MedialSpine {
    double ax = 0.0, ay = 0.0;
    double bx = 0.0, by = 0.0;
};

MedialSpine build_spine(const cv::Rect& r) {
    const double cx = r.x + r.width * 0.5;
    const double cy = r.y + r.height * 0.5;
    MedialSpine s;
    if (r.width > r.height) {
        const double inset = r.height * 0.5;
        s.ax = r.x + inset;
        s.bx = (r.x + r.width) - inset;
        if (s.ax > s.bx) { s.ax = s.bx = cx; }
        s.ay = s.by = cy;
    }
    else {
        const double inset = r.width * 0.5;
        s.ay = r.y + inset;
        s.by = (r.y + r.height) - inset;
        if (s.ay > s.by) { s.ay = s.by = cy; }
        s.ax = s.bx = cx;
    }
    return s;
}

double dist2_point_spine(double px, double py, const MedialSpine& s) {
    const double vx = s.bx - s.ax;
    const double vy = s.by - s.ay;
    const double len2 = vx * vx + vy * vy;
    if (len2 <= 1e-6) {
        const double dx = px - s.ax;
        const double dy = py - s.ay;
        return dx * dx + dy * dy;
    }
    const double t = std::clamp(((px - s.ax) * vx + (py - s.ay) * vy) / len2, 0.0, 1.0);
    const double proj_x = s.ax + t * vx;
    const double proj_y = s.ay + t * vy;
    const double dx = px - proj_x;
    const double dy = py - proj_y;
    return dx * dx + dy * dy;
}

cv::Mat ensure_binary_u8(const cv::Mat& src) {
    if (src.empty()) return cv::Mat();
    cv::Mat gray;
    if (src.channels() == 1) {
        if (src.type() == CV_8UC1) {
            gray = src;
        }
        else {
            src.convertTo(gray, CV_8UC1);
        }
    }
    else if (src.channels() == 3) {
        cv::cvtColor(src, gray, cv::COLOR_BGR2GRAY);
    }
    else if (src.channels() == 4) {
        cv::cvtColor(src, gray, cv::COLOR_BGRA2GRAY);
    }
    else {
        return cv::Mat();
    }
    cv::Mat bin;
    cv::threshold(gray, bin, 0, 255, cv::THRESH_BINARY);
    return bin;
}

// Extracts region i's binary Hi-SAM mask in clamped_box coordinates (size == clamped_box.size()).
cv::Mat extract_region_mask(
    const RegionGeoInput& reg,
    const cv::Rect& clamped_box,
    const cv::Mat& page_mask_u8,
    const cv::Size& page_size)
{
    if (clamped_box.width <= 0 || clamped_box.height <= 0) return cv::Mat();

    if (!reg.local_hisam_mask.empty()) {
        const cv::Mat bin = ensure_binary_u8(reg.local_hisam_mask);
        if (!bin.empty()) {
            // Case 1: local mask is in full page coordinates
            if (bin.size() == page_size) {
                return bin(clamped_box).clone();
            }
            // Case 2: local mask matches clamped_box directly
            if (bin.size() == clamped_box.size()) {
                return bin.clone();
            }
            // Case 3: local mask matches unclamped rfdetr_box coordinates
            if (bin.size() == reg.rfdetr_box.size() && reg.rfdetr_box.width > 0 && reg.rfdetr_box.height > 0) {
                const int ox = std::clamp(clamped_box.x - reg.rfdetr_box.x, 0, bin.cols - 1);
                const int oy = std::clamp(clamped_box.y - reg.rfdetr_box.y, 0, bin.rows - 1);
                const int ow = std::min(clamped_box.width, bin.cols - ox);
                const int oh = std::min(clamped_box.height, bin.rows - oy);
                if (ow == clamped_box.width && oh == clamped_box.height) {
                    return bin(cv::Rect(ox, oy, ow, oh)).clone();
                }
            }
            // Fallback: resize to clamped_box
            cv::Mat resized;
            cv::resize(bin, resized, clamped_box.size(), 0.0, 0.0, cv::INTER_NEAREST);
            return resized;
        }
    }

    if (!page_mask_u8.empty() && page_mask_u8.size() == page_size) {
        return page_mask_u8(clamped_box).clone();
    }

    return cv::Mat();
}

// Applies medial-spine Voronoi gating against neighboring regions so adjacent text never pollutes.
cv::Mat voronoi_gate_mask(
    const cv::Mat& local_mask,
    int self_idx,
    const std::vector<cv::Rect>& clamped_boxes,
    const std::vector<MedialSpine>& spines)
{
    if (local_mask.empty()) return cv::Mat();
    const cv::Rect& box_i = clamped_boxes[self_idx];
    const MedialSpine& spine_i = spines[self_idx];

    // Collect only nearby neighbors whose slightly padded boxes intersect box_i
    std::vector<int> neighbors;
    const cv::Rect search_i(box_i.x - 12, box_i.y - 12, box_i.width + 24, box_i.height + 24);
    for (int j = 0; j < static_cast<int>(clamped_boxes.size()); ++j) {
        if (j == self_idx) continue;
        if ((clamped_boxes[j] & search_i).area() > 0) {
            neighbors.push_back(j);
        }
    }
    if (neighbors.empty()) return local_mask.clone();

    cv::Mat gated = cv::Mat::zeros(local_mask.size(), CV_8UC1);
    int kept = 0;
    for (int y = 0; y < local_mask.rows; ++y) {
        const uint8_t* src_row = local_mask.ptr<uint8_t>(y);
        uint8_t* dst_row = gated.ptr<uint8_t>(y);
        const double py = static_cast<double>(box_i.y + y) + 0.5;
        for (int x = 0; x < local_mask.cols; ++x) {
            if (src_row[x] == 0) continue;
            const double px = static_cast<double>(box_i.x + x) + 0.5;
            const double d_self = dist2_point_spine(px, py, spine_i);
            bool owned = true;
            for (int nb : neighbors) {
                if (dist2_point_spine(px, py, spines[nb]) < d_self) {
                    owned = false;
                    break;
                }
            }
            if (owned) {
                dst_row[x] = 255;
                ++kept;
            }
        }
    }

    // If duplicate overlapping boxes gated out everything, retain the raw local mask
    if (kept == 0) return local_mask.clone();
    return gated;
}

cv::Point2d mask_centroid_page(const cv::Mat& mask_in_box, const cv::Rect& box) {
    const cv::Point2d fallback(box.x + box.width * 0.5, box.y + box.height * 0.5);
    if (mask_in_box.empty()) return fallback;
    double sx = 0.0;
    double sy = 0.0;
    int count = 0;
    for (int y = 0; y < mask_in_box.rows; ++y) {
        const uint8_t* row = mask_in_box.ptr<uint8_t>(y);
        for (int x = 0; x < mask_in_box.cols; ++x) {
            if (row[x] != 0) {
                sx += static_cast<double>(box.x + x) + 0.5;
                sy += static_cast<double>(box.y + y) + 0.5;
                ++count;
            }
        }
    }
    if (count == 0) return fallback;
    return cv::Point2d(sx / count, sy / count);
}

float quantile_of(std::vector<float> vals, double q) {
    if (vals.empty()) return 0.0f;
    const size_t idx = std::min(vals.size() - 1,
        static_cast<size_t>(std::floor(std::clamp(q, 0.0, 1.0) * static_cast<double>(vals.size() - 1))));
    std::nth_element(vals.begin(), vals.begin() + static_cast<ptrdiff_t>(idx), vals.end());
    return vals[idx];
}

double quantile_of_double(std::vector<double> vals, double q) {
    if (vals.empty()) return 0.0;
    const size_t idx = std::min(vals.size() - 1,
        static_cast<size_t>(std::floor(std::clamp(q, 0.0, 1.0) * static_cast<double>(vals.size() - 1))));
    std::nth_element(vals.begin(), vals.begin() + static_cast<ptrdiff_t>(idx), vals.end());
    return vals[idx];
}

// Compute exact Euclidean distance transform with a 1px zero border so ROI edges
// never leave unbounded distance values during placement rect fitting.
cv::Mat compute_distance_transform(const cv::Mat& binary_u8) {
    cv::Mat padded;
    cv::copyMakeBorder(binary_u8, padded, 1, 1, 1, 1, cv::BORDER_CONSTANT, cv::Scalar(0));
    cv::Mat dist_padded;
    cv::distanceTransform(padded, dist_padded, cv::DIST_L2, 5);
    return dist_padded(cv::Rect(1, 1, binary_u8.cols, binary_u8.rows)).clone();
}

// Replicate-padded Euclidean distance transform for neck/constriction detection:
// when an empty adjacent lobe crosses the 1.45x ROI frame on one side, replicating the
// ROI edge lets distanceTransform measure true clearance to the bubble's ink outline
// rather than collapsing artificially to 0 against the ROI crop wall.
cv::Mat compute_neck_distance_transform(const cv::Mat& binary_u8) {
    const int pad = std::clamp(std::max(binary_u8.cols, binary_u8.rows) / 2, 16, 180);
    cv::Mat rep;
    cv::copyMakeBorder(binary_u8, rep, pad, pad, pad, pad, cv::BORDER_REPLICATE);
    cv::Mat padded;
    cv::copyMakeBorder(rep, padded, 1, 1, 1, 1, cv::BORDER_CONSTANT, cv::Scalar(0));
    cv::Mat dist_padded;
    cv::distanceTransform(padded, dist_padded, cv::DIST_L2, 5);
    return dist_padded(cv::Rect(pad + 1, pad + 1, binary_u8.cols, binary_u8.rows)).clone();
}

// Fill enclosed interior holes (up to 30% of interior area) so smudges/halftone specks
// never punch false holes into the distance transform.
void fill_interior_holes(cv::Mat& interior_u8) {
    const int total_fg = cv::countNonZero(interior_u8);
    if (total_fg <= 0) return;

    cv::Mat inv;
    cv::bitwise_not(interior_u8, inv);

    cv::Mat padded;
    cv::copyMakeBorder(inv, padded, 1, 1, 1, 1, cv::BORDER_CONSTANT, cv::Scalar(255));
    cv::floodFill(padded, cv::Point(0, 0), cv::Scalar(128));

    cv::Mat holes = (padded(cv::Rect(1, 1, interior_u8.cols, interior_u8.rows)) == 255);
    if (cv::countNonZero(holes) == 0) return;

    cv::Mat labels, stats, centroids;
    const int ncomp = cv::connectedComponentsWithStats(holes, labels, stats, centroids, 4, CV_32S);
    const int max_hole_area = std::max(64, static_cast<int>(std::round(total_fg * 0.30)));

    for (int c = 1; c < ncomp; ++c) {
        const int area = stats.at<int>(c, cv::CC_STAT_AREA);
        if (area <= max_hole_area) {
            interior_u8.setTo(255, labels == c);
        }
    }
}

// Snap a point to the nearest non-zero pixel of mask_u8 within max_radius.
cv::Point snap_to_mask(const cv::Mat& mask_u8, cv::Point p, int max_radius) {
    const int w = mask_u8.cols;
    const int h = mask_u8.rows;
    p.x = std::clamp(p.x, 0, w - 1);
    p.y = std::clamp(p.y, 0, h - 1);
    if (mask_u8.at<uint8_t>(p.y, p.x) != 0) return p;

    int best_d2 = std::numeric_limits<int>::max();
    cv::Point best(-1, -1);
    const int y0 = std::max(0, p.y - max_radius);
    const int y1 = std::min(h - 1, p.y + max_radius);
    const int x0 = std::max(0, p.x - max_radius);
    const int x1 = std::min(w - 1, p.x + max_radius);
    for (int y = y0; y <= y1; ++y) {
        const uint8_t* row = mask_u8.ptr<uint8_t>(y);
        for (int x = x0; x <= x1; ++x) {
            if (row[x] == 0) continue;
            const int dx = x - p.x;
            const int dy = y - p.y;
            const int d2 = dx * dx + dy * dy;
            if (d2 < best_d2) {
                best_d2 = d2;
                best = cv::Point(x, y);
            }
        }
    }
    return best;
}

// Exact widest-path (maximum-bottleneck path) map from start_pt inside mask_u8 on float D.
// bottleneck[q] = max over all interior paths (start_pt -> q) of min_{u on path} D[u].
// Gives the exact geometric saddle height between two lobes even across curved necks!
cv::Mat compute_widest_path_bottleneck(
    const cv::Mat& mask_u8,
    const cv::Mat& dist_f32,
    cv::Point start_pt)
{
    const int w = mask_u8.cols;
    const int h = mask_u8.rows;
    cv::Mat bn = cv::Mat::zeros(h, w, CV_32FC1);
    if (start_pt.x < 0 || start_pt.x >= w || start_pt.y < 0 || start_pt.y >= h) return bn;
    if (mask_u8.at<uint8_t>(start_pt.y, start_pt.x) == 0) return bn;

    struct Node {
        float cap;
        int idx;
        bool operator<(const Node& o) const { return cap < o.cap; } // max-heap
    };

    std::priority_queue<Node> pq;
    const float start_cap = dist_f32.at<float>(start_pt.y, start_pt.x);
    bn.at<float>(start_pt.y, start_pt.x) = start_cap;
    pq.push({ start_cap, start_pt.y * w + start_pt.x });

    static constexpr int kDx[4] = { -1, 1, 0, 0 };
    static constexpr int kDy[4] = { 0, 0, -1, 1 };

    while (!pq.empty()) {
        const Node cur = pq.top();
        pq.pop();
        const int cy = cur.idx / w;
        const int cx = cur.idx % w;
        if (cur.cap + 1e-5f < bn.at<float>(cy, cx)) continue;

        for (int dir = 0; dir < 4; ++dir) {
            const int nx = cx + kDx[dir];
            const int ny = cy + kDy[dir];
            if (nx < 0 || nx >= w || ny < 0 || ny >= h) continue;
            if (mask_u8.at<uint8_t>(ny, nx) == 0) continue;
            const float ncap = std::min(cur.cap, dist_f32.at<float>(ny, nx));
            float& dst = bn.at<float>(ny, nx);
            if (ncap > dst + 1e-5f) {
                dst = ncap;
                pq.push({ ncap, ny * w + nx });
            }
        }
    }
    return bn;
}

// Exact priority-queue float watershed on -D (max-heap on float D, zero quantization loss).
// Cuts merged bubbles precisely along the narrowest geometric waist/neck.
// Markers have positive labels (label 1 = target basin, labels >= 2 = competing basins).
cv::Mat priority_queue_watershed(
    const cv::Mat& mask_u8,
    const cv::Mat& dist_f32,
    const std::vector<std::pair<cv::Point, int>>& markers,
    bool pure_geodesic_mode = false)
{
    const int w = mask_u8.cols;
    const int h = mask_u8.rows;
    cv::Mat labels = cv::Mat::zeros(h, w, CV_32SC1);

    struct WsNode {
        float d;
        int hop;
        int idx;
        int label;
        bool operator<(const WsNode& o) const {
            if (std::abs(d - o.d) > 1e-4f) return d < o.d; // higher D first
            return hop > o.hop;                            // smaller hop first on plateaus
        }
    };

    std::priority_queue<WsNode> pq;
    for (const auto& mk : markers) {
        const cv::Point& pt = mk.first;
        if (pt.x < 0 || pt.x >= w || pt.y < 0 || pt.y >= h) continue;
        if (mask_u8.at<uint8_t>(pt.y, pt.x) == 0) continue;
        if (labels.at<int>(pt.y, pt.x) != 0) continue;
        labels.at<int>(pt.y, pt.x) = mk.second;
        const float prio = pure_geodesic_mode ? 0.0f : dist_f32.at<float>(pt.y, pt.x);
        pq.push({ prio, 0, pt.y * w + pt.x, mk.second });
    }

    static constexpr int kDx[4] = { -1, 1, 0, 0 };
    static constexpr int kDy[4] = { 0, 0, -1, 1 };

    while (!pq.empty()) {
        const WsNode cur = pq.top();
        pq.pop();
        const int cy = cur.idx / w;
        const int cx = cur.idx % w;

        for (int dir = 0; dir < 4; ++dir) {
            const int nx = cx + kDx[dir];
            const int ny = cy + kDy[dir];
            if (nx < 0 || nx >= w || ny < 0 || ny >= h) continue;
            if (mask_u8.at<uint8_t>(ny, nx) == 0) continue;
            int& nlabel = labels.at<int>(ny, nx);
            if (nlabel != 0) continue;
            nlabel = cur.label;
            const float prio = pure_geodesic_mode ? 0.0f : dist_f32.at<float>(ny, nx);
            pq.push({ prio, cur.hop + 1, ny * w + nx, cur.label });
        }
    }
    return labels;
}

// Constrained steepest-ascent hill-climb on D_smooth inside mask_u8.
// Optionally stays inside the caller's medial-spine Voronoi cell among competing bubble regions.
cv::Point hill_climb_peak(
    const cv::Mat& mask_u8,
    const cv::Mat& dist_smooth,
    cv::Point start_pt,
    int self_region_idx,
    const std::vector<int>& competing_regions,
    const std::vector<MedialSpine>& spines,
    const cv::Rect& roi,
    double work_scale)
{
    const int w = mask_u8.cols;
    const int h = mask_u8.rows;
    cv::Point cur = start_pt;
    const double inv_scale = 1.0 / std::max(1e-6, work_scale);

    for (int iter = 0; iter < 512; ++iter) {
        float best_val = dist_smooth.at<float>(cur.y, cur.x);
        cv::Point best_pt = cur;
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                if (dx == 0 && dy == 0) continue;
                const int nx = cur.x + dx;
                const int ny = cur.y + dy;
                if (nx < 0 || nx >= w || ny < 0 || ny >= h) continue;
                if (mask_u8.at<uint8_t>(ny, nx) == 0) continue;
                const float val = dist_smooth.at<float>(ny, nx);
                if (val <= best_val + 1e-4f) continue;

                // Keep climb inside our own Voronoi cell when multiple seeds compete
                if (competing_regions.size() > 1 && self_region_idx >= 0) {
                    const double px = roi.x + (nx + 0.5) * inv_scale;
                    const double py = roi.y + (ny + 0.5) * inv_scale;
                    const double d_self = dist2_point_spine(px, py, spines[self_region_idx]);
                    bool ok = true;
                    for (int other_idx : competing_regions) {
                        if (other_idx == self_region_idx) continue;
                        if (dist2_point_spine(px, py, spines[other_idx]) < d_self) {
                            ok = false;
                            break;
                        }
                    }
                    if (!ok) continue;
                }

                best_val = val;
                best_pt = cv::Point(nx, ny);
            }
        }
        if (best_pt == cur) break;
        cur = best_pt;
    }
    return cur;
}

// Exact O(H*W) Maximum-Area Axis-Aligned Inscribed Rectangle via monotonic histogram stack.
cv::Rect max_inscribed_rectangle(const cv::Mat& mask_u8) {
    const int h = mask_u8.rows;
    const int w = mask_u8.cols;
    if (h <= 0 || w <= 0) return cv::Rect();

    std::vector<int> heights(static_cast<size_t>(w), 0);
    std::vector<int> stack;
    stack.reserve(static_cast<size_t>(w) + 1);

    int best_area = 0;
    cv::Rect best_rect;

    for (int y = 0; y < h; ++y) {
        const uint8_t* row = mask_u8.ptr<uint8_t>(y);
        for (int x = 0; x < w; ++x) {
            heights[static_cast<size_t>(x)] = (row[x] != 0) ? (heights[static_cast<size_t>(x)] + 1) : 0;
        }

        stack.clear();
        for (int x = 0; x <= w; ++x) {
            const int cur_h = (x < w) ? heights[static_cast<size_t>(x)] : 0;
            while (!stack.empty() && cur_h < heights[static_cast<size_t>(stack.back())]) {
                const int rect_h = heights[static_cast<size_t>(stack.back())];
                stack.pop_back();
                const int left_x = stack.empty() ? 0 : (stack.back() + 1);
                const int rect_w = x - left_x;
                const int area = rect_w * rect_h;
                if (area > best_area) {
                    best_area = area;
                    best_rect = cv::Rect(left_x, y - rect_h + 1, rect_w, rect_h);
                }
            }
            stack.push_back(x);
        }
    }
    return best_rect;
}

// Fraction of external polygon perimeter composed of axis-aligned (horizontal/vertical) edges.
// Crisp single rectangles and joined/stepped L-shaped narration boxes score >= 0.78..1.00,
// whereas ovals, clouds, and spiky shout bubbles score <= 0.45.
double axis_aligned_edge_fraction(const cv::Mat& mask_u8) {
    if (mask_u8.empty()) return 0.0;
    std::vector<std::vector<cv::Point>> contours;
    cv::findContours(mask_u8, contours, cv::RETR_EXTERNAL, cv::CHAIN_APPROX_NONE);
    if (contours.empty()) return 0.0;

    size_t best_idx = 0;
    double best_area = -1.0;
    for (size_t i = 0; i < contours.size(); ++i) {
        const double a = cv::contourArea(contours[i]);
        if (a > best_area) {
            best_area = a;
            best_idx = i;
        }
    }

    const auto& contour = contours[best_idx];
    if (contour.size() < 4) return 0.0;
    const double perim = cv::arcLength(contour, true);
    if (perim < 16.0) return 0.0;

    std::vector<cv::Point> poly;
    cv::approxPolyDP(contour, poly, std::clamp(0.008 * perim, 1.5, 4.5), true);
    if (poly.size() < 4) return 0.0;

    double hv_len = 0.0;
    double total_len = 0.0;
    const size_t m = poly.size();
    for (size_t k = 0; k < m; ++k) {
        const cv::Point& p0 = poly[k];
        const cv::Point& p1 = poly[(k + 1) % m];
        const double dx = std::abs(static_cast<double>(p1.x - p0.x));
        const double dy = std::abs(static_cast<double>(p1.y - p0.y));
        const double len = std::hypot(dx, dy);
        if (len < 3.0) continue;
        total_len += len;
        if (dy <= 0.18 * dx || dx <= 0.18 * dy) {
            hv_len += len;
        }
    }
    return (total_len > 1e-6) ? (hv_len / total_len) : 0.0;
}

// Purely geometric rectangularity detector (works even before OCR when ocr_btype_id == 0):
// Rectangles have extent >= 0.84 and >= 3 of 4 corners (at 8% inset) filled inside the mask,
// whereas ovals have extent <= 0.80 and 0 of 4 inset corners filled.
bool is_geometrically_rectangular(const cv::Mat& mask_u8) {
    if (mask_u8.empty()) return false;
    const cv::Rect bbox = cv::boundingRect(mask_u8);
    if (bbox.width < 12 || bbox.height < 12) return false;

    const double area = static_cast<double>(cv::countNonZero(mask_u8));
    const double extent = area / static_cast<double>(std::max(1, bbox.area()));
    if (extent < 0.84) return false;

    const int ix = std::clamp(static_cast<int>(std::round(bbox.width * 0.08)), 1, std::max(1, bbox.width / 4));
    const int iy = std::clamp(static_cast<int>(std::round(bbox.height * 0.08)), 1, std::max(1, bbox.height / 4));
    const int xL = std::clamp(bbox.x + ix, 0, mask_u8.cols - 1);
    const int xR = std::clamp(bbox.x + bbox.width - 1 - ix, 0, mask_u8.cols - 1);
    const int yT = std::clamp(bbox.y + iy, 0, mask_u8.rows - 1);
    const int yB = std::clamp(bbox.y + bbox.height - 1 - iy, 0, mask_u8.rows - 1);

    const int filled_corners =
        (mask_u8.at<uint8_t>(yT, xL) != 0 ? 1 : 0) +
        (mask_u8.at<uint8_t>(yT, xR) != 0 ? 1 : 0) +
        (mask_u8.at<uint8_t>(yB, xL) != 0 ? 1 : 0) +
        (mask_u8.at<uint8_t>(yB, xR) != 0 ? 1 : 0);
    return filled_corners >= 3;
}

// Extracts contiguous 1D projection bands (for horizontal line heights or vertical CJK column widths).
// Smooths lightly with [1, 2, 1]/4 and bridges 1px dips (or 2px dot/diacritic gaps next to <=5px runs).
std::vector<float> extract_projection_bands(const std::vector<float>& proj) {
    std::vector<float> band_sizes;
    const int n = static_cast<int>(proj.size());
    if (n <= 0) return band_sizes;

    std::vector<float> smooth(static_cast<size_t>(n), 0.0f);
    float max_val = 0.0f;
    for (int i = 0; i < n; ++i) {
        const float prev = proj[static_cast<size_t>(std::max(0, i - 1))];
        const float cur  = proj[static_cast<size_t>(i)];
        const float next = proj[static_cast<size_t>(std::min(n - 1, i + 1))];
        const float v = 0.25f * prev + 0.50f * cur + 0.25f * next;
        smooth[static_cast<size_t>(i)] = v;
        if (v > max_val) max_val = v;
    }
    if (max_val < 2.0f) return band_sizes;

    const float thresh = std::max(2.0f, 0.04f * max_val);
    std::vector<std::pair<int, int>> runs;
    int i = 0;
    while (i < n) {
        while (i < n && smooth[static_cast<size_t>(i)] < thresh) ++i;
        if (i >= n) break;
        const int s = i;
        while (i < n && smooth[static_cast<size_t>(i)] >= thresh) ++i;
        runs.emplace_back(s, i - 1);
    }
    if (runs.empty()) return band_sizes;

    // Bridge 1px gaps unconditionally, and 2px gaps adjacent to short dot/diacritic bands (<= 5px)
    std::vector<std::pair<int, int>> merged;
    merged.reserve(runs.size());
    merged.push_back(runs[0]);
    for (size_t k = 1; k < runs.size(); ++k) {
        auto& prev_run = merged.back();
        const auto& cur_run = runs[k];
        const int gap = cur_run.first - prev_run.second - 1;
        const int prev_len = prev_run.second - prev_run.first + 1;
        const int cur_len = cur_run.second - cur_run.first + 1;
        if (gap <= 1 || (gap <= 2 && (prev_len <= 5 || cur_len <= 5))) {
            prev_run.second = cur_run.second;
        }
        else {
            merged.push_back(cur_run);
        }
    }

    band_sizes.reserve(merged.size());
    for (const auto& r : merged) {
        const int len = r.second - r.first + 1;
        if (len >= 6) {
            band_sizes.push_back(static_cast<float>(len));
        }
    }
    return band_sizes;
}

// Compute placement rect for Case A (Free / Off-Bubble / SFX / Side-Dia).
RegionGeoResult solve_free_region(
    const RegionGeoInput& reg,
    const cv::Rect& clamped_box,
    const cv::Mat& gated_mask,
    int page_w,
    int page_h)
{
    RegionGeoResult res;
    res.id = reg.id;
    res.used_bubble_interior = false;
    res.split_merged_bubble = false;

    const cv::Point2d centroid = mask_centroid_page(gated_mask, clamped_box);
    const bool tilted = std::abs(reg.tilt_deg) > 10.0f;
    const double theta = tilted ? (static_cast<double>(reg.tilt_deg) * kPi / 180.0) : 0.0;
    const double ux = std::cos(theta);
    const double uy = std::sin(theta);
    const double vx = -uy;
    const double vy = ux;

    double max_horiz_dist = 0.0;
    double max_vert_dist = 0.0;
    int pixel_count = 0;

    if (!gated_mask.empty()) {
        for (int y = 0; y < gated_mask.rows; ++y) {
            const uint8_t* row = gated_mask.ptr<uint8_t>(y);
            const double py = static_cast<double>(clamped_box.y + y) + 0.5;
            const double dy = py - centroid.y;
            for (int x = 0; x < gated_mask.cols; ++x) {
                if (row[x] == 0) continue;
                const double px = static_cast<double>(clamped_box.x + x) + 0.5;
                const double dx = px - centroid.x;
                const double proj_u = std::abs(dx * ux + dy * uy);
                const double proj_v = std::abs(dx * vx + dy * vy);
                if (proj_u > max_horiz_dist) max_horiz_dist = proj_u;
                if (proj_v > max_vert_dist) max_vert_dist = proj_v;
                ++pixel_count;
            }
        }
    }

    const double box_w = static_cast<double>(clamped_box.width);
    const double box_h = static_cast<double>(clamped_box.height);
    const double box_diag = std::hypot(box_w, box_h);

    double final_w = box_w;
    double final_h = box_h;

    if (pixel_count > 0) {
        const double raw_w = 2.0 * (max_horiz_dist + 0.5);
        const double raw_h = std::max(2.0 * (max_vert_dist + 0.5), box_h * 0.75);

        const double min_w = std::min<double>(page_w, std::max(20.0, box_w * 0.40));
        const double max_w = std::min<double>(page_w, std::max(min_w, tilted ? std::max(box_w * 1.35, box_diag * 1.05) : box_w * 1.40));

        const double min_h = std::min<double>(page_h, std::max(16.0, box_h * 0.50));
        const double max_h = std::min<double>(page_h, std::max(min_h, tilted ? std::max(box_h * 1.35, box_diag * 1.05) : box_h * 1.40));

        final_w = std::clamp(raw_w, min_w, max_w);
        final_h = std::clamp(raw_h, min_h, max_h);
    }

    QRectF rect(centroid.x - final_w * 0.5, centroid.y - final_h * 0.5, final_w, final_h);
    res.placement_rect = clamp_qrect_to_page(rect, static_cast<double>(page_w), static_cast<double>(page_h));
    res.center = res.placement_rect.center();
    return res;
}

// Compute placement rect for Case B (All Speech / Thought / Shout / Narration / System / ...).
RegionGeoResult solve_bubble_region(
    int self_idx,
    const cv::Mat& page_rgb,
    const cv::Mat& page_mask_u8,
    bool mask_out_hisam_text,
    const std::vector<RegionGeoInput>& regions,
    const std::vector<cv::Rect>& clamped_boxes,
    const std::vector<cv::Mat>& gated_masks,
    const std::vector<cv::Point2d>& region_centroids,
    const std::vector<MedialSpine>& spines)
{
    const RegionGeoInput& reg = regions[self_idx];
    const cv::Rect& box_i = clamped_boxes[self_idx];
    const int page_w = page_rgb.cols;
    const int page_h = page_rgb.rows;
    const double rfdetr_area = static_cast<double>(std::max(1, box_i.area()));

    auto make_fallback = [&]() -> RegionGeoResult {
        RegionGeoResult fb;
        fb.id = reg.id;
        fb.placement_rect = QRectF(box_i.x, box_i.y, box_i.width, box_i.height);
        fb.center = fb.placement_rect.center();
        fb.used_bubble_interior = false;
        fb.split_merged_bubble = false;
        return fb;
    };

    if (page_rgb.empty() || box_i.width < 8 || box_i.height < 8) {
        return make_fallback();
    }

    // ------------------------------------------------------------------
    // 1. Adaptive Bounded ROI for Bubble Interior & Merged-Lobe Discovery:
    //    `box_i` is the tight text bounding box (e.g., a 1-line 244x29 box
    //    inside a 300x260 speech bubble). Expanding isotropically by ref_span
    //    ensures the full bubble contour + touching sibling lobes are captured
    //    instead of falsely triggering open-border leak fallbacks.
    // ------------------------------------------------------------------
    const double ref_span = std::max<double>(std::max(box_i.width, box_i.height), 96.0);
    const int max_roi_w = std::min(page_w, std::clamp(static_cast<int>(std::ceil(std::max(box_i.width * 4.5, ref_span * 4.2))), 420, 1150));
    const int max_roi_h = std::min(page_h, std::clamp(static_cast<int>(std::ceil(std::max(box_i.height * 4.5, ref_span * 4.2))), 420, 1150));

    auto make_centered_roi = [&](int w, int h) -> cv::Rect {
        const double cx = box_i.x + box_i.width * 0.5;
        const double cy = box_i.y + box_i.height * 0.5;
        const int x1 = std::clamp(static_cast<int>(std::floor(cx - w * 0.5)), 0, std::max(0, page_w - 1));
        const int y1 = std::clamp(static_cast<int>(std::floor(cy - h * 0.5)), 0, std::max(0, page_h - 1));
        const int x2 = std::clamp(static_cast<int>(std::ceil(cx + w * 0.5)), x1 + 1, page_w);
        const int y2 = std::clamp(static_cast<int>(std::ceil(cy + h * 0.5)), y1 + 1, page_h);
        return cv::Rect(x1, y1, x2 - x1, y2 - y1);
    };

    auto pad_box_isotropic = [&](const cv::Rect& r, double self_mul, double span_mul) -> cv::Rect {
        const double rs = std::max<double>(std::max(r.width, r.height), 88.0);
        const int px = static_cast<int>(std::ceil(std::clamp(std::max(r.width * self_mul, rs * span_mul), 56.0, 220.0)));
        const int py = static_cast<int>(std::ceil(std::clamp(std::max(r.height * self_mul, rs * span_mul), 56.0, 220.0)));
        return clamp_rect_to_page(cv::Rect(r.x - px, r.y - py, r.width + 2 * px, r.height + 2 * py), page_w, page_h);
    };

    const cv::Rect max_roi = make_centered_roi(max_roi_w, max_roi_h);
    cv::Rect roi = pad_box_isotropic(box_i, 0.85, 0.72) & max_roi;

    // Include nearby non-free bubble neighbors (2 hops so double & triple merged bubbles
    // are completely enclosed in ROI for exact watershed neck splitting).
    for (int hop = 0; hop < 2; ++hop) {
        cv::Rect next_roi = roi;
        for (int j = 0; j < static_cast<int>(regions.size()); ++j) {
            if (j == self_idx || is_free_region(regions[j])) continue;
            const cv::Rect nb_probe = pad_box_isotropic(clamped_boxes[j], 0.65, 0.58);
            if ((nb_probe & roi).area() > 0) {
                const cv::Rect nb_full = pad_box_isotropic(clamped_boxes[j], 0.75, 0.65);
                next_roi = (next_roi | nb_full) & max_roi;
            }
        }
        if (next_roi == roi) break;
        roi = next_roi;
    }
    roi = clamp_rect_to_page(roi, page_w, page_h);

    auto lab_dist2 = [](const cv::Vec3f& u, const cv::Vec3f& v) -> float {
        const float d0 = u[0] - v[0];
        const float d1 = u[1] - v[1];
        const float d2 = u[2] - v[2];
        return d0 * d0 + d1 * d1 + d2 * d2;
    };

    // Adaptive 2-pass interior flood: if the initial ROI clips an unusually large bubble
    // (touching a non-page-border ROI edge), expand the leaking edge(s) up to max_roi once
    // before attempting 2-stage barrier sealing or concluding that the text is borderless.
    double work_scale = 1.0;
    int work_w = 0;
    int work_h = 0;
    cv::Mat interior;
    cv::Point centroid_work;
    bool used_sealed_barrier = false;

    for (int roi_pass = 0; roi_pass < 2; ++roi_pass) {
        // Keep full 1:1 resolution up to 1024px so thin 1px black bubble outlines stay razor sharp.
        const int max_dim = std::max(roi.width, roi.height);
        work_scale = (max_dim > 1024) ? (1024.0 / static_cast<double>(max_dim)) : 1.0;
        work_w = std::max(8, static_cast<int>(std::round(roi.width * work_scale)));
        work_h = std::max(8, static_cast<int>(std::round(roi.height * work_scale)));

        cv::Mat roi_rgb_raw = page_rgb(roi);
        cv::Mat roi_rgb;
        if (roi_rgb_raw.channels() == 1) {
            cv::cvtColor(roi_rgb_raw, roi_rgb, cv::COLOR_GRAY2RGB);
        }
        else if (roi_rgb_raw.channels() == 4) {
            cv::cvtColor(roi_rgb_raw, roi_rgb, cv::COLOR_RGBA2RGB);
        }
        else {
            roi_rgb = roi_rgb_raw;
        }

        // Uncleaned-page mode (Detect Masks): mask out dilated Hi-SAM text strokes with
        // each box's non-text median interior RGB so BFS sees straight through dark letters
        // and snaps to the exact same bubble outline as after Clean Page!
        cv::Mat work_text_mask;
        if (mask_out_hisam_text) {
            cv::Mat roi_raw_mask;
            if (!page_mask_u8.empty() && page_mask_u8.size() == cv::Size(page_w, page_h)) {
                roi_raw_mask = page_mask_u8(roi).clone();
            }
            else {
                roi_raw_mask = cv::Mat::zeros(roi.size(), CV_8UC1);
                for (int j = 0; j < static_cast<int>(regions.size()); ++j) {
                    if (gated_masks[j].empty()) continue;
                    const cv::Rect inter = clamped_boxes[j] & roi;
                    if (inter.width <= 0 || inter.height <= 0) continue;
                    const cv::Rect src_r(inter.x - clamped_boxes[j].x, inter.y - clamped_boxes[j].y, inter.width, inter.height);
                    const cv::Rect dst_r(inter.x - roi.x, inter.y - roi.y, inter.width, inter.height);
                    cv::bitwise_or(roi_raw_mask(dst_r), gated_masks[j](src_r), roi_raw_mask(dst_r));
                }
            }

            if (!roi_raw_mask.empty() && cv::countNonZero(roi_raw_mask) > 0) {
                const cv::Mat k_txt = cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(5, 5));
                cv::Mat roi_text_dilated;
                cv::dilate(roi_raw_mask, roi_text_dilated, k_txt);

                cv::Mat roi_rgb_masked = roi_rgb.clone();

                auto sample_nontext_median_rgb = [&](const cv::Rect& box_page, cv::Vec3b& out_rgb) -> bool {
                    auto sample_in_rect = [&](const cv::Rect& r_page, std::vector<float>& rs,
                                              std::vector<float>& gs, std::vector<float>& bs) {
                        const cv::Rect inter = r_page & roi;
                        if (inter.width <= 0 || inter.height <= 0) return;
                        const int x0 = inter.x - roi.x;
                        const int y0 = inter.y - roi.y;
                        const int x1 = x0 + inter.width;
                        const int y1 = y0 + inter.height;
                        const int step = std::max(1, std::min(inter.width, inter.height) / 36);
                        for (int y = y0; y < y1; y += step) {
                            const uint8_t* mrow = roi_text_dilated.ptr<uint8_t>(y);
                            const cv::Vec3b* crow = roi_rgb.ptr<cv::Vec3b>(y);
                            for (int x = x0; x < x1; x += step) {
                                if (mrow[x] == 0) {
                                    rs.push_back(static_cast<float>(crow[x][0]));
                                    gs.push_back(static_cast<float>(crow[x][1]));
                                    bs.push_back(static_cast<float>(crow[x][2]));
                                }
                            }
                        }
                    };

                    std::vector<float> rs, gs, bs;
                    rs.reserve(256); gs.reserve(256); bs.reserve(256);
                    sample_in_rect(box_page, rs, gs, bs);
                    if (rs.size() < 12) {
                        const cv::Rect padded = clamp_rect_to_page(
                            cv::Rect(box_page.x - 8, box_page.y - 8, box_page.width + 16, box_page.height + 16),
                            page_w, page_h);
                        sample_in_rect(padded, rs, gs, bs);
                    }
                    if (rs.empty()) return false;
                    out_rgb = cv::Vec3b(
                        static_cast<uint8_t>(std::clamp(static_cast<int>(std::round(quantile_of(rs, 0.5))), 0, 255)),
                        static_cast<uint8_t>(std::clamp(static_cast<int>(std::round(quantile_of(gs, 0.5))), 0, 255)),
                        static_cast<uint8_t>(std::clamp(static_cast<int>(std::round(quantile_of(bs, 0.5))), 0, 255)));
                    return true;
                };

                auto fill_box_text = [&](int reg_idx) {
                    const cv::Rect& rb = clamped_boxes[reg_idx];
                    const cv::Rect padded = clamp_rect_to_page(
                        cv::Rect(rb.x - 8, rb.y - 8, rb.width + 16, rb.height + 16), page_w, page_h);
                    const cv::Rect inter = padded & roi;
                    if (inter.width <= 0 || inter.height <= 0) return;

                    cv::Vec3b med_rgb(255, 255, 255);
                    if (!sample_nontext_median_rgb(rb, med_rgb)) return;

                    const cv::Rect dst_r(inter.x - roi.x, inter.y - roi.y, inter.width, inter.height);
                    roi_rgb_masked(dst_r).setTo(cv::Scalar(med_rgb[0], med_rgb[1], med_rgb[2]),
                                                roi_text_dilated(dst_r));
                };

                // Fill neighboring boxes first, then self_idx last so self_idx wins any overlap
                for (int j = 0; j < static_cast<int>(regions.size()); ++j) {
                    if (j == self_idx) continue;
                    if ((clamped_boxes[j] & roi).area() > 0) {
                        fill_box_text(j);
                    }
                }
                fill_box_text(self_idx);

                roi_rgb = std::move(roi_rgb_masked);
                if (work_scale < 0.999) {
                    cv::resize(roi_text_dilated, work_text_mask, cv::Size(work_w, work_h), 0.0, 0.0, cv::INTER_NEAREST);
                }
                else {
                    work_text_mask = std::move(roi_text_dilated);
                }
            }
        }

        cv::Mat work_rgb;
        if (work_scale < 0.999) {
            cv::resize(roi_rgb, work_rgb, cv::Size(work_w, work_h), 0.0, 0.0, cv::INTER_AREA);
        }
        else {
            work_rgb = roi_rgb;
        }

        // ------------------------------------------------------------------
        // 2. Perceptual CIELab (true L in [0,100], a/b in [-127,127])
        //    + Scharr gradient magnitude edge barrier.
        // ------------------------------------------------------------------
        cv::Mat work_f32;
        work_rgb.convertTo(work_f32, CV_32FC3, 1.0 / 255.0);
        cv::Mat work_lab;
        cv::cvtColor(work_f32, work_lab, cv::COLOR_RGB2Lab);

        std::array<cv::Mat, 3> lab_ch;
        cv::split(work_lab, lab_ch.data());

        cv::Mat grad_sq = cv::Mat::zeros(work_h, work_w, CV_32FC1);
        for (int c = 0; c < 3; ++c) {
            cv::Mat gx, gy;
            cv::Scharr(lab_ch[c], gx, CV_32F, 1, 0, 1.0 / 16.0);
            cv::Scharr(lab_ch[c], gy, CV_32F, 0, 1, 1.0 / 16.0);
            grad_sq += gx.mul(gx) + gy.mul(gy);
        }
        cv::Mat edge_mag;
        cv::sqrt(grad_sq, edge_mag);

        // ------------------------------------------------------------------
        // 3. Seed selection inside Hi-SAM mask (or non-text ring/interior on
        //    uncleaned pages) using median Lab seed color.
        // ------------------------------------------------------------------
        auto pass_page_to_work = [&](double px, double py) -> cv::Point {
            const int wx = std::clamp(static_cast<int>(std::floor((px - roi.x) * work_scale)), 0, work_w - 1);
            const int wy = std::clamp(static_cast<int>(std::floor((py - roi.y) * work_scale)), 0, work_h - 1);
            return cv::Point(wx, wy);
        };

        std::vector<cv::Point> seed_candidates;
        const cv::Mat& self_mask = gated_masks[self_idx];

        if (mask_out_hisam_text && !work_text_mask.empty()) {
            seed_candidates.reserve(256);

            // Preferred: non-text halo ring immediately surrounding self_mask inside box_i
            // (stays strictly inside the bubble even when an RF-DETR box pokes outside the oval!)
            if (!self_mask.empty() && cv::countNonZero(self_mask) > 0) {
                const cv::Mat k_out = cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(15, 15));
                const cv::Mat k_in  = cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(5, 5));
                cv::Mat outer_ring, inner_mask, halo_ring;
                cv::dilate(self_mask, outer_ring, k_out);
                cv::dilate(self_mask, inner_mask, k_in);
                cv::bitwise_and(outer_ring, ~inner_mask, halo_ring);

                const int step = std::max(1, std::min(halo_ring.cols, halo_ring.rows) / 40);
                for (int y = 0; y < halo_ring.rows; y += step) {
                    const uint8_t* hrow = halo_ring.ptr<uint8_t>(y);
                    for (int x = 0; x < halo_ring.cols; x += step) {
                        if (hrow[x] == 0) continue;
                        const cv::Point wp = pass_page_to_work(box_i.x + x + 0.5, box_i.y + y + 0.5);
                        if (work_text_mask.at<uint8_t>(wp.y, wp.x) == 0) {
                            seed_candidates.push_back(wp);
                        }
                    }
                }
            }

            // Secondary: non-text pixels inside inner 80% of box_i, then full box_i
            if (seed_candidates.size() < 12) {
                auto sample_box_nontext = [&](double inset_frac) {
                    const int x0 = box_i.x + static_cast<int>(std::round(box_i.width * inset_frac));
                    const int x1 = box_i.x + static_cast<int>(std::round(box_i.width * (1.0 - inset_frac)));
                    const int y0 = box_i.y + static_cast<int>(std::round(box_i.height * inset_frac));
                    const int y1 = box_i.y + static_cast<int>(std::round(box_i.height * (1.0 - inset_frac)));
                    const int sx = std::max(1, (x1 - x0) / 16);
                    const int sy = std::max(1, (y1 - y0) / 16);
                    for (int y = y0; y <= y1; y += sy) {
                        for (int x = x0; x <= x1; x += sx) {
                            const cv::Point wp = pass_page_to_work(x + 0.5, y + 0.5);
                            if (work_text_mask.at<uint8_t>(wp.y, wp.x) == 0) {
                                seed_candidates.push_back(wp);
                            }
                        }
                    }
                };
                sample_box_nontext(0.10);
                if (seed_candidates.size() < 8) {
                    sample_box_nontext(0.0);
                }
            }
        }

        if (seed_candidates.empty() && !self_mask.empty()) {
            seed_candidates.reserve(256);
            const int step = std::max(1, std::min(self_mask.cols, self_mask.rows) / 48);
            for (int y = 0; y < self_mask.rows; y += step) {
                const uint8_t* row = self_mask.ptr<uint8_t>(y);
                for (int x = 0; x < self_mask.cols; x += step) {
                    if (row[x] != 0) {
                        seed_candidates.push_back(pass_page_to_work(box_i.x + x + 0.5, box_i.y + y + 0.5));
                    }
                }
            }
        }

        if (seed_candidates.empty()) {
            // Fallback: sample central 40% of rfdetr_box
            const int x0 = box_i.x + static_cast<int>(std::round(box_i.width * 0.30));
            const int x1 = box_i.x + static_cast<int>(std::round(box_i.width * 0.70));
            const int y0 = box_i.y + static_cast<int>(std::round(box_i.height * 0.30));
            const int y1 = box_i.y + static_cast<int>(std::round(box_i.height * 0.70));
            const int sx = std::max(1, (x1 - x0) / 8);
            const int sy = std::max(1, (y1 - y0) / 8);
            for (int y = y0; y <= y1; y += sy) {
                for (int x = x0; x <= x1; x += sx) {
                    seed_candidates.push_back(pass_page_to_work(x + 0.5, y + 0.5));
                }
            }
            if (seed_candidates.empty()) {
                seed_candidates.push_back(pass_page_to_work(box_i.x + box_i.width * 0.5, box_i.y + box_i.height * 0.5));
            }
        }

        std::vector<float> seed_L, seed_a, seed_b, seed_g;
        seed_L.reserve(seed_candidates.size());
        seed_a.reserve(seed_candidates.size());
        seed_b.reserve(seed_candidates.size());
        seed_g.reserve(seed_candidates.size());

        for (const cv::Point& pt : seed_candidates) {
            const cv::Vec3f lab = work_lab.at<cv::Vec3f>(pt.y, pt.x);
            seed_L.push_back(lab[0]);
            seed_a.push_back(lab[1]);
            seed_b.push_back(lab[2]);
            seed_g.push_back(edge_mag.at<float>(pt.y, pt.x));
        }

        const cv::Vec3f seed_lab(
            quantile_of(seed_L, 0.5),
            quantile_of(seed_a, 0.5),
            quantile_of(seed_b, 0.5));

        std::vector<float> seed_d;
        seed_d.reserve(seed_candidates.size());
        for (const cv::Point& pt : seed_candidates) {
            seed_d.push_back(std::sqrt(lab_dist2(work_lab.at<cv::Vec3f>(pt.y, pt.x), seed_lab)));
        }
        const float seed_d_p90 = quantile_of(seed_d, 0.90);
        const float seed_L_spread = quantile_of(seed_L, 0.90) - quantile_of(seed_L, 0.10);

        const float seed_grad_p85 = quantile_of(seed_g, 0.85);
        std::vector<float> roi_grads;
        const int gstep = std::max(1, std::min(work_w, work_h) / 48);
        roi_grads.reserve(static_cast<size_t>((work_w / gstep + 1) * (work_h / gstep + 1)));
        for (int y = 0; y < work_h; y += gstep) {
            const float* grow = edge_mag.ptr<float>(y);
            for (int x = 0; x < work_w; x += gstep) {
                roi_grads.push_back(grow[x]);
            }
        }
        const float roi_grad_p95 = quantile_of(roi_grads, 0.95);
        const float adaptive_edge_thresh = std::clamp(std::max(14.0f, seed_grad_p85 * 2.4f + 8.5f), 14.0f, 34.0f);
        const float max_global_drift = (roi_grad_p95 < 22.0f) ? 28.0f : 42.0f;
        const float max_global_drift_sq = max_global_drift * max_global_drift;
        const float max_local_step_sq = 12.0f * 12.0f;

        // Dual-cue ink-wall barrier:
        //   Cue 1: CIELab Scharr gradient > adaptive_edge_thresh
        //   Cue 2: Direct perceptual contrast/luminance drop from seed_lab
        //          (catches thin 1px anti-aliased outlines where central-difference gradient is ~0!)
        const float tight_wall = std::clamp(
            std::max(18.0f, seed_d_p90 * 2.4f + 12.0f),
            18.0f,
            std::min(28.0f, max_global_drift));
        const float tight_wall_sq = tight_wall * tight_wall;
        const bool bright_bubble = (seed_lab[0] > 75.0f);
        const float bright_L_cutoff = seed_lab[0] - std::clamp(14.0f + seed_L_spread * 0.5f, 14.0f, 22.0f);
        const bool dark_bubble = (seed_lab[0] < 25.0f);
        const float dark_L_cutoff = seed_lab[0] + std::clamp(16.0f + seed_L_spread * 0.5f, 16.0f, 24.0f);

        cv::Mat edge_barrier = cv::Mat::zeros(work_h, work_w, CV_8UC1);
        for (int y = 0; y < work_h; ++y) {
            const float* erow = edge_mag.ptr<float>(y);
            const cv::Vec3f* lrow = work_lab.ptr<cv::Vec3f>(y);
            uint8_t* brow = edge_barrier.ptr<uint8_t>(y);
            for (int x = 0; x < work_w; ++x) {
                const cv::Vec3f& lab = lrow[x];
                if (erow[x] > adaptive_edge_thresh
                    || (bright_bubble && lab[0] < bright_L_cutoff)
                    || (dark_bubble && lab[0] > dark_L_cutoff)
                    || lab_dist2(lab, seed_lab) > tight_wall_sq) {
                    brow[x] = 255;
                }
            }
        }

        // ------------------------------------------------------------------
        // 4. 4-connected Gradient-Aware BFS Region Grow (+ 2-Stage Seal Recovery).
        // ------------------------------------------------------------------
        centroid_work = pass_page_to_work(region_centroids[self_idx].x, region_centroids[self_idx].y);
        cv::Point primary_seed = centroid_work;
        float best_seed_d2 = std::numeric_limits<float>::max();
        for (const cv::Point& pt : seed_candidates) {
            const float d2 = lab_dist2(work_lab.at<cv::Vec3f>(pt.y, pt.x), seed_lab);
            if (d2 < best_seed_d2) {
                best_seed_d2 = d2;
                primary_seed = pt;
            }
        }

        struct BfsStats {
            bool ok = false;
            bool hit_top = false;
            bool hit_bot = false;
            bool hit_lt = false;
            bool hit_rt = false;
            int heavy_leaks = 0;
            double fill_frac = 0.0;
        };

        auto run_bfs_with_barrier = [&](const cv::Mat& barrier, cv::Mat& out_int, BfsStats& st) {
            st = BfsStats{};
            out_int = cv::Mat::zeros(work_h, work_w, CV_8UC1);
            std::queue<int> bfs;

            for (const cv::Point& pt : seed_candidates) {
                if (barrier.at<uint8_t>(pt.y, pt.x) != 0) continue;
                const float d2 = lab_dist2(work_lab.at<cv::Vec3f>(pt.y, pt.x), seed_lab);
                if (d2 <= 14.0f * 14.0f && edge_mag.at<float>(pt.y, pt.x) <= adaptive_edge_thresh * 1.15f) {
                    if (out_int.at<uint8_t>(pt.y, pt.x) == 0) {
                        out_int.at<uint8_t>(pt.y, pt.x) = 255;
                        bfs.push(pt.y * work_w + pt.x);
                    }
                }
            }
            if (barrier.at<uint8_t>(centroid_work.y, centroid_work.x) == 0
                && lab_dist2(work_lab.at<cv::Vec3f>(centroid_work.y, centroid_work.x), seed_lab) <= tight_wall_sq
                && out_int.at<uint8_t>(centroid_work.y, centroid_work.x) == 0) {
                out_int.at<uint8_t>(centroid_work.y, centroid_work.x) = 255;
                bfs.push(centroid_work.y * work_w + centroid_work.x);
            }

            if (bfs.empty()) {
                cv::Point fallback_seed = primary_seed;
                if (barrier.at<uint8_t>(fallback_seed.y, fallback_seed.x) != 0) {
                    cv::Mat inv_barrier = (barrier == 0);
                    const cv::Point snapped = snap_to_mask(inv_barrier, primary_seed, 12);
                    if (snapped.x >= 0) fallback_seed = snapped;
                }
                out_int.at<uint8_t>(fallback_seed.y, fallback_seed.x) = 255;
                bfs.push(fallback_seed.y * work_w + fallback_seed.x);
            }

            static constexpr int kDx[4] = { -1, 1, 0, 0 };
            static constexpr int kDy[4] = { 0, 0, -1, 1 };

            while (!bfs.empty()) {
                const int idx = bfs.front();
                bfs.pop();
                const int cy = idx / work_w;
                const int cx = idx % work_w;
                const cv::Vec3f lab_p = work_lab.at<cv::Vec3f>(cy, cx);

                for (int dir = 0; dir < 4; ++dir) {
                    const int nx = cx + kDx[dir];
                    const int ny = cy + kDy[dir];
                    if (nx < 0 || nx >= work_w || ny < 0 || ny >= work_h) continue;
                    if (out_int.at<uint8_t>(ny, nx) != 0) continue;
                    if (barrier.at<uint8_t>(ny, nx) != 0) continue;

                    const cv::Vec3f lab_q = work_lab.at<cv::Vec3f>(ny, nx);
                    if (lab_dist2(lab_q, lab_p) > max_local_step_sq) continue;
                    if (lab_dist2(lab_q, seed_lab) > max_global_drift_sq) continue;

                    out_int.at<uint8_t>(ny, nx) = 255;
                    bfs.push(ny * work_w + nx);
                }
            }

            // Close small speckles (5x5 close) & fill tiny interior holes
            const cv::Mat k5 = cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(5, 5));
            cv::morphologyEx(out_int, out_int, cv::MORPH_CLOSE, k5);
            fill_interior_holes(out_int);

            // Keep only the single connected component containing our text centroid / primary seed
            cv::Point seed_on_mask = snap_to_mask(out_int, centroid_work, 12);
            if (seed_on_mask.x < 0) seed_on_mask = snap_to_mask(out_int, primary_seed, 12);
            if (seed_on_mask.x < 0) return;

            cv::Mat cc_labels;
            cv::connectedComponents(out_int, cc_labels, 4, CV_32S);
            const int target_cc = cc_labels.at<int>(seed_on_mask.y, seed_on_mask.x);
            if (target_cc <= 0) return;
            out_int = (cc_labels == target_cc);

            // Measure border touches against non-page-border ROI edges
            int touch_top = 0, touch_bot = 0, touch_lt = 0, touch_rt = 0;
            if (roi.y > 0) {
                const uint8_t* top_row = out_int.ptr<uint8_t>(0);
                for (int x = 0; x < work_w; ++x) if (top_row[x]) ++touch_top;
            }
            if (roi.y + roi.height < page_h) {
                const uint8_t* bot_row = out_int.ptr<uint8_t>(work_h - 1);
                for (int x = 0; x < work_w; ++x) if (bot_row[x]) ++touch_bot;
            }
            if (roi.x > 0) {
                for (int y = 0; y < work_h; ++y) if (out_int.at<uint8_t>(y, 0)) ++touch_lt;
            }
            if (roi.x + roi.width < page_w) {
                for (int y = 0; y < work_h; ++y) if (out_int.at<uint8_t>(y, work_w - 1)) ++touch_rt;
            }

            st.hit_top = (touch_top >= std::max(4, static_cast<int>(work_w * 0.08)));
            st.hit_bot = (touch_bot >= std::max(4, static_cast<int>(work_w * 0.08)));
            st.hit_lt  = (touch_lt  >= std::max(4, static_cast<int>(work_h * 0.08)));
            st.hit_rt  = (touch_rt  >= std::max(4, static_cast<int>(work_h * 0.08)));

            st.heavy_leaks =
                (touch_top >= static_cast<int>(work_w * 0.50) ? 1 : 0) +
                (touch_bot >= static_cast<int>(work_w * 0.50) ? 1 : 0) +
                (touch_lt  >= static_cast<int>(work_h * 0.50) ? 1 : 0) +
                (touch_rt  >= static_cast<int>(work_h * 0.50) ? 1 : 0);

            st.fill_frac = static_cast<double>(cv::countNonZero(out_int))
                / static_cast<double>(std::max(1, work_w * work_h));
            st.ok = true;
        };

        BfsStats bfs_st;
        run_bfs_with_barrier(edge_barrier, interior, bfs_st);
        if (!bfs_st.ok) return make_fallback();

        if (roi_pass == 0 && (bfs_st.hit_top || bfs_st.hit_bot || bfs_st.hit_lt || bfs_st.hit_rt)) {
            int nx1 = roi.x;
            int ny1 = roi.y;
            int nx2 = roi.x + roi.width;
            int ny2 = roi.y + roi.height;
            const int grow_x = std::clamp(static_cast<int>(std::round(roi.width * 0.45)), 80, 260);
            const int grow_y = std::clamp(static_cast<int>(std::round(roi.height * 0.45)), 80, 260);
            if (bfs_st.hit_lt)  nx1 = std::max(max_roi.x, nx1 - grow_x);
            if (bfs_st.hit_rt)  nx2 = std::min(max_roi.x + max_roi.width, nx2 + grow_x);
            if (bfs_st.hit_top) ny1 = std::max(max_roi.y, ny1 - grow_y);
            if (bfs_st.hit_bot) ny2 = std::min(max_roi.y + max_roi.height, ny2 + grow_y);
            const cv::Rect grown = clamp_rect_to_page(cv::Rect(nx1, ny1, nx2 - nx1, ny2 - ny1), page_w, page_h);
            if (grown != roi) {
                roi = grown;
                continue;
            }
        }

        // 2-Stage Barrier Seal Recovery: if standard BFS leaked through a 1-2px outline notch
        // or open tail gap, retry ONCE with a 3x3 dilated barrier before giving up!
        used_sealed_barrier = false;
        if (bfs_st.heavy_leaks >= 2 || bfs_st.fill_frac > 0.88) {
            const cv::Mat k_seal = cv::getStructuringElement(cv::MORPH_RECT, cv::Size(3, 3));
            cv::Mat sealed_barrier;
            cv::dilate(edge_barrier, sealed_barrier, k_seal);

            cv::Mat sealed_interior;
            BfsStats sealed_st;
            run_bfs_with_barrier(sealed_barrier, sealed_interior, sealed_st);

            const double inv_s_cur = 1.0 / std::max(1e-6, work_scale);
            const double sealed_area_page = sealed_st.ok
                ? (static_cast<double>(cv::countNonZero(sealed_interior)) * inv_s_cur * inv_s_cur)
                : 0.0;

            if (sealed_st.ok && sealed_st.heavy_leaks <= 1 && sealed_st.fill_frac <= 0.88
                && sealed_area_page >= 0.50 * rfdetr_area) {
                interior = std::move(sealed_interior);
                used_sealed_barrier = true;
            }
            else if (bfs_st.heavy_leaks >= 3 || (bfs_st.heavy_leaks >= 2 && bfs_st.fill_frac > 0.88)) {
                return make_fallback();
            }
        }
        break;
    }

    auto page_to_work = [&](double px, double py) -> cv::Point {
        const int wx = std::clamp(static_cast<int>(std::floor((px - roi.x) * work_scale)), 0, work_w - 1);
        const int wy = std::clamp(static_cast<int>(std::floor((py - roi.y) * work_scale)), 0, work_h - 1);
        return cv::Point(wx, wy);
    };

    // ------------------------------------------------------------------
    // 5. Merged-Bubble & Joined-Rectangular-Box Splitting.
    // ------------------------------------------------------------------
    cv::Mat dist_f32 = compute_neck_distance_transform(interior);
    double max_d_val = 0.0;
    cv::minMaxLoc(dist_f32, nullptr, &max_d_val);
    if (max_d_val < 4.0) return make_fallback();

    cv::Mat dist_smooth;
    const double sigma = std::clamp(max_d_val * 0.08, 1.2, 4.5);
    cv::GaussianBlur(dist_f32, dist_smooth, cv::Size(0, 0), sigma);

    // Multi-seed check: find ALL bubble regions whose text centroids land inside this interior
    std::vector<int> seeds_in_interior;
    seeds_in_interior.push_back(self_idx);
    for (int j = 0; j < static_cast<int>(regions.size()); ++j) {
        if (j == self_idx || is_free_region(regions[j])) continue;
        const cv::Point2d& cj = region_centroids[j];
        if (cj.x < roi.x || cj.x >= roi.x + roi.width || cj.y < roi.y || cj.y >= roi.y + roi.height) {
            continue;
        }
        const cv::Point cw = page_to_work(cj.x, cj.y);
        if (interior.at<uint8_t>(cw.y, cw.x) != 0) {
            seeds_in_interior.push_back(j);
        }
    }

    cv::Mat basin = interior;
    bool split_merged = false;
    bool used_axis_rect_split = false;

    if (seeds_in_interior.size() >= 2) {
        // Check whether merged interior is formed by axis-aligned joined/stepped rectangular boxes
        // (e.g., L-shaped or staircase narration boxes) — diagonal Voronoi cuts would slice off
        // corners of BOTH rectangles, so split cleanly along the true horizontal/vertical step!
        bool any_rect_btype = false;
        for (int reg_idx : seeds_in_interior) {
            if (is_rectangular_bubble(regions[reg_idx].ocr_btype_id)) {
                any_rect_btype = true;
                break;
            }
        }
        const double interior_hv_frac = any_rect_btype ? 1.0 : axis_aligned_edge_fraction(interior);

        if (any_rect_btype || interior_hv_frac >= 0.72) {
            auto core_rect_work_for = [&](int reg_idx) -> cv::Rect {
                const cv::Rect& cb = clamped_boxes[reg_idx];
                cv::Rect page_r = cb;
                if (!gated_masks[reg_idx].empty() && cv::countNonZero(gated_masks[reg_idx]) >= 16) {
                    const cv::Rect mb = cv::boundingRect(gated_masks[reg_idx]);
                    page_r = cv::Rect(cb.x + mb.x, cb.y + mb.y, mb.width, mb.height);
                }
                const int x1 = std::clamp(static_cast<int>(std::floor((page_r.x - roi.x) * work_scale)), 0, work_w - 1);
                const int y1 = std::clamp(static_cast<int>(std::floor((page_r.y - roi.y) * work_scale)), 0, work_h - 1);
                const int x2 = std::clamp(static_cast<int>(std::ceil((page_r.x + page_r.width - roi.x) * work_scale)), x1 + 1, work_w);
                const int y2 = std::clamp(static_cast<int>(std::ceil((page_r.y + page_r.height - roi.y) * work_scale)), y1 + 1, work_h);
                return cv::Rect(x1, y1, std::max(1, x2 - x1), std::max(1, y2 - y1));
            };

            std::vector<cv::Rect> core_rects;
            core_rects.reserve(seeds_in_interior.size());
            for (int reg_idx : seeds_in_interior) {
                core_rects.push_back(core_rect_work_for(reg_idx));
            }

            const cv::Rect ibbox = cv::boundingRect(interior);
            cv::Mat rect_basin = interior.clone();
            bool axis_ok = true;

            const cv::Rect& cs = core_rects[0];
            const double cx_s = cs.x + cs.width * 0.5;
            const double cy_s = cs.y + cs.height * 0.5;

            for (size_t m = 1; m < seeds_in_interior.size(); ++m) {
                const cv::Rect& co = core_rects[m];
                const double cx_o = co.x + co.width * 0.5;
                const double cy_o = co.y + co.height * 0.5;

                const int v_gap = (cy_s <= cy_o) ? (co.y - (cs.y + cs.height)) : (cs.y - (co.y + co.height));
                const int h_gap = (cx_s <= cx_o) ? (co.x - (cs.x + cs.width)) : (cs.x - (co.x + co.width));

                const bool can_h_cut = (v_gap >= -4) || (std::abs(cy_s - cy_o) >= 0.55 * (cs.height + co.height));
                const bool can_v_cut = (h_gap >= -4) || (std::abs(cx_s - cx_o) >= 0.55 * (cs.width + co.width));
                if (!can_h_cut && !can_v_cut) {
                    axis_ok = false;
                    break;
                }

                int best_y = std::clamp(static_cast<int>(std::round(0.5 * (cy_s + cy_o))), 1, work_h - 2);
                int best_h_wall = 0;
                if (can_h_cut) {
                    int y_lo = (cy_s <= cy_o) ? (cs.y + cs.height) : (co.y + co.height);
                    int y_hi = (cy_s <= cy_o) ? co.y : cs.y;
                    if (y_lo > y_hi) {
                        const int ym = best_y;
                        y_lo = ym - 4;
                        y_hi = ym + 4;
                    }
                    else {
                        y_lo -= 2;
                        y_hi += 2;
                    }
                    const int min_cy = static_cast<int>(std::ceil(std::min(cy_s, cy_o))) + 1;
                    const int max_cy = static_cast<int>(std::floor(std::max(cy_s, cy_o))) - 1;
                    const int lo_bound = std::clamp(min_cy, 1, std::max(1, work_h - 2));
                    const int hi_bound = std::clamp(max_cy, lo_bound, std::max(lo_bound, work_h - 2));
                    y_lo = std::clamp(y_lo, lo_bound, hi_bound);
                    y_hi = std::clamp(y_hi, y_lo, hi_bound);

                    const double y_mid = 0.5 * static_cast<double>(y_lo + y_hi);
                    double best_mid_dist = std::numeric_limits<double>::max();
                    best_y = static_cast<int>(std::round(y_mid));

                    for (int y = y_lo; y <= y_hi; ++y) {
                        const int y_abv = std::max(0, y - 2);
                        const int y_blw = std::min(work_h - 1, y + 1);
                        const uint8_t* r_abv = interior.ptr<uint8_t>(y_abv);
                        const uint8_t* r_blw = interior.ptr<uint8_t>(y_blw);
                        int diff_cnt = 0;
                        for (int x = ibbox.x; x < ibbox.x + ibbox.width; ++x) {
                            if (r_abv[x] != r_blw[x]) ++diff_cnt;
                        }
                        const double md = std::abs(static_cast<double>(y) - y_mid);
                        if (diff_cnt > best_h_wall || (diff_cnt == best_h_wall && diff_cnt > 0 && md < best_mid_dist)) {
                            best_h_wall = diff_cnt;
                            best_y = y;
                            best_mid_dist = md;
                        }
                    }
                    if (best_h_wall < std::max(6, static_cast<int>(ibbox.width * 0.06))) {
                        best_y = std::clamp(static_cast<int>(std::round(y_mid)), 1, work_h - 2);
                    }
                }

                int best_x = std::clamp(static_cast<int>(std::round(0.5 * (cx_s + cx_o))), 1, work_w - 2);
                int best_v_wall = 0;
                if (can_v_cut) {
                    int x_lo = (cx_s <= cx_o) ? (cs.x + cs.width) : (co.x + co.width);
                    int x_hi = (cx_s <= cx_o) ? co.x : cs.x;
                    if (x_lo > x_hi) {
                        const int xm = best_x;
                        x_lo = xm - 4;
                        x_hi = xm + 4;
                    }
                    else {
                        x_lo -= 2;
                        x_hi += 2;
                    }
                    const int min_cx = static_cast<int>(std::ceil(std::min(cx_s, cx_o))) + 1;
                    const int max_cx = static_cast<int>(std::floor(std::max(cx_s, cx_o))) - 1;
                    const int lo_bound = std::clamp(min_cx, 1, std::max(1, work_w - 2));
                    const int hi_bound = std::clamp(max_cx, lo_bound, std::max(lo_bound, work_w - 2));
                    x_lo = std::clamp(x_lo, lo_bound, hi_bound);
                    x_hi = std::clamp(x_hi, x_lo, hi_bound);

                    const double x_mid = 0.5 * static_cast<double>(x_lo + x_hi);
                    double best_mid_dist = std::numeric_limits<double>::max();
                    best_x = static_cast<int>(std::round(x_mid));

                    for (int x = x_lo; x <= x_hi; ++x) {
                        const int x_lt = std::max(0, x - 2);
                        const int x_rt = std::min(work_w - 1, x + 1);
                        int diff_cnt = 0;
                        for (int y = ibbox.y; y < ibbox.y + ibbox.height; ++y) {
                            const uint8_t* r = interior.ptr<uint8_t>(y);
                            if (r[x_lt] != r[x_rt]) ++diff_cnt;
                        }
                        const double md = std::abs(static_cast<double>(x) - x_mid);
                        if (diff_cnt > best_v_wall || (diff_cnt == best_v_wall && diff_cnt > 0 && md < best_mid_dist)) {
                            best_v_wall = diff_cnt;
                            best_x = x;
                            best_mid_dist = md;
                        }
                    }
                    if (best_v_wall < std::max(6, static_cast<int>(ibbox.height * 0.06))) {
                        best_x = std::clamp(static_cast<int>(std::round(x_mid)), 1, work_w - 2);
                    }
                }

                bool choose_horiz = false;
                if (can_h_cut && !can_v_cut) {
                    choose_horiz = true;
                }
                else if (!can_h_cut && can_v_cut) {
                    choose_horiz = false;
                }
                else {
                    const double h_wall_frac = static_cast<double>(best_h_wall) / static_cast<double>(std::max(1, ibbox.width));
                    const double v_wall_frac = static_cast<double>(best_v_wall) / static_cast<double>(std::max(1, ibbox.height));
                    if (std::max(h_wall_frac, v_wall_frac) >= 0.12 && std::abs(h_wall_frac - v_wall_frac) >= 0.04) {
                        choose_horiz = (h_wall_frac >= v_wall_frac);
                    }
                    else {
                        const double v_norm = std::abs(cy_s - cy_o) / std::max(1.0, 0.5 * (cs.height + co.height));
                        const double h_norm = std::abs(cx_s - cx_o) / std::max(1.0, 0.5 * (cs.width + co.width));
                        choose_horiz = (v_norm >= h_norm);
                    }
                }

                if (choose_horiz) {
                    if (cy_s <= cy_o) {
                        rect_basin(cv::Rect(0, best_y, work_w, work_h - best_y)).setTo(0);
                    }
                    else {
                        rect_basin(cv::Rect(0, 0, work_w, best_y)).setTo(0);
                    }
                }
                else {
                    if (cx_s <= cx_o) {
                        rect_basin(cv::Rect(best_x, 0, work_w - best_x, work_h)).setTo(0);
                    }
                    else {
                        rect_basin(cv::Rect(0, 0, best_x, work_h)).setTo(0);
                    }
                }
            }

            if (axis_ok) {
                const cv::Point cw0 = snap_to_mask(rect_basin, centroid_work, 12);
                if (cw0.x >= 0) {
                    cv::Mat rcc;
                    cv::connectedComponents(rect_basin, rcc, 4, CV_32S);
                    const int lbl = rcc.at<int>(cw0.y, cw0.x);
                    if (lbl > 0) {
                        cv::Mat our_rect_basin = (rcc == lbl);
                        const int basin_px = cv::countNonZero(our_rect_basin);
                        const cv::Rect core_clamped = cs & cv::Rect(0, 0, work_w, work_h);
                        const int core_in_basin = (core_clamped.area() > 0)
                            ? cv::countNonZero(our_rect_basin(core_clamped)) : 0;
                        const int core_area = std::max(1, core_clamped.area());
                        if (basin_px >= static_cast<int>(0.50 * core_area)
                            && core_in_basin >= static_cast<int>(0.70 * core_area)) {
                            basin = std::move(our_rect_basin);
                            split_merged = true;
                            used_axis_rect_split = true;
                        }
                    }
                }
            }
        }

        if (!used_axis_rect_split) {
            // Multi-seed merged bubble: hill-climb each seed inside its Voronoi cell to its lobe peak
            std::vector<cv::Point> seed_peaks;
            seed_peaks.reserve(seeds_in_interior.size());
            for (int reg_idx : seeds_in_interior) {
                const cv::Point cw = snap_to_mask(interior, page_to_work(region_centroids[reg_idx].x, region_centroids[reg_idx].y), 10);
                const cv::Point pk = hill_climb_peak(interior, dist_smooth, cw, reg_idx, seeds_in_interior, spines, roi, work_scale);
                seed_peaks.push_back(pk);
            }

            // Check whether there is a geometric neck between our peak and any competing peak
            const cv::Mat bn_from_self = compute_widest_path_bottleneck(interior, dist_f32, seed_peaks[0]);
            const float d_self_pk = dist_f32.at<float>(seed_peaks[0].y, seed_peaks[0].x);
            bool has_neck = false;
            for (size_t m = 1; m < seed_peaks.size(); ++m) {
                const float d_other_pk = dist_f32.at<float>(seed_peaks[m].y, seed_peaks[m].x);
                const float bn = bn_from_self.at<float>(seed_peaks[m].y, seed_peaks[m].x);
                if (bn < 0.88f * std::min(d_self_pk, d_other_pk)) {
                    has_neck = true;
                    break;
                }
            }

            if (has_neck) {
                std::vector<std::pair<cv::Point, int>> markers;
                markers.reserve(seeds_in_interior.size());
                for (size_t m = 0; m < seeds_in_interior.size(); ++m) {
                    cv::Point pt = seed_peaks[m];
                    for (const auto& existing : markers) {
                        if (existing.first == pt) {
                            pt = snap_to_mask(interior, page_to_work(region_centroids[seeds_in_interior[m]].x,
                                                                     region_centroids[seeds_in_interior[m]].y), 10);
                            break;
                        }
                    }
                    markers.emplace_back(pt, static_cast<int>(m) + 1);
                }

                const cv::Mat ws_labels = priority_queue_watershed(interior, dist_f32, markers, false);
                cv::Mat our_basin = (ws_labels == 1);
                if (cv::countNonZero(our_basin) > 0) {
                    basin = our_basin;
                    split_merged = true;
                }
            }
            else {
                // Shallow / neckless merged bubble: partition cleanly by medial-spine Voronoi
                // so a wide lobe beside a narrow lobe never loses half its area to centroid bisection.
                cv::Mat vor_basin = cv::Mat::zeros(work_h, work_w, CV_8UC1);
                const double inv_s = 1.0 / std::max(1e-6, work_scale);
                for (int y = 0; y < work_h; ++y) {
                    const uint8_t* irow = interior.ptr<uint8_t>(y);
                    uint8_t* brow = vor_basin.ptr<uint8_t>(y);
                    const double py = roi.y + (y + 0.5) * inv_s;
                    for (int x = 0; x < work_w; ++x) {
                        if (irow[x] == 0) continue;
                        const double px = roi.x + (x + 0.5) * inv_s;
                        const double d_self = dist2_point_spine(px, py, spines[self_idx]);
                        bool owned = true;
                        for (size_t m = 1; m < seeds_in_interior.size(); ++m) {
                            if (dist2_point_spine(px, py, spines[seeds_in_interior[m]]) < d_self) {
                                owned = false;
                                break;
                            }
                        }
                        if (owned) brow[x] = 255;
                    }
                }
                // Keep only connected component containing our centroid so split stays contiguous
                const cv::Point cw0 = snap_to_mask(vor_basin, centroid_work, 12);
                if (cw0.x >= 0) {
                    cv::Mat vcc;
                    cv::connectedComponents(vor_basin, vcc, 4, CV_32S);
                    const int lbl = vcc.at<int>(cw0.y, cw0.x);
                    if (lbl > 0) {
                        cv::Mat our_basin = (vcc == lbl);
                        if (cv::countNonZero(our_basin) > 0) {
                            basin = our_basin;
                            split_merged = true;
                        }
                    }
                }
            }
        }
    }
    else {
        // Single-seed geometric constriction check (detect empty adjacent lobe separated by hourglass neck)
        const cv::Rect ibbox = cv::boundingRect(interior);
        const int min_dim = std::max(1, std::min(ibbox.width, ibbox.height));
        const double min_peak_sep = 0.45 * static_cast<double>(min_dim);

        double max_ds = 0.0;
        cv::minMaxLoc(dist_smooth, nullptr, &max_ds);
        const float peak_thresh = static_cast<float>(0.38 * max_ds);

        const int r_nms = std::clamp(static_cast<int>(std::round(0.14 * min_dim)), 4, 24);
        const cv::Mat k_nms = cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(2 * r_nms + 1, 2 * r_nms + 1));
        cv::Mat dilated;
        cv::dilate(dist_smooth, dilated, k_nms);

        cv::Mat local_max_mask = (dist_smooth >= dilated - 1e-4f) & (dist_smooth >= peak_thresh) & (interior > 0);

        // Collapse flat peak plateaus to single representative points
        cv::Mat pk_labels, pk_stats, pk_centroids;
        const int npk = cv::connectedComponentsWithStats(local_max_mask, pk_labels, pk_stats, pk_centroids, 8, CV_32S);

        struct PeakCand {
            cv::Point pt;
            float val = 0.0f;
        };
        std::vector<PeakCand> raw_peaks;
        raw_peaks.reserve(static_cast<size_t>(std::max(0, npk - 1)));
        for (int c = 1; c < npk; ++c) {
            cv::Point p(static_cast<int>(std::round(pk_centroids.at<double>(c, 0))),
                        static_cast<int>(std::round(pk_centroids.at<double>(c, 1))));
            p = snap_to_mask(interior, p, 4);
            if (p.x >= 0) {
                raw_peaks.push_back({ p, dist_f32.at<float>(p.y, p.x) });
            }
        }

        std::sort(raw_peaks.begin(), raw_peaks.end(), [](const PeakCand& a, const PeakCand& b) {
            return a.val > b.val;
        });

        // Greedy spatial NMS with separation >= 0.45 * min(w, h)
        std::vector<PeakCand> kept_peaks;
        const double min_sep_sq = min_peak_sep * min_peak_sep;
        for (const PeakCand& cand : raw_peaks) {
            bool too_close = false;
            for (const PeakCand& kp : kept_peaks) {
                const double dx = static_cast<double>(cand.pt.x - kp.pt.x);
                const double dy = static_cast<double>(cand.pt.y - kp.pt.y);
                if (dx * dx + dy * dy < min_sep_sq) {
                    too_close = true;
                    break;
                }
            }
            if (!too_close) kept_peaks.push_back(cand);
        }

        if (kept_peaks.size() >= 2) {
            // Identify peak_self as the kept peak closest to our region's text centroid
            int self_pk_idx = 0;
            double best_dist2 = std::numeric_limits<double>::max();
            for (int k = 0; k < static_cast<int>(kept_peaks.size()); ++k) {
                const double dx = static_cast<double>(kept_peaks[k].pt.x - centroid_work.x);
                const double dy = static_cast<double>(kept_peaks[k].pt.y - centroid_work.y);
                const double d2 = dx * dx + dy * dy;
                if (d2 < best_dist2) {
                    best_dist2 = d2;
                    self_pk_idx = k;
                }
            }

            const PeakCand& pk_self = kept_peaks[self_pk_idx];
            const cv::Mat bn_map = compute_widest_path_bottleneck(interior, dist_f32, pk_self.pt);

            std::vector<std::pair<cv::Point, int>> markers;
            markers.emplace_back(pk_self.pt, 1);

            int next_label = 2;
            for (int k = 0; k < static_cast<int>(kept_peaks.size()); ++k) {
                if (k == self_pk_idx) continue;
                const PeakCand& pk_other = kept_peaks[k];
                const float ridge_min = bn_map.at<float>(pk_other.pt.y, pk_other.pt.x);
                const float min_peak_h = std::min(pk_self.val, pk_other.val);
                if (ridge_min < 0.62f * min_peak_h) {
                    markers.emplace_back(pk_other.pt, next_label++);
                }
            }

            if (markers.size() >= 2) {
                const cv::Mat ws_labels = priority_queue_watershed(interior, dist_f32, markers, false);
                cv::Mat our_basin = (ws_labels == 1);
                if (cv::countNonZero(our_basin) > 0) {
                    basin = our_basin;
                    split_merged = true;
                }
            }
        }
    }

    // ------------------------------------------------------------------
    // 6. Tail Pruning & Optimal Placement Rect.
    // ------------------------------------------------------------------
    const cv::Mat basin_dist = compute_distance_transform(basin);
    double basin_max_d = 0.0;
    cv::Point pole_pt;
    cv::minMaxLoc(basin_dist, nullptr, &basin_max_d, nullptr, &pole_pt);
    if (basin_max_d < 4.0) return make_fallback();

    bool boxy = is_rectangular_bubble(reg.ocr_btype_id)
        || used_axis_rect_split
        || is_geometrically_rectangular(basin);

    // For split double/merged bubbles, prune speech tails using the TRUE distance to the
    // outer bubble ink border (dist_f32) rather than basin_dist, so the straight watershed
    // neck seam is NEVER eroded by 16% like a thick black ink wall! Instead, apply only a
    // crisp breathing margin directly along the shared neck seam.
    cv::Mat pruned;
    if (split_merged) {
        cv::Mat lobe_ink_dist = cv::Mat::zeros(work_h, work_w, CV_32FC1);
        dist_f32.copyTo(lobe_ink_dist, basin);
        double lobe_ink_max_d = 0.0;
        cv::Point ink_pole_pt = pole_pt;
        cv::minMaxLoc(lobe_ink_dist, nullptr, &lobe_ink_max_d, nullptr, &ink_pole_pt);
        const double ref_d = std::max(basin_max_d, lobe_ink_max_d);

        cv::Mat core = (lobe_ink_dist >= static_cast<float>(0.16 * ref_d)) & (basin > 0);
        if (cv::countNonZero(core) > 0) {
            cv::Mat c_labels;
            cv::connectedComponents(core, c_labels, 4, CV_32S);
            cv::Point anchor = (core.at<uint8_t>(ink_pole_pt.y, ink_pole_pt.x) != 0) ? ink_pole_pt : pole_pt;
            anchor = snap_to_mask(core, anchor, 16);
            if (anchor.x >= 0) {
                const int pole_cc = c_labels.at<int>(anchor.y, anchor.x);
                if (pole_cc > 0) core = (c_labels == pole_cc);
            }
            const int r_expand = std::max(1, static_cast<int>(std::ceil((boxy ? 0.17 : 0.15) * ref_d)));
            const cv::Mat k_exp = cv::getStructuringElement(
                boxy ? cv::MORPH_RECT : cv::MORPH_ELLIPSE,
                cv::Size(2 * r_expand + 1, 2 * r_expand + 1));
            cv::dilate(core, pruned, k_exp);
            cv::bitwise_and(pruned, basin, pruned);
        }
        else {
            pruned = basin.clone();
        }

        // Gentle safety clearance strictly along the neck seam facing sibling lobes
        cv::Mat sibling_lobes;
        cv::bitwise_and(interior, ~basin, sibling_lobes);
        if (cv::countNonZero(sibling_lobes) > 0) {
            const int seam_pad = used_axis_rect_split
                ? 1
                : std::clamp(static_cast<int>(std::round(0.035 * ref_d)), 2, 5);
            const cv::Mat k_seam = cv::getStructuringElement(
                used_axis_rect_split ? cv::MORPH_RECT : cv::MORPH_ELLIPSE,
                cv::Size(2 * seam_pad + 1, 2 * seam_pad + 1));
            cv::Mat seam_zone;
            cv::dilate(sibling_lobes, seam_zone, k_seam);
            cv::Mat trimmed;
            cv::bitwise_and(pruned, ~seam_zone, trimmed);
            if (cv::countNonZero(trimmed) >= static_cast<int>(cv::countNonZero(pruned) * 0.55)) {
                pruned = std::move(trimmed);
            }
        }
    }
    else {
        // Keep core D >= 0.16 * maxD (largest component containing pole), then expand back within basin
        cv::Mat core = (basin_dist >= static_cast<float>(0.16 * basin_max_d));
        {
            cv::Mat c_labels;
            cv::connectedComponents(core, c_labels, 4, CV_32S);
            const int pole_cc = c_labels.at<int>(pole_pt.y, pole_pt.x);
            if (pole_cc > 0) {
                core = (c_labels == pole_cc);
            }
        }

        const int r_expand = std::max(1, static_cast<int>(std::ceil((boxy ? 0.17 : 0.14) * basin_max_d)));
        const cv::Mat k_exp = cv::getStructuringElement(
            boxy ? cv::MORPH_RECT : cv::MORPH_ELLIPSE,
            cv::Size(2 * r_expand + 1, 2 * r_expand + 1));
        cv::dilate(core, pruned, k_exp);
        cv::bitwise_and(pruned, basin, pruned);
    }

    // Re-check rectangularity after tail pruning (catches rectangular narration boxes with tails)
    if (!boxy && is_geometrically_rectangular(pruned)) {
        boxy = true;
    }

    const double inv_scale = 1.0 / std::max(1e-6, work_scale);
    const double pruned_area_page = static_cast<double>(cv::countNonZero(pruned)) * inv_scale * inv_scale;
    const double min_area_ratio = used_sealed_barrier ? 0.50 : 0.35;

    if (pruned_area_page < min_area_ratio * rfdetr_area) {
        return make_fallback();
    }

    QRectF work_rect;
    if (boxy) {
        // Exact O(HW) Maximum-Area Axis-Aligned Inscribed Rectangle with light 4% inset (clamped 3..10 px)
        const cv::Rect max_rect = max_inscribed_rectangle(pruned);
        if (max_rect.width <= 0 || max_rect.height <= 0) return make_fallback();
        const double pad_x = std::min(
            max_rect.width * 0.20,
            std::clamp(max_rect.width * 0.04, 3.0 * work_scale, 10.0 * work_scale));
        const double pad_y = std::min(
            max_rect.height * 0.20,
            std::clamp(max_rect.height * 0.04, 3.0 * work_scale, 10.0 * work_scale));
        work_rect = QRectF(
            max_rect.x + pad_x,
            max_rect.y + pad_y,
            std::max(1.0, max_rect.width - 2.0 * pad_x),
            std::max(1.0, max_rect.height - 2.0 * pad_y));
    }
    else {
        // Oval / Diamond / Spiky / Split Double-Bubble Lobe:
        // Fit the TRUE LARGEST INSCRIBED ELLIPSE inside `pruned` (never checking rectangular
        // corners against an oval, which previously double-shrunk text to ~40-55% inside double bubbles!).
        const cv::Mat pruned_dist = compute_distance_transform(pruned);
        double p_max_d = 0.0;
        cv::Point p_pole;
        cv::minMaxLoc(pruned_dist, nullptr, &p_max_d, nullptr, &p_pole);
        if (p_max_d < 3.0) return make_fallback();

        // Blend pole of inaccessibility with interior centroid so off-center necks stay balanced
        double sum_px = 0.0, sum_py = 0.0;
        int pole_cnt = 0;
        const float pole_band = static_cast<float>(p_max_d - 0.5);
        for (int y = 0; y < pruned.rows; ++y) {
            const uint8_t* prow = pruned.ptr<uint8_t>(y);
            const float* drow = pruned_dist.ptr<float>(y);
            for (int x = 0; x < pruned.cols; ++x) {
                if (prow[x] != 0 && drow[x] >= pole_band) {
                    sum_px += static_cast<double>(x) + 0.5;
                    sum_py += static_cast<double>(y) + 0.5;
                    ++pole_cnt;
                }
            }
        }
        const double px = (pole_cnt > 0) ? (sum_px / pole_cnt) : (p_pole.x + 0.5);
        const double py = (pole_cnt > 0) ? (sum_py / pole_cnt) : (p_pole.y + 0.5);

        const cv::Moments mom = cv::moments(pruned, true);
        const double mx = (mom.m00 > 1e-6) ? (mom.m10 / mom.m00 + 0.5) : px;
        const double my = (mom.m00 > 1e-6) ? (mom.m01 / mom.m00 + 0.5) : py;

        double cx = 0.55 * px + 0.45 * mx;
        double cy = 0.55 * py + 0.45 * my;
        int icx = std::clamp(static_cast<int>(std::floor(cx)), 0, work_w - 1);
        int icy = std::clamp(static_cast<int>(std::floor(cy)), 0, work_h - 1);
        if (pruned.at<uint8_t>(icy, icx) == 0) {
            cx = px;
            cy = py;
            icx = std::clamp(static_cast<int>(std::floor(cx)), 0, work_w - 1);
            icy = std::clamp(static_cast<int>(std::floor(cy)), 0, work_h - 1);
        }

        // Measure primary center rays inside pruned lobe
        int xl_c = icx;
        while (xl_c > 0 && pruned.at<uint8_t>(icy, xl_c - 1) != 0) --xl_c;
        int xr_c = icx;
        while (xr_c + 1 < work_w && pruned.at<uint8_t>(icy, xr_c + 1) != 0) ++xr_c;
        int yt_c = icy;
        while (yt_c > 0 && pruned.at<uint8_t>(yt_c - 1, icx) != 0) --yt_c;
        int yb_c = icy;
        while (yb_c + 1 < work_h && pruned.at<uint8_t>(yb_c + 1, icx) != 0) ++yb_c;

        const double rx_lt = std::max(1.0, cx - xl_c);
        const double rx_rt = std::max(1.0, (xr_c + 1) - cx);
        const double ry_up = std::max(1.0, cy - yt_c);
        const double ry_dn = std::max(1.0, (yb_c + 1) - cy);

        // Estimate ellipse bounding box from center rays & deprojected mid-band chords
        std::vector<double> eff_lt, eff_rt;
        const int y_start = std::max(yt_c, static_cast<int>(std::floor(cy - 0.60 * ry_up)));
        const int y_end   = std::min(yb_c, static_cast<int>(std::ceil(cy + 0.60 * ry_dn)));
        for (int y = y_start; y <= y_end; ++y) {
            if (pruned.at<uint8_t>(y, icx) == 0) continue;
            const uint8_t* row = pruned.ptr<uint8_t>(y);
            int lx = icx;
            while (lx > 0 && row[lx - 1] != 0) --lx;
            int rx = icx;
            while (rx + 1 < work_w && row[rx + 1] != 0) ++rx;

            const double denom_y = (y < cy) ? ry_up : ry_dn;
            const double t = std::clamp(std::abs((y + 0.5) - cy) / std::max(1.0, denom_y), 0.0, 0.92);
            const double ell_scale = std::sqrt(std::max(0.20, 1.0 - t * t));
            eff_lt.push_back(std::min(rx_lt * 1.08, (cx - lx) / ell_scale));
            eff_rt.push_back(std::min(rx_rt * 1.08, ((rx + 1) - cx) / ell_scale));
        }

        std::vector<double> eff_up, eff_dn;
        const int x_start = std::max(xl_c, static_cast<int>(std::floor(cx - 0.60 * rx_lt)));
        const int x_end   = std::min(xr_c, static_cast<int>(std::ceil(cx + 0.60 * rx_rt)));
        for (int x = x_start; x <= x_end; ++x) {
            if (pruned.at<uint8_t>(icy, x) == 0) continue;
            int ty = icy;
            while (ty > 0 && pruned.at<uint8_t>(ty - 1, x) != 0) --ty;
            int by = icy;
            while (by + 1 < work_h && pruned.at<uint8_t>(by + 1, x) != 0) ++by;

            const double denom_x = (x < cx) ? rx_lt : rx_rt;
            const double t = std::clamp(std::abs((x + 0.5) - cx) / std::max(1.0, denom_x), 0.0, 0.92);
            const double ell_scale = std::sqrt(std::max(0.20, 1.0 - t * t));
            eff_up.push_back(std::min(ry_up * 1.08, (cy - ty) / ell_scale));
            eff_dn.push_back(std::min(ry_dn * 1.08, ((by + 1) - cy) / ell_scale));
        }

        const double span_lt = eff_lt.empty() ? rx_lt : quantile_of_double(eff_lt, 0.30);
        const double span_rt = eff_rt.empty() ? rx_rt : quantile_of_double(eff_rt, 0.30);
        const double span_up = eff_up.empty() ? ry_up : quantile_of_double(eff_up, 0.30);
        const double span_dn = eff_dn.empty() ? ry_dn : quantile_of_double(eff_dn, 0.30);

        double left  = cx - 0.94 * span_lt;
        double right = cx + 0.94 * span_rt;
        double top   = cy - 0.94 * span_up;
        double bot   = cy + 0.94 * span_dn;

        double rcx = 0.5 * (left + right);
        double rcy = 0.5 * (top + bot);
        double rw  = std::max(4.0, right - left);
        double rh  = std::max(4.0, bot - top);

        // Precompute 24 evenly spaced unit-circle angles for true ellipse-contour containment
        constexpr int kEllSamples = 24;
        std::array<double, kEllSamples> cos_lut{};
        std::array<double, kEllSamples> sin_lut{};
        for (int s = 0; s < kEllSamples; ++s) {
            const double a = (2.0 * kPi * static_cast<double>(s)) / static_cast<double>(kEllSamples);
            cos_lut[static_cast<size_t>(s)] = std::cos(a);
            sin_lut[static_cast<size_t>(s)] = std::sin(a);
        }

        // Ink safety margin: require ellipse perimeter points to sit cleanly inside `pruned`
        // at >= ~3% clearance from the outer ink border (while keeping seam margin lightweight).
        const float border_clearance = std::clamp(static_cast<float>(p_max_d * 0.045), 1.5f, 5.5f);
        auto ellipse_point_safe = [&](double qx, double qy) -> bool {
            const int ix = static_cast<int>(std::floor(qx));
            const int iy = static_cast<int>(std::floor(qy));
            if (ix < 0 || ix >= work_w || iy < 0 || iy >= work_h) return false;
            if (pruned.at<uint8_t>(iy, ix) == 0) return false;
            // Enforce clearance against true outer ink border (dist_f32), and >= 1 px inside pruned lobe
            return dist_f32.at<float>(iy, ix) >= border_clearance;
        };

        auto ellipse_fits = [&](double ecx, double ecy, double ew, double eh) -> bool {
            if (ew < 8.0 || eh < 8.0) return false;
            const double rx = 0.49 * ew;
            const double ry = 0.49 * eh;
            for (int s = 0; s < kEllSamples; ++s) {
                const double ca = cos_lut[static_cast<size_t>(s)];
                const double sa = sin_lut[static_cast<size_t>(s)];
                if (!ellipse_point_safe(ecx + rx * ca, ecy + ry * sa)) return false;
            }
            // Inner safety check (prevents spanning across concave horseshoe indentations)
            for (int s = 0; s < kEllSamples; s += 2) {
                const double ca = cos_lut[static_cast<size_t>(s)];
                const double sa = sin_lut[static_cast<size_t>(s)];
                if (!ellipse_point_safe(ecx + 0.34 * ew * ca, ecy + 0.34 * eh * sa)) return false;
            }
            return true;
        };

        // Phase 1: Nudge center smoothly away from one-sided hits across ALL iterations
        // (essential for spiky starburst & asymmetric bubbles), shrinking only on opposing
        // collisions or directional bounce so the ellipse never pins high against top spikes.
        double prev_nx = 0.0;
        double prev_ny = 0.0;
        int consec_pure_nudges = 0;
        for (int iter = 0; iter < 36; ++iter) {
            double hit_x = 0.0;
            double hit_y = 0.0;
            int hit_cnt = 0;
            bool hit_horiz = false;
            bool hit_vert = false;

            const double rx = 0.49 * rw;
            const double ry = 0.49 * rh;
            for (int s = 0; s < kEllSamples; ++s) {
                const double ca = cos_lut[static_cast<size_t>(s)];
                const double sa = sin_lut[static_cast<size_t>(s)];
                if (!ellipse_point_safe(rcx + rx * ca, rcy + ry * sa)) {
                    hit_x += ca;
                    hit_y += sa;
                    ++hit_cnt;
                    if (std::abs(ca) >= 0.45) hit_horiz = true;
                    if (std::abs(sa) >= 0.45) hit_vert = true;
                }
            }
            if (hit_cnt == 0) break;

            const double hmag = std::hypot(hit_x, hit_y);
            bool nudged = false;
            bool bounced = false;
            if (hmag > 0.35 && hit_cnt <= 12) {
                const double nx = -hit_x / hmag;
                const double ny = -hit_y / hmag;
                if (consec_pure_nudges > 0 && (prev_nx * nx + prev_ny * ny) < -0.25) {
                    bounced = true;
                }
                const double step_px = std::clamp(std::min(rw, rh) * (bounced ? 0.018 : 0.038), 1.0, 4.5);
                const double cand_cx = rcx + nx * step_px;
                const double cand_cy = rcy + ny * step_px;
                if (ellipse_point_safe(cand_cx, cand_cy)) {
                    rcx = cand_cx;
                    rcy = cand_cy;
                    nudged = true;
                    prev_nx = nx;
                    prev_ny = ny;
                }
            }

            if (nudged && !bounced && consec_pure_nudges < 16) {
                ++consec_pure_nudges;
            }
            else {
                consec_pure_nudges = 0;
                if (hit_horiz && !hit_vert) {
                    rw *= 0.96;
                }
                else if (hit_vert && !hit_horiz) {
                    rh *= 0.96;
                }
                else {
                    rw *= 0.97;
                    rh *= 0.97;
                }
            }
        }

        // Phase 2: Axis-independent + diagonal-shift expansion steered toward deepest
        // pruned_dist interior so spiky starbursts & asymmetric lobes fill all open room!
        const cv::Rect lobe_bbox = cv::boundingRect(pruned);
        const double max_rw = std::max(rw, lobe_bbox.width * 0.94);
        const double max_rh = std::max(rh, lobe_bbox.height * 0.94);

        auto center_clearance = [&](double qx, double qy) -> float {
            const int ix = std::clamp(static_cast<int>(std::floor(qx)), 0, work_w - 1);
            const int iy = std::clamp(static_cast<int>(std::floor(qy)), 0, work_h - 1);
            return pruned_dist.at<float>(iy, ix);
        };

        if (ellipse_fits(rcx, rcy, rw, rh)) {
            for (int grow = 0; grow < 16; ++grow) {
                bool expanded_any = false;
                const double diag_s = std::clamp(std::min(rw, rh) * 0.025, 1.0, 3.5);

                // Expand width: test centered, horizontal, and diagonal shifts
                if (rw < max_rw) {
                    const double next_w = std::min(max_rw, rw * 1.045);
                    const double dw = (next_w - rw) * 0.45;
                    const std::array<std::pair<double, double>, 7> shifts = {{
                        { 0.0, 0.0 },
                        { -dw, 0.0 }, { +dw, 0.0 },
                        { -dw, -diag_s }, { -dw, +diag_s },
                        { +dw, -diag_s }, { +dw, +diag_s }
                    }};
                    bool found = false;
                    double best_cx = rcx, best_cy = rcy;
                    float best_clear = -1.0f;
                    for (const auto& sh : shifts) {
                        const double ccx = rcx + sh.first;
                        const double ccy = rcy + sh.second;
                        if (ellipse_fits(ccx, ccy, next_w, rh)) {
                            const float clr = center_clearance(ccx, ccy);
                            if (!found || clr > best_clear + 0.05f) {
                                found = true;
                                best_clear = clr;
                                best_cx = ccx;
                                best_cy = ccy;
                            }
                        }
                    }
                    if (found) {
                        rcx = best_cx;
                        rcy = best_cy;
                        rw = next_w;
                        expanded_any = true;
                    }
                }

                // Expand height: test centered, vertical, and diagonal shifts
                if (rh < max_rh) {
                    const double next_h = std::min(max_rh, rh * 1.045);
                    const double dh = (next_h - rh) * 0.45;
                    const std::array<std::pair<double, double>, 7> shifts = {{
                        { 0.0, 0.0 },
                        { 0.0, -dh }, { 0.0, +dh },
                        { -diag_s, -dh }, { +diag_s, -dh },
                        { -diag_s, +dh }, { +diag_s, +dh }
                    }};
                    bool found = false;
                    double best_cx = rcx, best_cy = rcy;
                    float best_clear = -1.0f;
                    for (const auto& sh : shifts) {
                        const double ccx = rcx + sh.first;
                        const double ccy = rcy + sh.second;
                        if (ellipse_fits(ccx, ccy, rw, next_h)) {
                            const float clr = center_clearance(ccx, ccy);
                            if (!found || clr > best_clear + 0.05f) {
                                found = true;
                                best_clear = clr;
                                best_cx = ccx;
                                best_cy = ccy;
                            }
                        }
                    }
                    if (found) {
                        rcx = best_cx;
                        rcy = best_cy;
                        rh = next_h;
                        expanded_any = true;
                    }
                }

                if (!expanded_any) break;
            }
        }

        work_rect = QRectF(rcx - rw * 0.5, rcy - rh * 0.5, rw, rh);
    }

    // Map placement rect from working ROI coordinates back to page coordinates
    QRectF page_rect(
        roi.x + work_rect.left() * inv_scale,
        roi.y + work_rect.top() * inv_scale,
        work_rect.width() * inv_scale,
        work_rect.height() * inv_scale);
    page_rect = clamp_qrect_to_page(page_rect, static_cast<double>(page_w), static_cast<double>(page_h));

    // Final safety fallback against degenerate collapsed rectangles
    if (page_rect.width() < 24.0 || page_rect.height() < 24.0) {
        return make_fallback();
    }

    // Guard against shifting placement_rect off its own text (must overlap box_i by >= 40%)
    const QRectF box_qf(box_i.x, box_i.y, box_i.width, box_i.height);
    const QRectF inter_qf = page_rect.intersected(box_qf);
    const double inter_area = (inter_qf.width() > 0.0 && inter_qf.height() > 0.0)
        ? (inter_qf.width() * inter_qf.height()) : 0.0;
    const double min_area = std::max(1.0, std::min(box_qf.width() * box_qf.height(),
                                                   page_rect.width() * page_rect.height()));
    if (inter_area < 0.40 * min_area) {
        return make_fallback();
    }

    RegionGeoResult res;
    res.id = reg.id;
    res.placement_rect = page_rect;
    res.center = page_rect.center();
    res.used_bubble_interior = true;
    res.split_merged_bubble = split_merged;
    return res;
}

} // namespace

float estimate_original_font_px(const cv::Mat& gated_hisam_mask, bool is_vertical_source) {
    if (gated_hisam_mask.empty()) return 0.0f;
    const cv::Mat mask = ensure_binary_u8(gated_hisam_mask);
    if (mask.empty()) return 0.0f;

    const int fg = cv::countNonZero(mask);
    if (fg < 25) return 0.0f;

    const int mask_w = mask.cols;
    const int mask_h = mask.rows;
    float est_band = 0.0f;
    float est_glyph = 0.0f;

    cv::Mat labels, stats, centroids;
    const int ncomp = cv::connectedComponentsWithStats(mask, labels, stats, centroids, 8, CV_32S);

    if (!is_vertical_source) {
        // Horizontal text: row projection + 75th-percentile glyph cap height
        std::vector<float> row_sum(static_cast<size_t>(mask_h), 0.0f);
        for (int y = 0; y < mask_h; ++y) {
            const uint8_t* row = mask.ptr<uint8_t>(y);
            int cnt = 0;
            for (int x = 0; x < mask_w; ++x) {
                if (row[x] != 0) ++cnt;
            }
            row_sum[static_cast<size_t>(y)] = static_cast<float>(cnt);
        }

        const std::vector<float> band_heights = extract_projection_bands(row_sum);
        const float band_med = band_heights.empty() ? 0.0f : quantile_of(band_heights, 0.50);
        if (band_med > 0.0f) {
            est_band = band_med / 0.84f;
        }

        const bool multi_line = (band_heights.size() >= 2);
        const int max_glyph_h = static_cast<int>(std::round(0.75 * static_cast<double>(mask_h)));
        std::vector<float> normal_heights;
        std::vector<float> all_heights;
        normal_heights.reserve(static_cast<size_t>(std::max(0, ncomp - 1)));
        all_heights.reserve(static_cast<size_t>(std::max(0, ncomp - 1)));

        for (int c = 1; c < ncomp; ++c) {
            const int area = stats.at<int>(c, cv::CC_STAT_AREA);
            const int w    = stats.at<int>(c, cv::CC_STAT_WIDTH);
            const int h    = stats.at<int>(c, cv::CC_STAT_HEIGHT);
            if (area < 8 || h < 6 || w < 2) continue;
            if (multi_line && h > max_glyph_h) continue;
            all_heights.push_back(static_cast<float>(h));
            if (w <= 6 * h) {
                normal_heights.push_back(static_cast<float>(h));
            }
        }

        std::vector<float> chosen = (normal_heights.size() >= 3) ? std::move(normal_heights) : std::move(all_heights);
        if (multi_line && band_med > 0.0f && chosen.size() >= 3) {
            std::vector<float> filtered;
            filtered.reserve(chosen.size());
            const float cap_lim = 1.65f * band_med;
            for (float h : chosen) {
                if (h <= cap_lim) filtered.push_back(h);
            }
            if (filtered.size() >= 2) {
                chosen = std::move(filtered);
            }
        }

        if (!chosen.empty()) {
            const float gh_p75 = quantile_of(chosen, 0.75);
            if (gh_p75 > 0.0f) {
                est_glyph = gh_p75 / 0.72f;
            }
        }
    }
    else {
        // Vertical CJK text: column projection + 75th-percentile component width
        std::vector<float> col_sum(static_cast<size_t>(mask_w), 0.0f);
        for (int y = 0; y < mask_h; ++y) {
            const uint8_t* row = mask.ptr<uint8_t>(y);
            for (int x = 0; x < mask_w; ++x) {
                if (row[x] != 0) col_sum[static_cast<size_t>(x)] += 1.0f;
            }
        }

        const std::vector<float> col_widths = extract_projection_bands(col_sum);
        const float col_med = col_widths.empty() ? 0.0f : quantile_of(col_widths, 0.50);
        if (col_med > 0.0f) {
            est_band = col_med / 0.86f;
        }

        const bool multi_col = (col_widths.size() >= 2);
        const int max_glyph_w = static_cast<int>(std::round(0.75 * static_cast<double>(mask_w)));
        std::vector<float> normal_widths;
        std::vector<float> all_widths;
        normal_widths.reserve(static_cast<size_t>(std::max(0, ncomp - 1)));
        all_widths.reserve(static_cast<size_t>(std::max(0, ncomp - 1)));

        for (int c = 1; c < ncomp; ++c) {
            const int area = stats.at<int>(c, cv::CC_STAT_AREA);
            const int w    = stats.at<int>(c, cv::CC_STAT_WIDTH);
            const int h    = stats.at<int>(c, cv::CC_STAT_HEIGHT);
            if (area < 8 || w < 6 || h < 2) continue;
            if (multi_col && w > max_glyph_w) continue;
            all_widths.push_back(static_cast<float>(w));
            if (h <= 6 * w) {
                normal_widths.push_back(static_cast<float>(w));
            }
        }

        std::vector<float> chosen = (normal_widths.size() >= 3) ? std::move(normal_widths) : std::move(all_widths);
        if (multi_col && col_med > 0.0f && chosen.size() >= 3) {
            std::vector<float> filtered;
            filtered.reserve(chosen.size());
            const float cap_lim = 1.65f * col_med;
            for (float w : chosen) {
                if (w <= cap_lim) filtered.push_back(w);
            }
            if (filtered.size() >= 2) {
                chosen = std::move(filtered);
            }
        }

        if (!chosen.empty()) {
            const float gw_p75 = quantile_of(chosen, 0.75);
            if (gw_p75 > 0.0f) {
                est_glyph = gw_p75 / 0.78f;
            }
        }
    }

    float combined = 0.0f;
    if (est_glyph > 0.0f && est_band > 0.0f) {
        const float clamped_glyph = std::clamp(est_glyph, 0.78f * est_band, 1.25f * est_band);
        combined = 0.60f * clamped_glyph + 0.40f * est_band;
    }
    else if (est_glyph > 0.0f) {
        combined = est_glyph;
    }
    else if (est_band > 0.0f) {
        combined = est_band;
    }
    else {
        return 0.0f;
    }

    return std::clamp(combined, 11.0f, 96.0f);
}

std::vector<RegionGeoResult> compute_page_placements(
    const cv::Mat& cleaned_page_rgb,
    const cv::Mat& page_hisam_mask,
    const std::vector<RegionGeoInput>& regions,
    bool mask_out_hisam_text)
{
    std::vector<RegionGeoResult> results;
    const int n = static_cast<int>(regions.size());
    results.reserve(static_cast<size_t>(n));
    if (n == 0) return results;

    // If page image is empty, gracefully fall back to rfdetr_box for every region
    if (cleaned_page_rgb.empty()) {
        for (const RegionGeoInput& reg : regions) {
            RegionGeoResult r;
            r.id = reg.id;
            r.placement_rect = QRectF(
                reg.rfdetr_box.x,
                reg.rfdetr_box.y,
                std::max(1, reg.rfdetr_box.width),
                std::max(1, reg.rfdetr_box.height));
            r.center = r.placement_rect.center();
            if (!reg.local_hisam_mask.empty()) {
                r.ref_font_px = estimate_original_font_px(reg.local_hisam_mask, reg.is_vertical_source);
            }
            results.push_back(r);
        }
        return results;
    }

    const int page_w = cleaned_page_rgb.cols;
    const int page_h = cleaned_page_rgb.rows;
    const cv::Size page_size(page_w, page_h);

    // Normalize page-level Hi-SAM mask once
    cv::Mat page_mask_u8;
    if (!page_hisam_mask.empty()) {
        page_mask_u8 = ensure_binary_u8(page_hisam_mask);
        if (!page_mask_u8.empty() && page_mask_u8.size() != page_size) {
            cv::resize(page_mask_u8, page_mask_u8, page_size, 0.0, 0.0, cv::INTER_NEAREST);
        }
    }

    // Precompute clamped boxes, medial spines, Voronoi-gated masks, and text centroids
    std::vector<cv::Rect> clamped_boxes(static_cast<size_t>(n));
    std::vector<MedialSpine> spines(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        clamped_boxes[i] = clamp_rect_to_page(regions[i].rfdetr_box, page_w, page_h);
        spines[i] = build_spine(clamped_boxes[i]);
    }

    std::vector<cv::Mat> gated_masks(static_cast<size_t>(n));
    std::vector<cv::Point2d> centroids(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        const cv::Mat raw_mask = extract_region_mask(regions[i], clamped_boxes[i], page_mask_u8, page_size);
        gated_masks[i] = voronoi_gate_mask(raw_mask, i, clamped_boxes, spines);
        centroids[i] = mask_centroid_page(gated_masks[i], clamped_boxes[i]);
    }

    // Solve each region according to Case A (Free/Off-Bubble/SFX) vs Case B (Bubble)
    for (int i = 0; i < n; ++i) {
        RegionGeoResult r = is_free_region(regions[i])
            ? solve_free_region(regions[i], clamped_boxes[i], gated_masks[i], page_w, page_h)
            : solve_bubble_region(i, cleaned_page_rgb, page_mask_u8, mask_out_hisam_text,
                                  regions, clamped_boxes, gated_masks, centroids, spines);
        r.ref_font_px = estimate_original_font_px(gated_masks[i], regions[i].is_vertical_source);
        results.push_back(std::move(r));
    }

    return results;
}

} // namespace bubble_geometry
