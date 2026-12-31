#include "scanlation_doc.h"

#include <algorithm>
#include <cmath>

namespace {

// Pure geometric Right-to-Left, Top-to-Bottom (RTL-TTB) manga reading order.
// Groups boxes that share significant vertical overlap into visual rows/bands,
// sorts bands top-to-bottom, and sorts boxes within each band right-to-left.
QVector<int> sort_indices_rtl_ttb(const QVector<QRectF>& rects) {
    const int n = static_cast<int>(rects.size());
    QVector<int> result;
    result.reserve(n);
    if (n <= 1) {
        if (n == 1) result.push_back(0);
        return result;
    }

    QVector<int> order(n);
    for (int i = 0; i < n; ++i) order[i] = i;

    // 1. Sort candidates top-to-bottom first
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
        const QRectF& ra = rects[a];
        const QRectF& rb = rects[b];
        if (std::abs(ra.top() - rb.top()) > 1e-3) return ra.top() < rb.top();
        if (std::abs(ra.center().y() - rb.center().y()) > 1e-3) return ra.center().y() < rb.center().y();
        return ra.center().x() > rb.center().x();
    });

    auto same_visual_row = [](const QRectF& a, const QRectF& b) -> bool {
        const qreal ha = std::max<qreal>(1.0, a.height());
        const qreal hb = std::max<qreal>(1.0, b.height());
        const qreal min_h = std::min(ha, hb);
        const qreal overlap_y = std::min(a.bottom(), b.bottom()) - std::max(a.top(), b.top());
        const qreal dy_center = std::abs(a.center().y() - b.center().y());
        return (overlap_y >= 0.35 * min_h) || (dy_center < 0.45 * min_h);
    };

    struct Band {
        QRectF anchor;
        QVector<int> members;
        qreal sum_cy = 0.0;
        qreal min_top = 0.0;
        qreal mean_cy() const { return members.isEmpty() ? 0.0 : sum_cy / members.size(); }
    };

    // 2. Group into visual rows/bands without runaway vertical chaining
    QVector<Band> bands;
    for (int idx : order) {
        const QRectF& r = rects[idx];
        int best_band = -1;
        qreal best_dist = 1e18;
        for (int bi = 0; bi < bands.size(); ++bi) {
            if (same_visual_row(bands[bi].anchor, r)) {
                const qreal dist = std::abs(bands[bi].mean_cy() - r.center().y());
                if (dist < best_dist) {
                    best_dist = dist;
                    best_band = bi;
                }
            }
        }
        if (best_band >= 0) {
            Band& band = bands[best_band];
            band.members.push_back(idx);
            band.sum_cy += r.center().y();
            band.min_top = std::min(band.min_top, r.top());
        }
        else {
            Band band;
            band.anchor = r;
            band.members.push_back(idx);
            band.sum_cy = r.center().y();
            band.min_top = r.top();
            bands.push_back(std::move(band));
        }
    }

    // 3. Sort bands top-to-bottom by center Y (tie-break by topmost edge)
    std::stable_sort(bands.begin(), bands.end(), [](const Band& a, const Band& b) {
        const qreal ca = a.mean_cy();
        const qreal cb = b.mean_cy();
        if (std::abs(ca - cb) > 1e-3) return ca < cb;
        return a.min_top < b.min_top;
    });

    // 4. Within each band, sort Right-to-Left (center_x descending)
    for (Band& band : bands) {
        std::stable_sort(band.members.begin(), band.members.end(), [&](int a, int b) {
            const QRectF& ra = rects[a];
            const QRectF& rb = rects[b];
            if (std::abs(ra.center().x() - rb.center().x()) > 1e-3) {
                return ra.center().x() > rb.center().x();
            }
            return ra.center().y() < rb.center().y();
        });
        for (int idx : band.members) {
            result.push_back(idx);
        }
    }

    return result;
}

} // namespace

QString region_class_label(RegionClass cls) {
    switch (cls) {
    case RegionClass::TextBubble:    return "Bubble";
    case RegionClass::OffBubbleText: return "Off-Bubble";
    case RegionClass::SFX:           return "SFX";
    case RegionClass::Watermark:     return "Watermark";
    }
    return "Bubble";
}

QString clean_tier_label(CleanTier tier) {
    switch (tier) {
    case CleanTier::Auto:        return "Auto";
    case CleanTier::CpuSolid:    return "CPU Solid";
    case CleanTier::CpuGradient: return "CPU Gradient";
    case CleanTier::Lama:        return "LaMa";
    case CleanTier::Moebius:     return "Moebius";
    case CleanTier::PatchWiper:  return "PatchWiper";
    }
    return "Auto";
}

scanlation_doc::scanlation_doc(QObject* parent) : QObject(parent) {}

void scanlation_doc::set_active_page(const QString& filepath) {
    if (m_active_page == filepath) return;
    m_active_page = filepath;
    m_selected_id = -1;
    const auto& list = m_pages[m_active_page];
    if (!list.isEmpty()) m_selected_id = list.first().id;
    emit page_changed(filepath);
    emit items_changed();
    emit selection_changed(m_selected_id);
}

QVector<BubbleItem> scanlation_doc::items() const {
    return m_pages.value(m_active_page);
}

QVector<BubbleItem> scanlation_doc::items_for_page(const QString& filepath) const {
    return m_pages.value(filepath);
}

const BubbleItem* scanlation_doc::find(int id) const {
    const auto it = m_pages.constFind(m_active_page);
    if (it == m_pages.constEnd()) return nullptr;
    for (const BubbleItem& b : it.value()) {
        if (b.id == id) return &b;
    }
    return nullptr;
}

TextStyleMeta scanlation_doc::style_for_bubble_type(const QString& bubble_type_id) {
    TextStyleMeta m;
    const BubbleStyleClass* cls = font_vault::instance().find(bubble_type_id);
    if (cls) {
        m.font_family = cls->fonts.isEmpty() ? QString("Segoe UI") : cls->fonts.first();
        m.uppercase = cls->uppercase;
        m.bold = cls->bold;
        m.italic = cls->italic;
        m.shape_mode = cls->default_shape;
    }

    if (bubble_type_id == "narration") {
        m.text_color = QColor("#18181B");
        m.stroke_enabled = false;
        m.shape_mode = TextShapeMode::Rectangle;
    }
    else if (bubble_type_id == "system") {
        m.text_color = QColor("#E0F2FE");
        m.stroke_enabled = true;
        m.stroke_color = QColor("#0284C7");
        m.stroke_width = 2;
        m.glow_enabled = true;
        m.glow_color = QColor("#38BDF8");
        m.glow_size = 6;
        m.shape_mode = TextShapeMode::Rectangle;
    }
    else if (bubble_type_id == "sfx") {
        m.text_color = QColor("#F43F5E");
        m.gradient_enabled = true;
        m.gradient_color = QColor("#FBBF24");
        m.gradient_angle = 90;
        m.stroke_enabled = true;
        m.stroke_color = QColor("#111118");
        m.stroke_width = 5;
        m.shape_mode = TextShapeMode::Free;
    }
    else if (bubble_type_id == "shout" || bubble_type_id == "scream") {
        m.text_color = QColor("#111116");
        m.stroke_enabled = true;
        m.stroke_color = QColor("#FFFFFF");
        m.stroke_width = 4;
        m.shape_mode = TextShapeMode::Diamond;
    }
    else {
        m.text_color = QColor("#141418");
        m.stroke_enabled = true;
        m.stroke_color = QColor("#FFFFFF");
        m.stroke_width = 2;
    }
    return m;
}

int scanlation_doc::add_item(BubbleItem item) {
    if (m_active_page.isEmpty()) return -1;
    item.id = m_next_id++;
    m_pages[m_active_page].push_back(item);
    reindex_active_page();
    m_selected_id = item.id;
    emit items_changed();
    emit selection_changed(m_selected_id);
    return item.id;
}

void scanlation_doc::update_item(const BubbleItem& item) {
    auto it = m_pages.find(m_active_page);
    if (it == m_pages.end()) return;
    for (BubbleItem& b : it.value()) {
        if (b.id == item.id) {
            b = item;
            emit items_changed();
            return;
        }
    }
}

void scanlation_doc::remove_item(int id) {
    auto it = m_pages.find(m_active_page);
    if (it == m_pages.end()) return;
    auto& vec = it.value();
    for (int i = 0; i < vec.size(); ++i) {
        if (vec[i].id == id) {
            vec.removeAt(i);
            reindex_active_page();
            if (m_selected_id == id) {
                m_selected_id = vec.isEmpty() ? -1 : vec.first().id;
                emit selection_changed(m_selected_id);
            }
            emit items_changed();
            return;
        }
    }
}

void scanlation_doc::clear_page() {
    if (m_active_page.isEmpty()) return;
    m_pages[m_active_page].clear();
    m_selected_id = -1;
    emit items_changed();
    emit selection_changed(-1);
}

void scanlation_doc::clear_all_pages() {
    m_pages.clear();
    m_active_page.clear();
    m_selected_id = -1;
    emit page_changed(QString());
    emit items_changed();
    emit selection_changed(-1);
}

void scanlation_doc::set_page_items(const QString& filepath, QVector<BubbleItem> items) {
    if (filepath.isEmpty()) return;
    for (BubbleItem& b : items) {
        if (b.id <= 0) b.id = m_next_id++;
    }
    m_pages[filepath] = std::move(items);
    reindex_page(filepath);

    if (filepath == m_active_page) {
        const auto& vec = m_pages[filepath];
        bool sel_valid = false;
        for (const BubbleItem& b : vec) {
            if (b.id == m_selected_id) { sel_valid = true; break; }
        }
        if (!sel_valid) {
            m_selected_id = vec.isEmpty() ? -1 : vec.first().id;
        }
        emit items_changed();
        emit selection_changed(m_selected_id);
    }
}

void scanlation_doc::select_item(int id, bool request_focus_canvas) {
    if (m_selected_id != id) {
        m_selected_id = id;
        emit selection_changed(m_selected_id);
    }
    if (request_focus_canvas && id >= 0) {
        emit focus_item_requested(id);
    }
}

QVector<QRectF> scanlation_doc::sort_rects_rtl_ttb(QVector<QRectF> rects) {
    const QVector<int> perm = sort_indices_rtl_ttb(rects);
    QVector<QRectF> sorted;
    sorted.reserve(perm.size());
    for (int idx : perm) {
        sorted.push_back(rects[idx]);
    }
    return sorted;
}

void scanlation_doc::reindex_active_page() {
    reindex_page(m_active_page);
}

void scanlation_doc::reindex_page(const QString& filepath) {
    auto it = m_pages.find(filepath);
    if (it == m_pages.end()) return;
    auto& vec = it.value();
    if (vec.isEmpty()) return;

    QVector<QRectF> rects;
    rects.reserve(vec.size());
    for (const BubbleItem& b : vec) {
        rects.push_back(b.rect);
    }

    const QVector<int> perm = sort_indices_rtl_ttb(rects);
    QVector<BubbleItem> reordered;
    reordered.reserve(vec.size());
    for (int i = 0; i < perm.size(); ++i) {
        BubbleItem item = vec[perm[i]];
        item.order_index = i + 1;
        reordered.push_back(std::move(item));
    }
    vec = std::move(reordered);
}

void scanlation_doc::populate_sample_manga(const QString& filepath) {
    m_active_page = filepath;
    QVector<BubbleItem> list;

    auto make = [&](QRectF r, RegionClass rc, CleanTier ct, const QString& btype,
                    const QString& ocr, const QString& tr, float var) {
        BubbleItem b;
        b.id = m_next_id++;
        b.rect = r;
        b.region_class = rc;
        b.clean_tier = ct;
        b.bubble_type_id = btype;
        b.ocr_text = ocr;
        b.translated_text = tr;
        b.style = style_for_bubble_type(btype);
        b.variance_score = var;
        b.cleaned = true;
        list.push_back(b);
    };

    // Tailored for a 1200x1800 sample manga page
    make(QRectF(770, 120, 290, 220), RegionClass::TextBubble, CleanTier::CpuSolid, "speech",
         "やっとここまで辿り着いたな…", "We finally made it all the way here, huh?", 0.04f);
    make(QRectF(140, 180, 270, 175), RegionClass::TextBubble, CleanTier::CpuSolid, "thought",
         "この先には何があるんだろう", "What could possibly be waiting beyond this gate?", 0.06f);
    make(QRectF(690, 620, 380, 170), RegionClass::TextBubble, CleanTier::CpuGradient, "narration",
         "その瞬間、街の灯りがすべて消えた。", "In that exact moment, every light across the district went dark.", 0.18f);
    make(QRectF(150, 720, 330, 250), RegionClass::TextBubble, CleanTier::Lama, "shout",
         "止まれ!! 今すぐ下がれ!!", "HOLD IT!! FALL BACK RIGHT NOW!!", 0.42f);
    make(QRectF(560, 1080, 360, 190), RegionClass::SFX, CleanTier::Moebius, "sfx",
         "ゴゴゴゴ!!", "KRA-KOOM!!", 0.86f);
    make(QRectF(830, 1630, 310, 95), RegionClass::Watermark, CleanTier::PatchWiper, "sign",
         "RAW-SCAN.NET", "", 0.55f);

    m_pages[filepath] = list;
    reindex_active_page();
    const auto& ordered = m_pages[filepath];
    m_selected_id = ordered.isEmpty() ? -1 : ordered.first().id;
    emit page_changed(filepath);
    emit items_changed();
    emit selection_changed(m_selected_id);
}

void scanlation_doc::populate_sample_webtoon(const QString& filepath) {
    m_active_page = filepath;
    QVector<BubbleItem> list;

    auto make = [&](QRectF r, RegionClass rc, CleanTier ct, const QString& btype,
                    const QString& ocr, const QString& tr, float var) {
        BubbleItem b;
        b.id = m_next_id++;
        b.rect = r;
        b.region_class = rc;
        b.clean_tier = ct;
        b.bubble_type_id = btype;
        b.ocr_text = ocr;
        b.translated_text = tr;
        b.style = style_for_bubble_type(btype);
        b.variance_score = var;
        b.cleaned = true;
        list.push_back(b);
    };

    // Tailored for an 800x4800 vertical manhwa strip
    make(QRectF(140, 150, 520, 150), RegionClass::TextBubble, CleanTier::Lama, "system",
         "[시스템] 각성 퀘스트가 시작되었습니다.", "[SYSTEM] AWAKENING QUEST HAS COMMENCED.", 0.35f);
    make(QRectF(390, 520, 310, 220), RegionClass::TextBubble, CleanTier::CpuSolid, "speech",
         "잠깐… 방금 그 소리 들었어?", "Wait a second... did you just hear that sound?", 0.03f);
    make(QRectF(95, 1180, 340, 225), RegionClass::TextBubble, CleanTier::CpuSolid, "shout",
         "모두 뒤로 물러서!!", "EVERYONE GET BACK RIGHT NOW!!", 0.09f);
    make(QRectF(180, 1920, 440, 160), RegionClass::TextBubble, CleanTier::CpuGradient, "narration",
         "그날 밤, 탑의 꼭대기가 갈라졌다.", "That night, the spire of the tower split straight down the center.", 0.21f);
    make(QRectF(140, 2740, 510, 210), RegionClass::SFX, CleanTier::Moebius, "sfx",
         "쿠우우웅!!", "SHAAA-KROOM!!", 0.89f);
    make(QRectF(420, 3550, 290, 215), RegionClass::TextBubble, CleanTier::CpuSolid, "thought",
         "이번에는 절대 지지 않아.", "I refuse to lose this time. Not again.", 0.05f);
    make(QRectF(480, 4640, 270, 85), RegionClass::Watermark, CleanTier::PatchWiper, "sign",
         "TOONRAW.KR", "", 0.62f);

    m_pages[filepath] = list;
    reindex_active_page();
    const auto& ordered = m_pages[filepath];
    m_selected_id = ordered.isEmpty() ? -1 : ordered.first().id;
    emit page_changed(filepath);
    emit items_changed();
    emit selection_changed(m_selected_id);
}
