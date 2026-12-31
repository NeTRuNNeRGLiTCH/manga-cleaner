#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <winhttp.h>

#pragma comment(lib, "winhttp.lib")

#include "model_downloader.h"
#include "src/diagnostics/logger.h"
#include "src/ui/dialogs/model_setup_dialog.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cwchar>
#include <cwctype>
#include <string>
#include <vector>

namespace {

constexpr int kResolveTimeoutMs = 15000;
constexpr int kConnectTimeoutMs = 15000;
constexpr int kSendTimeoutMs    = 15000;
constexpr int kReceiveTimeoutMs = 30000;
constexpr int kMaxRedirects     = 10;
constexpr int kMaxRetries       = 2;
constexpr DWORD kReadChunkBytes = 65536;

constexpr qint64 kFallbackVocabBytes    = 123076;
constexpr qint64 kFallbackManifestBytes = 10017;
constexpr qint64 kFallbackXmlBytes      = 1024 * 1024;
constexpr qint64 kMinExistingJsonBytes  = 1000;
constexpr qint64 kMinExistingXmlBytes   = 1024;

QString strip_model_ext(const QString& filename) {
    if (filename.endsWith(QLatin1String(".xml"), Qt::CaseInsensitive)
        || filename.endsWith(QLatin1String(".bin"), Qt::CaseInsensitive)
        || filename.endsWith(QLatin1String(".trt"), Qt::CaseInsensitive)) {
        return filename.left(filename.size() - 4);
    }
    return filename;
}

QString hf_raw_url(const QString& sm_folder, const QString& filename) {
    return QStringLiteral("https://huggingface.co/manga-cleaner-dev/axis-models/raw/main/")
        + sm_folder + QLatin1Char('/') + filename;
}

QString hf_resolve_url(const QString& sm_folder, const QString& filename) {
    return QStringLiteral("https://huggingface.co/manga-cleaner-dev/axis-models/resolve/main/")
        + sm_folder + QLatin1Char('/') + filename;
}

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

WinHttpHandle open_winhttp_session() {
    static constexpr wchar_t kUserAgent[] =
        L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AxisStudio/4.1";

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
        WinHttpSetTimeouts(
            session.get(),
            kResolveTimeoutMs,
            kConnectTimeoutMs,
            kSendTimeoutMs,
            kReceiveTimeoutMs);
    }
    return session;
}

bool sleep_cancellable_ms(const std::atomic<bool>& cancel_flag, int total_ms) {
    int remaining = total_ms;
    while (remaining > 0) {
        if (cancel_flag.load()) return false;
        const int step = std::min(remaining, 40);
        std::this_thread::sleep_for(std::chrono::milliseconds(step));
        remaining -= step;
    }
    return !cancel_flag.load();
}

struct ParsedUrl {
    bool valid = false;
    bool is_https = true;
    INTERNET_PORT port = INTERNET_DEFAULT_HTTPS_PORT;
    std::wstring host;
    std::wstring path_and_query;
    std::wstring full_url;
};

ParsedUrl crack_url(const std::wstring& url) {
    ParsedUrl out;
    if (url.empty()) return out;

    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    uc.dwSchemeLength = static_cast<DWORD>(-1);
    uc.dwHostNameLength = static_cast<DWORD>(-1);
    uc.dwUrlPathLength = static_cast<DWORD>(-1);
    uc.dwExtraInfoLength = static_cast<DWORD>(-1);

    if (!WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &uc)) {
        return out;
    }
    if (!uc.lpszHostName || uc.dwHostNameLength == 0) {
        return out;
    }
    if (uc.nScheme != INTERNET_SCHEME_HTTPS && uc.nScheme != INTERNET_SCHEME_HTTP) {
        return out;
    }

    out.is_https = (uc.nScheme == INTERNET_SCHEME_HTTPS);
    out.port = uc.nPort;
    out.host.assign(uc.lpszHostName, uc.dwHostNameLength);
    if (uc.lpszUrlPath && uc.dwUrlPathLength > 0) {
        out.path_and_query.assign(uc.lpszUrlPath, uc.dwUrlPathLength);
    }
    else {
        out.path_and_query = L"/";
    }
    if (uc.lpszExtraInfo && uc.dwExtraInfoLength > 0) {
        out.path_and_query.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    }
    out.full_url = url;
    out.valid = true;
    return out;
}

std::wstring resolve_redirect_url(const ParsedUrl& current, const std::wstring& raw_location) {
    size_t start = 0;
    while (start < raw_location.size()
        && (raw_location[start] == L' ' || raw_location[start] == L'\t'
            || raw_location[start] == L'\r' || raw_location[start] == L'\n')) {
        ++start;
    }
    size_t end = raw_location.size();
    while (end > start
        && (raw_location[end - 1] == L' ' || raw_location[end - 1] == L'\t'
            || raw_location[end - 1] == L'\r' || raw_location[end - 1] == L'\n')) {
        --end;
    }
    if (start >= end) return {};
    const std::wstring loc = raw_location.substr(start, end - start);

    auto starts_ci = [&loc](const wchar_t* prefix) -> bool {
        const size_t n = wcslen(prefix);
        if (loc.size() < n) return false;
        for (size_t i = 0; i < n; ++i) {
            if (std::towlower(loc[i]) != std::towlower(prefix[i])) return false;
        }
        return true;
    };

    if (starts_ci(L"https://") || starts_ci(L"http://")) {
        return loc;
    }

    const std::wstring scheme = current.is_https ? L"https:" : L"http:";
    if (loc.size() >= 2 && loc[0] == L'/' && loc[1] == L'/') {
        return scheme + loc;
    }

    std::wstring origin = scheme + L"//" + current.host;
    const bool is_default_port =
        (current.is_https && current.port == INTERNET_DEFAULT_HTTPS_PORT)
        || (!current.is_https && current.port == INTERNET_DEFAULT_HTTP_PORT);
    if (!is_default_port && current.port != 0) {
        origin += L":" + std::to_wstring(current.port);
    }

    if (loc[0] == L'/') {
        return origin + loc;
    }

    std::wstring cur_path = current.path_and_query;
    const size_t qpos = cur_path.find(L'?');
    if (qpos != std::wstring::npos) {
        cur_path.resize(qpos);
    }
    const size_t slash = cur_path.rfind(L'/');
    const std::wstring dir = (slash != std::wstring::npos) ? cur_path.substr(0, slash + 1) : L"/";
    return origin + dir + loc;
}

QString redact_url_for_log(const ParsedUrl& u) {
    QString path = QString::fromStdWString(u.path_and_query);
    const int q = path.indexOf(QLatin1Char('?'));
    if (q >= 0) {
        path = path.left(q) + QStringLiteral("?<signed>");
    }
    return QString("%1://%2%3")
        .arg(u.is_https ? QStringLiteral("https") : QStringLiteral("http"),
             QString::fromStdWString(u.host),
             path);
}

std::wstring query_header_wstring(HINTERNET hRequest, DWORD info_level) {
    DWORD byte_len = 0;
    WinHttpQueryHeaders(
        hRequest,
        info_level,
        WINHTTP_HEADER_NAME_BY_INDEX,
        nullptr,
        &byte_len,
        WINHTTP_NO_HEADER_INDEX);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || byte_len == 0) {
        return {};
    }

    std::wstring buf(byte_len / sizeof(wchar_t) + 1, L'\0');
    if (!WinHttpQueryHeaders(
            hRequest,
            info_level,
            WINHTTP_HEADER_NAME_BY_INDEX,
            buf.data(),
            &byte_len,
            WINHTTP_NO_HEADER_INDEX)) {
        return {};
    }

    buf.resize(byte_len / sizeof(wchar_t));
    while (!buf.empty() && buf.back() == L'\0') {
        buf.pop_back();
    }
    return buf;
}

DWORD query_status_code(HINTERNET hRequest) {
    DWORD status = 0;
    DWORD size = sizeof(status);
    if (WinHttpQueryHeaders(
            hRequest,
            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX,
            &status,
            &size,
            WINHTTP_NO_HEADER_INDEX)) {
        return status;
    }
    return 0;
}

qint64 query_content_length(HINTERNET hRequest) {
    const std::wstring s = query_header_wstring(hRequest, WINHTTP_QUERY_CONTENT_LENGTH);
    if (s.empty()) return -1;
    bool ok = false;
    const qint64 val = QString::fromStdWString(s).trimmed().toLongLong(&ok);
    return (ok && val >= 0) ? val : -1;
}

bool parse_content_range(const std::wstring& hdr, qint64& out_start, qint64& out_total) {
    out_start = -1;
    out_total = -1;
    const QString s = QString::fromStdWString(hdr).trimmed();
    if (!s.startsWith(QLatin1String("bytes "), Qt::CaseInsensitive)) return false;

    const QString rest = s.mid(6).trimmed();
    const int slash = rest.indexOf(QLatin1Char('/'));
    if (slash < 0) return false;

    const QString range_part = rest.left(slash).trimmed();
    const QString total_part = rest.mid(slash + 1).trimmed();
    const int dash = range_part.indexOf(QLatin1Char('-'));
    if (dash < 0) return false;

    bool ok_start = false;
    const qint64 st = range_part.left(dash).trimmed().toLongLong(&ok_start);
    if (!ok_start || st < 0) return false;
    out_start = st;

    if (total_part != QLatin1String("*")) {
        bool ok_total = false;
        const qint64 tot = total_part.toLongLong(&ok_total);
        if (ok_total && tot > 0) {
            out_total = tot;
        }
    }
    return true;
}

bool is_redirect_status(DWORD status) {
    return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

struct OpenedRequest {
    bool ok = false;
    bool cancelled = false;
    DWORD status_code = 0;
    WinHttpHandle hConnect;
    WinHttpHandle hRequest;
    ParsedUrl final_url;
    QString error;
};

// Opens a GET request following 301/302/303/307/308 redirects manually (max 10 hops)
// using WINHTTP_OPTION_REDIRECT_POLICY_NEVER so cross-host HF LFS/XetHub redirects
// preserve Range headers and allow immediate cancellation between hops.
OpenedRequest open_get_following_redirects(
    HINTERNET hSession,
    const QString& initial_url,
    qint64 range_offset,
    const std::atomic<bool>& cancel_flag)
{
    OpenedRequest out;
    ParsedUrl current = crack_url(initial_url.toStdWString());
    if (!current.valid) {
        out.error = QString("Invalid download URL: %1").arg(initial_url);
        return out;
    }

    for (int hop = 0; hop <= kMaxRedirects; ++hop) {
        if (cancel_flag.load()) {
            out.cancelled = true;
            return out;
        }

        WinHttpHandle hConnect(WinHttpConnect(hSession, current.host.c_str(), current.port, 0));
        if (!hConnect) {
            out.error = QString("WinHttpConnect failed for %1 (err=%2)")
                .arg(QString::fromStdWString(current.host))
                .arg(GetLastError());
            return out;
        }

        const DWORD req_flags = current.is_https ? WINHTTP_FLAG_SECURE : 0;
        WinHttpHandle hRequest(WinHttpOpenRequest(
            hConnect.get(),
            L"GET",
            current.path_and_query.c_str(),
            nullptr,
            WINHTTP_NO_REFERER,
            WINHTTP_DEFAULT_ACCEPT_TYPES,
            req_flags));
        if (!hRequest) {
            out.error = QString("WinHttpOpenRequest failed (err=%1)").arg(GetLastError());
            return out;
        }

        WinHttpSetTimeouts(
            hRequest.get(),
            kResolveTimeoutMs,
            kConnectTimeoutMs,
            kSendTimeoutMs,
            kReceiveTimeoutMs);

        DWORD redirect_policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        WinHttpSetOption(
            hRequest.get(),
            WINHTTP_OPTION_REDIRECT_POLICY,
            &redirect_policy,
            sizeof(redirect_policy));

        std::wstring headers = L"Accept-Encoding: identity\r\n";
        if (range_offset > 0) {
            headers += L"Range: bytes=" + std::to_wstring(range_offset) + L"-\r\n";
        }
        WinHttpAddRequestHeaders(
            hRequest.get(),
            headers.c_str(),
            static_cast<DWORD>(headers.size()),
            WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);

        if (cancel_flag.load()) {
            out.cancelled = true;
            return out;
        }

        if (!WinHttpSendRequest(
                hRequest.get(),
                WINHTTP_NO_ADDITIONAL_HEADERS,
                0,
                WINHTTP_NO_REQUEST_DATA,
                0,
                0,
                0)) {
            out.error = QString("WinHttpSendRequest failed (err=%1)").arg(GetLastError());
            return out;
        }

        if (cancel_flag.load()) {
            out.cancelled = true;
            return out;
        }

        if (!WinHttpReceiveResponse(hRequest.get(), nullptr)) {
            out.error = QString("WinHttpReceiveResponse failed (err=%1)").arg(GetLastError());
            return out;
        }

        const DWORD status = query_status_code(hRequest.get());
        if (is_redirect_status(status)) {
            if (hop == kMaxRedirects) {
                out.status_code = status;
                out.error = QString("Too many HTTP redirects (max %1)").arg(kMaxRedirects);
                return out;
            }
            const std::wstring loc = query_header_wstring(hRequest.get(), WINHTTP_QUERY_LOCATION);
            if (loc.empty()) {
                out.status_code = status;
                out.error = QString("HTTP %1 redirect missing Location header").arg(status);
                return out;
            }
            const std::wstring next_full = resolve_redirect_url(current, loc);
            const ParsedUrl next_parsed = crack_url(next_full);
            if (!next_parsed.valid) {
                out.status_code = status;
                out.error = QString("Invalid redirect target from HTTP %1").arg(status);
                return out;
            }
            LOG_INFO(QString("[ModelDownloader] Redirect %1 (hop %2) -> %3")
                .arg(status)
                .arg(hop + 1)
                .arg(redact_url_for_log(next_parsed)));
            current = next_parsed;
            continue;
        }

        out.ok = true;
        out.status_code = status;
        out.hConnect = std::move(hConnect);
        out.hRequest = std::move(hRequest);
        out.final_url = current;
        return out;
    }

    out.error = QStringLiteral("Redirect loop terminated unexpectedly");
    return out;
}

bool fetch_small_bytes(
    HINTERNET hSession,
    const QString& url,
    const std::atomic<bool>& cancel_flag,
    QByteArray& out_body,
    QString& out_error)
{
    out_body.clear();
    OpenedRequest req = open_get_following_redirects(hSession, url, 0, cancel_flag);
    if (req.cancelled) {
        out_error = QStringLiteral("Cancelled");
        return false;
    }
    if (!req.ok) {
        out_error = req.error;
        return false;
    }
    if (req.status_code != 200) {
        out_error = QString("HTTP %1").arg(req.status_code);
        return false;
    }

    std::vector<char> buf(kReadChunkBytes);
    constexpr qint64 kMaxManifestBytes = 8 * 1024 * 1024;
    for (;;) {
        if (cancel_flag.load()) {
            out_error = QStringLiteral("Cancelled");
            return false;
        }
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(req.hRequest.get(), &avail)) {
            out_error = QString("WinHttpQueryDataAvailable failed (err=%1)").arg(GetLastError());
            return false;
        }
        if (avail == 0) break;

        const DWORD to_read = std::min<DWORD>(avail, kReadChunkBytes);
        DWORD read_bytes = 0;
        if (!WinHttpReadData(req.hRequest.get(), buf.data(), to_read, &read_bytes)) {
            out_error = QString("WinHttpReadData failed (err=%1)").arg(GetLastError());
            return false;
        }
        if (read_bytes == 0) break;
        if (out_body.size() + static_cast<qint64>(read_bytes) > kMaxManifestBytes) {
            out_error = QStringLiteral("Manifest response exceeded safety limit");
            return false;
        }
        out_body.append(buf.data(), static_cast<qsizetype>(read_bytes));
    }
    return !out_body.isEmpty();
}

bool atomic_replace_file(const QString& part_path, const QString& final_path, QString& out_error) {
    const std::wstring src = QDir::toNativeSeparators(part_path).toStdWString();
    const std::wstring dst = QDir::toNativeSeparators(final_path).toStdWString();
    DWORD last_err = 0;
    for (int attempt = 0; attempt < 4; ++attempt) {
        if (MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            return true;
        }
        last_err = GetLastError();
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
    }
    out_error = QString("Failed to finalize %1 (Win32 err=%2)")
        .arg(QFileInfo(final_path).fileName())
        .arg(last_err);
    return false;
}

bool write_bytes_atomically(const QString& dest_dir, const QString& filename, const QByteArray& data, QString& out_error) {
    const QString final_path = QDir(dest_dir).filePath(filename);
    const QString part_path  = final_path + QStringLiteral(".part");

    QFile f(part_path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        out_error = QString("Failed to open %1 for writing").arg(part_path);
        return false;
    }
    const qint64 written = f.write(data);
    const bool flushed = f.flush();
    f.close();

    if (written != data.size() || !flushed) {
        QFile::remove(part_path);
        out_error = QString("Failed to write %1 to disk").arg(filename);
        return false;
    }
    return atomic_replace_file(part_path, final_path, out_error);
}

bool is_existing_file_valid(const QString& final_path, qint64 expected_bytes, bool is_json, qint64& out_existing_size) {
    out_existing_size = 0;
    const QFileInfo fi(final_path);
    if (!fi.exists() || !fi.isFile()) return false;
    const qint64 sz = fi.size();
    if (sz <= 0) return false;

    if (is_json) {
        if (sz > kMinExistingJsonBytes) {
            out_existing_size = sz;
            return true;
        }
        return false;
    }

    if (final_path.endsWith(QLatin1String(".xml"), Qt::CaseInsensitive)) {
        if (sz >= kMinExistingXmlBytes) {
            out_existing_size = sz;
            return true;
        }
        return false;
    }

    if ((final_path.endsWith(QLatin1String(".trt"), Qt::CaseInsensitive)
            || final_path.endsWith(QLatin1String(".bin"), Qt::CaseInsensitive))
        && expected_bytes > 0) {
        const qint64 min_ok = static_cast<qint64>(static_cast<double>(expected_bytes) * 0.90);
        if (sz >= min_ok) {
            out_existing_size = sz;
            return true;
        }
        return false;
    }

    out_existing_size = sz;
    return true;
}

} // namespace

// ============================================================================
// ModelDownloader
// ============================================================================

ModelDownloader::ModelDownloader(QObject* parent) : QObject(parent) {
    qRegisterMetaType<DownloadProgress>("DownloadProgress");
}

ModelDownloader::~ModelDownloader() {
    cancel();
    join_previous_thread();
}

bool ModelDownloader::is_running() const {
    return m_running.load();
}

void ModelDownloader::cancel() {
    m_cancel.store(true);
}

void ModelDownloader::join_previous_thread() {
    if (m_worker.joinable()) {
        m_worker.join();
    }
}

bool ModelDownloader::start_pack_download(
    const QString& sm_folder,
    const QString& arch_label,
    const QString& dest_dir,
    int pack_tier)
{
    const int clamped_tier = std::clamp(pack_tier, 1, 3);
    const QString clean_sm = sm_folder.trimmed();
    const bool is_openvino = (clean_sm.compare(QLatin1String("openvino"), Qt::CaseInsensitive) == 0);
    QVector<FileJob> jobs;

    if (is_openvino) {
        const auto& catalog = model_setup_dialog::openvino_model_catalog();
        for (const ModelCatalogEntry& entry : catalog) {
            if (entry.min_pack > clamped_tier) continue;
            const QString stem = strip_model_ext(entry.filename);

            FileJob xml_job;
            xml_job.role = entry.role + QStringLiteral(" (IR)");
            xml_job.filename = stem + QStringLiteral(".xml");
            xml_job.expected_bytes = kFallbackXmlBytes;
            xml_job.is_manifest = false;
            xml_job.is_json = false;
            jobs.push_back(std::move(xml_job));

            FileJob bin_job;
            bin_job.role = entry.role;
            bin_job.filename = stem + QStringLiteral(".bin");
            bin_job.expected_bytes = static_cast<qint64>(std::llround(entry.size_mib * 1024.0 * 1024.0));
            bin_job.is_manifest = false;
            bin_job.is_json = false;
            jobs.push_back(std::move(bin_job));
        }
    }
    else {
        const auto& catalog = model_setup_dialog::model_catalog();
        for (const ModelCatalogEntry& entry : catalog) {
            if (entry.min_pack > clamped_tier) continue;
            FileJob job;
            job.role = entry.role;
            job.filename = entry.filename;
            job.expected_bytes = static_cast<qint64>(std::llround(entry.size_mib * 1024.0 * 1024.0));
            job.is_manifest = false;
            job.is_json = entry.filename.endsWith(QLatin1String(".json"), Qt::CaseInsensitive);
            jobs.push_back(std::move(job));
        }
    }

    if (clamped_tier >= 3) {
        FileJob vocab;
        vocab.role = QStringLiteral("OCR Vocabulary");
        vocab.filename = QStringLiteral("ocr_vocab_16384.json");
        vocab.expected_bytes = kFallbackVocabBytes;
        vocab.is_manifest = false;
        vocab.is_json = true;
        jobs.push_back(std::move(vocab));
    }

    FileJob manifest;
    manifest.role = is_openvino ? QStringLiteral("Model Manifest") : QStringLiteral("Engine Manifest");
    manifest.filename = QStringLiteral("manifest.json");
    manifest.expected_bytes = kFallbackManifestBytes;
    manifest.is_manifest = true;
    manifest.is_json = true;
    jobs.push_back(std::move(manifest));

    return launch_worker(clean_sm, arch_label, dest_dir, clamped_tier, std::move(jobs));
}

bool ModelDownloader::start_specific_files_download(
    const QString& sm_folder,
    const QString& arch_label,
    const QString& dest_dir,
    const QStringList& filenames)
{
    QVector<FileJob> jobs;
    const QString clean_sm = sm_folder.trimmed();
    const bool is_openvino = (clean_sm.compare(QLatin1String("openvino"), Qt::CaseInsensitive) == 0);
    const auto& catalog = model_setup_dialog::catalog_for_folder(clean_sm);

    QStringList seen;
    for (const QString& raw_name : filenames) {
        const QString name = raw_name.trimmed();
        if (name.isEmpty() || seen.contains(name, Qt::CaseInsensitive)) continue;
        seen.push_back(name);

        FileJob job;
        job.filename = name;
        job.is_manifest = (name.compare(QLatin1String("manifest.json"), Qt::CaseInsensitive) == 0);
        job.is_json = name.endsWith(QLatin1String(".json"), Qt::CaseInsensitive);

        bool matched_catalog = false;
        for (const ModelCatalogEntry& entry : catalog) {
            if (is_openvino) {
                const QString stem = strip_model_ext(entry.filename);
                if (name.compare(stem + QStringLiteral(".xml"), Qt::CaseInsensitive) == 0) {
                    job.role = entry.role + QStringLiteral(" (IR)");
                    job.expected_bytes = kFallbackXmlBytes;
                    matched_catalog = true;
                    break;
                }
                if (name.compare(stem + QStringLiteral(".bin"), Qt::CaseInsensitive) == 0) {
                    job.role = entry.role;
                    job.expected_bytes = static_cast<qint64>(std::llround(entry.size_mib * 1024.0 * 1024.0));
                    matched_catalog = true;
                    break;
                }
            }
            else if (entry.filename.compare(name, Qt::CaseInsensitive) == 0) {
                job.role = entry.role;
                job.expected_bytes = static_cast<qint64>(std::llround(entry.size_mib * 1024.0 * 1024.0));
                matched_catalog = true;
                break;
            }
        }
        if (!matched_catalog) {
            if (name.compare(QLatin1String("ocr_vocab_16384.json"), Qt::CaseInsensitive) == 0) {
                job.role = QStringLiteral("OCR Vocabulary");
                job.expected_bytes = kFallbackVocabBytes;
            }
            else if (job.is_manifest) {
                job.role = is_openvino ? QStringLiteral("Model Manifest") : QStringLiteral("Engine Manifest");
                job.expected_bytes = kFallbackManifestBytes;
            }
            else if (name.endsWith(QLatin1String(".xml"), Qt::CaseInsensitive)) {
                job.role = name;
                job.expected_bytes = kFallbackXmlBytes;
            }
            else {
                job.role = name;
                job.expected_bytes = 0;
            }
        }
        jobs.push_back(std::move(job));
    }

    if (jobs.isEmpty()) {
        LOG_WARN("[ModelDownloader] start_specific_files_download called with empty file list");
        return false;
    }

    return launch_worker(clean_sm, arch_label, dest_dir, 3, std::move(jobs));
}

bool ModelDownloader::launch_worker(
    const QString& sm_folder,
    const QString& arch_label,
    const QString& dest_dir,
    int pack_tier,
    QVector<FileJob> jobs)
{
    if (sm_folder.trimmed().isEmpty() || dest_dir.trimmed().isEmpty() || jobs.isEmpty()) {
        LOG_WARN("[ModelDownloader] Invalid download parameters");
        return false;
    }

    bool expected_false = false;
    if (!m_running.compare_exchange_strong(expected_false, true)) {
        LOG_WARN("[ModelDownloader] Download already in progress");
        return false;
    }

    join_previous_thread();
    m_cancel.store(false);

    QString clean_sm = sm_folder.trimmed();
    if (clean_sm.compare(QLatin1String("openvino"), Qt::CaseInsensitive) == 0) {
        clean_sm = QStringLiteral("openvino");
    }
    const QString clean_arch = arch_label.trimmed().isEmpty() ? clean_sm : arch_label.trimmed();
    const QString clean_dest = QDir::cleanPath(dest_dir.trimmed());

    m_worker = std::thread(
        &ModelDownloader::worker_main,
        this,
        clean_sm,
        clean_arch,
        clean_dest,
        pack_tier,
        std::move(jobs));
    return true;
}

void ModelDownloader::worker_main(
    QString sm_folder,
    QString arch_label,
    QString dest_dir,
    int pack_tier,
    QVector<FileJob> jobs)
{
    const int total_files = static_cast<int>(jobs.size());
    const QString kCancelledMsg = QStringLiteral("Download cancelled \u2014 partial progress kept for resume.");
    auto finish = [this](bool ok, bool cancelled, const QString& msg) {
        m_running.store(false);
        emit download_finished(ok, cancelled, msg);
    };

    LOG_INFO(QString("[ModelDownloader] Starting download: arch=%1 (%2), pack=%3, files=%4, dest=%5")
        .arg(arch_label, sm_folder)
        .arg(pack_tier)
        .arg(total_files)
        .arg(dest_dir));

    emit download_started(sm_folder, arch_label, pack_tier, total_files);

    if (!QDir().mkpath(dest_dir)) {
        const QString err = QString("Could not create models directory: %1").arg(QDir::toNativeSeparators(dest_dir));
        LOG_ERROR(QString("[ModelDownloader] %1").arg(err));
        finish(false, false, err);
        return;
    }

    WinHttpHandle hSession = open_winhttp_session();
    if (!hSession) {
        const QString err = QString("Failed to initialize WinHTTP session (err=%1)").arg(GetLastError());
        LOG_ERROR(QString("[ModelDownloader] %1").arg(err));
        finish(false, false, err);
        return;
    }

    // 1. Fetch <sm_folder>/manifest.json in memory first to refine per-model sizes.
    QByteArray manifest_bytes;
    {
        QString manifest_err;
        const QString raw_manifest_url = hf_raw_url(sm_folder, QStringLiteral("manifest.json"));
        bool got_manifest = fetch_small_bytes(hSession.get(), raw_manifest_url, m_cancel, manifest_bytes, manifest_err);
        if (!got_manifest && !m_cancel.load()) {
            const QString resolve_manifest_url = hf_resolve_url(sm_folder, QStringLiteral("manifest.json"));
            got_manifest = fetch_small_bytes(hSession.get(), resolve_manifest_url, m_cancel, manifest_bytes, manifest_err);
        }

        if (m_cancel.load()) {
            finish(false, true, QStringLiteral("Download cancelled."));
            return;
        }

        if (got_manifest) {
            QJsonParseError jerr{};
            const QJsonDocument doc = QJsonDocument::fromJson(manifest_bytes, &jerr);
            if (jerr.error == QJsonParseError::NoError && doc.isObject()) {
                QHash<QString, qint64> exact_sizes;
                const QJsonObject models_obj = doc.object().value(QStringLiteral("models")).toObject();
                for (auto it = models_obj.begin(); it != models_obj.end(); ++it) {
                    const QJsonObject m = it.value().toObject();
                    const double size_mib = m.value(QStringLiteral("size_mib")).toDouble(0.0);
                    const qint64 size_bytes = (size_mib > 0.0)
                        ? static_cast<qint64>(std::llround(size_mib * 1024.0 * 1024.0))
                        : 0;

                    // TensorRT-RTX manifest entry ("file": "*.trt")
                    const QString fname = m.value(QStringLiteral("file")).toString();
                    if (!fname.isEmpty() && size_bytes > 0) {
                        exact_sizes.insert(fname.toLower(), size_bytes);
                    }

                    // OpenVINO IR manifest entry ("bin": "*.bin", "xml": "*.xml")
                    const QString bin_name = m.value(QStringLiteral("bin")).toString();
                    if (!bin_name.isEmpty() && size_bytes > 0) {
                        exact_sizes.insert(bin_name.toLower(), size_bytes);
                    }
                    const QString xml_name = m.value(QStringLiteral("xml")).toString();
                    if (!xml_name.isEmpty()) {
                        const double xml_mib = m.value(QStringLiteral("xml_size_mib")).toDouble(0.0);
                        const qint64 xml_bytes = (xml_mib > 0.0)
                            ? static_cast<qint64>(std::llround(xml_mib * 1024.0 * 1024.0))
                            : kFallbackXmlBytes;
                        exact_sizes.insert(xml_name.toLower(), xml_bytes);
                    }
                }
                for (FileJob& job : jobs) {
                    if (job.is_manifest) {
                        job.expected_bytes = manifest_bytes.size();
                    }
                    else {
                        const auto found = exact_sizes.constFind(job.filename.toLower());
                        if (found != exact_sizes.cend() && found.value() > 0) {
                            job.expected_bytes = found.value();
                        }
                    }
                }
                LOG_INFO(QString("[ModelDownloader] Loaded manifest.json (%1 bytes, %2 models indexed)")
                    .arg(manifest_bytes.size())
                    .arg(exact_sizes.size()));
            }
            else {
                LOG_WARN(QString("[ModelDownloader] manifest.json parse warning: %1").arg(jerr.errorString()));
                manifest_bytes.clear();
            }
        }
        else {
            LOG_WARN(QString("[ModelDownloader] Could not prefetch manifest.json (%1); using catalog estimates")
                .arg(manifest_err));
        }
    }

    // 2. Inspect existing files on disk so already-present files count accurately toward overall progress.
    QVector<bool> job_skipped(total_files, false);
    QVector<qint64> job_totals(total_files, 0);
    qint64 overall_total = 0;
    qint64 completed_overall_bytes = 0;
    int completed_count = 0;

    for (int i = 0; i < total_files; ++i) {
        const QString final_path = QDir(dest_dir).filePath(jobs[i].filename);
        qint64 existing_sz = 0;
        if (is_existing_file_valid(final_path, jobs[i].expected_bytes, jobs[i].is_json, existing_sz)) {
            job_skipped[i] = true;
            job_totals[i] = existing_sz;
            overall_total += existing_sz;
            completed_overall_bytes += existing_sz;
            ++completed_count;
            LOG_INFO(QString("[ModelDownloader] Skipping already-present file: %1 (%2 bytes)")
                .arg(jobs[i].filename)
                .arg(existing_sz));
        }
        else {
            job_totals[i] = std::max<qint64>(0, jobs[i].expected_bytes);
            overall_total += job_totals[i];
        }
    }

    // Speed & ETA tracking (measures newly transferred network bytes only)
    double ema_speed_bps = 0.0;
    qint64 bytes_since_sample = 0;
    auto last_sample_time = std::chrono::steady_clock::now();
    auto last_emit_time   = last_sample_time - std::chrono::milliseconds(200);

    auto make_progress = [&](int idx, qint64 cur_file_bytes, qint64 cur_file_total) -> DownloadProgress {
        DownloadProgress p;
        p.sm_folder = sm_folder;
        p.arch_label = arch_label;
        p.pack_tier = pack_tier;
        p.file_index = std::min(total_files, completed_count + 1);
        p.total_files = total_files;
        p.current_role = jobs[idx].role;
        p.current_filename = jobs[idx].filename;
        p.file_bytes = cur_file_bytes;
        p.file_total = cur_file_total;
        p.overall_bytes = completed_overall_bytes + cur_file_bytes;
        p.overall_total = std::max(overall_total, p.overall_bytes);
        p.speed_bps = ema_speed_bps;
        if (ema_speed_bps > 1024.0 && p.overall_total > p.overall_bytes) {
            const double rem = static_cast<double>(p.overall_total - p.overall_bytes);
            p.eta_seconds = static_cast<int>(std::llround(rem / ema_speed_bps));
        }
        else if (p.overall_total > 0 && p.overall_bytes >= p.overall_total) {
            p.eta_seconds = 0;
        }
        else {
            p.eta_seconds = -1;
        }
        return p;
    };

    // If every single requested file was already present on disk, complete cleanly right away.
    if (completed_count == total_files) {
        if (total_files > 0) {
            const int last_idx = total_files - 1;
            DownloadProgress done_p = make_progress(last_idx, 0, job_totals[last_idx]);
            done_p.file_bytes = job_totals[last_idx];
            done_p.overall_bytes = overall_total;
            done_p.overall_total = overall_total;
            done_p.eta_seconds = 0;
            emit progress_changed(done_p);
        }
        finish(true, false, QString("All %1 model files are already installed.").arg(total_files));
        return;
    }

    int downloaded_files = 0;

    // 3. Process remaining files sequentially with resumable .part support.
    for (int i = 0; i < total_files; ++i) {
        if (m_cancel.load()) {
            finish(false, true, kCancelledMsg);
            return;
        }
        if (job_skipped[i]) {
            continue;
        }

        const FileJob& job = jobs[i];
        const QString final_path = QDir(dest_dir).filePath(job.filename);
        const QString part_path  = final_path + QStringLiteral(".part");

        // Fast path for manifest.json if we already fetched it cleanly from Hugging Face above.
        if (job.is_manifest && !manifest_bytes.isEmpty()) {
            emit progress_changed(make_progress(i, 0, manifest_bytes.size()));
            QString write_err;
            if (!write_bytes_atomically(dest_dir, job.filename, manifest_bytes, write_err)) {
                LOG_ERROR(QString("[ModelDownloader] %1").arg(write_err));
                finish(false, false, write_err);
                return;
            }
            const qint64 final_sz = manifest_bytes.size();
            overall_total += (final_sz - job_totals[i]);
            job_totals[i] = final_sz;
            completed_overall_bytes += final_sz;
            ++completed_count;
            ++downloaded_files;

            DownloadProgress p = make_progress(i, 0, final_sz);
            p.file_index = std::min(total_files, completed_count);
            p.file_bytes = final_sz;
            p.overall_bytes = completed_overall_bytes;
            emit progress_changed(p);
            emit file_completed(job.filename, completed_count, total_files);
            continue;
        }

        const QString file_url = hf_resolve_url(sm_folder, job.filename);
        bool file_ok = false;
        QString file_error;

        for (int attempt = 0; attempt <= kMaxRetries; ++attempt) {
            if (m_cancel.load()) {
                finish(false, true, kCancelledMsg);
                return;
            }

            if (attempt > 0) {
                LOG_WARN(QString("[ModelDownloader] Retrying %1 (attempt %2/%3) after: %4")
                    .arg(job.filename)
                    .arg(attempt + 1)
                    .arg(kMaxRetries + 1)
                    .arg(file_error));
                if (!sleep_cancellable_ms(m_cancel, 800 * attempt)) {
                    finish(false, true, kCancelledMsg);
                    return;
                }
            }

            bool retried_after_416 = false;
            bool permanent_failure = false;

            for (;;) {
                qint64 resume_offset = 0;
                const QFileInfo part_fi(part_path);
                if (part_fi.exists() && part_fi.isFile() && part_fi.size() > 0) {
                    resume_offset = part_fi.size();
                }

                // Emit initial progress for this file right away so UI updates immediately.
                emit progress_changed(make_progress(i, resume_offset, std::max(job_totals[i], resume_offset)));

                OpenedRequest req = open_get_following_redirects(
                    hSession.get(),
                    file_url,
                    resume_offset,
                    m_cancel);

                if (req.cancelled || m_cancel.load()) {
                    finish(false, true, kCancelledMsg);
                    return;
                }

                if (!req.ok) {
                    file_error = req.error;
                    break; // retryable network error
                }

                // Handle 416 Range Not Satisfiable: discard stale .part and restart from 0.
                if (req.status_code == 416 && resume_offset > 0 && !retried_after_416) {
                    LOG_WARN(QString("[ModelDownloader] HTTP 416 for %1 at offset %2; restarting from 0")
                        .arg(job.filename)
                        .arg(resume_offset));
                    QFile::remove(part_path);
                    retried_after_416 = true;
                    continue;
                }

                if (req.status_code != 200 && req.status_code != 206) {
                    file_error = QString("HTTP %1 downloading %2").arg(req.status_code).arg(job.filename);
                    const bool retryable = (req.status_code == 429 || req.status_code >= 500);
                    if (!retryable) {
                        permanent_failure = true;
                    }
                    break;
                }

                const qint64 content_len = query_content_length(req.hRequest.get());
                qint64 file_bytes = 0;
                qint64 expected_file_total = -1;
                bool append_mode = false;

                if (req.status_code == 206 && resume_offset > 0) {
                    qint64 cr_start = -1;
                    qint64 cr_total = -1;
                    const std::wstring cr_hdr = query_header_wstring(req.hRequest.get(), WINHTTP_QUERY_CONTENT_RANGE);
                    const bool has_cr = parse_content_range(cr_hdr, cr_start, cr_total);
                    if (has_cr && cr_start != resume_offset) {
                        LOG_WARN(QString("[ModelDownloader] Content-Range mismatch (%1 vs %2) for %3; restarting from 0")
                            .arg(cr_start)
                            .arg(resume_offset)
                            .arg(job.filename));
                        QFile::remove(part_path);
                        if (!retried_after_416) {
                            retried_after_416 = true;
                            continue;
                        }
                        file_error = QString("Server returned mismatched Content-Range for %1").arg(job.filename);
                        permanent_failure = true;
                        break;
                    }
                    append_mode = true;
                    file_bytes = resume_offset;
                    if (cr_total > 0) {
                        expected_file_total = cr_total;
                    }
                    else if (content_len > 0) {
                        expected_file_total = resume_offset + content_len;
                    }
                }
                else {
                    // HTTP 200 OK -> server sent full content from byte 0
                    append_mode = false;
                    file_bytes = 0;
                    if (content_len > 0) {
                        expected_file_total = content_len;
                    }
                }

                // Refine overall_total with exact Content-Length / Content-Range total.
                if (expected_file_total > 0) {
                    overall_total += (expected_file_total - job_totals[i]);
                    job_totals[i] = expected_file_total;
                }

                QFile part_file(part_path);
                bool opened = false;
                if (append_mode) {
                    opened = part_file.open(QIODevice::ReadWrite);
                    if (opened) {
                        if (part_file.size() != resume_offset) {
                            part_file.resize(resume_offset);
                        }
                        opened = part_file.seek(resume_offset);
                    }
                }
                else {
                    opened = part_file.open(QIODevice::WriteOnly | QIODevice::Truncate);
                }

                if (!opened) {
                    file_error = QString("Cannot open %1 for writing: %2")
                        .arg(QFileInfo(part_path).fileName(), part_file.errorString());
                    permanent_failure = true;
                    break;
                }

                emit progress_changed(make_progress(i, file_bytes, expected_file_total > 0 ? expected_file_total : job_totals[i]));

                std::vector<char> buf(kReadChunkBytes);
                bool stream_ok = true;
                bool disk_error = false;
                last_sample_time = std::chrono::steady_clock::now();
                bytes_since_sample = 0;

                for (;;) {
                    if (m_cancel.load()) {
                        part_file.flush();
                        part_file.close();
                        if (file_bytes == 0) {
                            QFile::remove(part_path);
                        }
                        finish(false, true, kCancelledMsg);
                        return;
                    }

                    DWORD avail = 0;
                    if (!WinHttpQueryDataAvailable(req.hRequest.get(), &avail)) {
                        file_error = QString("WinHttpQueryDataAvailable failed for %1 (err=%2)")
                            .arg(job.filename)
                            .arg(GetLastError());
                        stream_ok = false;
                        break;
                    }
                    if (avail == 0) {
                        break; // clean EOF
                    }

                    const DWORD to_read = std::min<DWORD>(avail, kReadChunkBytes);
                    DWORD read_bytes = 0;
                    if (!WinHttpReadData(req.hRequest.get(), buf.data(), to_read, &read_bytes)) {
                        file_error = QString("WinHttpReadData failed for %1 (err=%2)")
                            .arg(job.filename)
                            .arg(GetLastError());
                        stream_ok = false;
                        break;
                    }
                    if (read_bytes == 0) {
                        break;
                    }

                    const qint64 written = part_file.write(buf.data(), static_cast<qint64>(read_bytes));
                    if (written != static_cast<qint64>(read_bytes)) {
                        file_error = QString("Disk write error saving %1: %2")
                            .arg(job.filename, part_file.errorString());
                        stream_ok = false;
                        disk_error = true;
                        break;
                    }

                    file_bytes += written;
                    bytes_since_sample += written;

                    const auto now = std::chrono::steady_clock::now();
                    const double emit_ms = std::chrono::duration<double, std::milli>(now - last_emit_time).count();
                    if (emit_ms >= 100.0) {
                        const double dt_s = std::chrono::duration<double>(now - last_sample_time).count();
                        if (dt_s >= 0.05 && bytes_since_sample > 0) {
                            const double inst_bps = static_cast<double>(bytes_since_sample) / dt_s;
                            if (ema_speed_bps <= 0.0) {
                                ema_speed_bps = inst_bps;
                            }
                            else {
                                ema_speed_bps = 0.25 * inst_bps + 0.75 * ema_speed_bps;
                            }
                            bytes_since_sample = 0;
                            last_sample_time = now;
                        }
                        last_emit_time = now;
                        const qint64 disp_total = expected_file_total > 0
                            ? expected_file_total
                            : std::max(job_totals[i], file_bytes);
                        emit progress_changed(make_progress(i, file_bytes, disp_total));
                    }
                }

                const bool flush_ok = part_file.flush();
                part_file.close();

                if (!stream_ok || !flush_ok) {
                    if (!flush_ok && file_error.isEmpty()) {
                        file_error = QString("Failed to flush %1 to disk").arg(job.filename);
                        disk_error = true;
                    }
                    if (file_bytes == 0) {
                        QFile::remove(part_path);
                    }
                    if (disk_error) {
                        permanent_failure = true;
                    }
                    break;
                }

                // Verify non-zero and exact Content-Length match if server provided one.
                if (file_bytes <= 0) {
                    QFile::remove(part_path);
                    file_error = QString("Empty response received for %1").arg(job.filename);
                    break;
                }
                if (expected_file_total > 0 && file_bytes != expected_file_total) {
                    file_error = QString("Incomplete transfer for %1 (%2 / %3 bytes)")
                        .arg(job.filename)
                        .arg(file_bytes)
                        .arg(expected_file_total);
                    // Keep .part if under-sized so retry resumes from file_bytes; drop if over-sized.
                    if (file_bytes > expected_file_total) {
                        QFile::remove(part_path);
                    }
                    break;
                }

                // Atomically promote <filename>.part -> <filename>
                QString rename_err;
                if (!atomic_replace_file(part_path, final_path, rename_err)) {
                    file_error = rename_err;
                    permanent_failure = true;
                    break;
                }

                // Finalize accounting for this file.
                overall_total += (file_bytes - job_totals[i]);
                job_totals[i] = file_bytes;
                completed_overall_bytes += file_bytes;
                ++completed_count;
                ++downloaded_files;

                DownloadProgress done_p = make_progress(i, 0, file_bytes);
                done_p.file_index = std::min(total_files, completed_count);
                done_p.file_bytes = file_bytes;
                done_p.overall_bytes = completed_overall_bytes;
                emit progress_changed(done_p);
                emit file_completed(job.filename, completed_count, total_files);

                LOG_INFO(QString("[ModelDownloader] Completed %1 (%2 bytes, %3/%4)")
                    .arg(job.filename)
                    .arg(file_bytes)
                    .arg(completed_count)
                    .arg(total_files));

                file_ok = true;
                break;
            }

            if (file_ok || permanent_failure) {
                break;
            }
        }

        if (!file_ok) {
            if (m_cancel.load()) {
                finish(false, true, kCancelledMsg);
                return;
            }
            LOG_ERROR(QString("[ModelDownloader] Failed %1: %2").arg(job.filename, file_error));
            finish(false, false, file_error);
            return;
        }
    }

    const QString summary = QString("Downloaded %1 model file%2 for %3.")
        .arg(downloaded_files)
        .arg(downloaded_files == 1 ? QString() : QStringLiteral("s"), arch_label);
    LOG_INFO(QString("[ModelDownloader] %1").arg(summary));
    finish(true, false, summary);
}
