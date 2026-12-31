#ifndef CORE_TRANSLATION_GOOGLE_TRANSLATOR_H
#define CORE_TRANSLATION_GOOGLE_TRANSLATOR_H

#include <QString>
#include <QStringList>
#include <functional>

// ==========================================================
// Native Windows WinHTTP Google Translate Client
//
// Supports:
//   - Google Web Translate endpoint (translate.googleapis.com/translate_a/single)
//     with multi-line batching, marker verification, and automatic single-line fallback
//   - Official Google Cloud Translation v2 REST API when an API key is supplied
//   - Exclude/Placeholder mode ("placeholder")
//   - Strictly preserves all non-empty user-entered translations verbatim
//   - Cooperative cancellation via task_cancel_requested()
// ==========================================================
namespace axis_translate {

enum class TranslationMode {
    GoogleWebApi       = 0,
    ExcludePlaceholder = 1,
    LocalModel         = 2
};

struct TranslateRequest {
    QStringList source_lines;
    QStringList existing_translations;
    QString source_lang = "auto";
    QString target_lang = "en";
    TranslationMode mode = TranslationMode::GoogleWebApi;
    QString google_cloud_api_key;
};

struct TranslateResult {
    bool ok = false;
    bool cancelled = false;
    QStringList translations;
    QString error;
    int translated_count = 0;
    int preserved_count = 0;
};

TranslateResult translate_batch(
    const TranslateRequest& req,
    const std::function<void(int done, int total)>& on_progress = nullptr);

} // namespace axis_translate

#endif // CORE_TRANSLATION_GOOGLE_TRANSLATOR_H
