#ifndef UI_MODELS_FONT_VAULT_H
#define UI_MODELS_FONT_VAULT_H

#include <QColor>
#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>
#include <mutex>

enum class TextShapeMode {
    Auto      = 0,
    Diamond   = 1,
    Rectangle = 2,
    Free      = 3
};

struct BubbleStyleClass {
    QString id;
    QString name;
    QString description;
    TextShapeMode default_shape = TextShapeMode::Diamond;
    QColor badge_color = QColor("#4B83D4");
    QStringList fonts;
    bool uppercase = true;
    bool bold = false;
    bool italic = false;
};

struct FontLanguageProfile {
    QString code;   // e.g. "en", "ar", "es"
    QString name;   // e.g. "English", "Arabic", "Spanish"
    QVector<BubbleStyleClass> classes;
};

// Multi-language Font Vault persisted as font_vault.json (or embedded in app state JSON).
// Maps real manga/manhwa/scanlation bubble classes to ordered font pools with smart
// installed-font resolution across Windows/DirectWrite naming variants.
class font_vault : public QObject {
    Q_OBJECT

public:
    static constexpr int kVaultVersion = 6;

    static font_vault& instance();

    void init(const QString& config_dir);
    void save() const;
    void reset_defaults();

    // Unified JSON serialization (v3)
    QJsonObject to_json() const;
    bool from_json(const QJsonObject& obj);

    // Language profile management
    const QVector<FontLanguageProfile>& languages() const { return m_languages; }
    QString active_language_code() const;
    const FontLanguageProfile* active_language() const;
    void set_active_language(const QString& code);
    bool add_language(const QString& code, const QString& name);
    bool remove_language(const QString& code);

    // Bubble classes within the active language profile
    const QVector<BubbleStyleClass>& classes() const;
    const BubbleStyleClass* find(const QString& id) const;
    QString primary_font_for(const QString& id) const;
    QString primary_font_for_language(const QString& lang_code, const QString& id) const;

    // Resolves a requested font name against actually installed system fonts
    // (exact match, case-insensitive, then space/hyphen/underscore-normalized match).
    // Returns empty string if no installed match exists.
    QString resolve_installed_family(const QString& requested) const;
    void invalidate_installed_font_cache() const;

    void set_fonts_for(const QString& id, const QStringList& fonts);
    void add_font_to(const QString& id, const QString& family);
    void remove_font_from(const QString& id, const QString& family);
    void update_class(const BubbleStyleClass& updated);
    bool add_custom_class(const BubbleStyleClass& cls);
    bool remove_class(const QString& id);

signals:
    void vault_changed();

private:
    font_vault();
    static QString canonical_class_id(const QString& id);
    static QVector<BubbleStyleClass> build_default_classes_for(const QString& lang_code);
    static const BubbleStyleClass* find_in_list(const QVector<BubbleStyleClass>& list, const QString& id);
    void ensure_installed_font_cache() const;
    void seed_defaults();
    void load();
    FontLanguageProfile& active_profile_mut();

    QString m_path;
    QVector<FontLanguageProfile> m_languages;
    int m_active_lang_idx = 0;

    mutable std::mutex m_font_cache_mutex;
    mutable bool m_font_cache_ready = false;
    mutable QSet<QString> m_exact_families;
    mutable QHash<QString, QString> m_ci_families;
    mutable QHash<QString, QString> m_norm_families;
    mutable QHash<QString, QString> m_base_families;

    // On-demand index of Windows per-user HKCU installed fonts (%LOCALAPPDATA%\Microsoft\Windows\Fonts)
    mutable bool m_user_font_index_ready = false;
    mutable QHash<QString, QStringList> m_user_fonts_by_norm;
    mutable QHash<QString, QStringList> m_user_fonts_by_base;
    mutable QSet<QString> m_loaded_user_font_paths;
};

#endif // UI_MODELS_FONT_VAULT_H
