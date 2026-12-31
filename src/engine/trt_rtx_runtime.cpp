#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dxgi1_4.h>

#include "src/engine/trt_rtx_runtime.h"
#include "src/diagnostics/logger.h"

#include <QByteArray>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QStandardPaths>
#include <QStringList>

#include <algorithm>
#include <cstdlib>
#include <string>

namespace axis_engine {

namespace {

class TrtLogger final : public nvinfer1::ILogger {
public:
    void log(Severity severity, nvinfer1::AsciiChar const* msg) noexcept override {
        if (!msg) {
            return;
        }
        try {
            const QString text = QStringLiteral("[TRT-RTX] ") + QString::fromUtf8(msg);
            switch (severity) {
            case Severity::kINTERNAL_ERROR:
            case Severity::kERROR:
                LOG_ERROR(text);
                break;
            case Severity::kWARNING:
                LOG_WARN(text);
                break;
            case Severity::kINFO:
                LOG_TRACE(text);
                break;
            case Severity::kVERBOSE:
            default:
                break;
            }
        }
        catch (...) {
            // ILogger::log is noexcept; swallow any exception.
        }
    }
};

using CreateInferRuntimeFn = void* (*)(void*, int32_t);
using GetInferLibVersionFn = int32_t (*)();

QString env_var_qstring(const wchar_t* name) {
    if (!name) {
        return {};
    }
    const DWORD needed = ::GetEnvironmentVariableW(name, nullptr, 0);
    if (needed == 0) {
        return {};
    }
    std::wstring buf(static_cast<size_t>(needed), L'\0');
    const DWORD written = ::GetEnvironmentVariableW(name, buf.data(), needed);
    if (written == 0) {
        return {};
    }
    buf.resize(static_cast<size_t>(written));
    return QString::fromStdWString(buf);
}

QString format_win32_error(DWORD code) {
    wchar_t* msg_buf = nullptr;
    const DWORD len = ::FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr,
        code,
        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<LPWSTR>(&msg_buf),
        0,
        nullptr);
    QString out;
    if (len > 0 && msg_buf) {
        out = QString::fromWCharArray(msg_buf, static_cast<int>(len)).trimmed();
        ::LocalFree(msg_buf);
    }
    else {
        out = QStringLiteral("Win32 error %1").arg(static_cast<unsigned long>(code));
    }
    return out;
}

} // namespace

// ============================================================================
// GpuBuffer
// ============================================================================

bool GpuBuffer::ensure(size_t bytes) {
    if (bytes == 0) {
        return true;
    }
    if (m_ptr != nullptr && m_capacity >= bytes) {
        return true;
    }
    free();
    void* ptr = nullptr;
    const cudaError_t err = cudaMalloc(&ptr, bytes);
    if (err != cudaSuccess || ptr == nullptr) {
        LOG_ERROR(QStringLiteral("[TRT-RTX] cudaMalloc(%1 bytes) failed: %2")
                      .arg(static_cast<qulonglong>(bytes))
                      .arg(QString::fromUtf8(cudaGetErrorString(err))));
        return false;
    }
    m_ptr = ptr;
    m_capacity = bytes;
    return true;
}

void GpuBuffer::free() noexcept {
    if (m_ptr != nullptr) {
        (void)cudaFree(m_ptr);
        m_ptr = nullptr;
        m_capacity = 0;
    }
}

bool GpuBuffer::upload_async(const void* host_src, size_t bytes, cudaStream_t stream) {
    if (bytes == 0) {
        return true;
    }
    if (!host_src) {
        return false;
    }
    if (!ensure(bytes)) {
        return false;
    }
    const cudaError_t err = cudaMemcpyAsync(m_ptr, host_src, bytes, cudaMemcpyHostToDevice, stream);
    if (err != cudaSuccess) {
        LOG_ERROR(QStringLiteral("[TRT-RTX] cudaMemcpyAsync H2D (%1 bytes) failed: %2")
                      .arg(static_cast<qulonglong>(bytes))
                      .arg(QString::fromUtf8(cudaGetErrorString(err))));
        return false;
    }
    return true;
}

bool GpuBuffer::download_async(void* host_dst, size_t bytes, cudaStream_t stream) const {
    if (bytes == 0) {
        return true;
    }
    if (!host_dst || !m_ptr || m_capacity < bytes) {
        return false;
    }
    const cudaError_t err = cudaMemcpyAsync(host_dst, m_ptr, bytes, cudaMemcpyDeviceToHost, stream);
    if (err != cudaSuccess) {
        LOG_ERROR(QStringLiteral("[TRT-RTX] cudaMemcpyAsync D2H (%1 bytes) failed: %2")
                      .arg(static_cast<qulonglong>(bytes))
                      .arg(QString::fromUtf8(cudaGetErrorString(err))));
        return false;
    }
    return true;
}

bool GpuBuffer::zero_async(size_t bytes, cudaStream_t stream) {
    if (bytes == 0) {
        return true;
    }
    if (!ensure(bytes)) {
        return false;
    }
    const cudaError_t err = cudaMemsetAsync(m_ptr, 0, bytes, stream);
    if (err != cudaSuccess) {
        LOG_ERROR(QStringLiteral("[TRT-RTX] cudaMemsetAsync (%1 bytes) failed: %2")
                      .arg(static_cast<qulonglong>(bytes))
                      .arg(QString::fromUtf8(cudaGetErrorString(err))));
        return false;
    }
    return true;
}

// ============================================================================
// TrtEngine
// ============================================================================

size_t TrtEngine::workspace_bytes() const noexcept {
    if (!m_engine) {
        return 0;
    }
    const int64_t sz = m_engine->getDeviceMemorySizeV2();
    return sz > 0 ? static_cast<size_t>(sz) : 0u;
}

bool TrtEngine::set_input_shape(const char* name, const nvinfer1::Dims& dims) {
    if (!m_context || !name) {
        return false;
    }
    return m_context->setInputShape(name, dims);
}

bool TrtEngine::set_tensor_address(const char* name, void* gpu_ptr) {
    if (!m_context || !name) {
        return false;
    }
    return m_context->setTensorAddress(name, gpu_ptr);
}

nvinfer1::Dims TrtEngine::get_tensor_shape(const char* name) const {
    nvinfer1::Dims empty{};
    empty.nbDims = -1;
    if (!m_context || !name) {
        return empty;
    }
    return m_context->getTensorShape(name);
}

nvinfer1::DataType TrtEngine::get_tensor_dtype(const char* name) const {
    if (!m_engine || !name) {
        return nvinfer1::DataType::kFLOAT;
    }
    return m_engine->getTensorDataType(name);
}

bool TrtEngine::enqueue() {
    if (!m_context) {
        return false;
    }
    if (!m_context->enqueueV3(m_stream)) {
        LOG_ERROR(QStringLiteral("[TRT-RTX] enqueueV3 failed for engine '%1'").arg(m_key));
        return false;
    }
    return true;
}

bool TrtEngine::sync() {
    if (!m_stream) {
        return false;
    }
    const cudaError_t err = cudaStreamSynchronize(m_stream);
    if (err != cudaSuccess) {
        LOG_ERROR(QStringLiteral("[TRT-RTX] cudaStreamSynchronize failed for '%1': %2")
                      .arg(m_key, QString::fromUtf8(cudaGetErrorString(err))));
        return false;
    }
    return true;
}

bool TrtEngine::enqueue_and_sync() {
    return enqueue() && sync();
}

bool TrtEngine::save_cache_if_dirty() {
    if (!m_use_cache || !m_runtime_cache || m_cache_path.isEmpty()) {
        return true;
    }
    if (!m_runtime_cache->hasUnserializedChanges()) {
        return true;
    }

    std::unique_ptr<nvinfer1::IHostMemory> mem(m_runtime_cache->serialize());
    if (!mem || !mem->data() || mem->size() == 0) {
        LOG_WARN(QStringLiteral("[TRT-RTX] Runtime cache serialization returned empty buffer for '%1'").arg(m_key));
        return false;
    }

    const QFileInfo fi(m_cache_path);
    QDir parent_dir = fi.dir();
    if (!parent_dir.exists() && !parent_dir.mkpath(QStringLiteral("."))) {
        LOG_WARN(QStringLiteral("[TRT-RTX] Failed to create cache directory '%1'").arg(parent_dir.absolutePath()));
        return false;
    }

    // Prune stale cache files for this engine_key so replaced .trt files do not accumulate on disk.
    if (!m_key.isEmpty()) {
        const QString current_name = fi.fileName();
        const QStringList old_caches = parent_dir.entryList(
            { m_key + QStringLiteral("_*.trtcache") }, QDir::Files);
        for (const QString& old_name : old_caches) {
            if (old_name.compare(current_name, Qt::CaseInsensitive) != 0) {
                QFile::remove(parent_dir.filePath(old_name));
            }
        }
    }

    const QString tmp_path = m_cache_path + QStringLiteral(".tmp");
    QFile out_file(tmp_path);
    if (!out_file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        LOG_WARN(QStringLiteral("[TRT-RTX] Failed to open temp cache file '%1' for writing").arg(tmp_path));
        return false;
    }

    const qint64 expected_bytes = static_cast<qint64>(mem->size());
    const qint64 written = out_file.write(static_cast<const char*>(mem->data()), expected_bytes);
    const bool flushed = out_file.flush();
    out_file.close();

    if (written != expected_bytes || !flushed) {
        QFile::remove(tmp_path);
        LOG_WARN(QStringLiteral("[TRT-RTX] Incomplete write saving runtime cache '%1'").arg(m_cache_path));
        return false;
    }

    const std::wstring w_tmp = QDir::toNativeSeparators(tmp_path).toStdWString();
    const std::wstring w_dst = QDir::toNativeSeparators(m_cache_path).toStdWString();
    if (!::MoveFileExW(w_tmp.c_str(), w_dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        QFile::remove(m_cache_path);
        if (!QFile::rename(tmp_path, m_cache_path)) {
            QFile::remove(tmp_path);
            LOG_WARN(QStringLiteral("[TRT-RTX] Failed to atomically commit runtime cache '%1'").arg(m_cache_path));
            return false;
        }
    }

    LOG_INFO(QStringLiteral("[TRT-RTX] Saved JIT runtime cache for '%1' (%2 KiB) -> %3")
                 .arg(m_key)
                 .arg(static_cast<double>(mem->size()) / 1024.0, 0, 'f', 1)
                 .arg(m_cache_path));
    return true;
}

void TrtEngine::unload() noexcept {
    try {
        if (m_stream != nullptr) {
            (void)cudaStreamSynchronize(m_stream);
        }
        if (m_runtime_cache) {
            (void)save_cache_if_dirty();
        }
    }
    catch (...) {
        // Never propagate exceptions out of noexcept unload().
    }

    // Strict reverse-dependency teardown order: context -> config -> cache -> engine.
    m_context.reset();
    m_runtime_config.reset();
    m_runtime_cache.reset();
    m_engine.reset();
    m_dummy_buf.free();

    if (m_stream != nullptr) {
        (void)cudaStreamDestroy(m_stream);
        m_stream = nullptr;
    }

    m_key.clear();
    m_cache_path.clear();
    m_use_cache = true;

    // Return freed blocks from CUDA's async/graph pools to the OS immediately.
    TrtRtxRuntime::trim_vram_pool();
}

// ============================================================================
// TrtRtxRuntime
// ============================================================================

TrtRtxRuntime& TrtRtxRuntime::instance() {
    static TrtRtxRuntime inst;
    return inst;
}

TrtRtxRuntime::~TrtRtxRuntime() {
    m_runtime.reset();
    m_logger.reset();
    // Intentionally omit FreeLibrary during static atexit teardown to avoid
    // Windows Loader Lock deadlocks with CUDA/TensorRT DLL detach hooks.
    m_dll_handle = nullptr;
}

bool TrtRtxRuntime::init(const QString& app_dir) {
    std::lock_guard<std::mutex> lock(m_mutex);

    m_app_dir = QDir::cleanPath(app_dir);
    m_last_error.clear();

    detect_gpu_sm();
    if (m_gpu.cuda_available) {
        configure_vram_pool();
    }

    QString local_base = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    if (local_base.isEmpty()) {
        const QString local_env = env_var_qstring(L"LOCALAPPDATA");
        local_base = local_env.isEmpty()
                         ? QDir::homePath() + QStringLiteral("/AppData/Local/AxisStudio")
                         : QDir(local_env).filePath(QStringLiteral("AxisStudio"));
    }
    const QString arch_folder = m_gpu.folder_name.isEmpty() ? QStringLiteral("unknown") : m_gpu.folder_name;
    m_cache_dir = QDir::cleanPath(QDir(local_base).filePath(QStringLiteral("trt_cache/") + arch_folder));

    locate_model_pack();
    parse_manifest();

    if (!m_gpu.cuda_available) {
        m_last_error = QStringLiteral("No CUDA-capable NVIDIA GPU detected.");
        LOG_WARN(QStringLiteral("[TRT-RTX] %1").arg(m_last_error));
        return false;
    }

    if (m_gpu.folder_name.isEmpty()) {
        m_last_error = QStringLiteral("Unsupported GPU compute capability SM %1.%2 (%3). Supported: SM 7.5, 8.6, 8.9, 12.0.")
                           .arg(m_gpu.major)
                           .arg(m_gpu.minor)
                           .arg(m_gpu.gpu_name);
        LOG_WARN(QStringLiteral("[TRT-RTX] %1").arg(m_last_error));
        return false;
    }

    if (m_runtime) {
        return true;
    }

    return load_trt_dll(m_app_dir);
}

void TrtRtxRuntime::rescan_models() {
    std::lock_guard<std::mutex> lock(m_mutex);
    locate_model_pack();
    parse_manifest();
}

QString TrtRtxRuntime::last_error() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_last_error;
}

GpuSmInfo TrtRtxRuntime::gpu_info() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    GpuSmInfo copy = m_gpu;
    if (copy.cuda_available) {
        size_t free_b = 0;
        size_t total_b = 0;
        if (cudaMemGetInfo(&free_b, &total_b) == cudaSuccess) {
            copy.free_vram_bytes = free_b;
            copy.total_vram_bytes = total_b;
        }
    }
    return copy;
}

QString TrtRtxRuntime::model_pack_dir() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_model_pack_dir;
}

QString TrtRtxRuntime::cache_dir() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_cache_dir;
}

QString TrtRtxRuntime::resolve_model_file(const QString& filename) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_model_pack_dir.isEmpty() || filename.isEmpty()) {
        return {};
    }
    return QDir(m_model_pack_dir).filePath(filename);
}

bool TrtRtxRuntime::has_model_file(const QString& filename) const {
    const QString full = resolve_model_file(filename);
    return !full.isEmpty() && QFileInfo::exists(full);
}

ManifestEntry TrtRtxRuntime::manifest_entry(const QString& key) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_manifest.value(key);
}

bool TrtRtxRuntime::query_vram(size_t& out_free, size_t& out_total) {
    out_free = 0;
    out_total = 0;
    return cudaMemGetInfo(&out_free, &out_total) == cudaSuccess;
}

bool TrtRtxRuntime::query_process_vram_bytes(size_t& out_used_bytes) noexcept {
    out_used_bytes = 0;
    IDXGIFactory4* factory = nullptr;
    if (FAILED(::CreateDXGIFactory1(__uuidof(IDXGIFactory4), reinterpret_cast<void**>(&factory))) || !factory) {
        return false;
    }

    bool ok = false;
    IDXGIAdapter1* adapter = nullptr;
    for (UINT idx = 0; factory->EnumAdapters1(idx, &adapter) != DXGI_ERROR_NOT_FOUND; ++idx) {
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc)) &&
            (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0 &&
            desc.VendorId == 0x10DE) {
            IDXGIAdapter3* adapter3 = nullptr;
            if (SUCCEEDED(adapter->QueryInterface(__uuidof(IDXGIAdapter3), reinterpret_cast<void**>(&adapter3))) && adapter3) {
                DXGI_QUERY_VIDEO_MEMORY_INFO info{};
                if (SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) {
                    out_used_bytes = static_cast<size_t>(info.CurrentUsage);
                    ok = true;
                }
                adapter3->Release();
            }
            adapter->Release();
            break;
        }
        adapter->Release();
    }
    factory->Release();
    return ok;
}

void TrtRtxRuntime::configure_vram_pool() noexcept {
    cudaMemPool_t pool = nullptr;
    if (cudaDeviceGetDefaultMemPool(&pool, 0) == cudaSuccess && pool != nullptr) {
        uint64_t zero = 0;
        const cudaError_t err = cudaMemPoolSetAttribute(pool, cudaMemPoolAttrReleaseThreshold, &zero);
        if (err != cudaSuccess) {
            LOG_WARN(QStringLiteral("[TRT-RTX] cudaMemPoolSetAttribute(ReleaseThreshold=0) failed: %1")
                         .arg(QString::fromUtf8(cudaGetErrorString(err))));
        }
    }
}

void TrtRtxRuntime::trim_vram_pool() noexcept {
    (void)cudaDeviceSynchronize();
    cudaMemPool_t pool = nullptr;
    if (cudaDeviceGetDefaultMemPool(&pool, 0) == cudaSuccess && pool != nullptr) {
        (void)cudaMemPoolTrimTo(pool, 0);
    }
    (void)cudaDeviceGraphMemTrim(0);
}

bool TrtRtxRuntime::load_trt_dll(const QString& app_dir) {
    QStringList candidates;
    auto add_candidate = [&candidates](const QString& path) {
        if (!path.isEmpty() && !candidates.contains(path, Qt::CaseInsensitive)) {
            candidates.append(path);
        }
    };

    const QString dll_name = QStringLiteral("tensorrt_rtx_1_8.dll");
    if (!app_dir.isEmpty()) {
        add_candidate(QDir::cleanPath(QDir(app_dir).filePath(dll_name)));
        add_candidate(QDir::cleanPath(QDir(app_dir).filePath(QStringLiteral("../../") + dll_name)));
        add_candidate(QDir::cleanPath(QDir(app_dir).filePath(QStringLiteral("../") + dll_name)));
    }
    // Plain DLL name searches application directory + system PATH.
    add_candidate(dll_name);

    const QString appdata = env_var_qstring(L"APPDATA");
    const QString localappdata = env_var_qstring(L"LOCALAPPDATA");
    const QStringList py_versions = { QStringLiteral("Python312"), QStringLiteral("Python311"), QStringLiteral("Python313") };
    for (const QString& py : py_versions) {
        if (!appdata.isEmpty()) {
            add_candidate(QDir::cleanPath(QDir(appdata).filePath(
                QStringLiteral("Python/%1/site-packages/tensorrt_rtx_libs/%2").arg(py, dll_name))));
        }
        if (!localappdata.isEmpty()) {
            add_candidate(QDir::cleanPath(QDir(localappdata).filePath(
                QStringLiteral("Programs/Python/%1/Lib/site-packages/tensorrt_rtx_libs/%2").arg(py, dll_name))));
            add_candidate(QDir::cleanPath(QDir(localappdata).filePath(
                QStringLiteral("Python/%1/site-packages/tensorrt_rtx_libs/%2").arg(py, dll_name))));
        }
    }

    QString last_load_err;
    for (const QString& cand : candidates) {
        const bool is_plain_name = (cand == dll_name);
        if (!is_plain_name && !QFileInfo::exists(cand)) {
            continue;
        }

        const std::wstring wpath = is_plain_name
                                       ? cand.toStdWString()
                                       : QDir::toNativeSeparators(cand).toStdWString();
        HMODULE mod = nullptr;
        if (!is_plain_name) {
            mod = ::LoadLibraryExW(wpath.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        }
        if (!mod) {
            mod = ::LoadLibraryW(wpath.c_str());
        }
        if (!mod) {
            const DWORD code = ::GetLastError();
            last_load_err = QStringLiteral("%1 -> %2").arg(cand, format_win32_error(code));
            continue;
        }

        auto create_fn = reinterpret_cast<CreateInferRuntimeFn>(
            ::GetProcAddress(mod, "createInferRuntime_INTERNAL"));
        auto version_fn = reinterpret_cast<GetInferLibVersionFn>(
            ::GetProcAddress(mod, "getInferLibVersion"));

        if (!create_fn) {
            last_load_err = QStringLiteral("Loaded '%1' but symbol createInferRuntime_INTERNAL is missing").arg(cand);
            ::FreeLibrary(mod);
            continue;
        }

        const int32_t dll_ver = version_fn ? version_fn() : 0;
        auto logger = std::make_unique<TrtLogger>();
        void* raw_runtime = create_fn(logger.get(), static_cast<int32_t>(NV_TENSORRT_VERSION));
        if (!raw_runtime) {
            last_load_err = QStringLiteral("createInferRuntime_INTERNAL failed for '%1' (header=%2, dll=%3)")
                                .arg(cand)
                                .arg(static_cast<int>(NV_TENSORRT_VERSION))
                                .arg(static_cast<int>(dll_ver));
            ::FreeLibrary(mod);
            continue;
        }

        m_dll_handle = static_cast<void*>(mod);
        m_dll_version = static_cast<int>(dll_ver);
        m_logger = std::move(logger);
        m_runtime.reset(static_cast<nvinfer1::IRuntime*>(raw_runtime));

        wchar_t resolved_path[MAX_PATH] = {};
        const DWORD path_len = ::GetModuleFileNameW(mod, resolved_path, MAX_PATH);
        const QString final_path = (path_len > 0)
                                       ? QString::fromWCharArray(resolved_path, static_cast<int>(path_len))
                                       : cand;

        LOG_INFO(QStringLiteral("[TRT-RTX] Loaded TensorRT-RTX runtime (version=%1, header=%2) from: %3")
                     .arg(m_dll_version)
                     .arg(static_cast<int>(NV_TENSORRT_VERSION))
                     .arg(final_path));
        return true;
    }

    m_last_error = last_load_err.isEmpty()
                       ? QStringLiteral("Could not locate tensorrt_rtx_1_8.dll in application dir, PATH, or Python site-packages.")
                       : QStringLiteral("Failed to load tensorrt_rtx_1_8.dll: %1").arg(last_load_err);
    LOG_ERROR(QStringLiteral("[TRT-RTX] %1").arg(m_last_error));
    return false;
}

void TrtRtxRuntime::detect_gpu_sm() {
    m_gpu = GpuSmInfo{};

    int device_count = 0;
    const cudaError_t count_err = cudaGetDeviceCount(&device_count);
    if (count_err != cudaSuccess || device_count <= 0) {
        return;
    }

    const cudaError_t set_err = cudaSetDevice(0);
    if (set_err != cudaSuccess) {
        LOG_WARN(QStringLiteral("[TRT-RTX] cudaSetDevice(0) failed: %1")
                     .arg(QString::fromUtf8(cudaGetErrorString(set_err))));
        return;
    }

    int major = 0;
    int minor = 0;
    if (cudaDeviceGetAttribute(&major, cudaDevAttrComputeCapabilityMajor, 0) != cudaSuccess ||
        cudaDeviceGetAttribute(&minor, cudaDevAttrComputeCapabilityMinor, 0) != cudaSuccess) {
        return;
    }

    const int sm = major * 10 + minor;
    m_gpu.cuda_available = true;
    m_gpu.major = major;
    m_gpu.minor = minor;
    m_gpu.sm = sm;

    if (sm == 75) {
        m_gpu.arch = SmArch::SM75_Turing;
        m_gpu.folder_name = QStringLiteral("sm75_turing");
    }
    else if (sm == 86) {
        m_gpu.arch = SmArch::SM86_Ampere;
        m_gpu.folder_name = QStringLiteral("sm86_ampere");
    }
    else if (sm == 89) {
        m_gpu.arch = SmArch::SM89_Ada;
        m_gpu.folder_name = QStringLiteral("sm89_ada");
    }
    else if (sm == 120 || sm == 121) {
        m_gpu.arch = SmArch::SM120_Blackwell;
        m_gpu.folder_name = QStringLiteral("sm120_blackwell");
    }
    else {
        m_gpu.arch = SmArch::Unknown;
        m_gpu.folder_name.clear();
    }

    cudaDeviceProp prop{};
    if (cudaGetDeviceProperties(&prop, 0) == cudaSuccess) {
        m_gpu.gpu_name = QString::fromUtf8(prop.name);
    }

    size_t free_b = 0;
    size_t total_b = 0;
    if (cudaMemGetInfo(&free_b, &total_b) == cudaSuccess) {
        m_gpu.free_vram_bytes = free_b;
        m_gpu.total_vram_bytes = total_b;
    }

    LOG_INFO(QStringLiteral("[GPU] CUDA GPU: %1 | SM %2.%3 (%4) | VRAM: %5 / %6 MiB")
                 .arg(m_gpu.gpu_name)
                 .arg(m_gpu.major)
                 .arg(m_gpu.minor)
                 .arg(m_gpu.folder_name.isEmpty() ? QStringLiteral("unsupported") : m_gpu.folder_name)
                 .arg(static_cast<double>(m_gpu.free_vram_bytes) / (1024.0 * 1024.0), 0, 'f', 0)
                 .arg(static_cast<double>(m_gpu.total_vram_bytes) / (1024.0 * 1024.0), 0, 'f', 0));
}

void TrtRtxRuntime::locate_model_pack() {
    m_model_pack_dir.clear();
    if (m_gpu.folder_name.isEmpty()) {
        return;
    }

    const QString rel = QStringLiteral("assets/") + m_gpu.folder_name;
    QStringList candidates;
    if (!m_app_dir.isEmpty()) {
        candidates << QDir::cleanPath(QDir(m_app_dir).filePath(rel));
        candidates << QDir::cleanPath(QDir(m_app_dir).filePath(QStringLiteral("../../") + rel));
        candidates << QDir::cleanPath(QDir(m_app_dir).filePath(QStringLiteral("../") + rel));
        candidates << QDir::cleanPath(QDir(m_app_dir).filePath(QStringLiteral("../../../") + rel));
    }
    candidates << QDir::cleanPath(QDir::current().filePath(rel));

    QString fallback_dir;
    for (const QString& cand : candidates) {
        const QDir dir(cand);
        if (!dir.exists()) {
            continue;
        }
        if (QFileInfo::exists(dir.filePath(QStringLiteral("manifest.json")))) {
            m_model_pack_dir = dir.absolutePath();
            LOG_INFO(QStringLiteral("[TRT-RTX] Model pack located: %1").arg(m_model_pack_dir));
            return;
        }
        if (fallback_dir.isEmpty()) {
            const QStringList trts = dir.entryList({ QStringLiteral("*.trt") }, QDir::Files);
            if (!trts.isEmpty()) {
                fallback_dir = dir.absolutePath();
            }
        }
    }

    if (!fallback_dir.isEmpty()) {
        m_model_pack_dir = fallback_dir;
        LOG_INFO(QStringLiteral("[TRT-RTX] Model pack located (no manifest.json): %1").arg(m_model_pack_dir));
    }
    else {
        LOG_WARN(QStringLiteral("[TRT-RTX] Could not locate model pack folder 'assets/%1'").arg(m_gpu.folder_name));
    }
}

void TrtRtxRuntime::parse_manifest() {
    m_manifest.clear();
    if (m_model_pack_dir.isEmpty()) {
        return;
    }

    const QString manifest_path = QDir(m_model_pack_dir).filePath(QStringLiteral("manifest.json"));
    QFile f(manifest_path);
    if (!f.exists() || !f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return;
    }

    QJsonParseError parse_err{};
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &parse_err);
    f.close();
    if (parse_err.error != QJsonParseError::NoError || !doc.isObject()) {
        LOG_WARN(QStringLiteral("[TRT-RTX] Failed to parse manifest.json: %1").arg(parse_err.errorString()));
        return;
    }

    const QJsonObject models = doc.object().value(QStringLiteral("models")).toObject();
    for (auto it = models.constBegin(); it != models.constEnd(); ++it) {
        if (!it.value().isObject()) {
            continue;
        }
        const QJsonObject obj = it.value().toObject();
        ManifestEntry entry;
        entry.key = it.key();
        entry.file = obj.value(QStringLiteral("file")).toString();
        entry.sha256_16 = obj.value(QStringLiteral("sha256_16")).toString();
        entry.size_mib = obj.value(QStringLiteral("size_mib")).toDouble(0.0);
        m_manifest.insert(entry.key, entry);
    }
}

std::unique_ptr<TrtEngine> TrtRtxRuntime::load_engine(
    const QString& engine_key,
    const QString& trt_filename,
    bool enable_cuda_graph,
    bool use_jit_cache,
    QString* err_out)
{
    auto fail = [err_out](const QString& msg) -> std::unique_ptr<TrtEngine> {
        LOG_ERROR(QStringLiteral("[TRT-RTX] %1").arg(msg));
        if (err_out) {
            *err_out = msg;
        }
        return nullptr;
    };

    QString trt_path;
    QString cache_dir;
    int dll_version = 0;
    nvinfer1::IRuntime* raw_runtime = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_runtime) {
            return fail(QStringLiteral("TensorRT-RTX runtime is not initialized (%1)").arg(m_last_error));
        }
        raw_runtime = m_runtime.get();
        dll_version = m_dll_version;
        if (m_model_pack_dir.isEmpty()) {
            return fail(QStringLiteral("Model pack directory not found for %1").arg(m_gpu.folder_name));
        }
        trt_path = QDir(m_model_pack_dir).filePath(trt_filename);
        cache_dir = m_cache_dir;
    }

    QFile file(trt_path);
    if (!file.exists()) {
        return fail(QStringLiteral("Engine file not found: %1").arg(trt_path));
    }
    if (!file.open(QIODevice::ReadOnly)) {
        return fail(QStringLiteral("Failed to open engine file: %1").arg(trt_path));
    }

    QElapsedTimer timer;
    timer.start();

    const qint64 expected_size = file.size();
    QByteArray blob = file.readAll();
    file.close();
    if (blob.isEmpty() || blob.size() != expected_size) {
        return fail(QStringLiteral("Failed to read engine file '%1' (%2/%3 bytes)")
                        .arg(trt_path)
                        .arg(blob.size())
                        .arg(expected_size));
    }

    // Compute a fast (< 3 ms) deterministic content fingerprint directly from the actual .trt
    // engine bytes + byte size + TRT-RTX runtime version so replacing any .trt file in-place
    // ALWAYS invalidates stale JIT caches even if manifest.json is missing or unchanged.
    QString cache_path;
    if (!cache_dir.isEmpty()) {
        QCryptographicHash hasher(QCryptographicHash::Sha256);
        const QByteArray key_utf8 = engine_key.toUtf8();
        hasher.addData(QByteArrayView(key_utf8));
        const uint64_t meta_words[2] = {
            static_cast<uint64_t>(blob.size()),
            static_cast<uint64_t>(dll_version)
        };
        hasher.addData(QByteArrayView(reinterpret_cast<const char*>(meta_words), static_cast<qsizetype>(sizeof(meta_words))));

        constexpr qsizetype kFullHashLimit = 1536 * 1024;
        const qsizetype total_sz = blob.size();
        if (total_sz <= kFullHashLimit) {
            hasher.addData(QByteArrayView(blob));
        }
        else {
            constexpr qsizetype kEdgeBytes = 256 * 1024;
            constexpr qsizetype kSliceBytes = 64 * 1024;
            constexpr int kNumSlices = 16;
            hasher.addData(QByteArrayView(blob.constData(), kEdgeBytes));
            hasher.addData(QByteArrayView(blob.constData() + (total_sz - kEdgeBytes), kEdgeBytes));
            const qsizetype span = total_sz - 2 * kEdgeBytes - kSliceBytes;
            for (int s = 0; s < kNumSlices; ++s) {
                const qsizetype off = kEdgeBytes + (span > 0 ? (span * s) / (kNumSlices - 1) : 0);
                hasher.addData(QByteArrayView(blob.constData() + off, kSliceBytes));
            }
        }
        const QString content_tag = QString::fromLatin1(hasher.result().toHex().left(16));
        cache_path = QDir(cache_dir).filePath(QStringLiteral("%1_%2.trtcache").arg(engine_key, content_tag));
    }

    std::unique_ptr<nvinfer1::ICudaEngine> cuda_engine(
        raw_runtime->deserializeCudaEngine(blob.constData(), static_cast<size_t>(blob.size())));
    blob.clear();
    blob.squeeze();

    if (!cuda_engine) {
        return fail(QStringLiteral("deserializeCudaEngine failed for '%1'").arg(trt_filename));
    }

    std::unique_ptr<nvinfer1::IRuntimeConfig> rcfg(cuda_engine->createRuntimeConfig());
    if (!rcfg) {
        return fail(QStringLiteral("createRuntimeConfig failed for '%1'").arg(trt_filename));
    }

    // Disable CUDA Graph on heavy-workspace / diffusion / large-encoder engines to keep
    // peak DXGI/CUDA VRAM strictly bounded (< 4 GB cards) with zero persistent graph drift,
    // while keeping CUDA Graph enabled on small fast static engines (rfdetr, lama, patchwiper_wln).
    const int64_t raw_ws = cuda_engine->getDeviceMemorySizeV2();
    const bool is_heavy_engine =
        engine_key == QStringLiteral("hisam") ||
        engine_key == QStringLiteral("ocr_encoder") ||
        engine_key == QStringLiteral("moebius_vae_encoder") ||
        engine_key == QStringLiteral("moebius_unet") ||
        engine_key == QStringLiteral("moebius_vae_decoder") ||
        raw_ws >= static_cast<int64_t>(256ull * 1024ull * 1024ull);
    const bool effective_cuda_graph = enable_cuda_graph && !is_heavy_engine;

    const nvinfer1::CudaGraphStrategy graph_strat = effective_cuda_graph
                                                        ? nvinfer1::CudaGraphStrategy::kWHOLE_GRAPH_CAPTURE
                                                        : nvinfer1::CudaGraphStrategy::kDISABLED;
    if (!rcfg->setCudaGraphStrategy(graph_strat)) {
        LOG_WARN(QStringLiteral("[TRT-RTX] setCudaGraphStrategy(%1) returned false for '%2'")
                     .arg(effective_cuda_graph ? 1 : 0)
                     .arg(engine_key));
    }

    std::unique_ptr<nvinfer1::IRuntimeCache> rcache;
    bool loaded_disk_cache = false;
    if (use_jit_cache && !cache_path.isEmpty()) {
        rcache.reset(rcfg->createRuntimeCache());
        if (rcache) {
            if (QFileInfo::exists(cache_path)) {
                QFile cf(cache_path);
                if (cf.open(QIODevice::ReadOnly)) {
                    const QByteArray cdata = cf.readAll();
                    cf.close();
                    if (!cdata.isEmpty() && rcache->deserialize(cdata.constData(), static_cast<size_t>(cdata.size()))) {
                        loaded_disk_cache = true;
                    }
                    else {
                        LOG_WARN(QStringLiteral("[TRT-RTX] Stale/invalid JIT cache for '%1'; rebuilding").arg(engine_key));
                        (void)rcache->reset();
                    }
                }
            }
            if (!rcfg->setRuntimeCache(*rcache)) {
                LOG_WARN(QStringLiteral("[TRT-RTX] setRuntimeCache returned false for '%1'").arg(engine_key));
            }
        }
    }

    std::unique_ptr<nvinfer1::IExecutionContext> ctx(cuda_engine->createExecutionContext(rcfg.get()));
    if (!ctx && loaded_disk_cache && rcache) {
        LOG_WARN(QStringLiteral("[TRT-RTX] createExecutionContext failed with disk JIT cache for '%1'; purging cache and rebuilding")
                     .arg(engine_key));
        QFile::remove(cache_path);
        (void)rcache->reset();
        (void)rcfg->setRuntimeCache(*rcache);
        loaded_disk_cache = false;
        ctx.reset(cuda_engine->createExecutionContext(rcfg.get()));
    }
    if (!ctx) {
        return fail(QStringLiteral("createExecutionContext failed for '%1'").arg(trt_filename));
    }

    cudaStream_t stream = nullptr;
    const cudaError_t stream_err = cudaStreamCreateWithFlags(&stream, cudaStreamNonBlocking);
    if (stream_err != cudaSuccess || stream == nullptr) {
        return fail(QStringLiteral("cudaStreamCreateWithFlags failed for '%1': %2")
                        .arg(engine_key, QString::fromUtf8(cudaGetErrorString(stream_err))));
    }

    auto out = std::make_unique<TrtEngine>();
    out->m_key = engine_key;
    out->m_cache_path = cache_path;
    out->m_use_cache = use_jit_cache;
    out->m_engine = std::move(cuda_engine);
    out->m_runtime_config = std::move(rcfg);
    out->m_runtime_cache = std::move(rcache);
    out->m_context = std::move(ctx);
    out->m_stream = stream;

    if (!out->m_dummy_buf.ensure(4) || !out->m_dummy_buf.zero_async(4, stream)) {
        out->unload();
        return fail(QStringLiteral("Failed to allocate 4-byte GPU dummy buffer for '%1'").arg(engine_key));
    }

    // Persist any kernels JIT-compiled during createExecutionContext immediately.
    (void)out->save_cache_if_dirty();

    const double ws_mib = static_cast<double>(out->workspace_bytes()) / (1024.0 * 1024.0);
    LOG_INFO(QStringLiteral("[TRT-RTX] Loaded '%1' (%2) in %3 ms | ws=%4 MiB | cudaGraph=%5 | cache=%6")
                 .arg(engine_key, trt_filename)
                 .arg(timer.elapsed())
                 .arg(ws_mib, 0, 'f', 1)
                 .arg(effective_cuda_graph ? QStringLiteral("ON") : QStringLiteral("OFF"))
                 .arg(use_jit_cache ? (loaded_disk_cache ? QStringLiteral("HIT") : QStringLiteral("MISS"))
                                    : QStringLiteral("OFF")));

    return out;
}

} // namespace axis_engine
