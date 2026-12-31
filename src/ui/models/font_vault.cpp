#include "font_vault.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QJsonArray>
#include <QJsonDocument>
#include <QThread>

#include <algorithm>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace {

QString normalize_font_key(const QString& s) {
    QString out;
    out.reserve(s.size());
    for (QChar ch : s) {
        if (ch.isLetterOrNumber()) {
            out.append(ch.toLower());
        }
    }
    return out;
}

QString strip_style_suffix(QString norm) {
    // Iteratively strip trailing weight/style/distribution tokens that Windows
    // DirectWrite or scanlation font packs often append to family names.
    static const QStringList kSuffixes = {
        "regular", "normal", "norm", "bold", "italic", "oblique",
        "light", "lt", "medium", "med", "md", "semibold", "demibold",
        "black", "heavy", "extralight", "extrabold", "thin",
        "beta", "demo", "solid", "free", "font"
    };
    bool stripped = true;
    while (stripped && norm.size() > 4) {
        stripped = false;
        for (const QString& suf : kSuffixes) {
            if (norm.endsWith(suf) && norm.size() > suf.size() + 3) {
                norm.chop(suf.size());
                stripped = true;
                break;
            }
        }
    }
    return norm;
}

QString strip_registry_font_type(QString name) {
    name = name.trimmed();
    static const QStringList kTags = {
        " (TrueType)", " (OpenType)", " (All res)", " (VGA res)"
    };
    for (const QString& tag : kTags) {
        if (name.endsWith(tag, Qt::CaseInsensitive)) {
            name.chop(tag.size());
            break;
        }
    }
    return name.trimmed();
}

QVector<BubbleStyleClass> parse_classes_array(const QJsonArray& arr) {
    QVector<BubbleStyleClass> loaded;
    for (const QJsonValue& v : arr) {
        const QJsonObject o = v.toObject();
        BubbleStyleClass c;
        c.id = o["id"].toString().trimmed();
        c.name = o["name"].toString().trimmed();
        c.description = o["description"].toString();
        c.default_shape = static_cast<TextShapeMode>(o["shape"].toInt(static_cast<int>(TextShapeMode::Diamond)));
        c.badge_color = QColor(o["badge_color"].toString("#4B83D4"));
        c.uppercase = o["uppercase"].toBool(true);
        c.bold = o["bold"].toBool(false);
        c.italic = o["italic"].toBool(false);
        for (const QJsonValue& fv : o["fonts"].toArray()) {
            const QString fam = fv.toString().trimmed();
            if (!fam.isEmpty()) c.fonts << fam;
        }
        if (!c.id.isEmpty() && !c.name.isEmpty()) loaded.push_back(std::move(c));
    }
    return loaded;
}

} // namespace

font_vault& font_vault::instance() {
    static font_vault inst;
    return inst;
}

font_vault::font_vault() {
    seed_defaults();
}

void font_vault::init(const QString& config_dir) {
    m_path = QDir(config_dir).filePath("font_vault.json");
    load();
}

QString font_vault::canonical_class_id(const QString& id) {
    const QString low = id.trimmed().toLower();
    if (low == "regular") return "speech";
    if (low == "radio") return "electronic";
    if (low == "scream" || low == "monsters") return "monster";
    if (low == "bloody") return "blood";
    if (low == "handwritten") return "paper";
    if (low == "whisper") return "sad";
    if (low == "floating") return "free_text";
    if (low == "sign" || low == "title") return "titles";
    if (low == "joy") return "comedy";
    if (low == "thoughts" || low == "flashback" || low == "telepathy") return "thought";
    if (low == "narrator" || low == "monologue") return "narration";
    if (low == "skills") return "system";
    if (low == "threat" || low == "malice") return "shout";
    return low;
}

QVector<BubbleStyleClass> font_vault::build_default_classes_for(const QString& lang_code) {
    const bool is_ar = (lang_code.trimmed().toLower() == "ar");
    const bool upper_default = !is_ar;

    if (is_ar) {
        // Real Arabic manga scanlation font sets from assets/fonts/arabic fonts.txt
        // bundled directly inside assets/fonts/ (clean, Unicode + OpenType GSUB validated),
        // followed by clean readable Arabic fallbacks (Cairo, Tajawal, Amiri, etc.).
        return {
            { "speech", "Standard Speech", "Dialogue inside standard speech bubbles",
              TextShapeMode::Diamond, QColor("#4B83D4"),
              { "Hayah", "El Messiri", "Elmessiri", "Al-Mujahed Free 2", "Al-Hadith2",
                "Cairo", "Tajawal", "Cocon Next Arabic", "Almarai",
                "Sakkal Majalla", "Adobe Arabic", "Simplified Arabic", "Tahoma" },
              false, false, false },

            { "shout", "Shout / Burst", "Spiky or high-impact dialogue bubbles",
              TextShapeMode::Diamond, QColor("#B96B77"),
              { "Kharabeesh Font", "boahmed alhour", "Boahmed Alhour",
                "Mj_Joude", "MCS Modern SU norm", "Abuhmeda -f2",
                "Lalezar", "Changa", "Alexandria", "Lava Arabic",
                "Cocon Next Arabic", "Tahoma" },
              false, false, false },

            { "narration", "Narration Box", "Rectangular narrator captions and boxes",
              TextShapeMode::Rectangle, QColor("#B98B4E"),
              { "Hacen Tunisia", "hacen tunisia", "Hacen Tunisia Lt", "Hacen Tunisia Bd",
                "Amiri", "Noto Naskh Arabic", "Markazi Text",
                "Adobe Arabic", "Traditional Arabic", "Sakkal Majalla",
                "Cocon Next Arabic", "Tahoma" },
              false, false, false },

            { "sfx", "Sound Effect (SFX)", "Onomatopoeia and high-impact sound effects",
              TextShapeMode::Free, QColor("#C95D63"),
              { "Blabeloo MagdySoliman", "Blabeloo  MagdySoliman", "blabeloo magdysoliman",
                "Lava Arabic", "LavaArabic", "aref_ graffiti",
                "Lalezar", "Changa", "Cocon Next Arabic", "Tahoma" },
              false, false, false },

            { "electronic", "Phone / Digital", "Electronic voices, screens, and broadcasts",
              TextShapeMode::Diamond, QColor("#539491"),
              { "Boahmed AlHarf", "ae_Sharjah", "ae_Tarablus",
                "Reem Kufi", "Noto Kufi Arabic", "Cairo",
                "Cocon Next Arabic", "Simplified Arabic", "Tahoma" },
              false, false, false },

            { "comedy", "Cheery / Joy", "Lighthearted banter, joy, and comedic reactions",
              TextShapeMode::Diamond, QColor("#A8738E"),
              { "Mj_wafi", "Rosemary", "Marshmallow",
                "Baloo Bhaijaan 2", "Lemonada", "Jozoor Font",
                "Cocon Next Arabic", "Sakkal Majalla", "Tahoma" },
              false, false, false },

            { "monster", "Monster / Jagged", "Monstrous, demonic, or jagged speech frames",
              TextShapeMode::Diamond, QColor("#C26060"),
              { "Ara Hala Bo She'sha", "FF Bouya Messy", "FF Bouya Normal",
                "Lava Arabic", "aref_ graffiti", "Lalezar",
                "Adobe Arabic", "Tahoma" },
              false, false, false },

            { "blood", "Blood / Horror", "Visceral horror, dark aura, and bloody lettering",
              TextShapeMode::Diamond, QColor("#9E2A2B"),
              { "FF Bouya Messy", "Ff bouya messy", "FF Bouya Normal", "Ff bouya normal",
                "FF Bouya", "Ara Hala Bo She'sha", "Lava Arabic",
                "Adobe Arabic", "Tahoma" },
              false, false, false },

            { "paper", "Handwritten / Paper", "Letters, diaries, parchment, and notes",
              TextShapeMode::Free, QColor("#B9954E"),
              { "Cocon Next Arabic", "Cocon® Next Arabic", "CoconNextArabic",
                "Aref Ruqaa", "Harmattan", "Lateef",
                "Traditional Arabic", "Sakkal Majalla", "Tahoma" },
              false, false, false },

            { "sad", "Tremble / Sad", "Quiet, trembling, whispered, or sorrowful dialogue",
              TextShapeMode::Diamond, QColor("#7E8794"),
              { "Aref_Menna", "aref_manna", "bader_al yadawi",
                "Harmattan", "Amiri", "Tajawal",
                "Sakkal Majalla", "Cocon Next Arabic", "Adobe Arabic",
                "Simplified Arabic", "Tahoma" },
              false, false, false },

            { "side_dia", "Small / Side Text", "Small side dialogue, mutters, and asides",
              TextShapeMode::Free, QColor("#6D98A8"),
              { "Jozoor Font", "Ara Jozoor", "jozoor",
                "HSN sadiyah", "Hacen Beirut Poster", "HS Dream",
                "Readex Pro", "Almarai", "Tajawal",
                "Cocon Next Arabic", "Sakkal Majalla", "Simplified Arabic", "Tahoma" },
              false, false, false },

            { "free_text", "Free Text / Off-Bubble", "Unbordered dialogue floating over artwork",
              TextShapeMode::Free, QColor("#8E7AA8"),
              { "Abdo Free", "Abdo Free Bold", "djadli_Tachkili", "bader_al yadawi", "AZ Topaz",
                "Cairo", "Baloo Bhaijaan 2", "Almarai",
                "Cocon Next Arabic", "Simplified Arabic", "Tahoma" },
              false, false, false },

            { "thought", "Thought Bubble", "Internal monologue inside thought bubbles",
              TextShapeMode::Diamond, QColor("#7C7EB5"),
              { "Hacen Sahara Darker", "Hacen Sahara TX", "Hacen Sahara", "ae_AlHor",
                "Lateef", "Amiri", "El Messiri",
                "Sakkal Majalla", "Cocon Next Arabic", "Adobe Arabic",
                "Traditional Arabic", "Tahoma" },
              false, false, false },

            { "special", "Special / Fancy", "Decorative, stylized, and special display speech",
              TextShapeMode::Diamond, QColor("#9D6FB8"),
              { "ae_Rehan", "Asmaa Font", "GE MB Fares Medium", "GE MB Fares", "AL-Gemah-Alhoda",
                "Blabeloo MagdySoliman", "Blabeloo  MagdySoliman",
                "Al-Homam", "HSN Layan", "AL-Gemah-King", "Ala Typoo",
                "Andalus", "A Sane Jaleh", "Ara Asmaa Beltajie",
                "Aref Ruqaa", "Lava Arabic", "Tahoma" },
              false, false, false },

            { "elegant", "Elegant / Ornate", "Graceful, royal, and calligraphic lettering",
              TextShapeMode::Diamond, QColor("#A8845B"),
              { "Afsaneh Font", "Afsaneh", "ae_Sindibad", "AGA Sindibad Regular",
                "Lava Arabic", "LavaArabic", "aref_ graffiti", "aref graffiti",
                "A Farzian 2", "ARA-KORDI", "Persian-Sooreh",
                "Reem Kufi Fun", "Amiri", "Aref Ruqaa",
                "Traditional Arabic", "Tahoma" },
              false, false, false },

            { "titles", "Titles / Signs", "Chapter titles, banners, signs, and storefronts",
              TextShapeMode::Rectangle, QColor("#B98354"),
              { "Questv1", "Hacen Digital Arabia", "Hacen Extender Md", "Hacen Extender Bd",
                "Motken K Farnaz", "Israr-Syria", "Lava Arabic",
                "Reem Kufi", "Lalezar", "Changa",
                "Cocon Next Arabic", "Tahoma" },
              false, false, false },

            { "system", "System / UI", "Status windows, quests, skills, and interface panels",
              TextShapeMode::Rectangle, QColor("#4A929C"),
              { "beIN Normal", "Hacen Tunisia Bd", "beIN Black", "Hacen Tunisia",
                "Hacen Samra Lt", "Hacen Samra", "Hacen Beirut Poster", "HS Dream",
                "Noto Kufi Arabic", "Readex Pro", "Cairo",
                "Cocon Next Arabic", "Simplified Arabic", "Tahoma" },
              false, false, false }
        };
    }

    // Real LTR scanlation fonts (English / Spanish / Western comics & manga)
    // Commercial/custom scanlation fonts come first, followed immediately by our real bundled
    // open-license scanlation .ttf fonts in assets/fonts/ so every class resolves to a real font.
    return {
        { "speech", "Standard Speech", "Dialogue inside standard speech bubbles",
          TextShapeMode::Diamond, QColor("#4B83D4"),
          { "Might Makes Right BB", "Back Issues BB", "CCVictorySpeech", "CCRichardStarkings",
            "CCMightyMouth", "CCMildMannered", "CCJoeKubert", "CCMeanwhile", "CCChatterbox",
            "Clementine", "Spinner Rack Pro", "CC Ask For Mercy", "CC ReadyForAnything",
            "Laffayette Comic Pro", "CCWildWords",
            "Comic Neue", "Comic Relief", "Balsamiq Sans", "Patrick Hand", "Pangolin" },
          upper_default, true, false },

        { "shout", "Shout / Burst", "Spiky or high-impact dialogue bubbles",
          TextShapeMode::Diamond, QColor("#B96B77"),
          { "CCMoritat", "SS Spicy Noodles", "BlambasticaltBB", "CCSezWho",
            "Beatdown Alts BB", "Zap Raygun V2.0", "CCFontropolis", "Rooftop Run", "CCShoutOut",
            "Bangers", "Permanent Marker", "Rubik Mono One" },
          upper_default, true, false },

        { "narration", "Narration Box", "Rectangular narrator captions and boxes",
          TextShapeMode::Rectangle, QColor("#B98B4E"),
          { "CCMarianChurchland", "SS Rosehip", "CCTallTales", "CC Tall Tales",
            "CCWildButNotCrazy", "CCSamaritanTall", "Komika Text", "CCYadaYadaYada",
            "Norb Cobalt", "CCLegendaryLegerdemain", "GiantSizedSpectacular",
            "BottleRocket", "CCComicCrazy",
            "Barlow Condensed", "Oswald", "Cormorant Garamond" },
          false, false, false },

        { "sfx", "Sound Effect (SFX)", "Onomatopoeia and impact lettering",
          TextShapeMode::Free, QColor("#C95D63"),
          { "Komika Slick", "Scriptorama Markdown", "FightToTheFinishBB", "Display Patrol",
            "The 27 Club", "DK Downward Fall", "Dreamlist", "CDX Starstreak",
            "Bungee", "Black Ops One", "Rampart One", "Bangers" },
          upper_default, true, false },

        { "electronic", "Phone / Digital", "Electronic voices, phones, and broadcasts",
          TextShapeMode::Diamond, QColor("#539491"),
          { "CCCodeMonkey", "Built Tilting", "MechEffects One BB", "BankGothic",
            "Orbitron", "Share Tech Mono", "Chakra Petch", "Agency FB" },
          upper_default, false, false },

        { "comedy", "Cheery / Joy", "Lighthearted banter, joy, and comedic reactions",
          TextShapeMode::Diamond, QColor("#A8738E"),
          { "CCJimLee", "CCKissAndTell", "MyWriting", "CCAdamKubert", "CCJoeMad", "Dreamlist",
            "Fredoka", "Chewy", "Luckiest Guy" },
          false, false, false },

        { "monster", "Monster / Jagged", "Monstrous, demonic, or jagged speech frames",
          TextShapeMode::Diamond, QColor("#C26060"),
          { "HappyGoHeungB", "More Or Less", "SpaceThink", "MADE Soulmaze Brush",
            "Rustix", "JS Arirang Ppuri", "YiSunShin", "YDWINTER",
            "Creepster", "Metal Mania", "Nosifer" },
          upper_default, true, false },

        { "blood", "Blood / Horror", "Visceral horror, sinister aura, and bloody lettering",
          TextShapeMode::Diamond, QColor("#9E2A2B"),
          { "Mark of the Beast", "Monster Mash", "Protest Paint", "Aggressive Angry Baby Killer",
            "Gothic Flames", "CCShoutOut",
            "Eater", "Butcherman", "Nosifer" },
          upper_default, true, false },

        { "paper", "Handwritten / Paper", "Letters, diaries, notes, and handwriting",
          TextShapeMode::Free, QColor("#B9954E"),
          { "Amateur Comic", "Gilles' Comic Handwriting", "Maxine Script",
            "Irrep", "Janitor", "Cartoonist Hand",
            "Caveat", "Kalam", "Indie Flower" },
          false, false, false },

        { "sad", "Tremble / Sad", "Quiet, trembling, whispered, or sorrowful dialogue",
          TextShapeMode::Diamond, QColor("#7E8794"),
          { "CCDanPanosian Light", "Rockwild", "Hangover Monday", "CCPascualFerry",
            "Adam Warren Pro", "Augie", "Another", "FoldAndStaple BB",
            "Shadows Into Light", "Reenie Beanie", "Covered By Your Grace" },
          false, false, true },

        { "side_dia", "Small / Side Text", "Small side dialogue, mutters, and asides",
          TextShapeMode::Free, QColor("#6D98A8"),
          { "Covered By Your Grace", "Chewed Pen BB", "HandOfSeanPro", "Villain Team-Up Spiked",
            "Wolfganger", "Intruding Cat", "Tasty Chat", "Homer Simpson",
            "A Hundred Miles", "HUSaesol132",
            "Patrick Hand SC", "Handlee" },
          false, false, false },

        { "free_text", "Free Text / Off-Bubble", "Unbordered dialogue floating over artwork",
          TextShapeMode::Free, QColor("#8E7AA8"),
          { "Simply Marvelous Regular", "CCWildWords", "Back Issues BB", "Komika Text",
            "Architects Daughter", "Pangolin", "Comic Neue", "Comic Relief" },
          false, false, false },

        { "thought", "Thought Bubble", "Internal monologue inside thought bubbles",
          TextShapeMode::Diamond, QColor("#7C7EB5"),
          { "CCMeanwhile", "CCVictorySpeech", "Might Makes Right BB", "Back Issues BB",
            "CCWildWords", "CCChatterbox",
            "Balsamiq Sans", "Comic Neue", "Patrick Hand" },
          false, false, true },

        { "special", "Special / Fancy", "Decorative, script, and special display speech",
          TextShapeMode::Diamond, QColor("#9D6FB8"),
          { "Alex Brush", "Snell Roundhand", "Sofia", "Dancing Script OT", "Dancing Script",
            "Kaushan Script", "Blackjack", "Sign Painter", "Learning Curve Pro", "Great Vibes",
            "Blessed Day", "UCU Charles Script", "Aggressive Angry Baby Killer", "Bullet Train",
            "Mark of the Beast", "Protest Paint", "Worlds At War", "Vaporized", "Monster Mash",
            "Craterface", "Synchro LET", "Baby Kruffy", "Char", "Action Is",
            "Atland Sketches BB", "Baveuse", "Shark Soft Bites", "Pookie", "Elsewhere",
            "Flores", "Bubblegums", "Gothic Flames", "Angelic War", "Hybrid Hibiscus", "Agent Orange" },
          false, false, false },

        { "elegant", "Elegant / Ornate", "Graceful, ornate, and brush calligraphy",
          TextShapeMode::Diamond, QColor("#A8845B"),
          { "BlowBrush", "Standom Brush", "Hoshiko Satsuki", "Jessycat",
            "CC Prince Of Darkness", "Maddox",
            "Cinzel Decorative", "Great Vibes", "Alex Brush", "Tangerine" },
          false, false, false },

        { "titles", "Titles / Signs", "Chapter titles, banners, signs, and storefronts",
          TextShapeMode::Rectangle, QColor("#B98354"),
          { "CC Pulp Fiction", "Running With Scissors", "Komika Title", "Antigrav",
            "Arcanum", "You are the One", "Ccrige", "Android Nation", "TransRobotics",
            "Elder Gods", "BlamDude", "Armalite Rifle", "Samurai Cab Co", "Battlelines",
            "Armor Piercing", "Mars Police", "Vanilla", "Big Bloke", "Technique",
            "Soft Sugar", "Village Idiot", "Thirteen O'Clock", "Prototype", "Cheeky Monkey",
            "Bebas Neue", "Anton", "Abril Fatface", "Bungee", "Gabriola" },
          upper_default, true, false },

        { "system", "System / UI", "Status windows, quests, skills, and interface panels",
          TextShapeMode::Rectangle, QColor("#4A929C"),
          { "Built Tilting", "MechEffects One BB", "BankGothic",
            "Android Nation", "TransRobotics", "Prototype",
            "Chakra Petch", "Orbitron", "Rajdhani", "Share Tech Mono", "Agency FB" },
          upper_default, true, false }
    };
}

void font_vault::seed_defaults() {
    m_languages = {
        { "en", "English", build_default_classes_for("en") },
        { "ar", "Arabic",  build_default_classes_for("ar") },
        { "es", "Spanish", build_default_classes_for("es") }
    };
    m_active_lang_idx = 0;
}

FontLanguageProfile& font_vault::active_profile_mut() {
    if (m_languages.isEmpty()) seed_defaults();
    if (m_active_lang_idx < 0 || m_active_lang_idx >= m_languages.size()) m_active_lang_idx = 0;
    return m_languages[m_active_lang_idx];
}

QString font_vault::active_language_code() const {
    if (m_languages.isEmpty()) return "en";
    return m_languages[std::clamp(m_active_lang_idx, 0, static_cast<int>(m_languages.size()) - 1)].code;
}

const FontLanguageProfile* font_vault::active_language() const {
    if (m_languages.isEmpty()) return nullptr;
    return &m_languages[std::clamp(m_active_lang_idx, 0, static_cast<int>(m_languages.size()) - 1)];
}

void font_vault::set_active_language(const QString& code) {
    for (int i = 0; i < m_languages.size(); ++i) {
        if (m_languages[i].code == code) {
            if (m_active_lang_idx != i) {
                m_active_lang_idx = i;
                save();
                emit vault_changed();
            }
            return;
        }
    }
}

bool font_vault::add_language(const QString& code, const QString& name) {
    const QString clean_code = code.trimmed().toLower();
    const QString clean_name = name.trimmed();
    if (clean_code.isEmpty() || clean_name.isEmpty()) return false;
    for (const FontLanguageProfile& p : m_languages) {
        if (p.code == clean_code) return false;
    }
    m_languages.push_back({ clean_code, clean_name, build_default_classes_for(clean_code) });
    m_active_lang_idx = m_languages.size() - 1;
    save();
    emit vault_changed();
    return true;
}

bool font_vault::remove_language(const QString& code) {
    if (m_languages.size() <= 1) return false;
    for (int i = 0; i < m_languages.size(); ++i) {
        if (m_languages[i].code == code) {
            m_languages.removeAt(i);
            m_active_lang_idx = std::clamp(m_active_lang_idx, 0, static_cast<int>(m_languages.size()) - 1);
            save();
            emit vault_changed();
            return true;
        }
    }
    return false;
}

const QVector<BubbleStyleClass>& font_vault::classes() const {
    static const QVector<BubbleStyleClass> kEmpty;
    if (m_languages.isEmpty()) return kEmpty;
    return m_languages[std::clamp(m_active_lang_idx, 0, static_cast<int>(m_languages.size()) - 1)].classes;
}

const BubbleStyleClass* font_vault::find_in_list(const QVector<BubbleStyleClass>& list, const QString& id) {
    if (list.isEmpty()) return nullptr;
    const QString raw = id.trimmed();
    for (const BubbleStyleClass& c : list) {
        if (c.id == raw) return &c;
    }
    const QString low = raw.toLower();
    for (const BubbleStyleClass& c : list) {
        if (c.id.toLower() == low) return &c;
    }
    const QString canon = canonical_class_id(raw);
    if (canon != low) {
        for (const BubbleStyleClass& c : list) {
            if (c.id.toLower() == canon) return &c;
        }
    }
    return &list.first();
}

const BubbleStyleClass* font_vault::find(const QString& id) const {
    return find_in_list(classes(), id);
}

void font_vault::invalidate_installed_font_cache() const {
    std::lock_guard<std::mutex> lock(m_font_cache_mutex);
    m_font_cache_ready = false;
    m_exact_families.clear();
    m_ci_families.clear();
    m_norm_families.clear();
    m_base_families.clear();
    m_user_font_index_ready = false;
    m_user_fonts_by_norm.clear();
    m_user_fonts_by_base.clear();
}

void font_vault::ensure_installed_font_cache() const {
    // Caller holds m_font_cache_mutex!
    if (m_font_cache_ready) return;
    if (!QCoreApplication::instance()) return;
    if (QThread::currentThread() != QCoreApplication::instance()->thread()) return;

    const QStringList families = QFontDatabase::families();
    if (families.isEmpty()) return;

    auto register_family = [&](const QString& fam) {
        m_exact_families.insert(fam);
        const QString low = fam.toLower();
        if (!m_ci_families.contains(low)) {
            m_ci_families.insert(low, fam);
        }
        const QString norm = normalize_font_key(fam);
        if (!norm.isEmpty() && !m_norm_families.contains(norm)) {
            m_norm_families.insert(norm, fam);
        }
        const QString base = strip_style_suffix(norm);
        if (!base.isEmpty() && !m_base_families.contains(base)) {
            m_base_families.insert(base, fam);
        }
    };

    m_exact_families.reserve(families.size());
    m_ci_families.reserve(families.size());
    m_norm_families.reserve(families.size());
    m_base_families.reserve(families.size());

    for (const QString& fam : families) {
        register_family(fam);
    }

    // Auto-load any bundled .ttf / .otf / .ttc scanlation fonts placed in assets/fonts/
    const QStringList font_search_dirs = {
        QDir(QCoreApplication::applicationDirPath()).filePath("assets/fonts"),
        QDir(QCoreApplication::applicationDirPath()).filePath("../assets/fonts"),
        QDir(QCoreApplication::applicationDirPath()).filePath("../../assets/fonts"),
        QDir(QCoreApplication::applicationDirPath()).filePath("../../../assets/fonts"),
        QDir::current().filePath("assets/fonts")
    };
    QSet<QString> visited_dirs;
    for (const QString& fdir : font_search_dirs) {
        QDir d(fdir);
        if (!d.exists()) continue;
        const QString canon_dir = QFileInfo(d.absolutePath()).canonicalFilePath().toLower();
        if (!canon_dir.isEmpty() && visited_dirs.contains(canon_dir)) continue;
        if (!canon_dir.isEmpty()) visited_dirs.insert(canon_dir);

        const QStringList files = d.entryList({ "*.ttf", "*.otf", "*.ttc" }, QDir::Files | QDir::Readable, QDir::Name);
        for (const QString& fn : files) {
            const QString fp = d.absoluteFilePath(fn);
            const QString canon_fp = QFileInfo(fp).canonicalFilePath();
            const QString key_fp = (canon_fp.isEmpty() ? fp : canon_fp).toLower();
            if (m_loaded_user_font_paths.contains(key_fp)) continue;
            m_loaded_user_font_paths.insert(key_fp);
            const int fid = QFontDatabase::addApplicationFont(fp);
            if (fid < 0) continue;
            for (const QString& fam : QFontDatabase::applicationFontFamilies(fid)) {
                register_family(fam);
            }
        }
    }
    m_font_cache_ready = true;

#ifdef Q_OS_WIN
    if (!m_user_font_index_ready) {
        m_user_font_index_ready = true;
        HKEY hkey = nullptr;
        if (RegOpenKeyExW(
                HKEY_CURRENT_USER,
                L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Fonts",
                0,
                KEY_READ,
                &hkey) == ERROR_SUCCESS) {
            const QString local_fonts_dir = QDir::fromNativeSeparators(
                qEnvironmentVariable("LOCALAPPDATA") + "/Microsoft/Windows/Fonts");
            DWORD idx = 0;
            wchar_t val_name[512];
            BYTE val_data[2048];
            while (true) {
                DWORD name_len = static_cast<DWORD>(std::size(val_name));
                DWORD data_len = sizeof(val_data);
                DWORD type = 0;
                const LONG rc = RegEnumValueW(hkey, idx++, val_name, &name_len, nullptr, &type, val_data, &data_len);
                if (rc == ERROR_NO_MORE_ITEMS) break;
                if (rc != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) || data_len < 2) continue;

                const QString raw_name = QString::fromWCharArray(val_name, static_cast<int>(name_len));
                const QString clean_name = strip_registry_font_type(raw_name);
                const int wchars = static_cast<int>(data_len / sizeof(wchar_t));
                QString path = QString::fromWCharArray(reinterpret_cast<const wchar_t*>(val_data), wchars);
                const qsizetype nul = path.indexOf(QChar('\0'));
                if (nul >= 0) path.truncate(nul);
                path = QDir::fromNativeSeparators(path.trimmed());
                if (path.isEmpty()) continue;

                const QString low_path = path.toLower();
                if (!low_path.endsWith(".ttf") && !low_path.endsWith(".otf") && !low_path.endsWith(".ttc")) {
                    continue;
                }
                if (QFileInfo(path).isRelative()) {
                    path = QDir(local_fonts_dir).filePath(path);
                }
                // Cleanly skip stale HKCU registry entries whose font file no longer exists on disk.
                if (!QFileInfo::exists(path)) {
                    continue;
                }

                const QString norm = normalize_font_key(clean_name);
                const QString base = strip_style_suffix(norm);
                if (!norm.isEmpty()) {
                    auto& list = m_user_fonts_by_norm[norm];
                    if (!list.contains(path)) list.push_back(path);
                }
                if (!base.isEmpty()) {
                    auto& blist = m_user_fonts_by_base[base];
                    if (!blist.contains(path)) blist.push_back(path);
                }
            }
            RegCloseKey(hkey);
        }
    }
#endif
}

QString font_vault::resolve_installed_family(const QString& requested) const {
    const QString trimmed = requested.trimmed();
    if (trimmed.isEmpty()) return {};

    std::lock_guard<std::mutex> lock(m_font_cache_mutex);
    ensure_installed_font_cache();
    if (!m_font_cache_ready) return {};

    auto lookup_cached = [&](const QString& raw, const QString& norm, const QString& req_base) -> QString {
        // 1. Exact family name match
        if (m_exact_families.contains(raw)) return raw;

        // 2. Case-insensitive exact match
        const QString low = raw.toLower();
        auto ci_it = m_ci_families.constFind(low);
        if (ci_it != m_ci_families.constEnd()) return ci_it.value();

        // 3. Space/hyphen/underscore/punctuation-stripped match
        if (!norm.isEmpty()) {
            auto norm_it = m_norm_families.constFind(norm);
            if (norm_it != m_norm_families.constEnd()) return norm_it.value();

            // 4. Style-suffix-stripped match
            auto base_it = m_base_families.constFind(norm);
            if (base_it != m_base_families.constEnd()) return base_it.value();
        }
        if (!req_base.isEmpty() && req_base != norm) {
            auto rb_norm = m_norm_families.constFind(req_base);
            if (rb_norm != m_norm_families.constEnd()) return rb_norm.value();
            auto rb_base = m_base_families.constFind(req_base);
            if (rb_base != m_base_families.constEnd()) return rb_base.value();
        }
        return {};
    };

    const QString norm = normalize_font_key(trimmed);
    const QString req_base = strip_style_suffix(norm);

    const QString already = lookup_cached(trimmed, norm, req_base);
    if (!already.isEmpty()) return already;

#ifdef Q_OS_WIN
    // On Windows 10/11, per-user installed fonts in %LOCALAPPDATA%\Microsoft\Windows\Fonts (HKCU)
    // are not always enumerated by Qt's GDI font database. Load matching font file(s) on-demand
    // via QFontDatabase::addApplicationFont so Qt, QPainter, and QRawFont see them natively!
    QStringList candidate_paths;
    if (!norm.isEmpty()) {
        candidate_paths.append(m_user_fonts_by_norm.value(norm));
        candidate_paths.append(m_user_fonts_by_base.value(norm));
    }
    if (!req_base.isEmpty() && req_base != norm) {
        candidate_paths.append(m_user_fonts_by_norm.value(req_base));
        candidate_paths.append(m_user_fonts_by_base.value(req_base));
    }

    QString first_loaded_family;
    const bool on_gui_thread = QCoreApplication::instance()
        && (QThread::currentThread() == QCoreApplication::instance()->thread());
    if (on_gui_thread) {
        for (const QString& path : candidate_paths) {
            if (m_loaded_user_font_paths.contains(path)) continue;
            m_loaded_user_font_paths.insert(path);
            if (!QFileInfo::exists(path)) continue;

            const int fid = QFontDatabase::addApplicationFont(path);
            if (fid < 0) continue;
            const QStringList fams = QFontDatabase::applicationFontFamilies(fid);
            for (const QString& fam : fams) {
                if (first_loaded_family.isEmpty()) first_loaded_family = fam;
                m_exact_families.insert(fam);
                const QString low = fam.toLower();
                if (!m_ci_families.contains(low)) m_ci_families.insert(low, fam);
                const QString fn = normalize_font_key(fam);
                if (!fn.isEmpty() && !m_norm_families.contains(fn)) m_norm_families.insert(fn, fam);
                const QString fb = strip_style_suffix(fn);
                if (!fb.isEmpty() && !m_base_families.contains(fb)) m_base_families.insert(fb, fam);
            }
        }
    }

    if (!candidate_paths.isEmpty()) {
        const QString after = lookup_cached(trimmed, norm, req_base);
        if (!after.isEmpty()) return after;
        if (!first_loaded_family.isEmpty()) return first_loaded_family;
    }
#endif

    return {};
}

QString font_vault::primary_font_for_language(const QString& lang_code, const QString& id) const {
    const QString target = lang_code.trimmed().toLower();
    const FontLanguageProfile* profile = nullptr;
    for (const FontLanguageProfile& lp : m_languages) {
        if (lp.code.toLower() == target) {
            profile = &lp;
            break;
        }
    }
    if (!profile) profile = active_language();

    const bool is_ar = (profile && profile->code.toLower() == "ar") || (target == "ar");
    const BubbleStyleClass* c = profile ? find_in_list(profile->classes, id) : nullptr;
    if (c) {
        for (const QString& cand : c->fonts) {
            const QString installed = resolve_installed_family(cand);
            if (!installed.isEmpty()) return installed;
        }
    }

    // Fallback ONLY when zero fonts in that class are installed on the system
    const QString fallback = is_ar ? QStringLiteral("Tahoma") : QStringLiteral("Comic Sans MS");
    const QString resolved_fb = resolve_installed_family(fallback);
    return resolved_fb.isEmpty() ? fallback : resolved_fb;
}

QString font_vault::primary_font_for(const QString& id) const {
    return primary_font_for_language(active_language_code(), id);
}

void font_vault::set_fonts_for(const QString& id, const QStringList& fonts) {
    const QString canon = canonical_class_id(id);
    auto& list = active_profile_mut().classes;
    for (BubbleStyleClass& c : list) {
        if (c.id == id || c.id.toLower() == canon) {
            c.fonts = fonts;
            save();
            emit vault_changed();
            return;
        }
    }
}

void font_vault::add_font_to(const QString& id, const QString& family) {
    if (family.trimmed().isEmpty()) return;
    const QString canon = canonical_class_id(id);
    for (BubbleStyleClass& c : active_profile_mut().classes) {
        if (c.id == id || c.id.toLower() == canon) {
            if (!c.fonts.contains(family)) {
                c.fonts.append(family);
                save();
                emit vault_changed();
            }
            return;
        }
    }
}

void font_vault::remove_font_from(const QString& id, const QString& family) {
    const QString canon = canonical_class_id(id);
    for (BubbleStyleClass& c : active_profile_mut().classes) {
        if (c.id == id || c.id.toLower() == canon) {
            c.fonts.removeAll(family);
            save();
            emit vault_changed();
            return;
        }
    }
}

void font_vault::update_class(const BubbleStyleClass& updated) {
    const QString canon = canonical_class_id(updated.id);
    for (BubbleStyleClass& c : active_profile_mut().classes) {
        if (c.id == updated.id || c.id.toLower() == canon) {
            c = updated;
            save();
            emit vault_changed();
            return;
        }
    }
}

bool font_vault::add_custom_class(const BubbleStyleClass& cls) {
    if (cls.id.trimmed().isEmpty() || cls.name.trimmed().isEmpty()) return false;
    auto& list = active_profile_mut().classes;
    for (const BubbleStyleClass& c : list) {
        if (c.id == cls.id) return false;
    }
    list.push_back(cls);
    save();
    emit vault_changed();
    return true;
}

bool font_vault::remove_class(const QString& id) {
    auto& list = active_profile_mut().classes;
    for (int i = 0; i < list.size(); ++i) {
        if (list[i].id == id) {
            list.removeAt(i);
            save();
            emit vault_changed();
            return true;
        }
    }
    return false;
}

void font_vault::reset_defaults() {
    seed_defaults();
    save();
    emit vault_changed();
}

QJsonObject font_vault::to_json() const {
    QJsonArray langs;
    for (const FontLanguageProfile& lp : m_languages) {
        QJsonObject lo;
        lo["code"] = lp.code;
        lo["name"] = lp.name;
        QJsonArray arr;
        for (const BubbleStyleClass& c : lp.classes) {
            QJsonObject o;
            o["id"] = c.id;
            o["name"] = c.name;
            o["description"] = c.description;
            o["shape"] = static_cast<int>(c.default_shape);
            o["badge_color"] = c.badge_color.name();
            o["uppercase"] = c.uppercase;
            o["bold"] = c.bold;
            o["italic"] = c.italic;
            QJsonArray f;
            for (const QString& fam : c.fonts) f.append(fam);
            o["fonts"] = f;
            arr.append(o);
        }
        lo["classes"] = arr;
        langs.append(lo);
    }

    QJsonObject root;
    root["version"] = kVaultVersion;
    root["active_language"] = active_language_code();
    root["languages"] = langs;
    return root;
}

bool font_vault::from_json(const QJsonObject& obj) {
    if (obj.isEmpty()) return false;

    const int version = obj["version"].toInt(0);

    // Auto-upgrade legacy v1/v2 generic vaults to v3 real scanlation defaults
    // while preserving active language selection and any custom user-added language profiles.
    if (version < kVaultVersion) {
        const QString saved_active = obj["active_language"].toString("en");
        QVector<FontLanguageProfile> custom_profiles;
        if (obj.contains("languages")) {
            for (const QJsonValue& lv : obj["languages"].toArray()) {
                const QJsonObject lo = lv.toObject();
                const QString code = lo["code"].toString().trimmed().toLower();
                const QString name = lo["name"].toString().trimmed();
                if (code.isEmpty() || name.isEmpty()) continue;
                if (code == "en" || code == "ar" || code == "es") continue;
                auto cls = parse_classes_array(lo["classes"].toArray());
                if (!cls.isEmpty()) {
                    custom_profiles.push_back({ code, name, std::move(cls) });
                }
            }
        }

        seed_defaults();
        for (FontLanguageProfile& cp : custom_profiles) {
            m_languages.push_back(std::move(cp));
        }
        m_active_lang_idx = 0;
        for (int i = 0; i < m_languages.size(); ++i) {
            if (m_languages[i].code == saved_active) {
                m_active_lang_idx = i;
                break;
            }
        }
        emit vault_changed();
        return true;
    }

    if (obj.contains("languages")) {
        QVector<FontLanguageProfile> loaded_langs;
        for (const QJsonValue& lv : obj["languages"].toArray()) {
            const QJsonObject lo = lv.toObject();
            FontLanguageProfile lp;
            lp.code = lo["code"].toString().trimmed();
            lp.name = lo["name"].toString().trimmed();
            lp.classes = parse_classes_array(lo["classes"].toArray());
            if (!lp.code.isEmpty() && !lp.name.isEmpty() && !lp.classes.isEmpty()) {
                loaded_langs.push_back(std::move(lp));
            }
        }
        if (!loaded_langs.isEmpty()) {
            m_languages = std::move(loaded_langs);
            const QString active = obj["active_language"].toString("en");
            m_active_lang_idx = 0;
            for (int i = 0; i < m_languages.size(); ++i) {
                if (m_languages[i].code == active) {
                    m_active_lang_idx = i;
                    break;
                }
            }
            emit vault_changed();
            return true;
        }
    }

    return false;
}

void font_vault::save() const {
    if (m_path.isEmpty()) return;

    QFile file(m_path);
    if (file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        file.write(QJsonDocument(to_json()).toJson(QJsonDocument::Indented));
        file.close();
    }
}

void font_vault::load() {
    if (m_path.isEmpty()) return;
    QFile file(m_path);
    if (!file.exists()) {
        save();
        return;
    }
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    file.close();
    if (!doc.isObject()) return;

    const QJsonObject root = doc.object();
    const int ver = root["version"].toInt(0);
    if (from_json(root) && ver < kVaultVersion) {
        save();
    }
}
