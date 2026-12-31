#include "text_shaper.h"
#include "font_vault.h"

#include <QFont>
#include <QFontMetricsF>
#include <QGlyphRun>
#include <QHash>
#include <QLinearGradient>
#include <QPainterPath>
#include <QRawFont>
#include <QSet>
#include <QTextLayout>
#include <QTextOption>

#include <algorithm>
#include <cmath>
#include <limits>
#include <mutex>

namespace text_shaper {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDegToRad = kPi / 180.0;
constexpr int kMaxPathCacheEntries = 512;
constexpr int kMaxKashidasPerSite = 4;

struct CachedPathEntry {
    QPainterPath path;
    QRectF bounds;
};

struct PathCacheStore {
    std::mutex mtx;
    QHash<QString, CachedPathEntry> entries;
};

PathCacheStore& path_cache_store() {
    static PathCacheStore store;
    return store;
}

bool is_cjk_breakable_char(ushort u) {
    return (u >= 0x3040 && u <= 0x309F)   // Hiragana
        || (u >= 0x30A0 && u <= 0x30FF)   // Katakana
        || (u >= 0x3400 && u <= 0x4DBF)   // CJK Extension A
        || (u >= 0x4E00 && u <= 0x9FFF)   // CJK Unified Ideographs
        || (u >= 0xF900 && u <= 0xFAFF)   // CJK Compatibility Ideographs
        || (u >= 0x3000 && u <= 0x303F)   // CJK Symbols and Punctuation
        || (u >= 0xFF00 && u <= 0xFFEF);  // Halfwidth and Fullwidth Forms
}

bool is_cjk_closing_punct(ushort u) {
    switch (u) {
    case 0x3001: case 0x3002: case 0x3009: case 0x300B: case 0x300D:
    case 0x300F: case 0x3011: case 0x30FC: case 0x3063: case 0x30C3:
    case 0x2026: case 0xFF01: case 0xFF09: case 0xFF0C: case 0xFF0E:
    case 0xFF1A: case 0xFF1B: case 0xFF1F:
    case '!': case '?': case '.': case ',': case ';': case ':': case ')': case ']':
        return true;
    default:
        return false;
    }
}

bool is_cjk_opening_punct(ushort u) {
    switch (u) {
    case 0x3008: case 0x300A: case 0x300C: case 0x300E: case 0x3010:
    case 0xFF08: case '(': case '[':
        return true;
    default:
        return false;
    }
}

// ==========================================================
// Arabic / Kashida Joining Classification
// ==========================================================
bool is_arabic_diacritic(ushort u) {
    return (u >= 0x064B && u <= 0x065F)
        || u == 0x0670
        || (u >= 0x0610 && u <= 0x061A)
        || (u >= 0x06D6 && u <= 0x06ED);
}

bool is_arabic_dual_joining(ushort u) {
    switch (u) {
    case 0x0626: // ئ
    case 0x0628: // ب
    case 0x062A: // ت
    case 0x062B: // ث
    case 0x062C: // ج
    case 0x062D: // ح
    case 0x062E: // خ
    case 0x0633: // س
    case 0x0634: // ش
    case 0x0635: // ص
    case 0x0636: // ض
    case 0x0637: // ط
    case 0x0638: // ظ
    case 0x0639: // ع
    case 0x063A: // غ
    case 0x0641: // ف
    case 0x0642: // ق
    case 0x0643: // ك
    case 0x0644: // ل
    case 0x0645: // م
    case 0x0646: // ن
    case 0x0647: // ه
    case 0x064A: // ي
    case 0x067E: // پ
    case 0x0686: // چ
    case 0x06A9: // ک
    case 0x06AF: // گ
    case 0x06CC: // ی
        return true;
    default:
        return false;
    }
}

bool is_arabic_right_only_joining(ushort u) {
    switch (u) {
    case 0x0622: // آ
    case 0x0623: // أ
    case 0x0624: // ؤ
    case 0x0625: // إ
    case 0x0627: // ا
    case 0x0629: // ة
    case 0x062F: // د
    case 0x0630: // ذ
    case 0x0631: // ر
    case 0x0632: // ز
    case 0x0648: // و
    case 0x0649: // ى (Alef Maksura: right-joining only in Arabic script)
    case 0x0671: // ٱ
    case 0x0698: // ژ
        return true;
    default:
        return false;
    }
}

bool is_arabic_any_joining(ushort u) {
    return is_arabic_dual_joining(u) || is_arabic_right_only_joining(u);
}

bool is_arabic_alef(ushort u) {
    return u == 0x0627 || u == 0x0623 || u == 0x0625 || u == 0x0622 || u == 0x0671;
}

bool is_seen_sad_family(ushort u) {
    return u == 0x0633 || u == 0x0634 || u == 0x0635 || u == 0x0636;
}

// ==========================================================
// Glue-Word & Clause-Punctuation Helpers
// ==========================================================
bool ends_with_clause_punct(const QString& token) {
    if (token.isEmpty()) return false;
    const QChar last = token.back();
    const ushort u = last.unicode();
    return u == '.' || u == '!' || u == '?' || u == ',' || u == ';' || u == ':'
        || u == 0x2026 || u == 0x2014 || u == 0x060C || u == 0x061B || u == 0x061F
        || u == 0x3001 || u == 0x3002;
}

bool is_glue_word(const QString& token) {
    if (token.isEmpty() || ends_with_clause_punct(token)) return false;

    // Strip leading/trailing quotation marks or brackets
    qsizetype a = 0;
    qsizetype b = token.size();
    while (a < b && (token[a] == '"' || token[a] == '\'' || token[a] == '(' || token[a] == '['
                     || token[a] == QChar(0x201C) || token[a] == QChar(0x00AB))) {
        ++a;
    }
    while (b > a && (token[b - 1] == '"' || token[b - 1] == '\'' || token[b - 1] == ')'
                     || token[b - 1] == ']' || token[b - 1] == QChar(0x201D) || token[b - 1] == QChar(0x00BB))) {
        --b;
    }
    if (a >= b) return false;

    const QString word = token.mid(a, b - a);
    const QString up = word.toUpper();

    static const QSet<QString> kLatinGlue = {
        "OF", "THE", "A", "AN", "TO", "IN", "ON", "AT", "BY", "FOR",
        "OR", "AND", "BUT", "AS", "IS", "IT", "MY", "DE", "LA", "EL", "EN"
    };
    if (kLatinGlue.contains(up)) return true;

    // Strip Arabic diacritics before checking Arabic glue words
    QString ar_plain;
    ar_plain.reserve(word.size());
    for (QChar ch : word) {
        if (!is_arabic_diacritic(ch.unicode()) && ch.unicode() != 0x0640) {
            ar_plain.append(ch);
        }
    }
    static const QSet<QString> kArabicGlue = {
        QStringLiteral("في"), QStringLiteral("من"), QStringLiteral("إلى"), QStringLiteral("الى"),
        QStringLiteral("عن"), QStringLiteral("على"), QStringLiteral("أن"), QStringLiteral("ان"),
        QStringLiteral("إن"), QStringLiteral("و"), QStringLiteral("يا"), QStringLiteral("لا"),
        QStringLiteral("ما"), QStringLiteral("أو"), QStringLiteral("او"), QStringLiteral("ثم"),
        QStringLiteral("بل"), QStringLiteral("قد"), QStringLiteral("لم"), QStringLiteral("لن"),
        QStringLiteral("هل")
    };
    return kArabicGlue.contains(ar_plain);
}

struct LineToken {
    QString text;
    bool space_after = false;
};

// Tokenizes a paragraph into words (for LTR/RTL space-delimited scripts) while
// cleanly breaking CJK ideograph/kana sequences with Kinsoku punctuation rules.
QVector<LineToken> tokenize_paragraph(const QString& para) {
    QVector<LineToken> tokens;
    const qsizetype len = para.size();
    qsizetype i = 0;

    while (i < len) {
        while (i < len && para[i].isSpace()) ++i;
        if (i >= len) break;

        const qsizetype chunk_start = i;
        bool has_cjk = false;
        while (i < len && !para[i].isSpace()) {
            if (is_cjk_breakable_char(para[i].unicode())) {
                has_cjk = true;
            }
            ++i;
        }
        const QString chunk = para.mid(chunk_start, i - chunk_start);
        const bool trailing_space = (i < len);

        if (!has_cjk) {
            tokens.push_back({ chunk, trailing_space });
            continue;
        }

        QString pending_prefix;
        qsizetype j = 0;
        const qsizetype clen = chunk.size();
        const qsizetype first_tok_idx = tokens.size();

        while (j < clen) {
            const ushort u = chunk[j].unicode();
            if (is_cjk_opening_punct(u)) {
                pending_prefix += chunk[j];
                ++j;
                continue;
            }

            if (is_cjk_closing_punct(u) && tokens.size() > first_tok_idx && pending_prefix.isEmpty()) {
                tokens.back().text += chunk[j];
                ++j;
                continue;
            }

            if (is_cjk_breakable_char(u)) {
                QString piece = pending_prefix;
                pending_prefix.clear();
                piece += chunk[j];
                ++j;
                while (j < clen && is_cjk_closing_punct(chunk[j].unicode())) {
                    piece += chunk[j];
                    ++j;
                }
                tokens.push_back({ piece, false });
            }
            else {
                QString piece = pending_prefix;
                pending_prefix.clear();
                while (j < clen && !is_cjk_breakable_char(chunk[j].unicode())
                       && !is_cjk_opening_punct(chunk[j].unicode())) {
                    piece += chunk[j];
                    ++j;
                }
                tokens.push_back({ piece, false });
            }
        }

        if (!pending_prefix.isEmpty()) {
            if (tokens.size() > first_tok_idx) {
                tokens.back().text += pending_prefix;
            }
            else {
                tokens.push_back({ pending_prefix, false });
            }
        }

        if (trailing_space && tokens.size() > first_tok_idx) {
            tokens.back().space_after = true;
        }
    }

    if (!tokens.isEmpty()) {
        tokens.back().space_after = false;
    }
    return tokens;
}

QFont build_font(const QString& family, const TextStyleMeta& s, int px_size) {
    QFont f(family.isEmpty() ? QStringLiteral("Comic Sans MS") : family);
    f.setPixelSize(std::max(8, px_size));
    f.setBold(s.bold);
    f.setItalic(s.italic);
    f.setHintingPreference(QFont::PreferNoHinting);
    return f;
}

QString cache_key_for(const BubbleItem& item, const QString& resolved_family, TextShapeMode mode, bool rtl) {
    const TextStyleMeta& s = item.style;
    return QString("%1|%2|%3|%4|%5|%6|%7|%8|%9|%10|%11|%12|%13|%14")
        .arg(item.display_text())
        .arg(static_cast<int>(std::round(item.rect.width())))
        .arg(static_cast<int>(std::round(item.rect.height())))
        .arg(resolved_family)
        .arg(static_cast<int>(mode))
        .arg(s.uppercase ? 1 : 0)
        .arg(s.bold ? 1 : 0)
        .arg(s.italic ? 1 : 0)
        .arg(static_cast<int>(std::round(s.target_fill * 100.0)))
        .arg(static_cast<int>(std::round(s.line_spacing * 100.0)))
        .arg(item.bubble_type_id)
        .arg(static_cast<int>(std::round(s.tilt_deg * 10.0)))
        .arg(rtl ? 1 : 0)
        .arg(static_cast<int>(std::round(s.ref_font_px * 10.0)));
}

// Measures true HarfBuzz-shaped single-line width via QTextLayout.
double measure_shaped_line_width(const QString& line, const QFont& font, bool rtl) {
    if (line.isEmpty()) return 0.0;
    QTextOption opt;
    opt.setTextDirection(rtl ? Qt::RightToLeft : Qt::LeftToRight);
    opt.setAlignment(Qt::AlignLeft | Qt::AlignAbsolute);
    opt.setWrapMode(QTextOption::NoWrap);

    QTextLayout tl(line, font);
    tl.setTextOption(opt);
    tl.beginLayout();
    QTextLine tline = tl.createLine();
    double w = 0.0;
    if (tline.isValid()) {
        tline.setLineWidth(100000.0);
        tline.setPosition(QPointF(0.0, 0.0));
        w = tline.naturalTextWidth();
    }
    tl.endLayout();
    return w;
}

double effective_line_height(const QFontMetricsF& fm, int px_size, double line_spacing, bool rtl) {
    // Windows Arabic Naskh/Traditional fonts often advertise huge vertical WinAscent/WinDescent
    // (1.7x-2.0x em) for stacked Quranic diacritics, causing awkward double-spaced canyons in bubbles.
    const double base_h = rtl ? std::min(fm.height(), static_cast<double>(px_size) * 1.38) : fm.height();
    return std::max(8.0, base_h * line_spacing);
}

// Diamond target ratio relative to W_peak for line l of k.
//   k=3: [0.78, 1.00, 0.78]
//   k=4: [0.73, 0.97, 0.97, 0.73]
//   k=5: [0.70, 0.92, 1.00, 0.92, 0.70]
double envelope_ratio(int l, int k, TextShapeMode mode) {
    if (k <= 1) return 1.0;
    if (mode == TextShapeMode::Rectangle) return 1.0;
    if (mode == TextShapeMode::Free) return 0.95;
    if (k == 2) return 0.94;
    return 0.56 + 0.44 * std::sin(kPi * (static_cast<double>(l) + 0.5) / static_cast<double>(k));
}

// Oval chord width available at line l of k inside a speech bubble.
// Accounts for top/bottom line edges inside the inscribed ellipse bounding box
// so lines stay comfortably within curved bubble walls without clipping.
double oval_chord_width(int l, int k, double avail_w, double avail_h, double line_h, TextShapeMode mode) {
    if (mode != TextShapeMode::Diamond || k <= 1) return avail_w;
    const double total_h = k * line_h;
    const double v_center = (((static_cast<double>(l) + 0.5) / static_cast<double>(k)) - 0.5)
        * 2.0 * (total_h / std::max(1.0, avail_h));
    // Measure slightly toward the outer edge of top/bottom lines so ascenders/descenders stay inside the oval
    const double half_line_v = (line_h * 0.32) / std::max(1.0, avail_h * 0.5);
    const double v_outer = std::clamp(std::abs(v_center) + half_line_v * 0.65, 0.0, 0.94);
    return avail_w * std::sqrt(std::max(0.28, 1.0 - 0.82 * v_outer * v_outer));
}

struct PartitionEval {
    QStringList lines;
    double score = std::numeric_limits<double>::max();
    double max_width = 0.0;
    bool fits = false;
};

// Scores a completed k-line partition using exact HarfBuzz widths against self-normalized W_peak.
PartitionEval evaluate_partition(
    const QVector<LineToken>& tokens,
    const QVector<int>& breaks, // size k+1: [0, b1, ..., n]
    double avail_w,
    double avail_h,
    double line_h,
    int max_lines,
    const QFont& font,
    TextShapeMode mode,
    bool rtl)
{
    PartitionEval ev;
    const int k = static_cast<int>(breaks.size()) - 1;
    const int n = static_cast<int>(tokens.size());
    if (k <= 0 || n <= 0) return ev;

    ev.lines.reserve(k);
    QVector<double> w(k, 0.0);
    QVector<double> chord(k, avail_w);
    double w_peak = 0.0;
    bool all_fit = (k * line_h <= avail_h * 1.02);

    for (int l = 0; l < k; ++l) {
        const int a = breaks[l];
        const int b = breaks[l + 1];
        QString s;
        for (int idx = a; idx < b; ++idx) {
            s += tokens[idx].text;
            if (idx + 1 < b && tokens[idx].space_after) s += ' ';
        }
        ev.lines.push_back(s);
        w[l] = measure_shaped_line_width(s, font, rtl);
        w_peak = std::max(w_peak, w[l]);
        chord[l] = oval_chord_width(l, k, avail_w, avail_h, line_h, mode);
        if (w[l] > chord[l] * 1.015) {
            all_fit = false;
        }
    }

    ev.max_width = w_peak;
    ev.fits = all_fit;
    const double peak = std::max(1.0, w_peak);
    double cost = 0.0;

    // 1. Overflow penalty against oval chord (or avail_w)
    for (int l = 0; l < k; ++l) {
        if (w[l] > chord[l] * 1.015) {
            const double over = (w[l] - chord[l]) / std::max(1.0, chord[l]);
            cost += 80.0 + 220.0 * over * over;
        }
    }
    const double total_h = k * line_h;
    if (total_h > avail_h * 1.02) {
        const double over_h = (total_h - avail_h) / std::max(1.0, avail_h);
        cost += 80.0 + 220.0 * over_h * over_h;
    }

    // 2. Shape silhouette, convexity & symmetry
    if (mode == TextShapeMode::Diamond) {
        if (k >= 3) {
            double w_mid = 0.0;
            for (int l = 1; l < k - 1; ++l) {
                w_mid = std::max(w_mid, w[l]);
            }

            // Heavy convexity penalty if top or bottom line is >= adjacent interior line or middle peak
            if (w[0] >= w[1] * 0.96) {
                const double excess = (w[0] - w[1] * 0.96) / peak;
                cost += 7.5 + 26.0 * excess * excess;
            }
            if (w[k - 1] >= w[k - 2] * 0.96) {
                const double excess = (w[k - 1] - w[k - 2] * 0.96) / peak;
                cost += 7.5 + 26.0 * excess * excess;
            }
            if (w[0] >= w_mid * 0.95) {
                const double excess = (w[0] - w_mid * 0.95) / peak;
                cost += 5.0 + 18.0 * excess * excess;
            }
            if (w[k - 1] >= w_mid * 0.95) {
                const double excess = (w[k - 1] - w_mid * 0.95) / peak;
                cost += 5.0 + 18.0 * excess * excess;
            }

            // Enforce monotonic taper for taller diamonds (k >= 5)
            if (k >= 5) {
                const int half = k / 2;
                for (int l = 0; l + 1 < half; ++l) {
                    if (w[l] > w[l + 1] * 1.02) {
                        const double ex = (w[l] - w[l + 1]) / peak;
                        cost += 3.0 + 12.0 * ex * ex;
                    }
                }
                for (int l = (k + 1) / 2; l + 1 < k; ++l) {
                    if (w[l + 1] > w[l] * 1.02) {
                        const double ex = (w[l + 1] - w[l]) / peak;
                        cost += 3.0 + 12.0 * ex * ex;
                    }
                }
            }

            // Self-normalized diamond silhouette error vs r(l, k)
            double sil = 0.0;
            for (int l = 0; l < k; ++l) {
                const double diff = (w[l] / peak) - envelope_ratio(l, k, mode);
                sil += diff * diff;
            }
            cost += (sil / static_cast<double>(k)) * 14.0;

            // Avoid extreme stubby edge lines (< 25% of peak)
            if (w[0] < 0.25 * peak) cost += 2.2;
            if (w[k - 1] < 0.25 * peak) cost += 2.2;
        }

        // Top-bottom symmetry penalty (and inner mirror symmetry for k >= 4)
        if (k >= 2) {
            const double sym = (w[0] - w[k - 1]) / peak;
            cost += sym * sym * 5.2;
            for (int l = 1; l < k / 2; ++l) {
                const double ms = (w[l] - w[k - 1 - l]) / peak;
                cost += ms * ms * 2.2;
            }
        }
    }
    else if (mode == TextShapeMode::Rectangle) {
        if (k >= 2) {
            double rect_err = 0.0;
            for (int l = 0; l < k; ++l) {
                const double diff = (w[l] - peak) / peak;
                rect_err += diff * diff;
            }
            cost += (rect_err / static_cast<double>(k)) * 16.0;
            // Extra dislike for a raggedly short final line in a narration/system box
            if (w[k - 1] < 0.62 * peak) {
                const double deficit = (0.62 * peak - w[k - 1]) / peak;
                cost += 2.0 + 8.0 * deficit * deficit;
            }
        }
    }
    else {
        // Free mode: mild balance without forcing rigid silhouette
        if (k >= 2) {
            double ragged = 0.0;
            for (int l = 0; l < k; ++l) {
                const double diff = (w[l] - peak) / peak;
                ragged += diff * diff;
            }
            cost += (ragged / static_cast<double>(k)) * 3.0;
        }
    }

    // 3. Glue-word, clause-break & orphan penalties
    for (int l = 0; l < k; ++l) {
        const int a = breaks[l];
        const int b = breaks[l + 1];
        const QString& last_tok = tokens[b - 1].text;
        if (l < k - 1) {
            if (is_glue_word(last_tok)) {
                cost += 2.5;
            }
            else if (ends_with_clause_punct(last_tok)) {
                cost -= 0.22;
            }
        }
        if (k >= 3 && (l == 0 || l == k - 1) && (b - a == 1) && tokens[a].text.size() <= 2) {
            cost += 1.8;
        }
    }

    // 4. Aspect-ratio & line-count harmony
    const double bubble_ar = avail_h / std::max(1.0, avail_w);
    const double block_ar = total_h / peak;
    const double log_ar = std::log(std::max(0.12, block_ar) / std::max(0.12, bubble_ar));
    cost += 0.55 * log_ar * log_ar;

    if (mode == TextShapeMode::Diamond && n >= 5 && bubble_ar > 0.60 && bubble_ar < 1.80 && max_lines >= 3) {
        if (k == 2) cost += 2.2;
        else if (k == 1) cost += 4.5;
    }
    else if (mode == TextShapeMode::Diamond && n >= 4 && bubble_ar > 0.55 && k == 1 && max_lines >= 2) {
        cost += 2.4;
    }
    else if (mode == TextShapeMode::Rectangle && n >= 4 && bubble_ar > 0.35 && k == 1 && max_lines >= 2) {
        cost += 2.2;
    }

    ev.score = cost;
    return ev;
}

// Solves the exact DP for a given k and trial envelope width W_env, returning break indices [0..n].
QVector<int> solve_dp_for_envelope(
    const QVector<LineToken>& tokens,
    const QVector<double>& pref,
    const QVector<int>& space_pref,
    double space_w,
    int k,
    double w_env,
    const QVector<double>& chord_w,
    TextShapeMode mode)
{
    const int n = static_cast<int>(tokens.size());
    if (n == 0 || k <= 0 || k > n) return {};

    auto span_width = [&](int i, int j) -> double {
        const int spaces = (j - i > 1) ? (space_pref[j - 1] - space_pref[i]) : 0;
        return (pref[j] - pref[i]) + spaces * space_w;
    };

    const double INF = 1e18;
    QVector<QVector<double>> dp(k + 1, QVector<double>(n + 1, INF));
    QVector<QVector<int>> prev(k + 1, QVector<int>(n + 1, -1));
    dp[0][0] = 0.0;

    const double env_denom = std::max(1.0, w_env);

    for (int line = 1; line <= k; ++line) {
        const double r = envelope_ratio(line - 1, k, mode);
        const double desired = w_env * r;
        const double limit = chord_w[line - 1];

        for (int j = line; j <= n; ++j) {
            const bool glue_end = (line < k) && is_glue_word(tokens[j - 1].text);
            const bool punct_end = (line < k) && ends_with_clause_punct(tokens[j - 1].text);

            for (int i = line - 1; i < j; ++i) {
                if (dp[line - 1][i] >= INF * 0.5) continue;
                const double w = span_width(i, j);
                double pen = 0.0;
                if (w > limit * 1.015) {
                    const double over = (w - limit) / std::max(1.0, limit);
                    pen += 120.0 * over * over + 30.0;
                }
                const double diff = (w - desired) / env_denom;
                pen += diff * diff * 5.0;
                if (glue_end) pen += 1.6;
                else if (punct_end) pen -= 0.15;
                if (j - i == 1 && k > 2 && (line == 1 || line == k) && tokens[i].text.size() <= 2) {
                    pen += 1.1;
                }
                const double cand = dp[line - 1][i] + pen;
                if (cand < dp[line][j]) {
                    dp[line][j] = cand;
                    prev[line][j] = i;
                }
            }
        }
    }

    if (dp[k][n] >= INF * 0.5) return {};

    QVector<int> breaks(k + 1, 0);
    breaks[k] = n;
    int cur = n;
    for (int line = k; line >= 1; --line) {
        const int start = prev[line][cur];
        if (start < 0) return {};
        breaks[line - 1] = start;
        cur = start;
    }
    return breaks;
}

PartitionEval partition_tokens(
    const QVector<LineToken>& tokens,
    int k,
    double avail_w,
    double avail_h,
    double line_h,
    int max_lines,
    const QFont& font,
    const QFontMetricsF& fm,
    TextShapeMode mode,
    bool rtl)
{
    PartitionEval best;
    const int n = static_cast<int>(tokens.size());
    if (n == 0 || k <= 0 || k > n) return best;

    if (k == 1) {
        return evaluate_partition(tokens, { 0, n }, avail_w, avail_h, line_h, max_lines, font, mode, rtl);
    }

    const double space_w = fm.horizontalAdvance(' ');
    QVector<double> pref(n + 1, 0.0);
    QVector<int> space_pref(n + 1, 0);
    for (int i = 0; i < n; ++i) {
        const double tw = rtl ? measure_shaped_line_width(tokens[i].text, font, true)
                              : fm.horizontalAdvance(tokens[i].text);
        pref[i + 1] = pref[i] + tw;
        space_pref[i + 1] = space_pref[i] + (tokens[i].space_after ? 1 : 0);
    }

    const double total_w = pref[n] + std::max(0, space_pref[n] - (tokens.back().space_after ? 1 : 0)) * space_w;
    QVector<double> chord_w(k, avail_w);
    double sum_r = 0.0;
    for (int l = 0; l < k; ++l) {
        chord_w[l] = oval_chord_width(l, k, avail_w, avail_h, line_h, mode);
        sum_r += envelope_ratio(l, k, mode);
    }

    const double w_nat = std::clamp(total_w / std::max(0.5, sum_r), 0.35 * avail_w, avail_w);
    const QVector<double> env_trials = {
        0.55 * avail_w,
        0.70 * avail_w,
        0.85 * avail_w,
        1.00 * avail_w,
        w_nat,
        std::clamp(w_nat * 0.88, 0.35 * avail_w, avail_w),
        std::clamp(w_nat * 1.14, 0.35 * avail_w, avail_w)
    };

    QVector<QVector<int>> seen_breaks;
    for (double w_env : env_trials) {
        const QVector<int> br = solve_dp_for_envelope(
            tokens, pref, space_pref, space_w, k, w_env, chord_w, mode);
        if (br.isEmpty()) continue;
        if (seen_breaks.contains(br)) continue;
        seen_breaks.push_back(br);

        PartitionEval cand = evaluate_partition(
            tokens, br, avail_w, avail_h, line_h, max_lines, font, mode, rtl);
        if (cand.score < best.score) {
            best = std::move(cand);
        }
    }

    return best;
}

struct ShapedAtSize {
    QStringList lines;
    double score = std::numeric_limits<double>::max();
    double widest = 0.0;
    bool fits = false;
};

ShapedAtSize shape_text_at_size(
    const QString& text,
    double avail_w,
    double avail_h,
    int px_size,
    const QString& resolved_family,
    const TextStyleMeta& style,
    TextShapeMode mode,
    bool rtl)
{
    ShapedAtSize res;
    const QFont f = build_font(resolved_family, style, px_size);
    const QFontMetricsF fm(f);
    const double line_h = effective_line_height(fm, px_size, style.line_spacing, rtl);
    const int max_lines = std::max(1, static_cast<int>(std::floor(avail_h / std::max(1.0, line_h))));

    const QStringList paragraphs = text.split('\n');
    int non_empty_paras = 0;
    for (const QString& p : paragraphs) {
        if (!p.trimmed().isEmpty()) ++non_empty_paras;
    }
    const double per_para_h = avail_h / std::max(1, non_empty_paras);
    const int per_para_max_lines = std::max(1, max_lines - std::max(0, non_empty_paras - 1));

    double total_score = 0.0;
    bool all_para_fit = true;

    for (const QString& para : paragraphs) {
        const QString trimmed = para.trimmed();
        if (trimmed.isEmpty()) continue;
        const QVector<LineToken> tokens = tokenize_paragraph(trimmed);
        if (tokens.isEmpty()) continue;

        const int n = static_cast<int>(tokens.size());
        int min_k = 1;
        int max_k = std::min({ n, per_para_max_lines, 16 });
        if (n > 24) {
            const double total_w = measure_shaped_line_width(trimmed, f, rtl);
            const int est = std::max(1, static_cast<int>(std::ceil(total_w / std::max(1.0, avail_w * 0.82))));
            min_k = std::max(1, std::min(est - 1, n));
            max_k = std::min({ n, per_para_max_lines, est + 4, 20 });
        }

        PartitionEval best_fit;
        PartitionEval best_any;
        for (int k = min_k; k <= std::max(min_k, max_k); ++k) {
            PartitionEval cand = partition_tokens(
                tokens, k, avail_w, per_para_h, line_h, per_para_max_lines, f, fm, mode, rtl);
            if (cand.lines.isEmpty()) continue;
            if (cand.fits && cand.score < best_fit.score) {
                best_fit = cand;
            }
            if (cand.score < best_any.score) {
                best_any = std::move(cand);
            }
        }

        const PartitionEval& chosen = !best_fit.lines.isEmpty() ? best_fit : best_any;
        if (chosen.lines.isEmpty()) {
            res.lines << trimmed;
            all_para_fit = false;
            total_score += 200.0;
        }
        else {
            res.lines.append(chosen.lines);
            res.widest = std::max(res.widest, chosen.max_width);
            total_score += chosen.score;
            if (!chosen.fits) all_para_fit = false;
        }
    }

    const double total_h = res.lines.size() * line_h;
    res.fits = all_para_fit && !res.lines.isEmpty()
        && (res.widest <= avail_w * 1.02) && (total_h <= avail_h * 1.02);
    res.score = total_score;
    return res;
}

// ==========================================================
// Arabic Kashida Line Justification Helpers
// ==========================================================
struct KashidaSite {
    qsizetype insert_pos = 0; // index in original line right after prev char + its diacritics
    int word_index = 0;
    int priority = 3;         // 1 (best) .. 3
    int count = 0;            // number of tatweels inserted here so far
};

QVector<KashidaSite> find_kashida_sites(const QString& line) {
    QVector<KashidaSite> sites;
    const qsizetype len = line.size();
    int word_idx = 0;
    qsizetype i = 0;

    while (i < len) {
        while (i < len && line[i].isSpace()) ++i;
        if (i >= len) break;

        const qsizetype word_start = i;
        while (i < len && !line[i].isSpace()) ++i;
        const qsizetype word_end = i;

        // Locate all base (non-diacritic, non-tatweel) character positions in this word
        struct BaseChar {
            qsizetype pos;
            qsizetype after_diacritics;
            ushort u;
        };
        QVector<BaseChar> bases;
        qsizetype p = word_start;
        while (p < word_end) {
            const ushort u = line[p].unicode();
            if (is_arabic_diacritic(u) || u == 0x0640) {
                ++p;
                continue;
            }
            qsizetype q = p + 1;
            while (q < word_end && is_arabic_diacritic(line[q].unicode())) {
                ++q;
            }
            bases.push_back({ p, q, u });
            p = q;
        }

        // Never stretch hyphenated transliterations (e.g. "هي-يون") or 2-letter words
        int arabic_letter_count = 0;
        bool has_hyphen = false;
        for (const BaseChar& bc : bases) {
            if (is_arabic_any_joining(bc.u)) ++arabic_letter_count;
            if (bc.u == '-' || bc.u == 0x2010 || bc.u == 0x2013 || bc.u == 0x2014) has_hyphen = true;
        }
        if (has_hyphen || arabic_letter_count < 3) {
            ++word_idx;
            continue;
        }

        // Find index of the last Arabic joining base letter in the word (ignoring trailing punct)
        int last_arabic_base = -1;
        for (int b = static_cast<int>(bases.size()) - 1; b >= 0; --b) {
            if (is_arabic_any_joining(bases[b].u)) {
                last_arabic_base = b;
                break;
            }
        }

        // Identify definite-article "ال" prefix Lam index so we avoid awkward "الـــــقتال" stretches
        // when internal root letters exist in the same word.
        int def_article_lam_idx = -1;
        if (bases.size() >= 4 && is_arabic_alef(bases[0].u) && bases[1].u == 0x0644) {
            def_article_lam_idx = 1;
        }
        else if (bases.size() >= 5
                 && (bases[0].u == 0x0648 || bases[0].u == 0x0628 || bases[0].u == 0x0641 || bases[0].u == 0x0643)
                 && is_arabic_alef(bases[1].u) && bases[2].u == 0x0644) {
            def_article_lam_idx = 2;
        }

        for (int b = 0; b + 1 < static_cast<int>(bases.size()); ++b) {
            const ushort c_prev = bases[b].u;
            const ushort c_next = bases[b + 1].u;

            // Only insert after a dual-joining Arabic letter followed by any joining Arabic letter
            if (!is_arabic_dual_joining(c_prev)) continue;
            if (!is_arabic_any_joining(c_next)) continue;

            // Never break Lam-Alef (لا / لأ / لإ / لآ / لٱ) ligature!
            if (c_prev == 0x0644 && is_arabic_alef(c_next)) continue;

            int prio = 3;
            if (is_seen_sad_family(c_prev)) {
                prio = 1;
            }
            else if (b + 1 == last_arabic_base) {
                prio = 2;
            }
            else if (b == def_article_lam_idx) {
                prio = 4;
            }

            sites.push_back({ bases[b].after_diacritics, word_idx, prio, 0 });
        }

        ++word_idx;
    }

    return sites;
}

QString apply_kashidas(const QString& line, const QVector<KashidaSite>& sites) {
    // Collect (pos, count) sorted by pos ascending
    QVector<std::pair<qsizetype, int>> ops;
    ops.reserve(sites.size());
    for (const KashidaSite& s : sites) {
        if (s.count > 0) ops.push_back({ s.insert_pos, s.count });
    }
    if (ops.isEmpty()) return line;

    std::sort(ops.begin(), ops.end(), [](const auto& a, const auto& b) {
        return a.first < b.first;
    });

    QString out;
    out.reserve(line.size() + 32);
    qsizetype cursor = 0;
    for (const auto& op : ops) {
        if (op.first > cursor) {
            out.append(line.mid(cursor, op.first - cursor));
        }
        for (int c = 0; c < op.second; ++c) {
            out.append(QChar(0x0640));
        }
        cursor = op.first;
    }
    if (cursor < line.size()) {
        out.append(line.mid(cursor));
    }
    return out;
}

void apply_arabic_kashida_shaping(
    QStringList& lines,
    double avail_w,
    double avail_h,
    double line_h,
    const QFont& font,
    TextShapeMode mode)
{
    const int k = static_cast<int>(lines.size());
    if (k < 2) return;
    if (mode != TextShapeMode::Diamond && mode != TextShapeMode::Rectangle) return;

    QVector<double> cur_w(k, 0.0);
    QVector<double> chord(k, avail_w);
    double max_w = 0.0;
    for (int i = 0; i < k; ++i) {
        cur_w[i] = measure_shaped_line_width(lines[i], font, true);
        max_w = std::max(max_w, cur_w[i]);
        chord[i] = oval_chord_width(i, k, avail_w, avail_h, line_h, mode);
    }

    QVector<double> target_w(k, 0.0);
    if (mode == TextShapeMode::Rectangle) {
        const double rect_target = std::min(max_w, avail_w);
        for (int i = 0; i < k; ++i) {
            target_w[i] = std::max(cur_w[i], rect_target);
        }
    }
    else {
        // Diamond
        if (k == 2) {
            const double t = std::min({ max_w, chord[0], chord[1], avail_w });
            target_w[0] = std::max(cur_w[0], t);
            target_w[1] = std::max(cur_w[1], t);
        }
        else {
            double w_mid = 0.0;
            for (int i = 1; i < k - 1; ++i) {
                w_mid = std::max(w_mid, cur_w[i]);
            }
            w_mid = std::min(std::max(w_mid, max_w), avail_w);
            const double w_edge = std::clamp(
                std::max(cur_w.front(), cur_w.back()),
                0.56 * w_mid,
                0.78 * w_mid);

            const double s_min = std::sin(kPi * 0.5 / static_cast<double>(k));
            const double s_max = (k % 2 == 1)
                ? 1.0
                : std::sin(kPi * (static_cast<double>(k / 2) - 0.5) / static_cast<double>(k));
            const double s_span = std::max(1e-6, s_max - s_min);

            for (int i = 0; i < k; ++i) {
                const double s_raw = std::sin(kPi * (static_cast<double>(i) + 0.5) / static_cast<double>(k));
                const double s_norm = std::clamp((s_raw - s_min) / s_span, 0.0, 1.0);
                const double ideal = w_edge + (w_mid - w_edge) * s_norm;
                const double cap = std::min(chord[i], avail_w);
                target_w[i] = std::clamp(ideal, cur_w[i], std::max(cur_w[i], cap));
            }
        }
    }

    for (int i = 0; i < k; ++i) {
        if (target_w[i] > cur_w[i] + 1.5) {
            lines[i] = justify_arabic_kashida_line(lines[i], target_w[i], font);
        }
    }
}

// Builds exact vector outlines via QTextLayout + HarfBuzz QGlyphRun -> QRawFont::pathForGlyph.
// Preserves cursive Arabic ligatures, Kashidas, combining diacritics, BiDi ordering, and Latin kerning.
CachedPathEntry build_local_path(const BubbleItem& item, bool rtl) {
    CachedPathEntry entry;
    const ShapedLayout lay = layout_item(item);
    if (lay.lines.isEmpty()) return entry;

    const QString family = lay.resolved_font_family.isEmpty()
        ? resolve_font_family(item, rtl)
        : lay.resolved_font_family;
    const QFont f = build_font(family, item.style, lay.pixel_size);
    const QFontMetricsF fm(f);

    entry.path.setFillRule(Qt::WindingFill);

    QTextOption opt;
    opt.setTextDirection(rtl ? Qt::RightToLeft : Qt::LeftToRight);
    opt.setAlignment(Qt::AlignLeft | Qt::AlignAbsolute);
    opt.setWrapMode(QTextOption::NoWrap);

    const double total_h = lay.lines.size() * lay.line_height;
    const double start_top = (item.rect.height() - total_h) * 0.5;
    const double layout_width = std::max(item.rect.width() * 4.0, 100000.0);

    for (int i = 0; i < lay.lines.size(); ++i) {
        const QString& line = lay.lines[i];
        if (line.isEmpty()) continue;

        QTextLayout tl(line, f);
        tl.setTextOption(opt);
        tl.beginLayout();
        QTextLine tline = tl.createLine();
        if (!tline.isValid()) {
            tl.endLayout();
            continue;
        }
        tline.setLineWidth(layout_width);
        tline.setPosition(QPointF(0.0, 0.0));
        tl.endLayout();

        const QRectF nat = tline.naturalTextRect();
        const double line_offset_x = (item.rect.width() - nat.width()) * 0.5 - nat.left();
        const double line_offset_y = start_top + i * lay.line_height
            + (lay.line_height - tline.height()) * 0.5;

        bool added_glyphs = false;
        const QList<QGlyphRun> runs = tline.glyphRuns();
        for (const QGlyphRun& run : runs) {
            const QRawFont raw_font = run.rawFont();
            if (!raw_font.isValid()) continue;
            const QList<quint32> glyphs = run.glyphIndexes();
            const QList<QPointF> positions = run.positions();
            const qsizetype count = std::min(glyphs.size(), positions.size());
            for (qsizetype k = 0; k < count; ++k) {
                QPainterPath gp = raw_font.pathForGlyph(glyphs[k]);
                if (gp.isEmpty()) continue;
                gp.setFillRule(Qt::WindingFill);
                gp.translate(positions[k].x() + line_offset_x,
                             positions[k].y() + line_offset_y);
                entry.path.addPath(gp);
                added_glyphs = true;
            }
        }

        // Defensive fallback for non-outline bitmap fonts if QRawFont returned no vector paths
        if (!added_glyphs && !line.trimmed().isEmpty()) {
            const double lw = fm.horizontalAdvance(line);
            const double x = (item.rect.width() - lw) * 0.5;
            const double y = start_top + i * lay.line_height + fm.ascent();
            entry.path.addText(QPointF(x, y), f, line);
        }
    }

    entry.bounds = entry.path.boundingRect();
    return entry;
}

} // namespace

bool is_rtl_text(const QString& text) {
    for (QChar ch : text) {
        const ushort u = ch.unicode();
        if ((u >= 0x0590 && u <= 0x08FF)
            || (u >= 0xFB1D && u <= 0xFDFF)
            || (u >= 0xFE70 && u <= 0xFEFF)) {
            return true;
        }
    }
    return false;
}

TextShapeMode effective_shape(const BubbleItem& item) {
    if (item.style.shape_mode != TextShapeMode::Auto) return item.style.shape_mode;
    const BubbleStyleClass* cls = font_vault::instance().find(item.bubble_type_id);
    return cls ? cls->default_shape : TextShapeMode::Diamond;
}

QString resolve_font_family(const BubbleItem& item, bool rtl) {
    auto& vault = font_vault::instance();
    const QString requested = item.style.font_family.trimmed();
    const QString installed = vault.resolve_installed_family(requested);

    if (!installed.isEmpty()) {
        if (rtl) {
            QFont test_f(installed);
            test_f.setPixelSize(20);
            const QRawFont raw = QRawFont::fromFont(test_f);
            if (raw.isValid() && raw.supportsCharacter(QChar(0x0628)) && raw.supportsCharacter(QChar(0x0633))) {
                return installed;
            }
            return vault.primary_font_for_language(QStringLiteral("ar"), item.bubble_type_id);
        }
        return installed;
    }

    if (rtl) {
        return vault.primary_font_for_language(QStringLiteral("ar"), item.bubble_type_id);
    }
    if (vault.active_language_code().compare(QStringLiteral("ar"), Qt::CaseInsensitive) == 0) {
        return vault.primary_font_for_language(QStringLiteral("en"), item.bubble_type_id);
    }
    return vault.primary_font_for(item.bubble_type_id);
}

QString justify_arabic_kashida_line(const QString& line, double target_width, const QFont& font) {
    if (line.trimmed().isEmpty()) return line;

    double cur_w = measure_shaped_line_width(line, font, true);
    if (cur_w >= target_width - 0.5) return line;

    // Verify font actually produces positive advance width for Tatweel (U+0640)
    const double base_probe = measure_shaped_line_width(QStringLiteral("بب"), font, true);
    const double stretch_probe = measure_shaped_line_width(QStringLiteral("ب\u0640ب"), font, true);
    const double kashida_w = stretch_probe - base_probe;
    if (kashida_w <= 0.15) return line;

    QVector<KashidaSite> sites = find_kashida_sites(line);
    if (sites.isEmpty()) return line;

    // Partition sites into primary (best single site per word) and secondary (extra sites within same word)
    // so Kashidas spread gracefully across distinct words first before doubling up inside one word.
    QHash<int, int> best_site_for_word;
    for (int idx = 0; idx < sites.size(); ++idx) {
        const int widx = sites[idx].word_index;
        auto it = best_site_for_word.constFind(widx);
        if (it == best_site_for_word.constEnd() || sites[idx].priority < sites[it.value()].priority) {
            best_site_for_word.insert(widx, idx);
        }
    }

    QVector<int> primary_order;
    QVector<int> secondary_order;
    primary_order.reserve(best_site_for_word.size());
    for (int idx = 0; idx < sites.size(); ++idx) {
        if (best_site_for_word.value(sites[idx].word_index, -1) == idx) {
            primary_order.push_back(idx);
        }
        else {
            secondary_order.push_back(idx);
        }
    }

    auto site_cmp = [&](int a, int b) {
        if (sites[a].priority != sites[b].priority) return sites[a].priority < sites[b].priority;
        return sites[a].word_index < sites[b].word_index;
    };
    std::stable_sort(primary_order.begin(), primary_order.end(), site_cmp);
    std::stable_sort(secondary_order.begin(), secondary_order.end(), site_cmp);

    QString best_str = line;
    double best_w = cur_w;
    QHash<int, int> word_kashida_count;
    constexpr int kMaxKashidasPerWord = 4;

    auto run_rounds = [&](const QVector<int>& order, int max_per_site) {
        for (int round = 0; round < max_per_site; ++round) {
            bool any_inserted = false;
            for (int sidx : order) {
                const int widx = sites[sidx].word_index;
                if (sites[sidx].count >= kMaxKashidasPerSite) continue;
                if (word_kashida_count.value(widx, 0) >= kMaxKashidasPerWord) continue;
                if (best_w >= target_width - kashida_w * 0.45) return;

                sites[sidx].count += 1;
                const QString cand = apply_kashidas(line, sites);
                const double cand_w = measure_shaped_line_width(cand, font, true);

                if (cand_w <= target_width + 0.5) {
                    best_str = cand;
                    best_w = cand_w;
                    word_kashida_count[widx] = word_kashida_count.value(widx, 0) + 1;
                    any_inserted = true;
                }
                else {
                    // Would overshoot target_width — roll back this site and try remaining sites
                    sites[sidx].count -= 1;
                }
            }
            if (!any_inserted) break;
        }
    };

    // Spread round-robin across distinct words first (up to 3 tatweels per primary site, 4 total/word)
    run_rounds(primary_order, 3);
    // If still notably short of target (e.g. a 1-2 word line), use secondary sites gently within per-word cap
    if (best_w < target_width - kashida_w && !secondary_order.isEmpty()) {
        run_rounds(secondary_order, 2);
    }

    return best_str;
}

ShapedLayout layout_item(const BubbleItem& item) {
    ShapedLayout res;
    QString raw = item.display_text().trimmed();
    if (raw.isEmpty() || item.rect.width() < 8.0 || item.rect.height() < 8.0) return res;

    const bool rtl = is_rtl_text(raw);
    if (item.style.uppercase && !rtl) {
        raw = raw.toUpper();
    }

    const QString resolved_family = resolve_font_family(item, rtl);
    const TextShapeMode mode = effective_shape(item);
    const double fill = std::clamp(item.style.target_fill, 0.50, 0.94);

    const double scale_x = (mode == TextShapeMode::Diamond)
        ? std::min(0.88, std::sqrt(fill) * 0.98)
        : std::min(0.95, std::sqrt(fill) * 1.04);
    const double scale_y = (mode == TextShapeMode::Diamond)
        ? std::min(0.86, std::sqrt(fill) * 0.96)
        : std::min(0.94, std::sqrt(fill) * 1.02);
    const double avail_w = std::max(16.0, item.rect.width() * scale_x);
    const double avail_h = std::max(16.0, item.rect.height() * scale_y);

    const bool has_ref = (item.style.ref_font_px >= 10.0);
    const int ref_px = has_ref ? std::clamp(static_cast<int>(std::round(item.style.ref_font_px)), 10, 96) : 0;
    const int ref_lo = has_ref ? std::max(9, static_cast<int>(std::floor(item.style.ref_font_px * 0.90))) : 9;
    const int ref_hi = has_ref ? std::max(ref_lo, static_cast<int>(std::ceil(item.style.ref_font_px * 1.10))) : 140;

    // 1. Binary search for maximum font size that fits inside bubble & oval chords
    int lo = 9;
    int hi = std::clamp(static_cast<int>(std::min(avail_w, avail_h) * (has_ref ? 0.82 : 0.65)), 14, 140);
    if (has_ref) {
        hi = std::max(lo, std::min(hi, ref_hi));
    }
    int max_fit_px = lo;
    ShapedAtSize fallback_fit;

    while (lo <= hi) {
        const int mid = (lo + hi) / 2;
        const ShapedAtSize s = shape_text_at_size(raw, avail_w, avail_h, mid, resolved_family, item.style, mode, rtl);
        if (s.fits) {
            max_fit_px = mid;
            fallback_fit = s;
            lo = mid + 1;
        }
        else {
            hi = mid - 1;
        }
    }

    // 2. Shape-aware refinement:
    //    - When ref_font_px is known and fits within [-10%, +10%], stay strictly inside
    //      [ref_lo .. min(max_fit_px, ref_hi)] with a gentle pull toward ref_font_px so text
    //      matches the original lettering scale instead of blowing up in spacious bubbles.
    //    - If the translation is too long to fit at ref_lo, gracefully shrink to fit cleanly.
    int best_px = max_fit_px;
    QStringList best_lines = fallback_fit.lines;
    double best_obj = std::numeric_limits<double>::max();

    const bool use_ref_band = has_ref && (max_fit_px >= ref_lo);
    const int search_lo = use_ref_band
        ? ref_lo
        : std::max(9, static_cast<int>(std::floor(max_fit_px * (has_ref ? 0.85 : 0.72))));
    const int search_hi = use_ref_band ? std::min(max_fit_px, ref_hi) : max_fit_px;
    if (use_ref_band) {
        best_px = std::clamp(ref_px, search_lo, search_hi);
    }

    for (int px = search_lo; px <= search_hi; ++px) {
        const ShapedAtSize cand = shape_text_at_size(raw, avail_w, avail_h, px, resolved_family, item.style, mode, rtl);
        if (!cand.fits || cand.lines.isEmpty()) continue;

        double size_pen = 0.0;
        if (use_ref_band) {
            const double ref_dev = (static_cast<double>(px) - item.style.ref_font_px)
                / std::max(1.0, item.style.ref_font_px);
            size_pen = ref_dev * ref_dev * 12.0;
        }
        else {
            const QFont cf = build_font(resolved_family, item.style, px);
            const QFontMetricsF cfm(cf);
            const double clh = effective_line_height(cfm, px, item.style.line_spacing, rtl);
            const double fill_w = std::min(1.0, cand.widest / std::max(1.0, avail_w));
            const double fill_h = std::min(1.0, (cand.lines.size() * clh) / std::max(1.0, avail_h));
            const double peak_fill = std::max(fill_w, fill_h);

            const double size_ratio = static_cast<double>(px) / std::max(1, max_fit_px);
            size_pen = (1.0 - size_ratio) * (1.0 - size_ratio) * 3.8
                + std::max(0.0, 0.90 - peak_fill) * 1.4;
        }
        const double total_obj = cand.score + size_pen;

        if (total_obj < best_obj) {
            best_obj = total_obj;
            best_px = px;
            best_lines = cand.lines;
        }
    }

    if (best_lines.isEmpty()) {
        const ShapedAtSize forced = shape_text_at_size(raw, avail_w, avail_h, best_px, resolved_family, item.style, mode, rtl);
        best_lines = forced.lines;
    }

    const QFont f = build_font(resolved_family, item.style, best_px);
    const QFontMetricsF fm(f);
    const double line_h = effective_line_height(fm, best_px, item.style.line_spacing, rtl);

    // 3. Authentic Arabic Kashida (U+0640) justification for RTL Diamond & Rectangle bubbles
    if (rtl && (mode == TextShapeMode::Diamond || mode == TextShapeMode::Rectangle) && best_lines.size() >= 2) {
        apply_arabic_kashida_shaping(best_lines, avail_w, avail_h, line_h, f, mode);
    }

    res.lines = best_lines;
    res.pixel_size = best_px;
    res.line_height = line_h;
    res.resolved_font_family = resolved_family;

    double max_w = 0.0;
    for (const QString& ln : best_lines) {
        max_w = std::max(max_w, measure_shaped_line_width(ln, f, rtl));
    }
    const double total_h = best_lines.size() * res.line_height;
    res.bounds = QRectF(
        item.rect.center().x() - max_w * 0.5,
        item.rect.center().y() - total_h * 0.5,
        max_w, total_h);
    return res;
}

void paint_item(QPainter& painter, const BubbleItem& item) {
    if (!item.visible || item.region_class == RegionClass::Watermark) return;
    const QString display = item.display_text().trimmed();
    if (display.isEmpty()) return;

    const TextShapeMode mode = effective_shape(item);
    const bool rtl = is_rtl_text(display);
    const QString resolved_family = resolve_font_family(item, rtl);
    const QString key = cache_key_for(item, resolved_family, mode, rtl);

    CachedPathEntry cached;
    {
        auto& store = path_cache_store();
        std::lock_guard<std::mutex> lock(store.mtx);
        auto it = store.entries.constFind(key);
        if (it != store.entries.constEnd()) {
            cached = it.value();
        }
        else {
            if (store.entries.size() >= kMaxPathCacheEntries) {
                store.entries.clear();
            }
            cached = build_local_path(item, rtl);
            store.entries.insert(key, cached);
        }
    }

    if (cached.path.isEmpty()) return;

    const bool has_tilt = std::abs(item.style.tilt_deg) > 0.5;

    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);

    if (has_tilt) {
        const QPointF center = item.rect.center();
        painter.translate(center);
        painter.rotate(item.style.tilt_deg);
        painter.translate(-item.rect.width() * 0.5, -item.rect.height() * 0.5);
    }
    else {
        painter.translate(item.rect.topLeft());
    }

    // 1. Drop shadow (behind glow, stroke, and fill)
    if (item.style.shadow_enabled && item.style.shadow_opacity > 0) {
        const double effective_angle = item.style.shadow_angle - (has_tilt ? item.style.tilt_deg : 0.0);
        const double rad = effective_angle * kDegToRad;
        const QPointF offset(std::cos(rad) * item.style.shadow_distance,
                             std::sin(rad) * item.style.shadow_distance);
        painter.save();
        painter.translate(offset);
        const int blur = std::max(0, item.style.shadow_blur);
        const double base_alpha = std::clamp(item.style.shadow_opacity, 0, 100) / 100.0;
        if (blur <= 1) {
            QColor sc = item.style.shadow_color;
            sc.setAlphaF(base_alpha);
            painter.fillPath(cached.path, sc);
        }
        else {
            const int passes = 3;
            for (int step = passes; step >= 1; --step) {
                QColor sc = item.style.shadow_color;
                sc.setAlphaF(base_alpha * (0.28 / step));
                QPen sp(sc, blur * (static_cast<double>(step) / passes) * 1.4,
                        Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
                painter.strokePath(cached.path, sp);
            }
            QColor sc = item.style.shadow_color;
            sc.setAlphaF(base_alpha * 0.65);
            painter.fillPath(cached.path, sc);
        }
        painter.restore();
    }

    // 2. Outer glow
    if (item.style.glow_enabled && item.style.glow_size > 0) {
        for (int step = 3; step >= 1; --step) {
            QColor gc = item.style.glow_color;
            gc.setAlpha(static_cast<int>(64.0 / step));
            QPen gp(gc, (item.style.stroke_enabled ? item.style.stroke_width * 2.0 : 0.0)
                        + item.style.glow_size * (step * 0.65),
                    Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
            painter.strokePath(cached.path, gp);
        }
    }

    // 3. Outer stroke (solid or directional linear gradient)
    if (item.style.stroke_enabled && item.style.stroke_width > 0) {
        const double pen_w = item.style.stroke_width * 2.0;
        if (item.style.stroke_gradient_enabled) {
            const double sw = static_cast<double>(item.style.stroke_width);
            const QRectF br = cached.bounds.adjusted(-sw, -sw, sw, sw);
            const double rad = item.style.stroke_gradient_angle * kDegToRad;
            const QPointF c = br.center();
            const double half = std::max(br.width(), br.height()) * 0.55;
            const QPointF d(std::cos(rad) * half, std::sin(rad) * half);
            QLinearGradient sgrad(c - d, c + d);
            sgrad.setColorAt(0.0, item.style.stroke_color);
            sgrad.setColorAt(1.0, item.style.stroke_gradient_color);
            QPen sp(QBrush(sgrad), pen_w, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
            painter.strokePath(cached.path, sp);
        }
        else {
            QPen sp(item.style.stroke_color, pen_w,
                    Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
            painter.strokePath(cached.path, sp);
        }
    }

    // 4. Fill (solid or directional gradient)
    if (item.style.gradient_enabled) {
        const QRectF br = cached.bounds;
        const double rad = item.style.gradient_angle * kDegToRad;
        const QPointF c = br.center();
        const double half = std::max(br.width(), br.height()) * 0.55;
        const QPointF d(std::cos(rad) * half, std::sin(rad) * half);
        QLinearGradient grad(c - d, c + d);
        grad.setColorAt(0.0, item.style.text_color);
        grad.setColorAt(1.0, item.style.gradient_color);
        painter.fillPath(cached.path, grad);
    }
    else {
        painter.fillPath(cached.path, item.style.text_color);
    }

    painter.restore();
}

QPixmap render_preview(const BubbleItem& item, const QSize& size, const QColor& bg_color) {
    QPixmap pm(size * 2);
    pm.setDevicePixelRatio(2.0);
    pm.fill(Qt::transparent);

    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);

    const QRectF r(6, 6, size.width() - 12, size.height() - 12);
    p.setBrush(bg_color);
    const bool dark_bg = bg_color.lightness() < 120;
    p.setPen(QPen(dark_bg ? QColor("#5A8FB8") : QColor("#1E1F22"), 2.0));

    const TextShapeMode mode = effective_shape(item);
    if (mode == TextShapeMode::Diamond) {
        p.drawEllipse(r.adjusted(6, 4, -6, -4));
    }
    else {
        p.drawRoundedRect(r.adjusted(4, 10, -4, -10), 8, 8);
    }

    BubbleItem scaled = item;
    scaled.visible = true;
    scaled.style.ref_font_px = 0.0;
    scaled.rect = (mode == TextShapeMode::Diamond) ? r.adjusted(14, 10, -14, -10) : r.adjusted(10, 14, -10, -14);
    paint_item(p, scaled);
    p.end();
    return pm;
}

cv::Mat render_page_text_layer_rgba(const cv::Size& page_size, const QVector<BubbleItem>& items) {
    if (page_size.width <= 0 || page_size.height <= 0) return cv::Mat();

    QImage img(page_size.width, page_size.height, QImage::Format_RGBA8888);
    img.fill(Qt::transparent);

    QPainter painter(&img);
    painter.setRenderHint(QPainter::Antialiasing, true);
    for (const BubbleItem& item : items) {
        paint_item(painter, item);
    }
    painter.end();

    cv::Mat mat(img.height(), img.width(), CV_8UC4, const_cast<uchar*>(img.constBits()),
                static_cast<size_t>(img.bytesPerLine()));
    return mat.clone();
}

} // namespace text_shaper
