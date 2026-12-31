#include "psd_exporter.h"

#include "src/diagnostics/logger.h"
#include "src/ui/models/text_shaper.h"

#include <QByteArray>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QFontMetricsF>
#include <QImage>
#include <QLocale>
#include <QPainter>
#include <QRawFont>
#include <QRect>
#include <QSaveFile>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDegToRad = kPi / 180.0;

// ==========================================================
// Big-Endian Binary Writer
// ==========================================================
class ByteWriter {
public:
    void reserve(size_t n) { m_buf.reserve(n); }
    const std::vector<uint8_t>& data() const { return m_buf; }
    size_t size() const { return m_buf.size(); }

    void u8(uint8_t v) { m_buf.push_back(v); }

    void u16(uint16_t v) {
        m_buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
        m_buf.push_back(static_cast<uint8_t>(v & 0xFF));
    }

    void i16(int16_t v) { u16(static_cast<uint16_t>(v)); }

    void u32(uint32_t v) {
        m_buf.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
        m_buf.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
        m_buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
        m_buf.push_back(static_cast<uint8_t>(v & 0xFF));
    }

    void i32(int32_t v) { u32(static_cast<uint32_t>(v)); }

    void f64(double v) {
        uint64_t bits = 0;
        static_assert(sizeof(double) == sizeof(uint64_t));
        std::memcpy(&bits, &v, sizeof(bits));
        for (int shift = 56; shift >= 0; shift -= 8) {
            m_buf.push_back(static_cast<uint8_t>((bits >> shift) & 0xFF));
        }
    }

    void raw(const void* ptr, size_t len) {
        if (!ptr || len == 0) return;
        const auto* p = static_cast<const uint8_t*>(ptr);
        m_buf.insert(m_buf.end(), p, p + len);
    }

    void raw(const std::vector<uint8_t>& v) {
        if (!v.empty()) m_buf.insert(m_buf.end(), v.begin(), v.end());
    }

    void raw(const QByteArray& ba) {
        if (!ba.isEmpty()) raw(ba.constData(), static_cast<size_t>(ba.size()));
    }

    void tag4(const char t[4]) {
        m_buf.push_back(static_cast<uint8_t>(t[0]));
        m_buf.push_back(static_cast<uint8_t>(t[1]));
        m_buf.push_back(static_cast<uint8_t>(t[2]));
        m_buf.push_back(static_cast<uint8_t>(t[3]));
    }

    void pad_to(size_t multiple) {
        if (multiple <= 1) return;
        const size_t rem = m_buf.size() % multiple;
        if (rem != 0) {
            m_buf.insert(m_buf.end(), multiple - rem, 0);
        }
    }

    void pascal_string(const QString& text, size_t pad_multiple) {
        std::string ascii;
        ascii.reserve(std::min<qsizetype>(text.size(), 255));
        for (QChar ch : text) {
            if (ascii.size() >= 255) break;
            const ushort u = ch.unicode();
            if (u >= 0x20 && u <= 0x7E) ascii.push_back(static_cast<char>(u));
            else ascii.push_back('_');
        }
        const size_t start = m_buf.size();
        u8(static_cast<uint8_t>(ascii.size()));
        raw(ascii.data(), ascii.size());
        const size_t written = m_buf.size() - start;
        const size_t rem = written % pad_multiple;
        if (rem != 0) {
            m_buf.insert(m_buf.end(), pad_multiple - rem, 0);
        }
    }

    // Non-NUL-terminated Unicode string (used by `luni` tagged blocks).
    void unicode_string(const QString& s, size_t pad_multiple = 1) {
        const size_t start = m_buf.size();
        u32(static_cast<uint32_t>(s.size()));
        for (QChar ch : s) {
            u16(static_cast<uint16_t>(ch.unicode()));
        }
        if (pad_multiple > 1) {
            const size_t written = m_buf.size() - start;
            const size_t rem = written % pad_multiple;
            if (rem != 0) {
                m_buf.insert(m_buf.end(), pad_multiple - rem, 0);
            }
        }
    }

    // NUL-terminated Unicode string (Photoshop ActionDescriptor header names & TEXT values).
    void desc_unicode_string(const QString& s) {
        u32(static_cast<uint32_t>(s.size() + 1));
        for (QChar ch : s) {
            u16(static_cast<uint16_t>(ch.unicode()));
        }
        u16(0);
    }

    // Photoshop Descriptor length-and-key:
    // 4-char canonical OSTypes use length=0 + 4 bytes; all others use length=N + N bytes.
    void desc_key(const char* key) {
        const size_t len = std::strlen(key);
        if (len == 4) {
            u32(0);
            raw(key, 4);
        }
        else {
            u32(static_cast<uint32_t>(len));
            raw(key, len);
        }
    }

    // Explicitly length-prefixed descriptor string key (used where Photoshop encodes a 4-char
    // stringID like "warp" with explicit length 4 rather than 4cc length 0).
    void desc_str_key(const char* key) {
        const size_t len = std::strlen(key);
        u32(static_cast<uint32_t>(len));
        raw(key, len);
    }

    void desc_text(const char* key, const QString& val) {
        desc_key(key);
        tag4("TEXT");
        desc_unicode_string(val);
    }

    void desc_enum(const char* key, const char* type_id, const char* enum_id) {
        desc_key(key);
        tag4("enum");
        desc_key(type_id);
        desc_key(enum_id);
    }

    void desc_unit_float(const char* key, const char unit[4], double val) {
        desc_key(key);
        tag4("UntF");
        tag4(unit);
        f64(val);
    }

    void desc_bool(const char* key, bool val) {
        desc_key(key);
        tag4("bool");
        u8(val ? 1 : 0);
    }

    void desc_long(const char* key, int32_t val) {
        desc_key(key);
        tag4("long");
        i32(val);
    }

    void desc_double(const char* key, double val) {
        desc_key(key);
        tag4("doub");
        f64(val);
    }

    void desc_raw_data(const char* key, const QByteArray& bytes) {
        desc_key(key);
        tag4("tdta");
        u32(static_cast<uint32_t>(bytes.size()));
        raw(bytes);
    }

    void desc_rgb_color(const char* key, const QColor& c) {
        desc_key(key);
        tag4("Objc");
        desc_unicode_string(QString());
        desc_key("RGBC");
        u32(3);
        desc_double("Rd  ", static_cast<double>(c.red()));
        desc_double("Grn ", static_cast<double>(c.green()));
        desc_double("Bl  ", static_cast<double>(c.blue()));
    }

    void desc_default_contour(const char* key) {
        desc_key(key);
        tag4("Objc");
        desc_unicode_string(QString());
        desc_key("ShpC");
        u32(2);
        desc_text("Nm  ", QStringLiteral("Default"));
        desc_key("Crv ");
        tag4("VlLs");
        u32(2);
        const double pts[2] = { 0.0, 255.0 };
        for (double pt : pts) {
            tag4("Objc");
            desc_unicode_string(QString());
            desc_key("CrPt");
            u32(2);
            desc_double("Hrzn", pt);
            desc_double("Vrtc", pt);
        }
    }

    // Per-layer Additional Layer Info block: Photoshop rounds declared length to 4-byte multiple.
    void tagged_block(const char key[4], const ByteWriter& body) {
        tag4("8BIM");
        tag4(key);
        const size_t body_len = body.size();
        const size_t pad = (4 - (body_len % 4)) % 4;
        u32(static_cast<uint32_t>(body_len + pad));
        raw(body.data());
        for (size_t i = 0; i < pad; ++i) u8(0);
    }

    // Global Additional Layer Info block (e.g. `Txt2`): exact unpadded payload length in u32,
    // followed by 0..3 zero alignment bytes outside the declared length (exact Photoshop spec).
    void global_tagged_block(const char key[4], const QByteArray& payload) {
        tag4("8BIM");
        tag4(key);
        const size_t body_len = static_cast<size_t>(payload.size());
        const size_t pad = (4 - (body_len % 4)) % 4;
        u32(static_cast<uint32_t>(body_len));
        raw(payload);
        for (size_t i = 0; i < pad; ++i) u8(0);
    }

private:
    std::vector<uint8_t> m_buf;
};

// ==========================================================
// PackBits RLE Encoder (Apple / Adobe PSD Compression = 1)
// ==========================================================
void packbits_encode_row(const uint8_t* src, int width, std::vector<uint8_t>& out) {
    int i = 0;
    while (i < width) {
        int run = 1;
        while (i + run < width && run < 128 && src[i + run] == src[i]) {
            ++run;
        }
        if (run >= 3) {
            out.push_back(static_cast<uint8_t>(static_cast<int8_t>(1 - run)));
            out.push_back(src[i]);
            i += run;
            continue;
        }

        const int lit_start = i;
        while (i < width && (i - lit_start) < 128) {
            if (i + 2 < width && src[i] == src[i + 1] && src[i] == src[i + 2]) {
                break;
            }
            ++i;
        }
        const int lit_len = i - lit_start;
        out.push_back(static_cast<uint8_t>(lit_len - 1));
        out.insert(out.end(), src + lit_start, src + lit_start + lit_len);
    }
}

struct EncodedChannel {
    int16_t channel_id = 0; // -1 = Alpha, 0 = R, 1 = G, 2 = B
    std::vector<uint8_t> data; // includes 2-byte compression header
};

EncodedChannel encode_channel_rle(int16_t channel_id, const uint8_t* plane, int width, int height) {
    EncodedChannel ch;
    ch.channel_id = channel_id;
    ByteWriter bw;
    if (width <= 0 || height <= 0 || !plane) {
        bw.u16(0); // Raw compression with 0 bytes
        ch.data = bw.data();
        return ch;
    }

    std::vector<uint16_t> row_counts(static_cast<size_t>(height), 0);
    std::vector<uint8_t> rle_all;
    rle_all.reserve(static_cast<size_t>(width) * static_cast<size_t>(height) / 2 + 64);

    for (int y = 0; y < height; ++y) {
        const size_t before = rle_all.size();
        packbits_encode_row(plane + static_cast<size_t>(y) * static_cast<size_t>(width), width, rle_all);
        row_counts[static_cast<size_t>(y)] = static_cast<uint16_t>(rle_all.size() - before);
    }

    bw.reserve(2 + static_cast<size_t>(height) * 2 + rle_all.size());
    bw.u16(1); // RLE PackBits
    for (uint16_t rc : row_counts) bw.u16(rc);
    bw.raw(rle_all);
    ch.data = bw.data();
    return ch;
}

// ==========================================================
// OpenType `name` Table Extractor (PostScript Name, Version, FontType)
// ==========================================================
uint16_t read_be16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

struct FontInfo {
    QString ps_name;
    QString version;
    int font_type = 1; // 1 = TrueType, 0 = OpenType CFF / Type 1
};

QString extract_ot_name_record(const QByteArray& tbl, uint16_t target_name_id, bool allow_spaces) {
    if (tbl.size() < 6) return {};
    const auto* p = reinterpret_cast<const uint8_t*>(tbl.constData());
    const uint16_t count = read_be16(p + 2);
    const uint16_t str_off = read_be16(p + 4);
    QString win_str;
    QString mac_str;

    for (uint16_t i = 0; i < count; ++i) {
        const size_t rec = 6 + static_cast<size_t>(i) * 12;
        if (rec + 12 > static_cast<size_t>(tbl.size())) break;
        const uint16_t platform_id = read_be16(p + rec + 0);
        const uint16_t name_id     = read_be16(p + rec + 6);
        const uint16_t len         = read_be16(p + rec + 8);
        const uint16_t off         = read_be16(p + rec + 10);
        if (name_id != target_name_id || len == 0) continue;
        const size_t abs_off = static_cast<size_t>(str_off) + static_cast<size_t>(off);
        if (abs_off + len > static_cast<size_t>(tbl.size())) continue;

        const ushort min_ch = allow_spaces ? 0x20 : 0x21;
        if ((platform_id == 3 || platform_id == 0) && (len % 2 == 0) && win_str.isEmpty()) {
            QString s;
            s.reserve(len / 2);
            for (uint16_t k = 0; k < len; k += 2) {
                const ushort u = read_be16(p + abs_off + k);
                if (u >= min_ch && u <= 0x7E) s.append(QChar(u));
            }
            if (!s.isEmpty()) win_str = s;
        }
        else if (platform_id == 1 && mac_str.isEmpty()) {
            QString s;
            s.reserve(len);
            for (uint16_t k = 0; k < len; ++k) {
                const uint8_t b = p[abs_off + k];
                if (b >= min_ch && b <= 0x7E) s.append(QChar(b));
            }
            if (!s.isEmpty()) mac_str = s;
        }
    }
    return !win_str.isEmpty() ? win_str : mac_str;
}

FontInfo extract_font_info(const QFont& font, const QString& family, bool bold, bool italic) {
    FontInfo info;
    const QRawFont raw_font = QRawFont::fromFont(font);
    if (raw_font.isValid()) {
        const QByteArray name_tbl = raw_font.fontTable("name");
        info.ps_name = extract_ot_name_record(name_tbl, 6, false);
        info.version = extract_ot_name_record(name_tbl, 5, true);
        info.font_type = raw_font.fontTable("CFF ").isEmpty() ? 1 : 0;
    }

    if (info.ps_name.isEmpty()) {
        QString clean;
        for (QChar ch : family) {
            if (!ch.isSpace()) clean.append(ch);
        }
        if (clean.isEmpty()) clean = QStringLiteral("ComicSansMS");
        if (bold && italic) clean += QStringLiteral("-BoldItalic");
        else if (bold) clean += QStringLiteral("-Bold");
        else if (italic) clean += QStringLiteral("-Italic");
        info.ps_name = clean;
    }
    return info;
}

// ==========================================================
// Photoshop CoolType EngineData & ATE v7 Txt2 Serializers
// ==========================================================
QByteArray engine_utf16_string(const QString& s) {
    QByteArray out;
    out.reserve(s.size() * 2 + 12);
    out.append('(');
    out.append(static_cast<char>(0xFE));
    out.append(static_cast<char>(0xFF));
    for (QChar ch : s) {
        const uint8_t hi = static_cast<uint8_t>((ch.unicode() >> 8) & 0xFF);
        const uint8_t lo = static_cast<uint8_t>(ch.unicode() & 0xFF);
        const uint8_t pair[2] = { hi, lo };
        for (uint8_t b : pair) {
            if (b == '\\' || b == '(' || b == ')') {
                out.append('\\');
            }
            out.append(static_cast<char>(b));
        }
    }
    out.append(')');
    return out;
}

QByteArray fmt_num(double v) {
    if (std::abs(v) < 1e-9) v = 0.0;
    QByteArray s = QLocale::c().toString(v, 'f', 5).toLatin1();
    const int dot = s.indexOf('.');
    if (dot >= 0) {
        while (s.size() > dot + 2 && s.endsWith('0')) {
            s.chop(1);
        }
    }
    return s;
}

double normalize_ps_angle(double deg) {
    double a = std::fmod(deg, 360.0);
    if (a > 180.0) a -= 360.0;
    if (a <= -180.0) a += 360.0;
    return a;
}

struct TextStorySpec {
    QString text_with_cr;
    std::vector<int> para_lengths; // one entry per '\r'-terminated line, sum == text_with_cr.size()
    FontInfo font;
    double font_size_px = 18.0;
    double leading_px = 22.0;
    QColor fill_color = QColor("#121216");
    bool uppercase = false;
    bool faux_bold = false;
    bool faux_italic = false;
    bool rtl = false;
};

// Standard Photoshop Kinsoku / MojiKumi tables (exact UTF-16 codepoints emitted by Photoshop 2023)
QString kinsoku_hard_nostart() {
    return QStringLiteral(
        u"\u3001\u3002\uFF0C\uFF0E\u30FB\uFF1A\uFF1B\uFF1F\uFF01\u30FC\u2015\u2019\u201D\uFF09\u3015\uFF3D\uFF5D"
        u"\u3009\u300B\u300D\u300F\u3011\u30FD\u30FE\u309D\u309E\u3005\u3041\u3043\u3045\u3047\u3049\u3063\u3083"
        u"\u3085\u3087\u308E\u30A1\u30A3\u30A5\u30A7\u30A9\u30C3\u30E3\u30E5\u30E7\u30EE\u30F5\u30F6\u309B\u309C"
        u"?!)]},.:;\u2103\u2109\u00A2\uFF05\u2030");
}

QString kinsoku_hard_noend() {
    return QStringLiteral(
        u"\u2018\u201C\uFF08\u3014\uFF3B\uFF5B\u3008\u300A\u300C\u300E\u3010([{\uFFE5\uFF04\u00A3\uFF20\u00A7\u3012\uFF03");
}

QString kinsoku_soft_nostart() {
    return QStringLiteral(
        u"\u3001\u3002\uFF0C\uFF0E\u30FB\uFF1A\uFF1B\uFF1F\uFF01\u2019\u201D\uFF09\u3015\uFF3D\uFF5D"
        u"\u3009\u300B\u300D\u300F\u3011\u30FD\u30FE\u309D\u309E\u3005");
}

QString kinsoku_soft_noend() {
    return QStringLiteral(u"\u2018\u201C\uFF08\u3014\uFF3B\uFF5B\u3008\u300A\u300C\u300E\u3010");
}

QString kinsoku_keep() {
    return QStringLiteral(u"\u2015\u2025");
}

QString kinsoku_hanging() {
    return QStringLiteral(u"\u3001\u3002.,");
}

QByteArray build_engine_data(const TextStorySpec& story) {
    const int text_len = static_cast<int>(story.text_with_cr.size());
    const int script = story.rtl ? 3 : 0;
    const int language = story.rtl ? 32 : 0; // 0 = English US, 32 = Arabic
    const int font_caps = (story.uppercase && !story.rtl) ? 2 : 0; // 2 = AllCaps
    const QByteArray r = fmt_num(story.fill_color.redF());
    const QByteArray g = fmt_num(story.fill_color.greenF());
    const QByteArray b = fmt_num(story.fill_color.blueF());
    const QByteArray sz = fmt_num(story.font_size_px);
    const QByteArray ld = fmt_num(story.leading_px);
    const QByteArray fb = story.faux_bold ? "true" : "false";
    const QByteArray fi = story.faux_italic ? "true" : "false";
    const QByteArray text_tok = engine_utf16_string(story.text_with_cr);
    const QByteArray font_tok = engine_utf16_string(story.font.ps_name);
    const QByteArray myriad_tok = engine_utf16_string(QStringLiteral("MyriadPro-Regular"));
    const QByteArray invis_tok = engine_utf16_string(QStringLiteral("AdobeInvisFont"));
    const QByteArray normal_rgb_tok = engine_utf16_string(QStringLiteral("Normal RGB"));

    QByteArray res_block;
    res_block.reserve(3072);
    res_block += "\n\t<<";
    res_block += "\n\t\t/KinsokuSet [";
    res_block += "\n\t\t<< /Name "; res_block += engine_utf16_string(QStringLiteral("PhotoshopKinsokuHard"));
    res_block += " /NoStart "; res_block += engine_utf16_string(kinsoku_hard_nostart());
    res_block += " /NoEnd "; res_block += engine_utf16_string(kinsoku_hard_noend());
    res_block += " /Keep "; res_block += engine_utf16_string(kinsoku_keep());
    res_block += " /Hanging "; res_block += engine_utf16_string(kinsoku_hanging());
    res_block += " >>";
    res_block += "\n\t\t<< /Name "; res_block += engine_utf16_string(QStringLiteral("PhotoshopKinsokuSoft"));
    res_block += " /NoStart "; res_block += engine_utf16_string(kinsoku_soft_nostart());
    res_block += " /NoEnd "; res_block += engine_utf16_string(kinsoku_soft_noend());
    res_block += " /Keep "; res_block += engine_utf16_string(kinsoku_keep());
    res_block += " /Hanging "; res_block += engine_utf16_string(kinsoku_hanging());
    res_block += " >>";
    res_block += "\n\t\t]";
    res_block += "\n\t\t/MojiKumiSet [";
    for (int m = 1; m <= 4; ++m) {
        res_block += "\n\t\t<< /InternalName ";
        res_block += engine_utf16_string(QString("Photoshop6MojiKumiSet%1").arg(m));
        res_block += " >>";
    }
    res_block += "\n\t\t]";
    res_block += "\n\t\t/TheNormalStyleSheet 0";
    res_block += "\n\t\t/TheNormalParagraphSheet 0";
    res_block += "\n\t\t/ParagraphSheetSet [ << /Name ";
    res_block += normal_rgb_tok;
    res_block += " /DefaultStyleSheet 0 /Properties << /Justification 0 /FirstLineIndent 0.0 /StartIndent 0.0 /EndIndent 0.0 /SpaceBefore 0.0 /SpaceAfter 0.0 /AutoHyphenate true /HyphenatedWordSize 6 /PreHyphen 2 /PostHyphen 2 /ConsecutiveHyphens 8 /Zone 36.0 /WordSpacing [ .8 1.0 1.33 ] /LetterSpacing [ 0.0 0.0 0.0 ] /GlyphSpacing [ 1.0 1.0 1.0 ] /AutoLeading 1.2 /LeadingType 0 /Hanging false /Burasagari false /KinsokuOrder 0 /EveryLineComposer false >> >> ]";
    res_block += "\n\t\t/StyleSheetSet [ << /Name ";
    res_block += normal_rgb_tok;
    res_block += " /StyleSheetData << /Font 1 /FontSize 12.0 /FauxBold false /FauxItalic false /AutoLeading true /Leading 0.0 /HorizontalScale 1.0 /VerticalScale 1.0 /Tracking 0 /AutoKerning true /Kerning 0 /BaselineShift 0.0 /FontCaps 0 /FontBaseline 0 /Underline false /Strikethrough false /Ligatures true /DLigatures false /BaselineDirection 2 /Tsume 0.0 /StyleRunAlignment 2 /Language 0 /NoBreak false /FillColor << /Type 1 /Values [ 1.0 0.0 0.0 0.0 ] >> /StrokeColor << /Type 1 /Values [ 1.0 0.0 0.0 0.0 ] >> /FillFlag true /StrokeFlag false /FillFirst true /YUnderline 1 /OutlineWidth 1.0 /CharacterDirection 0 /HindiNumbers false /Kashida 1 /DiacriticPos 2 >> >> ]";
    res_block += "\n\t\t/FontSet [";
    res_block += "\n\t\t<< /Name "; res_block += font_tok;
    res_block += " /Script "; res_block += QByteArray::number(script);
    res_block += " /FontType "; res_block += QByteArray::number(story.font.font_type);
    res_block += " /Synthetic 0 >>";
    res_block += "\n\t\t<< /Name "; res_block += myriad_tok;
    res_block += " /Script 0 /FontType 0 /Synthetic 0 >>";
    res_block += "\n\t\t<< /Name "; res_block += invis_tok;
    res_block += " /Script 0 /FontType 0 /Synthetic 0 >>";
    res_block += "\n\t\t]";
    res_block += "\n\t\t/SuperscriptSize .583";
    res_block += "\n\t\t/SuperscriptPosition .333";
    res_block += "\n\t\t/SubscriptSize .583";
    res_block += "\n\t\t/SubscriptPosition .333";
    res_block += "\n\t\t/SmallCapSize .7";
    res_block += "\n\t>>";

    QByteArray ed;
    ed.reserve(res_block.size() * 2 + 2048);
    ed += "\n\n<<";
    ed += "\n\t/EngineDict";
    ed += "\n\t<<";
    ed += "\n\t\t/Editor << /Text ";
    ed += text_tok;
    ed += " >>";
    ed += "\n\t\t/ParagraphRun";
    ed += "\n\t\t<<";
    ed += "\n\t\t\t/DefaultRunData << /ParagraphSheet << /DefaultStyleSheet 0 /Properties << >> >> /Adjustments << /Axis [ 1.0 0.0 1.0 ] /XY [ 0.0 0.0 ] >> >>";
    ed += "\n\t\t\t/RunArray [";
    // CRITICAL: One ParagraphRun entry per '\r'-terminated line!
    // Merging multiple '\r' lines into a single ParagraphRun causes CoolType to ignore
    // internal carriage returns and collapse multiline text onto one overflowing line.
    for (size_t i = 0; i < story.para_lengths.size(); ++i) {
        ed += "\n\t\t\t<< /ParagraphSheet << /DefaultStyleSheet 0 /Properties << /Justification 2 /FirstLineIndent 0.0 /StartIndent 0.0 /EndIndent 0.0 /SpaceBefore 0.0 /SpaceAfter 0.0 /AutoHyphenate false /HyphenatedWordSize 6 /PreHyphen 2 /PostHyphen 2 /ConsecutiveHyphens 8 /Zone 36.0 /WordSpacing [ .8 1.0 1.33 ] /LetterSpacing [ 0.0 0.0 0.0 ] /GlyphSpacing [ 1.0 1.0 1.0 ] /AutoLeading 1.2 /LeadingType 0 /Hanging false /Burasagari false /KinsokuOrder 0 /EveryLineComposer false >> >> /Adjustments << /Axis [ 1.0 0.0 1.0 ] /XY [ 0.0 0.0 ] >> >>";
    }
    ed += "\n\t\t\t]";
    ed += "\n\t\t\t/RunLengthArray [";
    for (int plen : story.para_lengths) {
        ed += ' ';
        ed += QByteArray::number(plen);
    }
    ed += " ]";
    ed += "\n\t\t\t/IsJoinable 1";
    ed += "\n\t\t>>";
    ed += "\n\t\t/StyleRun";
    ed += "\n\t\t<<";
    ed += "\n\t\t\t/DefaultRunData << /StyleSheet << /StyleSheetData << >> >> >>";
    ed += "\n\t\t\t/RunArray [ << /StyleSheet << /StyleSheetData << /Font 0 /FontSize ";
    ed += sz;
    ed += " /FauxBold ";
    ed += fb;
    ed += " /FauxItalic ";
    ed += fi;
    ed += " /AutoLeading false /Leading ";
    ed += ld;
    ed += " /HorizontalScale 1.0 /VerticalScale 1.0 /Tracking 0 /AutoKerning true /Kerning 0 /BaselineShift 0.0 /FontCaps ";
    ed += QByteArray::number(font_caps);
    ed += " /FontBaseline 0 /Underline false /Strikethrough false /Ligatures true /DLigatures false /BaselineDirection 1 /Tsume 0.0 /StyleRunAlignment 2 /Language ";
    ed += QByteArray::number(language);
    ed += " /NoBreak false /FillColor << /Type 1 /Values [ 1.0 ";
    ed += r + " " + g + " " + b;
    ed += " ] >> /StrokeColor << /Type 1 /Values [ 1.0 0.0 0.0 0.0 ] >> /FillFlag true /StrokeFlag false /FillFirst true /YUnderline 1 /HindiNumbers false /Kashida 1 >> >> >> ]";
    ed += "\n\t\t\t/RunLengthArray [ ";
    ed += QByteArray::number(text_len);
    ed += " ]";
    ed += "\n\t\t\t/IsJoinable 2";
    ed += "\n\t\t>>";
    ed += "\n\t\t/GridInfo << /GridIsOn false /ShowGrid false /GridSize 18.0 /GridLeading 22.0 /GridColor << /Type 1 /Values [ 0.0 0.0 0.0 1.0 ] >> /GridLeadingFillColor << /Type 1 /Values [ 0.0 0.0 0.0 1.0 ] >> /AlignLineHeightToGridFlags false >>";
    ed += "\n\t\t/AntiAlias 1";
    ed += "\n\t\t/UseFractionalGlyphWidths true";
    ed += "\n\t\t/Rendered << /Version 1 /Shapes << /WritingDirection 0 /Children [ << /ShapeType 0 /Procession 0 /Lines << /WritingDirection 0 /Children [ ] >> /Cookie << /Photoshop << /ShapeType 0 /PointBase [ 0.0 0.0 ] /Base << /ShapeType 0 /TransformPoint0 [ 1.0 0.0 ] /TransformPoint1 [ 0.0 1.0 ] /TransformPoint2 [ 0.0 0.0 ] >> >> >> >> ] >> >>";
    ed += "\n\t>>";
    ed += "\n\t/ResourceDict";
    ed += res_block;
    ed += "\n\t/DocumentResources";
    ed += res_block;
    ed += "\n>>";
    return ed;
}

// Builds the global ATE v7 `Txt2` tagged block required by modern Photoshop (CS/CC/2023+)
// so PSDs open with ZERO "Some text layers might need to be updated..." dialogs, ZERO
// warning badges on text layers, preserved multiline paragraph runs, and World-Ready RTL.
QByteArray build_txt2_block(const std::vector<TextStorySpec>& stories) {
    if (stories.empty()) return {};

    // Deduplicated document FontSet:
    //   [0] = MyriadPro-Regular (referenced by Normal RGB & Basic Paragraph default sheets)
    //   [1] = AdobeInvisFont    (referenced by /1 /0 /0 /0 whitespace glyph table)
    //   [2..] = layer fonts
    std::vector<FontInfo> fonts;
    fonts.reserve(stories.size() + 2);
    fonts.push_back({ QStringLiteral("MyriadPro-Regular"), QString(), 0 });
    fonts.push_back({ QStringLiteral("AdobeInvisFont"), QString(), 0 });

    std::vector<int> story_font_idx(stories.size(), 0);
    for (size_t i = 0; i < stories.size(); ++i) {
        int found = -1;
        for (size_t j = 0; j < fonts.size(); ++j) {
            if (fonts[j].ps_name == stories[i].font.ps_name) {
                found = static_cast<int>(j);
                break;
            }
        }
        if (found < 0) {
            found = static_cast<int>(fonts.size());
            fonts.push_back(stories[i].font);
        }
        story_font_idx[i] = found;
    }

    const QByteArray empty_u16 = engine_utf16_string(QString());

    QByteArray out;
    out.reserve(12288 + stories.size() * 1536);

    // Header: ATE version 7 + DocumentResources (/0)
    out += " /98 << /0 7 >> /0 << ";

    // /0 /1: FontSet
    out += "/1 << /0 [ ";
    for (const FontInfo& fi : fonts) {
        out += "<< /0 << /99 /CoolTypeFont /0 << /0 ";
        out += engine_utf16_string(fi.ps_name);
        out += " /2 ";
        out += QByteArray::number(fi.font_type);
        if (!fi.version.isEmpty()) {
            out += " /5 ";
            out += engine_utf16_string(fi.version);
        }
        out += " >> >> >> ";
    }
    out += "] >> ";

    // /0 /2: TabStops default
    out += "/2 << /0 [ << /0 << /0 ";
    out += empty_u16;
    out += " >> >> ] /1 [ << /0 0 >> ] >> ";

    // /0 /3: Standard 8 MojiKumi sets
    struct MojiEntry { const char* name; int code; };
    static const MojiEntry kMojiEntries[8] = {
        { "Photoshop6MojiKumiSet4", 2 },
        { "Photoshop6MojiKumiSet3", 4 },
        { "Photoshop6MojiKumiSet2", 3 },
        { "Photoshop6MojiKumiSet1", 1 },
        { "YakumonoHankaku", 1 },
        { "GyomatsuYakumonoHankaku", 3 },
        { "GyomatsuYakumonoZenkaku", 4 },
        { "YakumonoZenkaku", 2 }
    };
    out += "/3 << /0 [ ";
    for (const auto& me : kMojiEntries) {
        out += "<< /0 << /0 ";
        out += engine_utf16_string(QString::fromLatin1(me.name));
        out += " /5 << /0 0 /3 ";
        out += QByteArray::number(me.code);
        out += " >> >> >> ";
    }
    out += "] /1 [ ";
    for (int i = 0; i < 8; ++i) {
        out += "<< /0 " + QByteArray::number(i) + " >> ";
    }
    out += "] >> ";

    // /0 /4: Standard 5 Kinsoku sets
    const QByteArray k_hard_ns = engine_utf16_string(kinsoku_hard_nostart());
    const QByteArray k_hard_ne = engine_utf16_string(kinsoku_hard_noend());
    const QByteArray k_soft_ns = engine_utf16_string(kinsoku_soft_nostart());
    const QByteArray k_soft_ne = engine_utf16_string(kinsoku_soft_noend());
    const QByteArray k_keep    = engine_utf16_string(QStringLiteral(u"\u2014\u2025\u2026"));
    const QByteArray k_hang    = engine_utf16_string(QStringLiteral(u"\u3001\u3002\uFF0C\uFF0E"));

    auto append_kinsoku = [&](const char* name, const QByteArray& ns, const QByteArray& ne,
                              const QByteArray& kp, const QByteArray& hg, int code) {
        out += "<< /0 << /0 ";
        out += engine_utf16_string(QString::fromLatin1(name));
        out += " /5 << /0 "; out += ns;
        out += " /1 "; out += ne;
        out += " /2 "; out += kp;
        out += " /3 "; out += hg;
        out += " /4 "; out += QByteArray::number(code);
        out += " >> >> >> ";
    };
    out += "/4 << /0 [ ";
    append_kinsoku("None", empty_u16, empty_u16, empty_u16, empty_u16, 0);
    append_kinsoku("PhotoshopKinsokuHard", k_hard_ns, k_hard_ne, k_keep, k_hang, 1);
    append_kinsoku("PhotoshopKinsokuSoft", k_soft_ns, k_soft_ne, k_keep, k_hang, 2);
    append_kinsoku("Hard", k_hard_ns, k_hard_ne, k_keep, k_hang, 1);
    append_kinsoku("Soft", k_soft_ns, k_soft_ne, k_keep, k_hang, 2);
    out += "] /1 [ ";
    for (int i = 0; i < 5; ++i) {
        out += "<< /0 " + QByteArray::number(i) + " >> ";
    }
    out += "] >> ";

    // /0 /9: Standard 6 PredefinedListStyles
    static const char* kListTags[6] = {
        "kPredefinedNumericListStyleTag",
        "kPredefinedUppercaseAlphaListStyleTag",
        "kPredefinedLowercaseAlphaListStyleTag",
        "kPredefinedUppercaseRomanNumListStyleTag",
        "kPredefinedLowercaseRomanNumListStyleTag",
        "kPredefinedBulletListStyleTag"
    };
    out += "/9 << /0 [ ";
    for (int i = 0; i < 6; ++i) {
        out += "<< /0 << /0 ";
        out += engine_utf16_string(QString::fromLatin1(kListTags[i]));
        out += " /6 " + QByteArray::number(i + 1) + " >> >> ";
    }
    out += "] /1 [ ";
    for (int i = 0; i < 6; ++i) {
        out += "<< /0 " + QByteArray::number(i) + " >> ";
    }
    out += "] >> ";

    // /0 /5: StyleSheetSet (Normal RGB -> font 0 MyriadPro-Regular, None -> parent 0)
    static const char* kDefaultStyleProps =
        "/0 0 /1 12.0 /2 false /3 false /4 true /5 0.0 /6 1.0 /7 1.0 /8 0 /9 0.0 /10 0.0 "
        "/11 1 /12 0 /13 0 /14 0 /15 0 /16 0 /17 0.0 /18 true /19 false /20 false /21 false "
        "/22 false /23 false /24 false /25 false /26 false /27 false /28 false /29 false /30 0 "
        "/31 false /32 false /33 false /34 false /35 2 /36 0.0 /37 2 /38 0 /39 0 /40 false "
        "/41 2 /42 0 /43 << /0 .5 >> /44 2 /45 2 /46 7 /47 0 /48 0 /49 -1.0 /50 -1.0 /51 0 "
        "/52 false /53 << /99 /SimplePaint /0 << /0 1 /1 [ 1.0 0.0 0.0 0.0 ] >> >> "
        "/54 << /99 /SimplePaint /0 << /0 1 /1 [ 1.0 0.0 0.0 0.0 ] >> >> "
        "/55 << /99 /SimpleBlender >> /56 true /57 false /58 true /59 false /60 false /61 0 "
        "/62 0 /63 1.0 /64 4.0 /65 0.0 /66 [ ] /67 [ ] /68 0 /69 0 /70 0 /71 4 /72 0.0 /73 0.0 "
        "/74 false /75 false /76 false /77 true /78 true "
        "/79 << /99 /SimplePaint /0 << /0 1 /1 [ 1.0 1.0 1.0 0.0 ] >> >> "
        "/80 false /81 0 /82 3.0 /83 3.0 /84 false /85 0 /86 << /99 /SimpleCustomFeature >> "
        "/87 100.0 /88 true /92 5.0 /93 0.0";

    out += "/5 << /0 [ << /0 << /0 ";
    out += engine_utf16_string(QStringLiteral("Normal RGB"));
    out += " /6 << ";
    out += kDefaultStyleProps;
    out += " >> >> >> << /0 << /0 ";
    out += engine_utf16_string(QStringLiteral("None"));
    out += " /5 0 /6 << >> >> >> ] /1 [ << /0 0 >> << /0 1 >> ] >> ";

    // /0 /6: ParagraphSheetSet (Normal RGB + Basic Paragraph with World-Ready composer /40 2)
    static const char* kDefaultParaProps =
        "/0 0 /1 0.0 /2 0.0 /3 0.0 /4 0.0 /5 0.0 /6 1 /7 1.2 /8 0 /9 true /10 6 /11 2 /12 2 "
        "/13 0 /14 36.0 /15 true /16 .5 /17 [ .8 1.0 1.33 ] /18 [ 0.0 0.0 0.0 ] "
        "/19 [ 1.0 1.0 1.0 ] /20 6 /21 false /22 0 /23 true /24 0 /25 0 /27 /nil /26 false "
        "/28 /nil /29 false /30 << >> /31 36.0 /32 << >> /33 0 /34 7 /35 1 /36 /nil /37 0 "
        "/38 false /39 0 /40 2";

    out += "/6 << /0 [ << /0 << /0 ";
    out += engine_utf16_string(QStringLiteral("Normal RGB"));
    out += " /5 << ";
    out += kDefaultParaProps;
    out += " >> >> >> << /0 << /0 ";
    out += engine_utf16_string(QStringLiteral("Basic Paragraph"));
    out += " /5 << /0 0 /1 0.0 /2 0.0 /3 0.0 /4 0.0 /5 0.0 /6 1 /7 1.2 /8 0 /9 false /10 6 /11 2 "
           "/12 2 /13 0 /14 36.0 /15 true /16 .5 /17 [ .8 1.0 1.33 ] /18 [ 0.0 0.0 0.0 ] "
           "/19 [ 1.0 1.0 1.0 ] /20 6 /21 false /22 0 /23 true /24 0 /25 0 /27 /nil /26 false "
           "/28 /nil /29 false /30 << >> /31 36.0 /32 << /0 0 /1 12.0 /2 false /3 false /4 true "
           "/5 0.0 /6 1.0 /7 1.0 /8 0 /9 0.0 /10 0.0 /11 1 /12 0 /13 0 /15 0 /16 0 /18 true "
           "/19 false /20 true /21 false /22 false /23 false /24 false /25 false /26 false "
           "/27 true /28 false /29 false /30 0 /35 1 /38 0 "
           "/53 << /99 /SimplePaint /0 << /0 1 /1 [ 1.0 0.0 0.0 0.0 ] >> >> "
           "/54 << /99 /SimplePaint /0 << /0 1 /1 [ 1.0 0.0 0.0 0.0 ] >> >> "
           "/68 0 /70 1 /71 4 /72 0.0 /73 0.0 /85 0 /87 0.0 >> "
           "/33 0 /34 7 /35 1 /36 /nil /37 0 /38 false /39 0 /40 2 >> /6 0 >> >> ] "
           "/1 [ << /0 1 >> << /0 0 >> ] >> ";

    // /0 /8: TextFrames (1 per story, point-text sentinel [-1.0 -1.0])
    out += "/8 << /0 [ ";
    for (size_t i = 0; i < stories.size(); ++i) {
        out += "<< /0 << /2 << /6 [ -1.0 -1.0 ] /11 << /4 -1 /18 -1.0 /7 false >> >> >> >> ";
    }
    out += "] >> ";

    // Close /0 DocumentResources and open /1 DocumentObjects
    out += ">> /1 << ";

    // /1 /0: DocumentSettings (/0 /0 1 -> AdobeInvisFont at index 1 in FontSet)
    out += "/0 << /0 << /0 1 /1 [ ";
    struct InvisGlyph { QChar ch; char code; };
    static const InvisGlyph kInvisGlyphs[7] = {
        { QChar(' '), '1' },
        { QChar('\r'), '6' },
        { QChar('\t'), '0' },
        { QChar(0x2029), '5' },
        { QChar(0x0003), '5' },
        { QChar(0x3000), '1' },
        { QChar(0x00AD), '3' }
    };
    for (const auto& ig : kInvisGlyphs) {
        out += "<< /0 ";
        out += engine_utf16_string(QString(ig.ch));
        out += " /1 ";
        out += engine_utf16_string(QString(QChar::fromLatin1(ig.code)));
        out += " >> ";
    }
    out += "] >> /1 0 /2 0 /3 .583 /4 .333 /5 .583 /6 .333 /7 .7 /8 true /9 [ ";
    // Minimal standard quote pair table (matches language 0..45)
    for (int lang = 0; lang <= 45; ++lang) {
        out += "<< /0 " + QByteArray::number(lang);
        out += " /1 " + engine_utf16_string(QString(QChar(0x201C)));
        out += " /2 " + engine_utf16_string(QString(QChar(0x201D)));
        out += " /3 " + engine_utf16_string(QString(QChar(0x2018)));
        out += " /4 " + engine_utf16_string(QString(QChar(0x2019)));
        out += " >> ";
    }
    out += "] /15 << /0 ";
    out += engine_utf16_string(QStringLiteral("Hunspell"));
    out += " >> /16 false /17 0 >> ";

    // /1 /1: Stories array (index i matches TextIndex = i in layer i's TySh)
    out += "/1 [ ";
    for (size_t i = 0; i < stories.size(); ++i) {
        const TextStorySpec& st = stories[i];
        const int total_len = static_cast<int>(st.text_with_cr.size());
        const int dir = st.rtl ? 1 : 0; // /33: 0 = LTR, 1 = RTL
        const int font_caps = (st.uppercase && !st.rtl) ? 2 : 0; // /12: 0 = Normal, 2 = AllCaps
        const int language = st.rtl ? 32 : 0; // /38: 0 = English US, 32 = Arabic
        const QByteArray r = fmt_num(st.fill_color.redF());
        const QByteArray g = fmt_num(st.fill_color.greenF());
        const QByteArray b = fmt_num(st.fill_color.blueF());

        out += "<< /0 << /0 ";
        out += engine_utf16_string(st.text_with_cr);

        // /5: ParagraphRuns — ONE run per '\r'-terminated line!
        // /33 sets paragraph direction (0=LTR, 1=RTL), /40 2 sets World-Ready (Optyca) composer!
        out += " /5 << /0 [ ";
        for (int plen : st.para_lengths) {
            out += "<< /0 << /0 << /0 ";
            out += empty_u16;
            out += " /5 << /0 2 /1 0.0 /2 0.0 /3 0.0 /4 0.0 /5 0.0 /7 1.2 /8 0 /9 false "
                   "/17 [ .8 1.0 1.33 ] /18 [ 0.0 0.0 0.0 ] /19 [ 1.0 1.0 1.0 ] "
                   "/21 false /24 0 /25 0 /27 /nil /28 /nil /29 false /33 ";
            out += QByteArray::number(dir);
            out += " /35 1 /40 2 >> /6 1 >> >> /1 ";
            out += QByteArray::number(plen);
            out += " >> ";
        }
        out += "] >> ";

        // /6: StyleRuns
        out += "/6 << /0 [ << /0 << /0 << /0 ";
        out += empty_u16;
        out += " /5 1 /6 << /0 ";
        out += QByteArray::number(story_font_idx[i]);
        out += " /1 "; out += fmt_num(st.font_size_px);
        out += " /2 "; out += (st.faux_bold ? "true" : "false");
        out += " /3 "; out += (st.faux_italic ? "true" : "false");
        out += " /4 false /5 "; out += fmt_num(st.leading_px);
        out += " /6 1.0 /7 1.0 /8 0 /9 0.0 /11 1 /12 ";
        out += QByteArray::number(font_caps);
        out += " /13 0 /14 0 /15 0 /16 0 /18 true /19 false /20 false /23 false /24 false "
               "/25 false /26 false /27 false /28 false /29 false /30 0 /31 false /32 false "
               "/33 false /35 1 /36 0.0 /37 2 /38 ";
        out += QByteArray::number(language);
        out += " /39 0 /52 false /53 << /99 /SimplePaint /0 << /0 1 /1 [ 1.0 ";
        out += r + " " + g + " " + b;
        out += " ] >> >> /54 << /99 /SimplePaint /0 << /0 1 /1 [ 1.0 0.0 0.0 0.0 ] >> >> "
               "/56 true /57 false /58 true /68 0 /70 0 /72 0.0 /73 0.0 /75 false /85 ";
        out += QByteArray::number(st.rtl ? 1 : 0);
        out += " /87 100.0 /88 false >> >> >> /1 ";
        out += QByteArray::number(total_len);
        out += " >> ] >> ";

        // /10: AntiAlias=1 (Crisp), UseFractionalGlyphWidths=true
        out += "/10 << /0 1 /2 true >> >> ";

        // Story /1: TextFrame reference + per-paragraph composer run list (omit /2 glyph cache)
        out += "/1 << /0 [ << /0 " + QByteArray::number(static_cast<int>(i)) + " >> ] /1 << /0 [ ";
        for (int plen : st.para_lengths) {
            out += "<< /0 << /1 1 >> /1 " + QByteArray::number(plen) + " >> ";
        }
        out += "] >> >> >> ";
    }
    out += "] ";

    // /1 /2: Default StyleSheetData
    out += "/2 << ";
    out += kDefaultStyleProps;
    out += " >> ";

    // /1 /3: Default ParagraphSheetData
    out += "/3 << ";
    out += kDefaultParaProps;
    out += " >> >>";

    return out;
}

// ==========================================================
// TySh (Type Tool Object Setting) & lfx2 (Layer Effects)
// ==========================================================
ByteWriter build_tysh_block(
    const BubbleItem& item,
    const text_shaper::ShapedLayout& layout,
    int32_t text_index,
    bool rtl,
    TextStorySpec& out_story)
{
    const QString family = layout.resolved_font_family.isEmpty()
        ? text_shaper::resolve_font_family(item, rtl)
        : layout.resolved_font_family;
    QFont font(family);
    font.setPixelSize(std::max(8, layout.pixel_size));
    font.setBold(item.style.bold);
    font.setItalic(item.style.italic);
    const QFontMetricsF fm(font);

    const FontInfo font_info = extract_font_info(font, family, item.style.bold, item.style.italic);
    const QRawFont raw_face = QRawFont::fromFont(font);
    const bool face_already_bold = font_info.ps_name.contains(QLatin1String("Bold"), Qt::CaseInsensitive)
        || font_info.ps_name.contains(QLatin1String("Black"), Qt::CaseInsensitive)
        || font_info.ps_name.contains(QLatin1String("Heavy"), Qt::CaseInsensitive)
        || (raw_face.isValid() && raw_face.weight() >= QFont::Bold);
    const bool face_already_italic = font_info.ps_name.contains(QLatin1String("Italic"), Qt::CaseInsensitive)
        || font_info.ps_name.contains(QLatin1String("Oblique"), Qt::CaseInsensitive)
        || (raw_face.isValid() && raw_face.style() != QFont::StyleNormal);
    const bool faux_bold = item.style.bold && !face_already_bold;
    const bool faux_italic = item.style.italic && !face_already_italic;

    QStringList safe_lines;
    safe_lines.reserve(layout.lines.size());
    std::vector<int> para_lengths;
    para_lengths.reserve(static_cast<size_t>(layout.lines.size()));
    for (QString ln : layout.lines) {
        ln.replace(QLatin1Char('\r'), QLatin1Char(' '));
        ln.replace(QLatin1Char('\n'), QLatin1Char(' '));
        para_lengths.push_back(static_cast<int>(ln.size()) + 1); // +1 for trailing '\r'
        safe_lines.push_back(std::move(ln));
    }

    // Photoshop TxLr `Txt ` omits trailing '\r' (NUL-terminated by desc_text),
    // while EngineData `/Editor /Text` and `Txt2` include trailing '\r' with no NUL.
    const QString text_for_desc = safe_lines.join(QChar('\r'));
    const QString text_with_cr = text_for_desc + QChar('\r');

    // Match text_shaper::paint_item's exact vertical baseline and tilt threshold (> 0.5 deg)
    const double total_h = layout.lines.size() * layout.line_height;
    const double start_top = item.rect.top() + (item.rect.height() - total_h) * 0.5;
    const double first_baseline_local_y = (start_top + (layout.line_height - fm.height()) * 0.5 + fm.ascent())
        - item.rect.center().y();

    const double eff_tilt = (std::abs(item.style.tilt_deg) > 0.5) ? item.style.tilt_deg : 0.0;
    const double rad = eff_tilt * kDegToRad;
    const double cos_a = std::cos(rad);
    const double sin_a = std::sin(rad);
    const double tx = item.rect.center().x() - sin_a * first_baseline_local_y;
    const double ty = item.rect.center().y() + cos_a * first_baseline_local_y;

    const double half_w = layout.bounds.width() * 0.5;
    const double local_left = -half_w;
    const double local_top  = -fm.ascent();
    const double local_rght = half_w;
    const double local_btom = (std::max<qsizetype>(1, layout.lines.size()) - 1) * layout.line_height + fm.descent();

    out_story = TextStorySpec{};
    out_story.text_with_cr = text_with_cr;
    out_story.para_lengths = std::move(para_lengths);
    out_story.font = font_info;
    out_story.font_size_px = static_cast<double>(layout.pixel_size);
    out_story.leading_px = layout.line_height;
    out_story.fill_color = item.style.text_color;
    out_story.uppercase = item.style.uppercase;
    out_story.faux_bold = faux_bold;
    out_story.faux_italic = faux_italic;
    out_story.rtl = rtl;

    const QByteArray engine_bytes = build_engine_data(out_story);

    ByteWriter bw;
    // Version = 1
    bw.u16(1);
    // 6-double affine transform: [xx, xy, yx, yy, tx, ty]
    bw.f64(cos_a);
    bw.f64(sin_a);
    bw.f64(-sin_a);
    bw.f64(cos_a);
    bw.f64(tx);
    bw.f64(ty);

    // Text version = 50, Descriptor version = 16
    bw.u16(50);
    bw.u32(16);

    // Text Descriptor (classID = "TxLr", 8 items matching Photoshop 2023)
    bw.desc_unicode_string(QString());
    bw.desc_key("TxLr");
    bw.u32(8);

    bw.desc_text("Txt ", text_for_desc);
    bw.desc_enum("textGridding", "textGridding", "None");
    bw.desc_enum("Ornt", "Ornt", "Hrzn");
    bw.desc_enum("AntA", "Annt", "AnCr");

    // bounds Objc (classID = "bounds")
    bw.desc_key("bounds");
    bw.tag4("Objc");
    bw.desc_unicode_string(QString());
    bw.desc_key("bounds");
    bw.u32(4);
    bw.desc_unit_float("Left", "#Pnt", local_left);
    bw.desc_unit_float("Top ", "#Pnt", local_top);
    bw.desc_unit_float("Rght", "#Pnt", local_rght);
    bw.desc_unit_float("Btom", "#Pnt", local_btom);

    // boundingBox Objc (classID = "boundingBox")
    bw.desc_key("boundingBox");
    bw.tag4("Objc");
    bw.desc_unicode_string(QString());
    bw.desc_key("boundingBox");
    bw.u32(4);
    bw.desc_unit_float("Left", "#Pnt", local_left);
    bw.desc_unit_float("Top ", "#Pnt", local_top);
    bw.desc_unit_float("Rght", "#Pnt", local_rght);
    bw.desc_unit_float("Btom", "#Pnt", local_btom);

    // TextIndex -> 0-based index into global Txt2 `/1 /1` stories array
    bw.desc_long("TextIndex", text_index);

    // EngineData (tdta)
    bw.desc_raw_data("EngineData", engine_bytes);

    // Warp version = 1, Descriptor version = 16 (classID encoded as str(4) "warp")
    bw.u16(1);
    bw.u32(16);
    bw.desc_unicode_string(QString());
    bw.desc_str_key("warp");
    bw.u32(5);
    bw.desc_enum("warpStyle", "warpStyle", "warpNone");
    bw.desc_double("warpValue", 0.0);
    bw.desc_double("warpPerspective", 0.0);
    bw.desc_double("warpPerspectiveOther", 0.0);
    bw.desc_enum("warpRotate", "Ornt", "Hrzn");

    // Trailing 4 x int32 bounding box (Photoshop 2023 writes 0, 0, 0, 0)
    bw.i32(0);
    bw.i32(0);
    bw.i32(0);
    bw.i32(0);
    return bw;
}

void write_gradient_object(ByteWriter& bw, const char* key, const QColor& c0, const QColor& c1) {
    bw.desc_key(key);
    bw.tag4("Objc");
    bw.desc_unicode_string(QStringLiteral("Gradient"));
    bw.desc_key("Grdn");
    bw.u32(5); // Nm  , GrdF, Intr, Clrs, Trns

    bw.desc_text("Nm  ", QStringLiteral("Custom"));
    bw.desc_enum("GrdF", "GrdF", "CstS");
    bw.desc_double("Intr", 4096.0);

    // Color stops (VlLs of 2 Clrt objects)
    bw.desc_key("Clrs");
    bw.tag4("VlLs");
    bw.u32(2);
    const QColor stops[2] = { c0, c1 };
    const int32_t locs[2] = { 0, 4096 };
    for (int i = 0; i < 2; ++i) {
        bw.tag4("Objc");
        bw.desc_unicode_string(QString());
        bw.desc_key("Clrt");
        bw.u32(4);
        bw.desc_rgb_color("Clr ", stops[i]);
        bw.desc_enum("Type", "Clry", "UsrS");
        bw.desc_long("Lctn", locs[i]);
        bw.desc_long("Mdpn", 50);
    }

    // Transparency stops (VlLs of 2 TrnS objects)
    bw.desc_key("Trns");
    bw.tag4("VlLs");
    bw.u32(2);
    for (int i = 0; i < 2; ++i) {
        bw.tag4("Objc");
        bw.desc_unicode_string(QString());
        bw.desc_key("TrnS");
        bw.u32(3);
        bw.desc_unit_float("Opct", "#Prc", 100.0);
        bw.desc_long("Lctn", locs[i]);
        bw.desc_long("Mdpn", 50);
    }
}

void write_offset_point(ByteWriter& bw, const char* key) {
    bw.desc_key(key);
    bw.tag4("Objc");
    bw.desc_unicode_string(QString());
    bw.desc_key("Pnt ");
    bw.u32(2);
    bw.desc_unit_float("Hrzn", "#Prc", 0.0);
    bw.desc_unit_float("Vrtc", "#Prc", 0.0);
}

bool has_any_layer_effect(const TextStyleMeta& s) {
    return s.gradient_enabled
        || (s.stroke_enabled && s.stroke_width > 0)
        || (s.glow_enabled && s.glow_size > 0)
        || (s.shadow_enabled && s.shadow_opacity > 0);
}

ByteWriter build_lfx2_block(const TextStyleMeta& s) {
    const bool use_grad   = s.gradient_enabled;
    const bool use_stroke = s.stroke_enabled && s.stroke_width > 0;
    const bool use_glow   = s.glow_enabled && s.glow_size > 0;
    const bool use_shadow = s.shadow_enabled && s.shadow_opacity > 0;

    uint32_t count = 2; // Scl , masterFXSwitch
    if (use_shadow) ++count;
    if (use_glow) ++count;
    if (use_grad) ++count;
    if (use_stroke) ++count;

    ByteWriter bw;
    bw.u32(0);  // lfx2 version = 0
    bw.u32(16); // Descriptor version = 16
    bw.desc_unicode_string(QString());
    bw.desc_key("null");
    bw.u32(count);

    bw.desc_unit_float("Scl ", "#Prc", 100.0);
    bw.desc_bool("masterFXSwitch", true);

    if (use_shadow) {
        bw.desc_key("DrSh");
        bw.tag4("Objc");
        bw.desc_unicode_string(QString());
        bw.desc_key("DrSh");
        bw.u32(15);
        bw.desc_bool("enab", true);
        bw.desc_bool("present", true);
        bw.desc_bool("showInDialog", true);
        bw.desc_enum("Md  ", "BlnM", "Mltp");
        bw.desc_rgb_color("Clr ", s.shadow_color);
        bw.desc_unit_float("Opct", "#Prc", static_cast<double>(std::clamp(s.shadow_opacity, 0, 100)));
        bw.desc_bool("uglg", false);
        // Qt shadow cast direction (Y-down) -> Photoshop light source angle (CCW Y-up): lagl = 180 - angle
        bw.desc_unit_float("lagl", "#Ang", normalize_ps_angle(180.0 - static_cast<double>(s.shadow_angle)));
        bw.desc_unit_float("Dstn", "#Pxl", static_cast<double>(s.shadow_distance));
        bw.desc_unit_float("Ckmt", "#Pxl", 0.0);
        bw.desc_unit_float("blur", "#Pxl", static_cast<double>(s.shadow_blur));
        bw.desc_unit_float("Nose", "#Prc", 0.0);
        bw.desc_bool("AntA", true);
        bw.desc_default_contour("TrnS");
        bw.desc_bool("layerConceals", true);
    }

    if (use_glow) {
        bw.desc_key("OrGl");
        bw.tag4("Objc");
        bw.desc_unicode_string(QString());
        bw.desc_key("OrGl");
        bw.u32(14);
        bw.desc_bool("enab", true);
        bw.desc_bool("present", true);
        bw.desc_bool("showInDialog", true);
        bw.desc_enum("Md  ", "BlnM", "Scrn");
        bw.desc_rgb_color("Clr ", s.glow_color);
        bw.desc_unit_float("Opct", "#Prc", 75.0);
        bw.desc_enum("GlwT", "BETE", "SfBL");
        bw.desc_unit_float("Ckmt", "#Pxl", 0.0);
        bw.desc_unit_float("blur", "#Pxl", static_cast<double>(s.glow_size));
        bw.desc_unit_float("Nose", "#Prc", 0.0);
        bw.desc_unit_float("ShdN", "#Prc", 0.0);
        bw.desc_bool("AntA", true);
        bw.desc_default_contour("TrnS");
        bw.desc_unit_float("Inpr", "#Prc", 100.0);
    }

    if (use_grad) {
        bw.desc_key("GrFl");
        bw.tag4("Objc");
        bw.desc_unicode_string(QString());
        bw.desc_key("GrFl");
        bw.u32(14);
        bw.desc_bool("enab", true);
        bw.desc_bool("present", true);
        bw.desc_bool("showInDialog", true);
        bw.desc_enum("Md  ", "BlnM", "Nrml");
        bw.desc_unit_float("Opct", "#Prc", 100.0);
        write_gradient_object(bw, "Grad", s.text_color, s.gradient_color);
        // Qt screen Y-down gradient angle -> Photoshop CCW Y-up angle
        bw.desc_unit_float("Angl", "#Ang", normalize_ps_angle(-static_cast<double>(s.gradient_angle)));
        bw.desc_enum("Type", "GrdT", "Lnr ");
        bw.desc_bool("Rvrs", false);
        bw.desc_bool("Dthr", false);
        bw.desc_enum("gs99", "gradientInterpolationMethodType", "Gcls");
        bw.desc_bool("Algn", true);
        bw.desc_unit_float("Scl ", "#Prc", 100.0);
        write_offset_point(bw, "Ofst");
    }

    if (use_stroke) {
        bw.desc_key("FrFX");
        bw.tag4("Objc");
        bw.desc_unicode_string(QString());
        bw.desc_key("FrFX");
        const bool stroke_grad = s.stroke_gradient_enabled;
        bw.u32(stroke_grad ? 17u : 10u);
        bw.desc_bool("enab", true);
        bw.desc_bool("present", true);
        bw.desc_bool("showInDialog", true);
        bw.desc_enum("Styl", "FStl", "OutF");
        bw.desc_enum("PntT", "FrFl", stroke_grad ? "GrFl" : "SClr");
        bw.desc_enum("Md  ", "BlnM", "Nrml");
        bw.desc_unit_float("Opct", "#Prc", 100.0);
        bw.desc_unit_float("Sz  ", "#Pxl", static_cast<double>(s.stroke_width));
        if (stroke_grad) {
            write_gradient_object(bw, "Grad", s.stroke_color, s.stroke_gradient_color);
            bw.desc_unit_float("Angl", "#Ang", normalize_ps_angle(-static_cast<double>(s.stroke_gradient_angle)));
            bw.desc_enum("Type", "GrdT", "Lnr ");
            bw.desc_bool("Rvrs", false);
            bw.desc_bool("Dthr", false);
            bw.desc_bool("Algn", true);
            bw.desc_unit_float("Scl ", "#Prc", 100.0);
            write_offset_point(bw, "Ofst");
        }
        else {
            bw.desc_rgb_color("Clr ", s.stroke_color);
        }
        bw.desc_bool("overprint", false);
    }

    return bw;
}

// ==========================================================
// Layer Representation & Image Preparation Helpers
// ==========================================================
struct PsdLayer {
    QString name;
    int32_t top = 0;
    int32_t left = 0;
    int32_t bottom = 0;
    int32_t right = 0;
    uint8_t opacity = 255;
    uint8_t flags = 0x08;
    std::vector<EncodedChannel> channels;
    ByteWriter extra_tagged_blocks;
};

void append_common_layer_blocks(ByteWriter& dst, const QString& name, uint32_t layer_id) {
    ByteWriter luni;
    luni.unicode_string(name, 4);
    dst.tagged_block("luni", luni);

    ByteWriter lyid;
    lyid.u32(layer_id);
    dst.tagged_block("lyid", lyid);
}

cv::Mat ensure_rgb_u8(const cv::Mat& img) {
    if (img.empty()) return {};
    cv::Mat out;
    if (img.channels() == 3 && img.depth() == CV_8U) {
        out = img.isContinuous() ? img : img.clone();
    }
    else if (img.channels() == 4 && img.depth() == CV_8U) {
        cv::cvtColor(img, out, cv::COLOR_RGBA2RGB);
    }
    else if (img.channels() == 1 && img.depth() == CV_8U) {
        cv::cvtColor(img, out, cv::COLOR_GRAY2RGB);
    }
    else {
        cv::Mat u8;
        img.convertTo(u8, CV_8U);
        return ensure_rgb_u8(u8);
    }
    return out;
}

cv::Mat ensure_mask_u8(const cv::Mat& mask, const cv::Mat& orig_rgb, const cv::Mat& clean_rgb) {
    if (!mask.empty() && mask.size() == orig_rgb.size()) {
        cv::Mat m;
        if (mask.channels() == 1 && mask.depth() == CV_8U) {
            m = mask.isContinuous() ? mask : mask.clone();
        }
        else if (mask.channels() >= 3) {
            cv::Mat u8;
            if (mask.depth() != CV_8U) mask.convertTo(u8, CV_8U);
            else u8 = mask;
            cv::cvtColor(u8, m, u8.channels() == 4 ? cv::COLOR_RGBA2GRAY : cv::COLOR_RGB2GRAY);
        }
        else if (mask.channels() == 2) {
            std::vector<cv::Mat> ch;
            cv::split(mask, ch);
            ch[0].convertTo(m, CV_8U);
        }
        else {
            mask.convertTo(m, CV_8U);
        }
        if (!m.empty() && cv::countNonZero(m) > 0) {
            return m;
        }
    }

    // Fallback: compute pixel diff |cleaned - original| > 1
    cv::Mat diff_mask(orig_rgb.rows, orig_rgb.cols, CV_8UC1, cv::Scalar(0));
    for (int y = 0; y < orig_rgb.rows; ++y) {
        const cv::Vec3b* o = orig_rgb.ptr<cv::Vec3b>(y);
        const cv::Vec3b* c = clean_rgb.ptr<cv::Vec3b>(y);
        uint8_t* dst = diff_mask.ptr<uint8_t>(y);
        for (int x = 0; x < orig_rgb.cols; ++x) {
            const int dr = std::abs(int(c[x][0]) - int(o[x][0]));
            const int dg = std::abs(int(c[x][1]) - int(o[x][1]));
            const int db = std::abs(int(c[x][2]) - int(o[x][2]));
            if (std::max({ dr, dg, db }) > 1) {
                dst[x] = 255;
            }
        }
    }
    return diff_mask;
}

PsdLayer build_opaque_base_layer(const QString& name, const cv::Mat& rgb, uint32_t layer_id) {
    PsdLayer layer;
    layer.name = name;
    layer.top = 0;
    layer.left = 0;
    layer.bottom = rgb.rows;
    layer.right = rgb.cols;
    layer.flags = 0x08;

    const int w = rgb.cols;
    const int h = rgb.rows;
    const size_t n = static_cast<size_t>(w) * static_cast<size_t>(h);
    // Include an all-255 alpha channel (compresses to tiny PackBits runs) so Photoshop
    // keeps the exact layer name `<base>` instead of locking/renaming it to "Background".
    std::vector<uint8_t> a(n, 255), r(n), g(n), b(n);
    for (int y = 0; y < h; ++y) {
        const cv::Vec3b* row = rgb.ptr<cv::Vec3b>(y);
        const size_t off = static_cast<size_t>(y) * static_cast<size_t>(w);
        for (int x = 0; x < w; ++x) {
            r[off + x] = row[x][0];
            g[off + x] = row[x][1];
            b[off + x] = row[x][2];
        }
    }

    layer.channels.push_back(encode_channel_rle(-1, a.data(), w, h));
    layer.channels.push_back(encode_channel_rle(0, r.data(), w, h));
    layer.channels.push_back(encode_channel_rle(1, g.data(), w, h));
    layer.channels.push_back(encode_channel_rle(2, b.data(), w, h));

    append_common_layer_blocks(layer.extra_tagged_blocks, name, layer_id);
    return layer;
}

PsdLayer build_masked_cleaned_layer(
    const QString& name,
    const cv::Mat& clean_rgb,
    const cv::Mat& mask_u8,
    uint32_t layer_id,
    cv::Mat& inout_merged_rgb)
{
    PsdLayer layer;
    layer.name = name;
    layer.flags = 0x08;

    const int H = clean_rgb.rows;
    const int W = clean_rgb.cols;
    int min_x = W, min_y = H, max_x = -1, max_y = -1;

    for (int y = 0; y < H; ++y) {
        const uint8_t* mp = mask_u8.ptr<uint8_t>(y);
        const cv::Vec3b* cp = clean_rgb.ptr<cv::Vec3b>(y);
        cv::Vec3b* dp = inout_merged_rgb.ptr<cv::Vec3b>(y);
        for (int x = 0; x < W; ++x) {
            const uint8_t a = mp[x];
            if (a == 0) continue;
            if (x < min_x) min_x = x;
            if (x > max_x) max_x = x;
            if (y < min_y) min_y = y;
            if (y > max_y) max_y = y;

            if (a == 255) {
                dp[x] = cp[x];
            }
            else {
                const float af = a / 255.0f;
                const float inv = 1.0f - af;
                dp[x][0] = static_cast<uint8_t>(std::round(cp[x][0] * af + dp[x][0] * inv));
                dp[x][1] = static_cast<uint8_t>(std::round(cp[x][1] * af + dp[x][1] * inv));
                dp[x][2] = static_cast<uint8_t>(std::round(cp[x][2] * af + dp[x][2] * inv));
            }
        }
    }

    if (max_x < min_x || max_y < min_y) {
        layer.top = layer.left = layer.bottom = layer.right = 0;
        layer.channels.push_back(encode_channel_rle(-1, nullptr, 0, 0));
        layer.channels.push_back(encode_channel_rle(0, nullptr, 0, 0));
        layer.channels.push_back(encode_channel_rle(1, nullptr, 0, 0));
        layer.channels.push_back(encode_channel_rle(2, nullptr, 0, 0));
    }
    else {
        layer.top = min_y;
        layer.left = min_x;
        layer.bottom = max_y + 1;
        layer.right = max_x + 1;
        const int bw = layer.right - layer.left;
        const int bh = layer.bottom - layer.top;
        const size_t n = static_cast<size_t>(bw) * static_cast<size_t>(bh);
        std::vector<uint8_t> a(n, 0), r(n, 0), g(n, 0), b(n, 0);

        for (int y = 0; y < bh; ++y) {
            const uint8_t* mp = mask_u8.ptr<uint8_t>(min_y + y) + min_x;
            const cv::Vec3b* cp = clean_rgb.ptr<cv::Vec3b>(min_y + y) + min_x;
            const size_t off = static_cast<size_t>(y) * static_cast<size_t>(bw);
            for (int x = 0; x < bw; ++x) {
                const uint8_t mv = mp[x];
                a[off + x] = mv;
                if (mv > 0) {
                    r[off + x] = cp[x][0];
                    g[off + x] = cp[x][1];
                    b[off + x] = cp[x][2];
                }
            }
        }

        layer.channels.push_back(encode_channel_rle(-1, a.data(), bw, bh));
        layer.channels.push_back(encode_channel_rle(0, r.data(), bw, bh));
        layer.channels.push_back(encode_channel_rle(1, g.data(), bw, bh));
        layer.channels.push_back(encode_channel_rle(2, b.data(), bw, bh));
    }

    append_common_layer_blocks(layer.extra_tagged_blocks, name, layer_id);
    return layer;
}

PsdLayer build_rgba_raster_layer(
    const QString& name,
    const cv::Mat& rgba,
    uint32_t layer_id,
    cv::Mat& inout_merged_rgb)
{
    PsdLayer layer;
    layer.name = name;
    layer.flags = 0x08;

    const int H = rgba.rows;
    const int W = rgba.cols;
    int min_x = W, min_y = H, max_x = -1, max_y = -1;

    for (int y = 0; y < H; ++y) {
        const cv::Vec4b* sp = rgba.ptr<cv::Vec4b>(y);
        cv::Vec3b* dp = inout_merged_rgb.ptr<cv::Vec3b>(y);
        for (int x = 0; x < W; ++x) {
            const uint8_t av = sp[x][3];
            if (av == 0) continue;
            if (x < min_x) min_x = x;
            if (x > max_x) max_x = x;
            if (y < min_y) min_y = y;
            if (y > max_y) max_y = y;
            const float af = av / 255.0f;
            const float inv = 1.0f - af;
            dp[x][0] = static_cast<uint8_t>(std::round(sp[x][0] * af + dp[x][0] * inv));
            dp[x][1] = static_cast<uint8_t>(std::round(sp[x][1] * af + dp[x][1] * inv));
            dp[x][2] = static_cast<uint8_t>(std::round(sp[x][2] * af + dp[x][2] * inv));
        }
    }

    if (max_x < min_x || max_y < min_y) {
        layer.top = layer.left = layer.bottom = layer.right = 0;
        layer.channels.push_back(encode_channel_rle(-1, nullptr, 0, 0));
        layer.channels.push_back(encode_channel_rle(0, nullptr, 0, 0));
        layer.channels.push_back(encode_channel_rle(1, nullptr, 0, 0));
        layer.channels.push_back(encode_channel_rle(2, nullptr, 0, 0));
    }
    else {
        layer.top = min_y;
        layer.left = min_x;
        layer.bottom = max_y + 1;
        layer.right = max_x + 1;
        const int bw = layer.right - layer.left;
        const int bh = layer.bottom - layer.top;
        const size_t n = static_cast<size_t>(bw) * static_cast<size_t>(bh);
        std::vector<uint8_t> a(n, 0), r(n, 0), g(n, 0), b(n, 0);

        for (int y = 0; y < bh; ++y) {
            const cv::Vec4b* sp = rgba.ptr<cv::Vec4b>(min_y + y) + min_x;
            const size_t off = static_cast<size_t>(y) * static_cast<size_t>(bw);
            for (int x = 0; x < bw; ++x) {
                a[off + x] = sp[x][3];
                r[off + x] = sp[x][0];
                g[off + x] = sp[x][1];
                b[off + x] = sp[x][2];
            }
        }
        layer.channels.push_back(encode_channel_rle(-1, a.data(), bw, bh));
        layer.channels.push_back(encode_channel_rle(0, r.data(), bw, bh));
        layer.channels.push_back(encode_channel_rle(1, g.data(), bw, bh));
        layer.channels.push_back(encode_channel_rle(2, b.data(), bw, bh));
    }

    append_common_layer_blocks(layer.extra_tagged_blocks, name, layer_id);
    return layer;
}

bool build_editable_text_layer(
    const BubbleItem& item,
    int page_w,
    int page_h,
    uint32_t layer_id,
    int32_t text_index,
    cv::Mat& inout_merged_rgb,
    PsdLayer& out_layer,
    TextStorySpec& out_story)
{
    if (!item.visible || item.region_class == RegionClass::Watermark) return false;
    const QString display = item.display_text().trimmed();
    if (display.isEmpty()) return false;

    const text_shaper::ShapedLayout lay = text_shaper::layout_item(item);
    if (lay.lines.isEmpty()) return false;

    const bool rtl = text_shaper::is_rtl_text(display);
    const bool has_fx = has_any_layer_effect(item.style);

    // Clean preview layer name: "#1 <first 24 chars>"
    QString preview = display;
    preview.replace('\r', ' ');
    preview.replace('\n', ' ');
    preview = preview.simplified();
    if (preview.size() > 24) preview = preview.left(24).trimmed();
    const QString layer_name = QString("#%1 %2").arg(item.order_index).arg(preview);

    const int effect_pad = std::max(48,
        (item.style.stroke_enabled ? item.style.stroke_width * 3 : 0)
        + (item.style.glow_enabled ? item.style.glow_size * 4 : 0)
        + (item.style.shadow_enabled ? (item.style.shadow_distance + item.style.shadow_blur * 3) : 0)
        + 32);
    const int rot_pad = (std::abs(item.style.tilt_deg) > 0.5)
        ? static_cast<int>(std::ceil(std::hypot(item.rect.width(), item.rect.height()) * 0.5))
        : 0;
    const int pad = effect_pad + rot_pad;

    const int roi_x0 = std::clamp(static_cast<int>(std::floor(item.rect.left())) - pad, 0, page_w);
    const int roi_y0 = std::clamp(static_cast<int>(std::floor(item.rect.top())) - pad, 0, page_h);
    const int roi_x1 = std::clamp(static_cast<int>(std::ceil(item.rect.right())) + pad, 0, page_w);
    const int roi_y1 = std::clamp(static_cast<int>(std::ceil(item.rect.bottom())) + pad, 0, page_h);
    const int roi_w = roi_x1 - roi_x0;
    const int roi_h = roi_y1 - roi_y0;

    out_layer = PsdLayer();
    out_layer.name = layer_name;
    out_layer.flags = has_fx ? 0x28 : 0x08;

    auto encode_patch_into_layer = [&](const QImage& patch) {
        int min_x = roi_w, min_y = roi_h, max_x = -1, max_y = -1;
        for (int y = 0; y < roi_h; ++y) {
            const uint8_t* sp = patch.constScanLine(y);
            for (int x = 0; x < roi_w; ++x) {
                if (sp[x * 4 + 3] == 0) continue;
                if (x < min_x) min_x = x;
                if (x > max_x) max_x = x;
                if (y < min_y) min_y = y;
                if (y > max_y) max_y = y;
            }
        }
        if (max_x < min_x || max_y < min_y) return;

        out_layer.top    = roi_y0 + min_y;
        out_layer.left   = roi_x0 + min_x;
        out_layer.bottom = roi_y0 + max_y + 1;
        out_layer.right  = roi_x0 + max_x + 1;

        const int bw = out_layer.right - out_layer.left;
        const int bh = out_layer.bottom - out_layer.top;
        const size_t n = static_cast<size_t>(bw) * static_cast<size_t>(bh);
        std::vector<uint8_t> a(n, 0), r(n, 0), g(n, 0), b(n, 0);

        for (int y = 0; y < bh; ++y) {
            const uint8_t* sp = patch.constScanLine(min_y + y) + static_cast<size_t>(min_x) * 4;
            const size_t off = static_cast<size_t>(y) * static_cast<size_t>(bw);
            for (int x = 0; x < bw; ++x) {
                r[off + x] = sp[x * 4 + 0];
                g[off + x] = sp[x * 4 + 1];
                b[off + x] = sp[x * 4 + 2];
                a[off + x] = sp[x * 4 + 3];
            }
        }
        out_layer.channels.push_back(encode_channel_rle(-1, a.data(), bw, bh));
        out_layer.channels.push_back(encode_channel_rle(0, r.data(), bw, bh));
        out_layer.channels.push_back(encode_channel_rle(1, g.data(), bw, bh));
        out_layer.channels.push_back(encode_channel_rle(2, b.data(), bw, bh));
    };

    if (roi_w > 0 && roi_h > 0) {
        // 1. Render FULL styled item into merged composite so thumbnails/viewers show all effects.
        QImage styled_patch(roi_w, roi_h, QImage::Format_RGBA8888);
        styled_patch.fill(Qt::transparent);
        {
            QPainter painter(&styled_patch);
            painter.setRenderHint(QPainter::Antialiasing, true);
            painter.translate(-roi_x0, -roi_y0);
            text_shaper::paint_item(painter, item);
            painter.end();
        }
        for (int y = 0; y < roi_h; ++y) {
            const uint8_t* sp = styled_patch.constScanLine(y);
            cv::Vec3b* dp = inout_merged_rgb.ptr<cv::Vec3b>(roi_y0 + y) + roi_x0;
            for (int x = 0; x < roi_w; ++x) {
                const uint8_t av = sp[x * 4 + 3];
                if (av == 0) continue;
                const float af = av / 255.0f;
                const float inv = 1.0f - af;
                dp[x][0] = static_cast<uint8_t>(std::round(sp[x * 4 + 0] * af + dp[x][0] * inv));
                dp[x][1] = static_cast<uint8_t>(std::round(sp[x * 4 + 1] * af + dp[x][1] * inv));
                dp[x][2] = static_cast<uint8_t>(std::round(sp[x * 4 + 2] * af + dp[x][2] * inv));
            }
        }

        // 2. For the Type layer's own pixel channels: when live `lfx2` effects are attached,
        //    render ONLY the unstyled base glyphs so Photoshop applies live Stroke/Glow/Shadow/
        //    Gradient cleanly on top without double-stroking or double-shadowing!
        if (has_fx) {
            BubbleItem plain_item = item;
            plain_item.style.stroke_enabled = false;
            plain_item.style.glow_enabled = false;
            plain_item.style.shadow_enabled = false;
            plain_item.style.gradient_enabled = false;

            QImage plain_patch(roi_w, roi_h, QImage::Format_RGBA8888);
            plain_patch.fill(Qt::transparent);
            {
                QPainter painter(&plain_patch);
                painter.setRenderHint(QPainter::Antialiasing, true);
                painter.translate(-roi_x0, -roi_y0);
                text_shaper::paint_item(painter, plain_item);
                painter.end();
            }
            encode_patch_into_layer(plain_patch);
        }
        else {
            encode_patch_into_layer(styled_patch);
        }
    }

    if (out_layer.channels.empty()) {
        out_layer.top = out_layer.left = out_layer.bottom = out_layer.right = 0;
        out_layer.channels.push_back(encode_channel_rle(-1, nullptr, 0, 0));
        out_layer.channels.push_back(encode_channel_rle(0, nullptr, 0, 0));
        out_layer.channels.push_back(encode_channel_rle(1, nullptr, 0, 0));
        out_layer.channels.push_back(encode_channel_rle(2, nullptr, 0, 0));
    }

    // Tagged Blocks in native Photoshop order: optional lfx2, TySh, luni, lyid
    if (has_fx) {
        const ByteWriter lfx2 = build_lfx2_block(item.style);
        out_layer.extra_tagged_blocks.tagged_block("lfx2", lfx2);
    }

    const ByteWriter tysh = build_tysh_block(item, lay, text_index, rtl, out_story);
    out_layer.extra_tagged_blocks.tagged_block("TySh", tysh);

    append_common_layer_blocks(out_layer.extra_tagged_blocks, layer_name, layer_id);
    return true;
}

// ==========================================================
// Full 8BPS PSD Document Assembly
// ==========================================================
bool write_psd_document(
    const QString& save_path,
    int width,
    int height,
    const std::vector<PsdLayer>& layers,
    const std::vector<TextStorySpec>& text_stories,
    const cv::Mat& merged_rgb)
{
    if (width <= 0 || height <= 0 || width > 30000 || height > 30000) {
        LOG_ERROR(QString("Cannot export standard PSD: dimensions %1x%2 exceed 8BPS limit (30000x30000).")
                      .arg(width).arg(height));
        return false;
    }

    ByteWriter doc;

    // 1. File Header Section (26 bytes)
    doc.tag4("8BPS");
    doc.u16(1);                           // PSD version 1
    for (int i = 0; i < 6; ++i) doc.u8(0); // Reserved
    doc.u16(3);                           // 3 base channels (R, G, B)
    doc.u32(static_cast<uint32_t>(height));
    doc.u32(static_cast<uint32_t>(width));
    doc.u16(8);                           // 8 bits per channel
    doc.u16(3);                           // RGB color mode

    // 2. Color Mode Data Section (4 bytes)
    doc.u32(0);

    // 3. Image Resources Section (8BIM 0x03ED ResolutionInfo @ 72 DPI)
    ByteWriter img_res;
    img_res.tag4("8BIM");
    img_res.u16(0x03ED); // ResolutionInfo
    img_res.u16(0);      // Empty Pascal string padded to 2 bytes
    img_res.u32(16);     // Payload length
    img_res.u32(72u << 16); // hRes 72.0 (16.16 fixed)
    img_res.u16(1);         // hResUnit = pixels/inch
    img_res.u16(1);         // widthUnit = inches
    img_res.u32(72u << 16); // vRes 72.0 (16.16 fixed)
    img_res.u16(1);         // vResUnit = pixels/inch
    img_res.u16(1);         // heightUnit = inches

    doc.u32(static_cast<uint32_t>(img_res.size()));
    doc.raw(img_res.data());

    // 4. Layer and Mask Information Section
    ByteWriter layer_info;
    layer_info.i16(static_cast<int16_t>(layers.size()));

    // Standard 40-byte default Photoshop layer blending ranges (Gray + R + G + B + composite)
    static const uint8_t kDefaultBlendRanges[40] = {
        0x00, 0x00, 0xFF, 0xFF, 0x00, 0x00, 0xFF, 0xFF,
        0x00, 0x00, 0xFF, 0xFF, 0x00, 0x00, 0xFF, 0xFF,
        0x00, 0x00, 0xFF, 0xFF, 0x00, 0x00, 0xFF, 0xFF,
        0x00, 0x00, 0xFF, 0xFF, 0x00, 0x00, 0xFF, 0xFF,
        0x00, 0x00, 0xFF, 0xFF, 0x00, 0x00, 0xFF, 0xFF
    };

    // 4a. Layer Records
    for (const PsdLayer& layer : layers) {
        layer_info.i32(layer.top);
        layer_info.i32(layer.left);
        layer_info.i32(layer.bottom);
        layer_info.i32(layer.right);
        layer_info.u16(static_cast<uint16_t>(layer.channels.size()));

        for (const EncodedChannel& ch : layer.channels) {
            layer_info.i16(ch.channel_id);
            layer_info.u32(static_cast<uint32_t>(ch.data.size()));
        }

        layer_info.tag4("8BIM");
        layer_info.tag4("norm");
        layer_info.u8(layer.opacity);
        layer_info.u8(0);           // clipping = base
        layer_info.u8(layer.flags); // flags = visible (0x08 normal, 0x28 w/ effects)
        layer_info.u8(0);           // filler

        ByteWriter extra;
        extra.u32(0); // Layer mask data length = 0
        extra.u32(sizeof(kDefaultBlendRanges));
        extra.raw(kDefaultBlendRanges, sizeof(kDefaultBlendRanges));
        extra.pascal_string(layer.name, 4); // Pascal name padded to multiple of 4 bytes
        extra.raw(layer.extra_tagged_blocks.data());

        layer_info.u32(static_cast<uint32_t>(extra.size()));
        layer_info.raw(extra.data());
    }

    // 4b. Channel Image Data
    for (const PsdLayer& layer : layers) {
        for (const EncodedChannel& ch : layer.channels) {
            layer_info.raw(ch.data);
        }
    }

    // Pad Layer Info section body to a multiple of 4 bytes
    layer_info.pad_to(4);

    ByteWriter layer_and_mask;
    layer_and_mask.u32(static_cast<uint32_t>(layer_info.size()));
    layer_and_mask.raw(layer_info.data());
    layer_and_mask.u32(0); // Global layer mask info length = 0

    // 4c. Global Additional Layer Info: ATE v7 `Txt2` block (eliminates text update dialogs/badges)
    const QByteArray txt2 = build_txt2_block(text_stories);
    if (!txt2.isEmpty()) {
        layer_and_mask.global_tagged_block("Txt2", txt2);
    }

    doc.u32(static_cast<uint32_t>(layer_and_mask.size()));
    doc.raw(layer_and_mask.data());

    // 5. Merged Image Data Section (Compression = 1, RLE PackBits for R, G, B planes)
    const size_t n = static_cast<size_t>(width) * static_cast<size_t>(height);
    std::vector<uint8_t> planes[3];
    for (int c = 0; c < 3; ++c) planes[c].resize(n);
    for (int y = 0; y < height; ++y) {
        const cv::Vec3b* row = merged_rgb.ptr<cv::Vec3b>(y);
        const size_t off = static_cast<size_t>(y) * static_cast<size_t>(width);
        for (int x = 0; x < width; ++x) {
            planes[0][off + x] = row[x][0];
            planes[1][off + x] = row[x][1];
            planes[2][off + x] = row[x][2];
        }
    }

    std::vector<uint16_t> merged_counts(static_cast<size_t>(height) * 3, 0);
    std::vector<uint8_t> merged_rle;
    merged_rle.reserve(n);

    for (int c = 0; c < 3; ++c) {
        for (int y = 0; y < height; ++y) {
            const size_t before = merged_rle.size();
            packbits_encode_row(
                planes[c].data() + static_cast<size_t>(y) * static_cast<size_t>(width),
                width,
                merged_rle);
            merged_counts[static_cast<size_t>(c) * static_cast<size_t>(height) + static_cast<size_t>(y)] =
                static_cast<uint16_t>(merged_rle.size() - before);
        }
    }

    doc.u16(1); // RLE PackBits
    for (uint16_t rc : merged_counts) doc.u16(rc);
    doc.raw(merged_rle);

    QSaveFile file(save_path);
    if (!file.open(QIODevice::WriteOnly)) {
        LOG_ERROR(QString("Cannot open PSD path for writing: %1").arg(save_path));
        return false;
    }
    const qint64 written = file.write(
        reinterpret_cast<const char*>(doc.data().data()),
        static_cast<qint64>(doc.size()));
    if (written != static_cast<qint64>(doc.size()) || !file.commit()) {
        LOG_ERROR(QString("Short or failed atomic write while saving PSD: %1").arg(save_path));
        return false;
    }

    LOG_INFO(QString("Wrote native editable %1-layer PSD (%2 bytes): %3")
                 .arg(layers.size()).arg(doc.size()).arg(save_path));
    return true;
}

QString base_layer_name(const QString& save_path) {
    QString base = QFileInfo(save_path).completeBaseName();
    if (base.endsWith("_cleaned", Qt::CaseInsensitive)) base.chop(8);
    if (base.isEmpty()) base = QStringLiteral("page");
    return base;
}

} // namespace

bool psd_exporter::save_layered_psd(
    const QString& save_path,
    const cv::Mat& original_img_rgb,
    const cv::Mat& cleaned_img_rgb,
    const cv::Mat& cleaning_mask_u8,
    const QVector<BubbleItem>& text_items)
{
    if (original_img_rgb.empty() || cleaned_img_rgb.empty()) {
        LOG_ERROR("Cannot export PSD: One or both input images are empty.");
        return false;
    }
    if (original_img_rgb.size() != cleaned_img_rgb.size()) {
        LOG_ERROR("Cannot export PSD: Original and Cleaned images have different dimensions.");
        return false;
    }

    const cv::Mat orig_rgb = ensure_rgb_u8(original_img_rgb);
    const cv::Mat clean_rgb = ensure_rgb_u8(cleaned_img_rgb);
    const cv::Mat mask_u8 = ensure_mask_u8(cleaning_mask_u8, orig_rgb, clean_rgb);
    const QString base = base_layer_name(save_path);

    cv::Mat merged_rgb = orig_rgb.clone();
    std::vector<PsdLayer> layers;
    std::vector<TextStorySpec> text_stories;
    layers.reserve(2 + static_cast<size_t>(text_items.size()));
    text_stories.reserve(static_cast<size_t>(text_items.size()));

    uint32_t next_layer_id = 2;

    // Layer 1 (bottom): Original raw scan (opaque RGBA, preserves exact layer name)
    layers.push_back(build_opaque_base_layer(base, orig_rgb, next_layer_id++));

    // Layer 2 (middle): Cleaned patch ONLY inside cleaning_mask_u8 (alpha=0 outside mask)
    layers.push_back(build_masked_cleaned_layer("C_" + base, clean_rgb, mask_u8, next_layer_id++, merged_rgb));

    // Layers 3..N (top): Native Editable Photoshop Type Layers + ATE v7 Txt2 stories
    for (const BubbleItem& item : text_items) {
        PsdLayer text_layer;
        TextStorySpec story;
        const int32_t story_idx = static_cast<int32_t>(text_stories.size());
        if (build_editable_text_layer(
                item, orig_rgb.cols, orig_rgb.rows, next_layer_id, story_idx,
                merged_rgb, text_layer, story)) {
            ++next_layer_id;
            layers.push_back(std::move(text_layer));
            text_stories.push_back(std::move(story));
        }
    }

    return write_psd_document(save_path, orig_rgb.cols, orig_rgb.rows, layers, text_stories, merged_rgb);
}

bool psd_exporter::save_layered_psd(
    const QString& save_path,
    const cv::Mat& original_img_rgb,
    const cv::Mat& cleaned_img_rgb,
    const cv::Mat& text_layer_rgba)
{
    if (original_img_rgb.empty() || cleaned_img_rgb.empty()) {
        LOG_ERROR("Cannot export PSD: One or both input images are empty.");
        return false;
    }
    if (original_img_rgb.size() != cleaned_img_rgb.size()) {
        LOG_ERROR("Cannot export PSD: Original and Cleaned images have different dimensions.");
        return false;
    }

    const cv::Mat orig_rgb = ensure_rgb_u8(original_img_rgb);
    const cv::Mat clean_rgb = ensure_rgb_u8(cleaned_img_rgb);
    const cv::Mat diff_mask = ensure_mask_u8(cv::Mat(), orig_rgb, clean_rgb);
    const QString base = base_layer_name(save_path);

    cv::Mat merged_rgb = orig_rgb.clone();
    std::vector<PsdLayer> layers;
    layers.reserve(3);

    uint32_t next_layer_id = 2;
    layers.push_back(build_opaque_base_layer(base, orig_rgb, next_layer_id++));
    layers.push_back(build_masked_cleaned_layer("C_" + base, clean_rgb, diff_mask, next_layer_id++, merged_rgb));

    if (!text_layer_rgba.empty()
        && text_layer_rgba.size() == clean_rgb.size()
        && text_layer_rgba.channels() == 4) {
        cv::Mat text_cont = text_layer_rgba.isContinuous() ? text_layer_rgba : text_layer_rgba.clone();
        layers.push_back(build_rgba_raster_layer("T_" + base, text_cont, next_layer_id++, merged_rgb));
    }

    return write_psd_document(save_path, orig_rgb.cols, orig_rgb.rows, layers, {}, merged_rgb);
}
