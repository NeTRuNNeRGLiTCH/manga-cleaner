#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "src/engine/openvino_runtime.h"
#include "src/diagnostics/logger.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QStringList>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <string>
#include <vector>

namespace axis_engine {

namespace {

// Guard against static destruction ordering if any late destructor runs after OpenVinoRuntime.
std::atomic<bool> g_ov_runtime_alive{ false };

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

QString bin_filename_for_xml(const QString& xml_filename) {
    if (xml_filename.endsWith(QStringLiteral(".xml"), Qt::CaseInsensitive)) {
        return xml_filename.left(xml_filename.size() - 4) + QStringLiteral(".bin");
    }
    return xml_filename + QStringLiteral(".bin");
}

const char* role_label(OvModelRole role) noexcept {
    switch (role) {
    case OvModelRole::DefaultCNN: return "DefaultCNN";
    case OvModelRole::OcrEncoder: return "OcrEncoder";
    case OvModelRole::OcrDecoder: return "OcrDecoder";
    }
    return "DefaultCNN";
}

struct ScopedOvShape {
    ov_shape_t shape{ 0, nullptr };
    ov_status_e (__cdecl* free_fn)(ov_shape_t*) = nullptr;

    explicit ScopedOvShape(ov_status_e (__cdecl* fn)(ov_shape_t*)) noexcept
        : free_fn(fn) {}

    ~ScopedOvShape() {
        if (shape.dims != nullptr && free_fn != nullptr) {
            (void)free_fn(&shape);
            shape.dims = nullptr;
            shape.rank = 0;
        }
    }

    ScopedOvShape(const ScopedOvShape&) = delete;
    ScopedOvShape& operator=(const ScopedOvShape&) = delete;
};

template <typename FnPtr>
bool resolve_proc(HMODULE mod, const char* symbol, FnPtr& out_fn, QString& missing_sym) {
    FARPROC proc = ::GetProcAddress(mod, symbol);
    if (!proc) {
        missing_sym = QString::fromLatin1(symbol);
        return false;
    }
    out_fn = reinterpret_cast<FnPtr>(proc);
    return true;
}

} // namespace

// ============================================================================
// OvTensorHandle
// ============================================================================

void OvTensorHandle::reset(ov_tensor_t* raw) noexcept {
    if (m_tensor != nullptr) {
        if (g_ov_runtime_alive.load(std::memory_order_acquire)) {
            const auto& api = OpenVinoRuntime::instance().api();
            if (api.tensor_free != nullptr) {
                api.tensor_free(m_tensor);
            }
        }
        m_tensor = nullptr;
    }
    m_tensor = raw;
}

void* OvTensorHandle::raw_data() const noexcept {
    if (!m_tensor || !g_ov_runtime_alive.load(std::memory_order_acquire)) {
        return nullptr;
    }
    const auto& api = OpenVinoRuntime::instance().api();
    if (!api.tensor_data) {
        return nullptr;
    }
    void* ptr = nullptr;
    if (api.tensor_data(m_tensor, &ptr) != OK) {
        return nullptr;
    }
    return ptr;
}

std::vector<int64_t> OvTensorHandle::shape() const {
    std::vector<int64_t> out;
    if (!m_tensor || !g_ov_runtime_alive.load(std::memory_order_acquire)) {
        return out;
    }
    const auto& api = OpenVinoRuntime::instance().api();
    if (!api.tensor_get_shape || !api.shape_free) {
        return out;
    }
    ScopedOvShape sc(api.shape_free);
    if (api.tensor_get_shape(m_tensor, &sc.shape) != OK || sc.shape.rank <= 0 || !sc.shape.dims) {
        return out;
    }
    out.assign(sc.shape.dims, sc.shape.dims + sc.shape.rank);
    return out;
}

ov_element_type_e OvTensorHandle::element_type() const noexcept {
    if (!m_tensor || !g_ov_runtime_alive.load(std::memory_order_acquire)) {
        return DYNAMIC;
    }
    const auto& api = OpenVinoRuntime::instance().api();
    if (!api.tensor_get_element_type) {
        return DYNAMIC;
    }
    ov_element_type_e t = DYNAMIC;
    if (api.tensor_get_element_type(m_tensor, &t) != OK) {
        return DYNAMIC;
    }
    return t;
}

size_t OvTensorHandle::element_count() const noexcept {
    if (!m_tensor || !g_ov_runtime_alive.load(std::memory_order_acquire)) {
        return 0;
    }
    const auto& api = OpenVinoRuntime::instance().api();
    if (!api.tensor_get_size) {
        return 0;
    }
    size_t sz = 0;
    if (api.tensor_get_size(m_tensor, &sz) != OK) {
        return 0;
    }
    return sz;
}

size_t OvTensorHandle::byte_size() const noexcept {
    if (!m_tensor || !g_ov_runtime_alive.load(std::memory_order_acquire)) {
        return 0;
    }
    const auto& api = OpenVinoRuntime::instance().api();
    if (!api.tensor_get_byte_size) {
        return 0;
    }
    size_t sz = 0;
    if (api.tensor_get_byte_size(m_tensor, &sz) != OK) {
        return 0;
    }
    return sz;
}

OvTensorHandle OvTensorHandle::create_from_host_ptr(
    ov_element_type_e dtype,
    const std::vector<int64_t>& dims,
    void* host_ptr,
    QString* err)
{
    bool has_zero = false;
    for (const int64_t d : dims) {
        if (d < 0) {
            if (err) {
                *err = QStringLiteral("OpenVINO: negative tensor dimension in create_from_host_ptr");
            }
            return {};
        }
        if (d == 0) {
            has_zero = true;
        }
    }

    // Zero-element tensors (e.g. OCR prefill past_self_k/v [8,1,12,0,64]) do not
    // safely accept external host pointers; allocate via ov_tensor_create instead.
    if (has_zero) {
        return create_allocated(dtype, dims, err);
    }

    if (!host_ptr) {
        if (err) {
            *err = QStringLiteral("OpenVINO: null host_ptr for non-empty tensor");
        }
        return {};
    }

    auto& rt = OpenVinoRuntime::instance();
    const auto& api = rt.api();
    if (!rt.is_runtime_ready() || !api.tensor_create_from_host_ptr || !api.shape_create || !api.shape_free) {
        if (err) {
            *err = QStringLiteral("OpenVINO runtime is not initialized");
        }
        return {};
    }

    ScopedOvShape sc(api.shape_free);
    if (!dims.empty()) {
        const ov_status_e s_st = api.shape_create(static_cast<int64_t>(dims.size()), dims.data(), &sc.shape);
        if (s_st != OK) {
            if (err) {
                *err = rt.format_ov_status(s_st, QStringLiteral("ov_shape_create"));
            }
            return {};
        }
    }

    ov_tensor_t* raw = nullptr;
    const ov_status_e st = api.tensor_create_from_host_ptr(dtype, sc.shape, host_ptr, &raw);
    if (st != OK || !raw) {
        if (err) {
            *err = rt.format_ov_status(st, QStringLiteral("ov_tensor_create_from_host_ptr"));
        }
        return {};
    }
    return OvTensorHandle(raw);
}

OvTensorHandle OvTensorHandle::create_allocated(
    ov_element_type_e dtype,
    const std::vector<int64_t>& dims,
    QString* err)
{
    for (const int64_t d : dims) {
        if (d < 0) {
            if (err) {
                *err = QStringLiteral("OpenVINO: negative tensor dimension in create_allocated");
            }
            return {};
        }
    }

    auto& rt = OpenVinoRuntime::instance();
    const auto& api = rt.api();
    if (!rt.is_runtime_ready() || !api.tensor_create || !api.shape_create || !api.shape_free) {
        if (err) {
            *err = QStringLiteral("OpenVINO runtime is not initialized");
        }
        return {};
    }

    ScopedOvShape sc(api.shape_free);
    if (!dims.empty()) {
        const ov_status_e s_st = api.shape_create(static_cast<int64_t>(dims.size()), dims.data(), &sc.shape);
        if (s_st != OK) {
            if (err) {
                *err = rt.format_ov_status(s_st, QStringLiteral("ov_shape_create"));
            }
            return {};
        }
    }

    ov_tensor_t* raw = nullptr;
    const ov_status_e st = api.tensor_create(dtype, sc.shape, &raw);
    if (st != OK || !raw) {
        if (err) {
            *err = rt.format_ov_status(st, QStringLiteral("ov_tensor_create"));
        }
        return {};
    }
    return OvTensorHandle(raw);
}

OvTensorHandle OvTensorHandle::clone_from(const ov_tensor_t* src, QString* err) {
    if (!src) {
        if (err) {
            *err = QStringLiteral("OpenVINO: clone_from received null source tensor");
        }
        return {};
    }

    auto& rt = OpenVinoRuntime::instance();
    const auto& api = rt.api();
    if (!rt.is_runtime_ready() ||
        !api.tensor_get_element_type ||
        !api.tensor_get_shape ||
        !api.tensor_get_byte_size ||
        !api.tensor_create ||
        !api.tensor_data ||
        !api.shape_free) {
        if (err) {
            *err = QStringLiteral("OpenVINO runtime is not initialized");
        }
        return {};
    }

    ov_element_type_e dtype = DYNAMIC;
    ov_status_e st = api.tensor_get_element_type(src, &dtype);
    if (st != OK) {
        if (err) {
            *err = rt.format_ov_status(st, QStringLiteral("ov_tensor_get_element_type"));
        }
        return {};
    }

    ScopedOvShape sc(api.shape_free);
    st = api.tensor_get_shape(src, &sc.shape);
    if (st != OK) {
        if (err) {
            *err = rt.format_ov_status(st, QStringLiteral("ov_tensor_get_shape"));
        }
        return {};
    }

    size_t bytes = 0;
    st = api.tensor_get_byte_size(src, &bytes);
    if (st != OK) {
        if (err) {
            *err = rt.format_ov_status(st, QStringLiteral("ov_tensor_get_byte_size"));
        }
        return {};
    }

    ov_tensor_t* dst_raw = nullptr;
    st = api.tensor_create(dtype, sc.shape, &dst_raw);
    if (st != OK || !dst_raw) {
        if (err) {
            *err = rt.format_ov_status(st, QStringLiteral("ov_tensor_create (clone)"));
        }
        return {};
    }

    OvTensorHandle dst(dst_raw);
    if (bytes > 0) {
        void* src_ptr = nullptr;
        void* dst_ptr = nullptr;
        st = api.tensor_data(src, &src_ptr);
        if (st != OK || !src_ptr) {
            if (err) {
                *err = rt.format_ov_status(st, QStringLiteral("ov_tensor_data (clone src)"));
            }
            return {};
        }
        st = api.tensor_data(dst_raw, &dst_ptr);
        if (st != OK || !dst_ptr) {
            if (err) {
                *err = rt.format_ov_status(st, QStringLiteral("ov_tensor_data (clone dst)"));
            }
            return {};
        }
        std::memcpy(dst_ptr, src_ptr, bytes);
    }

    return dst;
}

// ============================================================================
// OvEngine
// ============================================================================

const ov_output_const_port_t* OvEngine::resolve_input_port(const char* name, QString* err) {
    if (!m_compiled_model || !name) {
        if (err) {
            *err = QStringLiteral("OpenVINO: invalid engine or input name");
        }
        return nullptr;
    }

    const std::string key(name);
    auto it = m_input_ports.find(key);
    if (it != m_input_ports.end()) {
        return it->second;
    }

    auto& rt = OpenVinoRuntime::instance();
    const auto& api = rt.api();
    ov_output_const_port_t* port = nullptr;
    const ov_status_e st = api.compiled_model_input_by_name(m_compiled_model, name, &port);
    if (st != OK || !port) {
        if (err) {
            *err = rt.format_ov_status(st, QStringLiteral("compiled_model_input_by_name('%1', '%2')")
                                               .arg(m_key, QString::fromUtf8(name)));
        }
        return nullptr;
    }
    m_input_ports.emplace(key, port);
    return port;
}

const ov_output_const_port_t* OvEngine::resolve_output_port(const char* name, QString* err) {
    if (!m_compiled_model || !name) {
        if (err) {
            *err = QStringLiteral("OpenVINO: invalid engine or output name");
        }
        return nullptr;
    }

    const std::string key(name);
    auto it = m_output_ports.find(key);
    if (it != m_output_ports.end()) {
        return it->second;
    }

    auto& rt = OpenVinoRuntime::instance();
    const auto& api = rt.api();
    ov_output_const_port_t* port = nullptr;
    const ov_status_e st = api.compiled_model_output_by_name(m_compiled_model, name, &port);
    if (st != OK || !port) {
        if (err) {
            *err = rt.format_ov_status(st, QStringLiteral("compiled_model_output_by_name('%1', '%2')")
                                               .arg(m_key, QString::fromUtf8(name)));
        }
        return nullptr;
    }
    m_output_ports.emplace(key, port);
    return port;
}

std::vector<int64_t> OvEngine::output_static_shape(const char* name) {
    std::vector<int64_t> out;
    if (!is_loaded() || !name) {
        return out;
    }
    const ov_output_const_port_t* port = resolve_output_port(name, nullptr);
    if (!port) {
        return out;
    }
    const auto& api = OpenVinoRuntime::instance().api();
    if (!api.const_port_get_shape || !api.shape_free) {
        return out;
    }
    ScopedOvShape sc(api.shape_free);
    if (api.const_port_get_shape(port, &sc.shape) != OK || sc.shape.rank <= 0 || !sc.shape.dims) {
        return out;
    }
    out.assign(sc.shape.dims, sc.shape.dims + sc.shape.rank);
    return out;
}

bool OvEngine::set_input_host_ptr(
    const char* name,
    ov_element_type_e dtype,
    const std::vector<int64_t>& dims,
    const void* host_ptr,
    QString* err)
{
    if (!is_loaded() || !name) {
        if (err) {
            *err = QStringLiteral("OpenVINO: engine '%1' is not loaded").arg(m_key);
        }
        return false;
    }

    const ov_output_const_port_t* port = resolve_input_port(name, err);
    if (!port) {
        return false;
    }

    OvTensorHandle handle = OvTensorHandle::create_from_host_ptr(
        dtype, dims, const_cast<void*>(host_ptr), err);
    if (!handle) {
        return false;
    }

    auto& rt = OpenVinoRuntime::instance();
    const auto& api = rt.api();
    const ov_status_e st = api.infer_request_set_tensor_by_const_port(m_infer_request, port, handle.get());
    if (st != OK) {
        if (err) {
            *err = rt.format_ov_status(st, QStringLiteral("set_input_host_ptr('%1', '%2')")
                                               .arg(m_key, QString::fromUtf8(name)));
        }
        return false;
    }

    // Keep the ov_tensor_t wrapper alive across infer() without leaking.
    m_bound_inputs[std::string(name)] = std::move(handle);
    return true;
}

bool OvEngine::set_input_tensor(const char* name, const ov_tensor_t* tensor, QString* err) {
    if (!is_loaded() || !name || !tensor) {
        if (err) {
            *err = QStringLiteral("OpenVINO: invalid engine, name, or tensor in set_input_tensor");
        }
        return false;
    }

    const ov_output_const_port_t* port = resolve_input_port(name, err);
    if (!port) {
        return false;
    }

    auto& rt = OpenVinoRuntime::instance();
    const auto& api = rt.api();
    const ov_status_e st = api.infer_request_set_tensor_by_const_port(m_infer_request, port, tensor);
    if (st != OK) {
        if (err) {
            *err = rt.format_ov_status(st, QStringLiteral("set_input_tensor('%1', '%2')")
                                               .arg(m_key, QString::fromUtf8(name)));
        }
        return false;
    }

    // Release any prior temporary host-ptr wrapper for this input name.
    m_bound_inputs.erase(std::string(name));
    return true;
}

bool OvEngine::infer(QString* err) {
    if (!is_loaded()) {
        if (err) {
            *err = QStringLiteral("OpenVINO: engine '%1' is not loaded").arg(m_key);
        }
        return false;
    }

    auto& rt = OpenVinoRuntime::instance();
    const auto& api = rt.api();
    const ov_status_e st = api.infer_request_infer(m_infer_request);
    if (st != OK) {
        if (err) {
            *err = rt.format_ov_status(st, QStringLiteral("infer('%1')").arg(m_key));
        }
        return false;
    }
    return true;
}

OvTensorHandle OvEngine::get_output_tensor(const char* name, QString* err) {
    if (!is_loaded() || !name) {
        if (err) {
            *err = QStringLiteral("OpenVINO: engine '%1' is not loaded").arg(m_key);
        }
        return {};
    }

    const ov_output_const_port_t* port = resolve_output_port(name, err);
    if (!port) {
        return {};
    }

    auto& rt = OpenVinoRuntime::instance();
    const auto& api = rt.api();
    ov_tensor_t* raw = nullptr;
    const ov_status_e st = api.infer_request_get_tensor_by_const_port(m_infer_request, port, &raw);
    if (st != OK || !raw) {
        if (err) {
            *err = rt.format_ov_status(st, QStringLiteral("get_output_tensor('%1', '%2')")
                                               .arg(m_key, QString::fromUtf8(name)));
        }
        return {};
    }
    return OvTensorHandle(raw);
}

void OvEngine::unload() noexcept {
    // Strict reverse-dependency teardown: infer_request -> bound input tensors -> ports -> compiled_model.
    if (g_ov_runtime_alive.load(std::memory_order_acquire)) {
        const auto& api = OpenVinoRuntime::instance().api();
        if (m_infer_request != nullptr) {
            if (api.infer_request_free != nullptr) {
                api.infer_request_free(m_infer_request);
            }
            m_infer_request = nullptr;
        }
        m_bound_inputs.clear();
        for (auto& kv : m_input_ports) {
            if (kv.second != nullptr && api.output_const_port_free != nullptr) {
                api.output_const_port_free(kv.second);
            }
        }
        m_input_ports.clear();
        for (auto& kv : m_output_ports) {
            if (kv.second != nullptr && api.output_const_port_free != nullptr) {
                api.output_const_port_free(kv.second);
            }
        }
        m_output_ports.clear();
        if (m_compiled_model != nullptr) {
            if (api.compiled_model_free != nullptr) {
                api.compiled_model_free(m_compiled_model);
            }
            m_compiled_model = nullptr;
        }
    }
    else {
        m_infer_request = nullptr;
        m_bound_inputs.clear();
        m_input_ports.clear();
        m_output_ports.clear();
        m_compiled_model = nullptr;
    }

    m_key.clear();
    m_device_id.clear();
}

// ============================================================================
// OpenVinoRuntime
// ============================================================================

OpenVinoRuntime& OpenVinoRuntime::instance() {
    static OpenVinoRuntime inst;
    return inst;
}

OpenVinoRuntime::~OpenVinoRuntime() {
    g_ov_runtime_alive.store(false, std::memory_order_release);
    try {
        if (m_core != nullptr && m_api.core_free != nullptr) {
            m_api.core_free(m_core);
            m_core = nullptr;
        }
    }
    catch (...) {
        m_core = nullptr;
    }
    // Intentionally omit FreeLibrary during static atexit teardown to avoid
    // Windows Loader Lock deadlocks with TBB / OpenCL DLL detach hooks.
    m_dll_handle = nullptr;
}

QString OpenVinoRuntime::format_ov_status(ov_status_e status, const QString& context) const {
    QString code_str;
    if (m_api.get_error_info != nullptr) {
        const char* info = m_api.get_error_info(status);
        if (info && *info) {
            code_str = QString::fromUtf8(info);
        }
    }
    if (code_str.isEmpty()) {
        code_str = QStringLiteral("ov_status_e(%1)").arg(static_cast<int>(status));
    }

    QString detail;
    if (m_api.get_last_err_msg != nullptr) {
        const char* last = m_api.get_last_err_msg();
        if (last && *last) {
            detail = QString::fromUtf8(last).trimmed();
        }
    }

    if (!detail.isEmpty()) {
        return QStringLiteral("%1 failed (%2): %3").arg(context, code_str, detail);
    }
    return QStringLiteral("%1 failed (%2)").arg(context, code_str);
}

bool OpenVinoRuntime::init(const QString& app_dir) {
    std::lock_guard<std::mutex> lock(m_mutex);

    m_app_dir = QDir::cleanPath(app_dir);
    m_last_error.clear();

    locate_model_pack_locked();
    parse_manifest_locked();

    if (m_core != nullptr) {
        resolve_active_device_locked();
        return true;
    }

    if (!load_ov_dll_locked(m_app_dir)) {
        return false;
    }

    ov_core_t* raw_core = nullptr;
    const ov_status_e core_st = m_api.core_create(&raw_core);
    if (core_st != OK || !raw_core) {
        m_last_error = format_ov_status(core_st, QStringLiteral("ov_core_create"));
        LOG_ERROR(QStringLiteral("[OpenVINO] %1").arg(m_last_error));
        return false;
    }

    m_core = raw_core;
    g_ov_runtime_alive.store(true, std::memory_order_release);

    configure_cache_dir_locked();
    enumerate_devices_locked();
    resolve_active_device_locked();

    LOG_INFO(QStringLiteral("[OpenVINO] Initialized %1 | active=%2 (%3) | cache=%4")
                 .arg(m_version_short.isEmpty() ? QStringLiteral("OpenVINO") : (QStringLiteral("OpenVINO ") + m_version_short),
                      m_active_device.device_id,
                      m_active_device.full_name,
                      m_cache_dir));
    return true;
}

void OpenVinoRuntime::rescan_models() {
    std::lock_guard<std::mutex> lock(m_mutex);
    locate_model_pack_locked();
    parse_manifest_locked();
}

bool OpenVinoRuntime::is_runtime_ready() const noexcept {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_core != nullptr;
}

QString OpenVinoRuntime::version_string() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_version_full;
}

QString OpenVinoRuntime::version_short() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_version_short;
}

QString OpenVinoRuntime::last_error() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_last_error;
}

void OpenVinoRuntime::set_device_pref(OvDevicePref pref) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_device_pref = pref;
    if (m_core != nullptr) {
        resolve_active_device_locked();
        LOG_INFO(QStringLiteral("[OpenVINO] Active device set -> %1 (%2) [pref=%3]")
                     .arg(m_active_device.device_id, m_active_device.full_name)
                     .arg(static_cast<int>(m_device_pref)));
    }
}

OvDevicePref OpenVinoRuntime::device_pref() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_device_pref;
}

OvDeviceChoice OpenVinoRuntime::active_device() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_active_device;
}

bool OpenVinoRuntime::has_intel_gpu() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_has_intel_dgpu || m_has_intel_igpu;
}

bool OpenVinoRuntime::has_intel_discrete_gpu() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_has_intel_dgpu;
}

bool OpenVinoRuntime::has_intel_integrated_gpu() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_has_intel_igpu;
}

QString OpenVinoRuntime::model_pack_dir() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_model_pack_dir;
}

QString OpenVinoRuntime::cache_dir() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_cache_dir;
}

QString OpenVinoRuntime::resolve_model_file(const QString& filename) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_model_pack_dir.isEmpty() || filename.isEmpty()) {
        return {};
    }
    return QDir(m_model_pack_dir).filePath(filename);
}

bool OpenVinoRuntime::has_file(const QString& filename) const {
    const QString full = resolve_model_file(filename);
    if (full.isEmpty()) {
        return false;
    }
    const QFileInfo fi(full);
    return fi.isFile() && fi.size() > 0;
}

bool OpenVinoRuntime::has_model_pair(const QString& xml_filename) const {
    if (xml_filename.isEmpty()) {
        return false;
    }
    const QString xml_path = resolve_model_file(xml_filename);
    const QString bin_path = resolve_model_file(bin_filename_for_xml(xml_filename));
    if (xml_path.isEmpty() || bin_path.isEmpty()) {
        return false;
    }
    const QFileInfo xml_fi(xml_path);
    const QFileInfo bin_fi(bin_path);
    return xml_fi.isFile() && xml_fi.size() > 0 && bin_fi.isFile() && bin_fi.size() > 0;
}

OvManifestEntry OpenVinoRuntime::manifest_entry(const QString& key) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_manifest.value(key);
}

bool OpenVinoRuntime::load_ov_dll_locked(const QString& app_dir) {
    if (m_dll_handle != nullptr) {
        return true;
    }

    QStringList candidates;
    auto add_candidate = [&candidates](const QString& path) {
        if (!path.isEmpty() && !candidates.contains(path, Qt::CaseInsensitive)) {
            candidates.append(path);
        }
    };

    const QString dll_name = QStringLiteral("openvino_c.dll");
    if (!app_dir.isEmpty()) {
        add_candidate(QDir::cleanPath(QDir(app_dir).filePath(dll_name)));
        add_candidate(QDir::cleanPath(QDir(app_dir).filePath(QStringLiteral("../") + dll_name)));
        add_candidate(QDir::cleanPath(QDir(app_dir).filePath(QStringLiteral("../../") + dll_name)));
    }
    add_candidate(dll_name);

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

        ApiTable tbl{};
        QString missing;
        const bool all_resolved =
            resolve_proc(mod, "ov_get_openvino_version", tbl.get_openvino_version, missing) &&
            resolve_proc(mod, "ov_version_free", tbl.version_free, missing) &&
            resolve_proc(mod, "ov_get_error_info", tbl.get_error_info, missing) &&
            resolve_proc(mod, "ov_free", tbl.ov_free_fn, missing) &&
            resolve_proc(mod, "ov_core_create", tbl.core_create, missing) &&
            resolve_proc(mod, "ov_core_free", tbl.core_free, missing) &&
            resolve_proc(mod, "ov_core_set_properties", tbl.core_set_properties, missing) &&
            resolve_proc(mod, "ov_core_get_property", tbl.core_get_property, missing) &&
            resolve_proc(mod, "ov_core_get_available_devices", tbl.core_get_available_devices, missing) &&
            resolve_proc(mod, "ov_available_devices_free", tbl.available_devices_free, missing) &&
            resolve_proc(mod, "ov_core_compile_model_from_file_unicode_props",
                         tbl.core_compile_model_from_file_unicode_props, missing) &&
            resolve_proc(mod, "ov_compiled_model_free", tbl.compiled_model_free, missing) &&
            resolve_proc(mod, "ov_compiled_model_create_infer_request",
                         tbl.compiled_model_create_infer_request, missing) &&
            resolve_proc(mod, "ov_compiled_model_input_by_name", tbl.compiled_model_input_by_name, missing) &&
            resolve_proc(mod, "ov_compiled_model_output_by_name", tbl.compiled_model_output_by_name, missing) &&
            resolve_proc(mod, "ov_const_port_get_shape", tbl.const_port_get_shape, missing) &&
            resolve_proc(mod, "ov_output_const_port_free", tbl.output_const_port_free, missing) &&
            resolve_proc(mod, "ov_infer_request_free", tbl.infer_request_free, missing) &&
            resolve_proc(mod, "ov_infer_request_set_tensor_by_const_port",
                         tbl.infer_request_set_tensor_by_const_port, missing) &&
            resolve_proc(mod, "ov_infer_request_get_tensor_by_const_port",
                         tbl.infer_request_get_tensor_by_const_port, missing) &&
            resolve_proc(mod, "ov_infer_request_infer", tbl.infer_request_infer, missing) &&
            resolve_proc(mod, "ov_shape_create", tbl.shape_create, missing) &&
            resolve_proc(mod, "ov_shape_free", tbl.shape_free, missing) &&
            resolve_proc(mod, "ov_tensor_create_from_host_ptr", tbl.tensor_create_from_host_ptr, missing) &&
            resolve_proc(mod, "ov_tensor_create", tbl.tensor_create, missing) &&
            resolve_proc(mod, "ov_tensor_get_shape", tbl.tensor_get_shape, missing) &&
            resolve_proc(mod, "ov_tensor_get_element_type", tbl.tensor_get_element_type, missing) &&
            resolve_proc(mod, "ov_tensor_get_size", tbl.tensor_get_size, missing) &&
            resolve_proc(mod, "ov_tensor_get_byte_size", tbl.tensor_get_byte_size, missing) &&
            resolve_proc(mod, "ov_tensor_data", tbl.tensor_data, missing) &&
            resolve_proc(mod, "ov_tensor_free", tbl.tensor_free, missing);

        if (!all_resolved) {
            last_load_err = QStringLiteral("Loaded '%1' but required symbol '%2' is missing").arg(cand, missing);
            ::FreeLibrary(mod);
            continue;
        }

        // Optional diagnostics helper
        QString ignored_missing;
        (void)resolve_proc(mod, "ov_get_last_err_msg", tbl.get_last_err_msg, ignored_missing);

        m_dll_handle = static_cast<void*>(mod);
        m_api = tbl;

        ov_version_t ver{ nullptr, nullptr };
        if (m_api.get_openvino_version(&ver) == OK) {
            if (ver.buildNumber && *ver.buildNumber) {
                m_version_full = QString::fromUtf8(ver.buildNumber);
                const qsizetype dash = m_version_full.indexOf(QLatin1Char('-'));
                m_version_short = (dash > 0) ? m_version_full.left(dash) : m_version_full;
            }
            m_api.version_free(&ver);
        }
        if (m_version_short.isEmpty()) {
            m_version_short = QStringLiteral("2026.5.1");
        }

        wchar_t resolved_path[MAX_PATH] = {};
        const DWORD path_len = ::GetModuleFileNameW(mod, resolved_path, MAX_PATH);
        const QString final_path = (path_len > 0)
                                       ? QString::fromWCharArray(resolved_path, static_cast<int>(path_len))
                                       : cand;

        LOG_INFO(QStringLiteral("[OpenVINO] Loaded openvino_c.dll (version=%1) from: %2")
                     .arg(m_version_full.isEmpty() ? m_version_short : m_version_full, final_path));
        return true;
    }

    m_last_error = last_load_err.isEmpty()
                       ? QStringLiteral("Could not locate openvino_c.dll in application directory or PATH.")
                       : QStringLiteral("Failed to load openvino_c.dll: %1").arg(last_load_err);
    LOG_ERROR(QStringLiteral("[OpenVINO] %1").arg(m_last_error));
    return false;
}

void OpenVinoRuntime::configure_cache_dir_locked() {
    const QString local_env = env_var_qstring(L"LOCALAPPDATA");
    QString local_base;
    if (!local_env.isEmpty()) {
        local_base = QDir(local_env).filePath(QStringLiteral("AxisStudio"));
    }
    else {
        local_base = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
        if (local_base.isEmpty()) {
            local_base = QDir::homePath() + QStringLiteral("/AppData/Local/AxisStudio");
        }
    }

    m_cache_dir = QDir::cleanPath(QDir(local_base).filePath(QStringLiteral("ov_cache")));
    if (!QDir().mkpath(m_cache_dir)) {
        LOG_WARN(QStringLiteral("[OpenVINO] Failed to create cache directory '%1'").arg(m_cache_dir));
    }

    if (m_core != nullptr && m_api.core_set_properties != nullptr) {
        const std::string cache_utf8 = QDir::toNativeSeparators(m_cache_dir).toUtf8().toStdString();
        ov_property_t prop{ "CACHE_DIR", cache_utf8.c_str() };
        const ov_status_e st = m_api.core_set_properties(m_core, nullptr, 1, &prop);
        if (st != OK) {
            LOG_WARN(QStringLiteral("[OpenVINO] %1").arg(format_ov_status(st, QStringLiteral("set CACHE_DIR"))));
        }
    }
}

void OpenVinoRuntime::enumerate_devices_locked() {
    m_intel_dgpu = OvDeviceChoice{};
    m_intel_igpu = OvDeviceChoice{};
    m_cpu_device = OvDeviceChoice{ QStringLiteral("CPU"), QStringLiteral("CPU"), false, false };
    m_has_intel_dgpu = false;
    m_has_intel_igpu = false;
    m_cpu_supports_scheduling_core_type = false;
    m_cpu_supports_denormals_opt = false;

    if (!m_core) {
        return;
    }

    auto query_prop_str = [this](const char* device_name, const char* prop_key) -> QString {
        char* raw_val = nullptr;
        const ov_status_e st = m_api.core_get_property(m_core, device_name, prop_key, &raw_val);
        QString out;
        if (st == OK && raw_val != nullptr) {
            out = QString::fromUtf8(raw_val);
        }
        if (raw_val != nullptr && m_api.ov_free_fn != nullptr) {
            m_api.ov_free_fn(raw_val);
        }
        return out;
    };

    // Query CPU metadata & supported optimization properties once.
    const QString cpu_name = query_prop_str("CPU", "FULL_DEVICE_NAME").trimmed();
    if (!cpu_name.isEmpty()) {
        m_cpu_device.full_name = cpu_name;
    }
    const QString cpu_props = query_prop_str("CPU", "SUPPORTED_PROPERTIES");
    m_cpu_supports_scheduling_core_type = cpu_props.contains(QStringLiteral("SCHEDULING_CORE_TYPE"), Qt::CaseInsensitive);
    m_cpu_supports_denormals_opt = cpu_props.contains(QStringLiteral("CPU_DENORMALS_OPTIMIZATION"), Qt::CaseInsensitive);

    LOG_INFO(QStringLiteral("[OpenVINO] CPU: %1 | SCHEDULING_CORE_TYPE=%2 | CPU_DENORMALS_OPTIMIZATION=%3")
                 .arg(m_cpu_device.full_name,
                      m_cpu_supports_scheduling_core_type ? QStringLiteral("YES") : QStringLiteral("NO"),
                      m_cpu_supports_denormals_opt ? QStringLiteral("YES") : QStringLiteral("NO")));

    // Enumerate devices and apply CRITICAL Intel-only GPU filter (docs/openvino.md §3.2)
    // so NVIDIA RTX / AMD OpenCL devices are NEVER selected!
    ov_available_devices_t devices{ nullptr, 0 };
    const ov_status_e enum_st = m_api.core_get_available_devices(m_core, &devices);
    if (enum_st != OK) {
        LOG_WARN(QStringLiteral("[OpenVINO] %1").arg(format_ov_status(enum_st, QStringLiteral("get_available_devices"))));
        return;
    }

    for (size_t i = 0; i < devices.size; ++i) {
        if (!devices.devices || !devices.devices[i]) {
            continue;
        }
        const char* dev_cstr = devices.devices[i];
        const QString dev_id = QString::fromUtf8(dev_cstr).trimmed();
        if (dev_id != QStringLiteral("GPU") && !dev_id.startsWith(QStringLiteral("GPU."))) {
            continue;
        }

        const QString full_name = query_prop_str(dev_cstr, "FULL_DEVICE_NAME").trimmed();
        if (!full_name.contains(QStringLiteral("intel"), Qt::CaseInsensitive)) {
            LOG_INFO(QStringLiteral("[OpenVINO] Skipping non-Intel GPU '%1' (%2)").arg(dev_id, full_name));
            continue;
        }

        const QString dev_type = query_prop_str(dev_cstr, "DEVICE_TYPE").trimmed();
        const bool is_discrete = (dev_type.compare(QStringLiteral("discrete"), Qt::CaseInsensitive) == 0);

        LOG_INFO(QStringLiteral("[OpenVINO] Detected Intel GPU '%1': %2 (type=%3)")
                     .arg(dev_id, full_name, dev_type.isEmpty() ? QStringLiteral("unknown") : dev_type));

        if (is_discrete && !m_has_intel_dgpu) {
            m_intel_dgpu = OvDeviceChoice{ dev_id, full_name, true, true };
            m_has_intel_dgpu = true;
        }
        else if (!is_discrete && !m_has_intel_igpu) {
            m_intel_igpu = OvDeviceChoice{ dev_id, full_name, true, false };
            m_has_intel_igpu = true;
        }
    }

    m_api.available_devices_free(&devices);
}

void OpenVinoRuntime::resolve_active_device_locked() {
    switch (m_device_pref) {
    case OvDevicePref::AutoGpu:
        if (m_has_intel_dgpu) {
            m_active_device = m_intel_dgpu;
        }
        else if (m_has_intel_igpu) {
            m_active_device = m_intel_igpu;
        }
        else {
            m_active_device = m_cpu_device;
        }
        break;
    case OvDevicePref::IntegratedGpu:
        if (m_has_intel_igpu) {
            m_active_device = m_intel_igpu;
        }
        else if (m_has_intel_dgpu) {
            m_active_device = m_intel_dgpu;
        }
        else {
            m_active_device = m_cpu_device;
        }
        break;
    case OvDevicePref::CpuOnly:
    default:
        m_active_device = m_cpu_device;
        break;
    }

    if (m_active_device.device_id.isEmpty()) {
        m_active_device = OvDeviceChoice{ QStringLiteral("CPU"), QStringLiteral("CPU"), false, false };
    }
}

void OpenVinoRuntime::locate_model_pack_locked() {
    m_model_pack_dir.clear();

    const QStringList rel_paths = {
        QStringLiteral("assets/models_openvino"),
        QStringLiteral("assets/openvino")
    };

    QStringList candidates;
    auto add_candidate = [&candidates](const QString& p) {
        const QString clean = QDir::cleanPath(p);
        if (!clean.isEmpty() && !candidates.contains(clean, Qt::CaseInsensitive)) {
            candidates.append(clean);
        }
    };

    const QStringList prefixes = {
        QString(),
        QStringLiteral("../"),
        QStringLiteral("../../"),
        QStringLiteral("../../../")
    };

    if (!m_app_dir.isEmpty()) {
        const QDir app_d(m_app_dir);
        for (const QString& pfx : prefixes) {
            for (const QString& rel : rel_paths) {
                add_candidate(app_d.filePath(pfx + rel));
            }
        }
    }
    const QDir cwd = QDir::current();
    for (const QString& rel : rel_paths) {
        add_candidate(cwd.filePath(rel));
    }

    QString fallback_xml_dir;
    QString fallback_existing_dir;

    for (const QString& cand : candidates) {
        const QDir dir(cand);
        if (!dir.exists()) {
            continue;
        }
        if (fallback_existing_dir.isEmpty()) {
            fallback_existing_dir = dir.absolutePath();
        }
        const bool has_manifest = QFileInfo::exists(dir.filePath(QStringLiteral("manifest.json")));
        const QStringList xmls = dir.entryList({ QStringLiteral("*.xml") }, QDir::Files);
        if (has_manifest && !xmls.isEmpty()) {
            m_model_pack_dir = dir.absolutePath();
            LOG_INFO(QStringLiteral("[OpenVINO] Model pack located: %1").arg(m_model_pack_dir));
            return;
        }
        if (fallback_xml_dir.isEmpty() && (has_manifest || !xmls.isEmpty())) {
            fallback_xml_dir = dir.absolutePath();
        }
    }

    if (!fallback_xml_dir.isEmpty()) {
        m_model_pack_dir = fallback_xml_dir;
        LOG_INFO(QStringLiteral("[OpenVINO] Model pack located: %1").arg(m_model_pack_dir));
    }
    else if (!fallback_existing_dir.isEmpty()) {
        m_model_pack_dir = fallback_existing_dir;
        LOG_WARN(QStringLiteral("[OpenVINO] Model pack directory exists but contains no .xml models: %1")
                     .arg(m_model_pack_dir));
    }
    else {
        LOG_WARN(QStringLiteral("[OpenVINO] Could not locate assets/models_openvino or assets/openvino model pack."));
    }
}

void OpenVinoRuntime::parse_manifest_locked() {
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
        LOG_WARN(QStringLiteral("[OpenVINO] Failed to parse manifest.json: %1").arg(parse_err.errorString()));
        return;
    }

    const QJsonObject models = doc.object().value(QStringLiteral("models")).toObject();
    for (auto it = models.constBegin(); it != models.constEnd(); ++it) {
        if (!it.value().isObject()) {
            continue;
        }
        const QJsonObject obj = it.value().toObject();
        OvManifestEntry entry;
        entry.key = it.key();
        entry.xml_file = obj.value(QStringLiteral("xml")).toString();
        entry.bin_file = obj.value(QStringLiteral("bin")).toString();
        entry.bin_sha256_16 = obj.value(QStringLiteral("bin_sha256_16")).toString();
        entry.size_mib = obj.value(QStringLiteral("size_mib")).toDouble(0.0);
        m_manifest.insert(entry.key, entry);
    }
}

std::unique_ptr<OvEngine> OpenVinoRuntime::load_engine(
    const QString& engine_key,
    const QString& xml_filename,
    OvModelRole role,
    QString* err_out)
{
    auto fail = [err_out](const QString& msg) -> std::unique_ptr<OvEngine> {
        LOG_ERROR(QStringLiteral("[OpenVINO] %1").arg(msg));
        if (err_out) {
            *err_out = msg;
        }
        return nullptr;
    };

    ov_core_t* core = nullptr;
    OvDeviceChoice dev;
    bool cpu_sched = false;
    bool cpu_denorm = false;
    QString xml_path;
    QString bin_path;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_core) {
            return fail(QStringLiteral("OpenVINO runtime is not initialized (%1)").arg(m_last_error));
        }
        if (m_model_pack_dir.isEmpty()) {
            return fail(QStringLiteral("OpenVINO model pack directory not found."));
        }
        core = m_core;
        dev = m_active_device;
        cpu_sched = m_cpu_supports_scheduling_core_type;
        cpu_denorm = m_cpu_supports_denormals_opt;
        xml_path = QDir(m_model_pack_dir).filePath(xml_filename);
        bin_path = QDir(m_model_pack_dir).filePath(bin_filename_for_xml(xml_filename));
    }

    const QFileInfo xml_fi(xml_path);
    const QFileInfo bin_fi(bin_path);
    if (!xml_fi.isFile() || xml_fi.size() <= 0) {
        return fail(QStringLiteral("OpenVINO IR XML file missing or empty: %1").arg(xml_path));
    }
    if (!bin_fi.isFile() || bin_fi.size() <= 0) {
        return fail(QStringLiteral("OpenVINO IR BIN weights file missing or empty: %1").arg(bin_path));
    }

    // Optimal per-model compile properties (docs/openvino.md §3.3).
    std::vector<ov_property_t> props;
    props.reserve(6);
    props.push_back(ov_property_t{ "PERFORMANCE_HINT", "LATENCY" });

    if (!dev.is_intel_gpu) {
        props.push_back(ov_property_t{ "ENABLE_CPU_PINNING", "YES" });
        if (cpu_denorm) {
            props.push_back(ov_property_t{ "CPU_DENORMALS_OPTIMIZATION", "YES" });
        }
        if (role == OvModelRole::OcrDecoder) {
            props.push_back(ov_property_t{ "INFERENCE_PRECISION_HINT", "f32" });
        }
        else if (role == OvModelRole::DefaultCNN) {
            props.push_back(ov_property_t{ "ENABLE_HYPER_THREADING", "NO" });
            if (cpu_sched) {
                props.push_back(ov_property_t{ "SCHEDULING_CORE_TYPE", "PCORE_ONLY" });
            }
        }
        else if (role == OvModelRole::OcrEncoder) {
            props.push_back(ov_property_t{ "ENABLE_HYPER_THREADING", "YES" });
        }
    }
    // On Intel GPU (UHD / Iris Xe / Arc): ONLY {"PERFORMANCE_HINT", "LATENCY"}.

    const std::wstring xml_wstr = QDir::toNativeSeparators(xml_path).toStdWString();
    const std::string dev_utf8 = dev.device_id.toUtf8().toStdString();

    QElapsedTimer timer;
    timer.start();

    ov_compiled_model_t* cm = nullptr;
    const ov_status_e compile_st = m_api.core_compile_model_from_file_unicode_props(
        core,
        xml_wstr.c_str(),
        dev_utf8.c_str(),
        props.size(),
        props.data(),
        &cm);
    if (compile_st != OK || !cm) {
        return fail(format_ov_status(
            compile_st,
            QStringLiteral("compile_model('%1' on %2)").arg(xml_filename, dev.device_id)));
    }

    ov_infer_request_t* req = nullptr;
    const ov_status_e req_st = m_api.compiled_model_create_infer_request(cm, &req);
    if (req_st != OK || !req) {
        m_api.compiled_model_free(cm);
        return fail(format_ov_status(req_st, QStringLiteral("create_infer_request('%1')").arg(engine_key)));
    }

    auto out = std::make_unique<OvEngine>();
    out->m_key = engine_key;
    out->m_device_id = dev.device_id;
    out->m_compiled_model = cm;
    out->m_infer_request = req;

    LOG_INFO(QStringLiteral("[OpenVINO] Loaded '%1' (%2) on %3 (%4) in %5 ms | role=%6")
                 .arg(engine_key, xml_filename, dev.device_id, dev.full_name)
                 .arg(timer.elapsed())
                 .arg(QString::fromLatin1(role_label(role))));
    return out;
}

} // namespace axis_engine
