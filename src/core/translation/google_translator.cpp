#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <winhttp.h>

#pragma comment(lib, "winhttp.lib")

#include "google_translator.h"
#include "src/core/pipeline/task_queue.h"
#include "src/diagnostics/logger.h"

#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QUrl>

#include <algorithm>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

namespace axis_translate {

namespace {

constexpr int kTimeoutMs = 15000;
constexpr int kMaxWebBatchLines = 12;
constexpr int kMaxWebGetEncodedBytes = 1500;
constexpr int kMaxCloudBatchLines = 32;
constexpr int kPolitePacingMs = 120;
constexpr int kRetryBackoffMs = 450;

class WinHttpHandle {
public:
    WinHttpHandle() = default;
    explicit WinHttpHandle(HINTERNET h) : m_h(h) {}
    ~WinHttpHandle() { reset(); }

    WinHttpHandle(const WinHttpHandle&) = delete;
    WinHttpHandle& operator=(const WinHttpHandle&) = delete;

    WinHttpHandle(WinHttpHandle&& other) noexcept : m_h(other.m_h) { other.m_h = nullptr; }
    WinHttpHandle& operator=(WinHttpHandle&& other) noexcept {
        if (this != &other) {
            reset();
            m_h = other.m_h;
            other.m_h = nullptr;
        }
        return *this;
    }

    void reset(HINTERNET h = nullptr) {
        if (m_h) {
            WinHttpCloseHandle(m_h);
        }
        m_h = h;
    }

    HINTERNET get() const { return m_h; }
    explicit operator bool() const { return m_h != nullptr; }

private:
    HINTERNET m_h = nullptr;
};

// Cooperative cancel-aware sleep; returns false immediately if cancelled.
bool sleep_cancellable_ms(int total_ms) {
    int remaining = total_ms;
    while (remaining > 0) {
        if (task_cancel_requested()) return false;
        const int chunk = std::min(remaining, 25);
        std::this_thread::sleep_for(std::chrono::milliseconds(chunk));
        remaining -= chunk;
    }
    return !task_cancel_requested();
}

WinHttpHandle open_winhttp_session() {
    static constexpr wchar_t kUserAgent[] =
        L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AxisStudio/1.0";

    WinHttpHandle session(WinHttpOpen(
        kUserAgent,
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0));

    if (!session) {
        session.reset(WinHttpOpen(
            kUserAgent,
            WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
            WINHTTP_NO_PROXY_NAME,
            WINHTTP_NO_PROXY_BYPASS,
            0));
    }

    if (session) {
        WinHttpSetTimeouts(session.get(), kTimeoutMs, kTimeoutMs, kTimeoutMs, kTimeoutMs);
    }
    return session;
}

struct HttpResponse {
    bool ok = false;
    bool cancelled = false;
    DWORD status_code = 0;
    QByteArray body;
    QString error;
};

HttpResponse winhttp_https_request(
    HINTERNET hSession,
    const std::wstring& host,
    const std::wstring& verb,
    const std::wstring& path_and_query,
    const std::wstring& extra_headers,
    const QByteArray& request_body)
{
    HttpResponse resp;
    if (task_cancel_requested()) {
        resp.cancelled = true;
        return resp;
    }

    WinHttpHandle hConnect(WinHttpConnect(hSession, host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!hConnect) {
        resp.error = QString("WinHttpConnect failed (err=%1)").arg(GetLastError());
        return resp;
    }

    WinHttpHandle hRequest(WinHttpOpenRequest(
        hConnect.get(),
        verb.c_str(),
        path_and_query.c_str(),
        nullptr,
        WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES,
        WINHTTP_FLAG_SECURE));
    if (!hRequest) {
        resp.error = QString("WinHttpOpenRequest failed (err=%1)").arg(GetLastError());
        return resp;
    }

    WinHttpSetTimeouts(hRequest.get(), kTimeoutMs, kTimeoutMs, kTimeoutMs, kTimeoutMs);

    if (!extra_headers.empty()) {
        WinHttpAddRequestHeaders(
            hRequest.get(),
            extra_headers.c_str(),
            static_cast<DWORD>(extra_headers.size()),
            WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }

    if (task_cancel_requested()) {
        resp.cancelled = true;
        return resp;
    }

    LPVOID body_ptr = request_body.isEmpty()
        ? WINHTTP_NO_REQUEST_DATA
        : const_cast<char*>(request_body.constData());
    const DWORD body_len = static_cast<DWORD>(request_body.size());

    if (!WinHttpSendRequest(hRequest.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0, body_ptr, body_len, body_len, 0)) {
        resp.error = QString("WinHttpSendRequest failed (err=%1)").arg(GetLastError());
        return resp;
    }

    if (task_cancel_requested()) {
        resp.cancelled = true;
        return resp;
    }

    if (!WinHttpReceiveResponse(hRequest.get(), nullptr)) {
        resp.error = QString("WinHttpReceiveResponse failed (err=%1)").arg(GetLastError());
        return resp;
    }

    DWORD status_code = 0;
    DWORD status_size = sizeof(status_code);
    if (WinHttpQueryHeaders(
            hRequest.get(),
            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX,
            &status_code,
            &status_size,
            WINHTTP_NO_HEADER_INDEX)) {
        resp.status_code = status_code;
    }

    char buf[8192];
    for (;;) {
        if (task_cancel_requested()) {
            resp.cancelled = true;
            return resp;
        }
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hRequest.get(), &avail)) {
            resp.error = QString("WinHttpQueryDataAvailable failed (err=%1)").arg(GetLastError());
            return resp;
        }
        if (avail == 0) break;

        DWORD to_read = std::min<DWORD>(avail, static_cast<DWORD>(sizeof(buf)));
        DWORD read_bytes = 0;
        if (!WinHttpReadData(hRequest.get(), buf, to_read, &read_bytes)) {
            resp.error = QString("WinHttpReadData failed (err=%1)").arg(GetLastError());
            return resp;
        }
        if (read_bytes == 0) break;
        resp.body.append(buf, static_cast<qsizetype>(read_bytes));
    }

    if (resp.status_code == 200) {
        resp.ok = true;
    }
    else {
        resp.error = QString("HTTP %1").arg(resp.status_code);
    }
    return resp;
}

HttpResponse winhttp_request_with_retry(
    HINTERNET hSession,
    const std::wstring& host,
    const std::wstring& verb,
    const std::wstring& path_and_query,
    const std::wstring& extra_headers,
    const QByteArray& request_body)
{
    HttpResponse resp = winhttp_https_request(hSession, host, verb, path_and_query, extra_headers, request_body);
    if (resp.ok || resp.cancelled) return resp;

    // Retry once on transient network errors, HTTP 429, or 5xx
    const bool retryable = (resp.status_code == 0 || resp.status_code == 429 || resp.status_code >= 500);
    if (!retryable) return resp;

    LOG_WARN(QString("[Translate] Transient failure (%1), retrying once...").arg(resp.error));
    if (!sleep_cancellable_ms(kRetryBackoffMs)) {
        resp.cancelled = true;
        return resp;
    }
    return winhttp_https_request(hSession, host, verb, path_and_query, extra_headers, request_body);
}

QByteArray url_encode_utf8(const QString& text) {
    return QUrl::toPercentEncoding(text);
}

// Parses Google translate_a/single nested JSON array:
//   [[["translated seg", "source seg", ...], ...], ...]
bool parse_web_translate_json(const QByteArray& json_bytes, QString& out_text) {
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json_bytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isArray()) return false;

    const QJsonArray root = doc.array();
    if (root.isEmpty() || !root.at(0).isArray()) return false;

    const QJsonArray segments = root.at(0).toArray();
    QString combined;
    for (const QJsonValue& seg_val : segments) {
        if (!seg_val.isArray()) continue;
        const QJsonArray seg = seg_val.toArray();
        if (!seg.isEmpty() && seg.at(0).isString()) {
            combined += seg.at(0).toString();
        }
    }
    out_text = combined.trimmed();
    return true;
}

// Parses numeric digits including ASCII, Arabic-Indic (0660-0669), Extended Arabic-Indic
// (06F0-06F9), and CJK fullwidth digits (FF10-FF19).
int parse_marker_index(const QString& digits) {
    int val = 0;
    for (QChar ch : digits) {
        const ushort u = ch.unicode();
        int d = -1;
        if (u >= '0' && u <= '9') d = u - '0';
        else if (u >= 0x0660 && u <= 0x0669) d = u - 0x0660;
        else if (u >= 0x06F0 && u <= 0x06F9) d = u - 0x06F0;
        else if (u >= 0xFF10 && u <= 0xFF19) d = u - 0xFF10;
        else return -1;
        val = val * 10 + d;
    }
    return val;
}

// Splits a multi-line batched response back into exact chunks using [[[0]]], [[[1]]], ...
bool split_batched_response(const QString& joined_translated, int expected_count, QStringList& out_chunks) {
    static const QRegularExpression kMarkerRe(
        QStringLiteral(R"([\[\x{3010}]\s*[\[\x{3010}]\s*[\[\x{3010}]\s*([0-9\x{0660}-\x{0669}\x{06F0}-\x{06F9}\x{FF10}-\x{FF19}]+)\s*[\]\x{3011}]\s*[\]\x{3011}]\s*[\]\x{3011}])"));

    struct MatchSpan {
        int index = -1;
        qsizetype start = 0;
        qsizetype end = 0;
    };

    std::vector<MatchSpan> spans;
    QRegularExpressionMatchIterator it = kMarkerRe.globalMatch(joined_translated);
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        const int parsed = parse_marker_index(m.captured(1));
        spans.push_back({ parsed, m.capturedStart(0), m.capturedEnd(0) });
    }

    if (static_cast<int>(spans.size()) != expected_count) return false;
    for (int k = 0; k < expected_count; ++k) {
        if (spans[static_cast<size_t>(k)].index != k) return false;
    }

    out_chunks.clear();
    out_chunks.reserve(expected_count);
    for (int k = 0; k < expected_count; ++k) {
        const qsizetype seg_start = spans[static_cast<size_t>(k)].end;
        const qsizetype seg_end = (k + 1 < expected_count)
            ? spans[static_cast<size_t>(k + 1)].start
            : joined_translated.size();
        const QString chunk = joined_translated.mid(seg_start, seg_end - seg_start).trimmed();
        if (chunk.isEmpty()) return false;
        out_chunks.push_back(chunk);
    }
    return true;
}

HttpResponse translate_web_single_payload(
    HINTERNET hSession,
    const QString& src_lang,
    const QString& dst_lang,
    const QString& payload,
    QString& out_translated)
{
    const QByteArray enc_src = url_encode_utf8(src_lang);
    const QByteArray enc_dst = url_encode_utf8(dst_lang);
    const QByteArray enc_q   = url_encode_utf8(payload);

    static const std::wstring kHost = L"translate.googleapis.com";
    HttpResponse resp;

    if (enc_q.size() <= kMaxWebGetEncodedBytes) {
        const QString path_q = QString("/translate_a/single?client=gtx&sl=%1&tl=%2&dt=t&q=%3")
            .arg(QString::fromLatin1(enc_src), QString::fromLatin1(enc_dst), QString::fromLatin1(enc_q));
        resp = winhttp_request_with_retry(
            hSession,
            kHost,
            L"GET",
            path_q.toStdWString(),
            L"Accept: application/json\r\n",
            QByteArray());
    }
    else {
        const QString path_q = QString("/translate_a/single?client=gtx&sl=%1&tl=%2&dt=t")
            .arg(QString::fromLatin1(enc_src), QString::fromLatin1(enc_dst));
        QByteArray form_body = "q=" + enc_q;
        resp = winhttp_request_with_retry(
            hSession,
            kHost,
            L"POST",
            path_q.toStdWString(),
            L"Content-Type: application/x-www-form-urlencoded; charset=utf-8\r\nAccept: application/json\r\n",
            form_body);
    }

    if (!resp.ok) return resp;

    if (!parse_web_translate_json(resp.body, out_translated)) {
        resp.ok = false;
        resp.error = "Failed to parse Google Translate JSON response.";
    }
    return resp;
}

// Calls official Google Cloud Translation v2 REST API with JSON POST.
HttpResponse translate_cloud_v2_batch(
    HINTERNET hSession,
    const QString& api_key,
    const QString& src_lang,
    const QString& dst_lang,
    const QStringList& lines,
    QStringList& out_translations)
{
    QJsonArray q_arr;
    for (const QString& ln : lines) {
        q_arr.append(ln);
    }

    QJsonObject body_obj;
    body_obj["q"] = q_arr;
    body_obj["target"] = dst_lang;
    body_obj["format"] = "text";
    if (!src_lang.isEmpty() && src_lang.compare("auto", Qt::CaseInsensitive) != 0) {
        body_obj["source"] = src_lang;
    }

    const QByteArray payload = QJsonDocument(body_obj).toJson(QJsonDocument::Compact);
    const QString path_q = QString("/language/translate/v2?key=%1")
        .arg(QString::fromLatin1(url_encode_utf8(api_key)));

    HttpResponse resp = winhttp_request_with_retry(
        hSession,
        L"translation.googleapis.com",
        L"POST",
        path_q.toStdWString(),
        L"Content-Type: application/json; charset=utf-8\r\nAccept: application/json\r\n",
        payload);

    if (!resp.ok) return resp;

    QJsonParseError jerr;
    const QJsonDocument doc = QJsonDocument::fromJson(resp.body, &jerr);
    if (jerr.error != QJsonParseError::NoError || !doc.isObject()) {
        resp.ok = false;
        resp.error = "Invalid JSON from Cloud Translation v2 API.";
        return resp;
    }

    const QJsonArray tr_arr = doc.object()
        .value("data").toObject()
        .value("translations").toArray();

    if (tr_arr.size() != lines.size()) {
        resp.ok = false;
        resp.error = QString("Cloud Translation v2 returned %1 items, expected %2.")
            .arg(tr_arr.size()).arg(lines.size());
        return resp;
    }

    out_translations.clear();
    out_translations.reserve(lines.size());
    for (const QJsonValue& v : tr_arr) {
        out_translations.push_back(v.toObject().value("translatedText").toString().trimmed());
    }
    return resp;
}

} // namespace

TranslateResult translate_batch(
    const TranslateRequest& req,
    const std::function<void(int done, int total)>& on_progress)
{
    TranslateResult res;
    const int total = static_cast<int>(req.source_lines.size());
    res.translations = QStringList(total);

    if (total == 0) {
        res.ok = true;
        if (on_progress) on_progress(0, 0);
        return res;
    }

    // Step 1: Strictly preserve every non-empty manual user translation verbatim
    std::vector<int> pending_indices;
    pending_indices.reserve(static_cast<size_t>(total));
    int done_count = 0;

    for (int i = 0; i < total; ++i) {
        const bool has_existing = (i < req.existing_translations.size())
            && !req.existing_translations[i].trimmed().isEmpty();
        if (has_existing) {
            res.translations[i] = req.existing_translations[i];
            ++res.preserved_count;
            ++done_count;
        }
        else {
            pending_indices.push_back(i);
        }
    }

    // Step 2: Handle Exclude/Placeholder mode
    if (req.mode == TranslationMode::ExcludePlaceholder) {
        for (int idx : pending_indices) {
            if (task_cancel_requested()) {
                res.cancelled = true;
                return res;
            }
            res.translations[idx] = QStringLiteral("placeholder");
            ++res.translated_count;
            ++done_count;
        }
        res.ok = true;
        if (on_progress) on_progress(done_count, total);
        return res;
    }

    // Step 3: Handle LocalModel mode (reserved)
    if (req.mode == TranslationMode::LocalModel) {
        res.ok = false;
        res.error = QStringLiteral("Local translation model is not configured.");
        if (on_progress) on_progress(done_count, total);
        return res;
    }

    // Filter out empty source lines for web/cloud translation
    std::vector<int> work_indices;
    work_indices.reserve(pending_indices.size());
    for (int idx : pending_indices) {
        if (req.source_lines[idx].trimmed().isEmpty()) {
            res.translations[idx].clear();
            ++done_count;
        }
        else {
            work_indices.push_back(idx);
        }
    }

    if (on_progress) on_progress(done_count, total);

    if (work_indices.empty()) {
        res.ok = true;
        return res;
    }

    const QString src_lang = req.source_lang.trimmed().isEmpty()
        ? QStringLiteral("auto") : req.source_lang.trimmed();
    const QString dst_lang = req.target_lang.trimmed().isEmpty()
        ? QStringLiteral("en") : req.target_lang.trimmed();
    const QString api_key = req.google_cloud_api_key.trimmed();

    // Detect dominant Unicode script so mixed-script pages (e.g., English dialogue
    // + Korean/Japanese SFX in the same chapter) never get packed into one sl=auto
    // batch where Google detects only the majority script and skips SFX.
    auto detect_script_lang = [](const QString& text) -> QString {
        int hangul = 0;
        int kana = 0;
        int han = 0;
        int arabic = 0;
        int cyrillic = 0;
        int latin = 0;
        for (const QChar ch : text) {
            const ushort u = ch.unicode();
            if ((u >= 0xAC00 && u <= 0xD7AF) || (u >= 0x1100 && u <= 0x11FF) || (u >= 0x3130 && u <= 0x318F)) {
                ++hangul;
            }
            else if ((u >= 0x3040 && u <= 0x30FF) || (u >= 0x31F0 && u <= 0x31FF)) {
                ++kana;
            }
            else if ((u >= 0x4E00 && u <= 0x9FFF) || (u >= 0x3400 && u <= 0x4DBF)) {
                ++han;
            }
            else if ((u >= 0x0600 && u <= 0x06FF) || (u >= 0x0750 && u <= 0x077F) || (u >= 0x08A0 && u <= 0x08FF)) {
                ++arabic;
            }
            else if (u >= 0x0400 && u <= 0x04FF) {
                ++cyrillic;
            }
            else if ((u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z')) {
                ++latin;
            }
        }
        if (hangul > 0 && hangul >= latin && hangul >= kana) return QStringLiteral("ko");
        if (kana > 0 && (kana + han) >= latin) return QStringLiteral("ja");
        if (han > 0 && han >= latin) return QStringLiteral("zh-CN");
        if (arabic > 0 && arabic >= latin) return QStringLiteral("ar");
        if (cyrillic > 0 && cyrillic >= latin) return QStringLiteral("ru");
        return QStringLiteral("auto");
    };

    struct ScriptGroup {
        QString eff_sl;
        std::vector<int> indices;
    };
    std::vector<ScriptGroup> script_groups;
    const bool split_by_script = (src_lang.compare(QStringLiteral("auto"), Qt::CaseInsensitive) == 0);
    for (int idx : work_indices) {
        const QString eff_sl = split_by_script
            ? detect_script_lang(req.source_lines[idx])
            : src_lang;
        auto it = std::find_if(script_groups.begin(), script_groups.end(), [&](const ScriptGroup& g) {
            return g.eff_sl == eff_sl;
        });
        if (it == script_groups.end()) {
            script_groups.push_back(ScriptGroup{ eff_sl, { idx } });
        }
        else {
            it->indices.push_back(idx);
        }
    }

    WinHttpHandle session = open_winhttp_session();
    if (!session) {
        res.ok = false;
        res.error = QString("Failed to initialize Windows WinHTTP session (err=%1).").arg(GetLastError());
        LOG_ERROR("[Translate] " + res.error);
        return res;
    }

    bool first_http_call = true;
    auto pace_before_request = [&]() -> bool {
        if (first_http_call) {
            first_http_call = false;
            return !task_cancel_requested();
        }
        return sleep_cancellable_ms(kPolitePacingMs);
    };

    // ------------------------------------------------------------------
    // Mode A: Official Google Cloud Translation v2 API (when key set)
    // ------------------------------------------------------------------
    if (!api_key.isEmpty()) {
        for (const ScriptGroup& grp : script_groups) {
            size_t pos = 0;
            while (pos < grp.indices.size()) {
                if (!pace_before_request()) {
                    res.cancelled = true;
                    return res;
                }

                const size_t count = std::min<size_t>(kMaxCloudBatchLines, grp.indices.size() - pos);
                QStringList batch_src;
                batch_src.reserve(static_cast<int>(count));
                for (size_t k = 0; k < count; ++k) {
                    batch_src.push_back(req.source_lines[grp.indices[pos + k]].trimmed());
                }

                QStringList batch_out;
                const HttpResponse resp = translate_cloud_v2_batch(
                    session.get(), api_key, grp.eff_sl, dst_lang, batch_src, batch_out);

                if (resp.cancelled) {
                    res.cancelled = true;
                    return res;
                }
                if (!resp.ok) {
                    res.ok = false;
                    res.error = resp.error;
                    LOG_ERROR("[Translate] Cloud v2 failed: " + res.error);
                    return res;
                }

                for (size_t k = 0; k < count; ++k) {
                    res.translations[grp.indices[pos + k]] = batch_out[static_cast<int>(k)];
                    ++res.translated_count;
                    ++done_count;
                }
                pos += count;
                if (on_progress) on_progress(done_count, total);
            }
        }

        res.ok = true;
        return res;
    }

    // ------------------------------------------------------------------
    // Mode B: Google Web Translate (translate.googleapis.com/translate_a/single)
    // Batches up to 12 same-script lines with [[[0]]] markers, verifies exact
    // count, and automatically falls back to single-line requests if mutated.
    // ------------------------------------------------------------------
    for (const ScriptGroup& grp : script_groups) {
        size_t pos = 0;
        while (pos < grp.indices.size()) {
            if (task_cancel_requested()) {
                res.cancelled = true;
                return res;
            }

            // Build a batch bounded by both line count (<= 12) and GET URI budget
            std::vector<int> batch_idxs;
            QString joined_payload;
            while (pos + batch_idxs.size() < grp.indices.size()
                   && static_cast<int>(batch_idxs.size()) < kMaxWebBatchLines) {
                const int reg_idx = grp.indices[pos + batch_idxs.size()];
                const QString line = req.source_lines[reg_idx].trimmed();
                const QString seg = QString("[[[%1]]]\n%2").arg(static_cast<int>(batch_idxs.size())).arg(line);
                const QString cand = batch_idxs.empty() ? seg : (joined_payload + "\n" + seg);
                if (!batch_idxs.empty() && url_encode_utf8(cand).size() > kMaxWebGetEncodedBytes) {
                    break;
                }
                batch_idxs.push_back(reg_idx);
                joined_payload = cand;
            }

            const int batch_n = static_cast<int>(batch_idxs.size());
            bool batch_succeeded = false;

            if (batch_n == 1) {
                if (!pace_before_request()) {
                    res.cancelled = true;
                    return res;
                }
                QString single_out;
                const HttpResponse resp = translate_web_single_payload(
                    session.get(), grp.eff_sl, dst_lang,
                    req.source_lines[batch_idxs[0]].trimmed(), single_out);
                if (resp.cancelled) {
                    res.cancelled = true;
                    return res;
                }
                if (!resp.ok) {
                    res.ok = false;
                    res.error = resp.error;
                    LOG_ERROR("[Translate] Web request failed: " + res.error);
                    return res;
                }
                res.translations[batch_idxs[0]] = single_out;
                ++res.translated_count;
                ++done_count;
                batch_succeeded = true;
                if (on_progress) on_progress(done_count, total);
            }
            else {
                if (!pace_before_request()) {
                    res.cancelled = true;
                    return res;
                }
                QString joined_out;
                const HttpResponse resp = translate_web_single_payload(
                    session.get(), grp.eff_sl, dst_lang, joined_payload, joined_out);
                if (resp.cancelled) {
                    res.cancelled = true;
                    return res;
                }
                if (!resp.ok) {
                    res.ok = false;
                    res.error = resp.error;
                    LOG_ERROR("[Translate] Web batch failed: " + res.error);
                    return res;
                }

                QStringList split_chunks;
                if (split_batched_response(joined_out, batch_n, split_chunks)) {
                    for (int k = 0; k < batch_n; ++k) {
                        res.translations[batch_idxs[static_cast<size_t>(k)]] = split_chunks[k];
                        ++res.translated_count;
                        ++done_count;
                    }
                    batch_succeeded = true;
                    if (on_progress) on_progress(done_count, total);
                }
                else {
                    LOG_WARN(QString("[Translate] Batch marker mismatch for %1 lines; falling back to single-line mode.")
                                 .arg(batch_n));
                }
            }

            // Automatic single-line fallback if Google stripped/merged a batch marker
            if (!batch_succeeded) {
                for (int reg_idx : batch_idxs) {
                    if (!pace_before_request()) {
                        res.cancelled = true;
                        return res;
                    }
                    QString single_out;
                    const HttpResponse resp = translate_web_single_payload(
                        session.get(), grp.eff_sl, dst_lang,
                        req.source_lines[reg_idx].trimmed(), single_out);
                    if (resp.cancelled) {
                        res.cancelled = true;
                        return res;
                    }
                    if (!resp.ok) {
                        res.ok = false;
                        res.error = resp.error;
                        LOG_ERROR("[Translate] Single-line fallback failed: " + res.error);
                        return res;
                    }
                    res.translations[reg_idx] = single_out;
                    ++res.translated_count;
                    ++done_count;
                    if (on_progress) on_progress(done_count, total);
                }
            }

            pos += static_cast<size_t>(batch_n);
        }
    }

    res.ok = true;
    return res;
}

} // namespace axis_translate
