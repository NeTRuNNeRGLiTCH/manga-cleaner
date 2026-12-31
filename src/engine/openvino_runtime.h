#ifndef ENGINE_OPENVINO_RUNTIME_H
#define ENGINE_OPENVINO_RUNTIME_H

#include <QMap>
#include <QString>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

// Guard Win32 macro/typedef collisions before including OpenVINO C API headers:
//   - winnt.h defines `typedef BYTE BOOLEAN;` in global scope, colliding with
//     unscoped enumerator `ov_element_type_e::BOOLEAN`.
//   - windows.h without NOMINMAX defines `min`/`max` macros, colliding with
//     `ov_dimension_t::{min, max}`.
#ifdef _WIN32
#pragma push_macro("BOOLEAN")
#define BOOLEAN OV_ELEMENT_BOOLEAN
#pragma push_macro("min")
#undef min
#pragma push_macro("max")
#undef max
#endif
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
#include <openvino/c/ov_common.h>
#include <openvino/c/ov_shape.h>
#include <openvino/c/ov_property.h>
#include <openvino/c/ov_node.h>
#include <openvino/c/ov_tensor.h>
#include <openvino/c/ov_infer_request.h>
#include <openvino/c/ov_compiled_model.h>
#include <openvino/c/ov_core.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#ifdef _WIN32
#pragma pop_macro("max")
#pragma pop_macro("min")
#pragma pop_macro("BOOLEAN")
#endif

namespace axis_engine {

enum class InferenceBackendKind {
    TensorRtRtx = 0,
    OpenVino = 1
};

enum class OvDevicePref {
    AutoGpu = 0,
    IntegratedGpu = 1,
    CpuOnly = 2
};

enum class OvModelRole {
    DefaultCNN = 0,
    OcrEncoder = 1,
    OcrDecoder = 2
};

struct OvDeviceChoice {
    QString device_id;      // e.g. "GPU.0" or "CPU"
    QString full_name;      // e.g. "Intel(R) UHD Graphics (iGPU)"
    bool is_intel_gpu = false;
    bool is_discrete = false;
};

struct OvManifestEntry {
    QString key;
    QString xml_file;
    QString bin_file;
    QString bin_sha256_16;
    double size_mib = 0.0;
};

// RAII owner for an OpenVINO C API ov_tensor_t*.
// Always frees via dynamically resolved ov_tensor_free().
class OvTensorHandle {
public:
    OvTensorHandle() = default;
    explicit OvTensorHandle(ov_tensor_t* raw) noexcept : m_tensor(raw) {}
    ~OvTensorHandle() { reset(); }

    OvTensorHandle(const OvTensorHandle&) = delete;
    OvTensorHandle& operator=(const OvTensorHandle&) = delete;

    OvTensorHandle(OvTensorHandle&& other) noexcept
        : m_tensor(other.m_tensor) {
        other.m_tensor = nullptr;
    }

    OvTensorHandle& operator=(OvTensorHandle&& other) noexcept {
        if (this != &other) {
            reset();
            m_tensor = other.m_tensor;
            other.m_tensor = nullptr;
        }
        return *this;
    }

    void reset(ov_tensor_t* raw = nullptr) noexcept;
    ov_tensor_t* get() const noexcept { return m_tensor; }
    explicit operator bool() const noexcept { return m_tensor != nullptr; }
    bool valid() const noexcept { return m_tensor != nullptr; }

    void* raw_data() const noexcept;

    template <typename T>
    T* data() const noexcept {
        return static_cast<T*>(raw_data());
    }

    std::vector<int64_t> shape() const;
    ov_element_type_e element_type() const noexcept;
    size_t element_count() const noexcept;
    size_t byte_size() const noexcept;

    // Creates a tensor backed by external host memory.
    // If any dimension is 0, transparently delegates to create_allocated() since
    // zero-element tensors cannot safely wrap a host pointer.
    static OvTensorHandle create_from_host_ptr(
        ov_element_type_e dtype,
        const std::vector<int64_t>& dims,
        void* host_ptr,
        QString* err = nullptr);

    // Allocates an OpenVINO-owned host tensor of the given dtype and shape.
    static OvTensorHandle create_allocated(
        ov_element_type_e dtype,
        const std::vector<int64_t>& dims,
        QString* err = nullptr);

    // Allocates a fresh non-aliased tensor matching src's dtype & shape and copies byte_size bytes.
    static OvTensorHandle clone_from(
        const ov_tensor_t* src,
        QString* err = nullptr);

private:
    ov_tensor_t* m_tensor = nullptr;
};

// Owns one compiled OpenVINO model + infer request + cached const input/output ports.
// Never calls ov_port_get_any_name (which is unsafe across CPU/GPU plugins); resolves
// ports strictly via ov_compiled_model_input_by_name / ov_compiled_model_output_by_name.
class OvEngine {
public:
    OvEngine() = default;
    ~OvEngine() { unload(); }

    OvEngine(const OvEngine&) = delete;
    OvEngine& operator=(const OvEngine&) = delete;

    bool is_loaded() const noexcept { return m_compiled_model != nullptr && m_infer_request != nullptr; }
    const QString& engine_key() const noexcept { return m_key; }
    const QString& device_id() const noexcept { return m_device_id; }

    // Queries static output port shape if static; returns empty vector if dynamic/unavailable.
    std::vector<int64_t> output_static_shape(const char* name);

    // Wraps host_ptr in an OvTensorHandle (kept alive in m_bound_inputs until overwritten or unload())
    // and binds it to the named input port.
    bool set_input_host_ptr(
        const char* name,
        ov_element_type_e dtype,
        const std::vector<int64_t>& dims,
        const void* host_ptr,
        QString* err = nullptr);

    // Binds an existing ov_tensor_t* directly to the named input port (zero-copy sharing).
    bool set_input_tensor(
        const char* name,
        const ov_tensor_t* tensor,
        QString* err = nullptr);

    bool infer(QString* err = nullptr);

    OvTensorHandle get_output_tensor(const char* name, QString* err = nullptr);

    void unload() noexcept;

private:
    friend class OpenVinoRuntime;

    const ov_output_const_port_t* resolve_input_port(const char* name, QString* err);
    const ov_output_const_port_t* resolve_output_port(const char* name, QString* err);

    QString m_key;
    QString m_device_id;
    ov_compiled_model_t* m_compiled_model = nullptr;
    ov_infer_request_t* m_infer_request = nullptr;
    std::unordered_map<std::string, ov_output_const_port_t*> m_input_ports;
    std::unordered_map<std::string, ov_output_const_port_t*> m_output_ports;
    std::unordered_map<std::string, OvTensorHandle> m_bound_inputs;
};

// Process-wide dynamic OpenVINO 2026.5.1 C API runtime & universal IR pack locator.
// Loads openvino_c.dll dynamically via LoadLibraryExW + GetProcAddress (no static .lib link).
class OpenVinoRuntime {
public:
    static OpenVinoRuntime& instance();

    // Dynamically loads openvino_c.dll, initializes ov_core_t with global CACHE_DIR,
    // enumerates Intel-only GPUs + CPU capabilities, and locates the OpenVINO IR model pack.
    bool init(const QString& app_dir);
    void rescan_models();

    bool is_runtime_ready() const noexcept;
    QString version_string() const;       // Full build string (e.g. "2026.5.1-23908-...")
    QString version_short() const;        // Short display version (e.g. "2026.5.1")
    QString last_error() const;

    void set_device_pref(OvDevicePref pref);
    OvDevicePref device_pref() const;
    OvDeviceChoice active_device() const;
    bool has_intel_gpu() const;
    bool has_intel_discrete_gpu() const;
    bool has_intel_integrated_gpu() const;

    QString model_pack_dir() const;
    QString cache_dir() const;
    QString resolve_model_file(const QString& filename) const;
    bool has_file(const QString& filename) const;
    bool has_model_pair(const QString& xml_filename) const;
    OvManifestEntry manifest_entry(const QString& key) const;

    // Compiles an OpenVINO IR model (.xml + .bin) onto the currently selected active device
    // with optimal per-model latency / CPU / Intel GPU properties.
    std::unique_ptr<OvEngine> load_engine(
        const QString& engine_key,
        const QString& xml_filename,
        OvModelRole role,
        QString* err_out = nullptr);

private:
    friend class OvTensorHandle;
    friend class OvEngine;

    struct ApiTable {
        ov_status_e (__cdecl* get_openvino_version)(ov_version_t*) = nullptr;
        void (__cdecl* version_free)(ov_version_t*) = nullptr;
        const char* (__cdecl* get_error_info)(ov_status_e) = nullptr;
        const char* (__cdecl* get_last_err_msg)(void) = nullptr;
        void (__cdecl* ov_free_fn)(const char*) = nullptr;

        ov_status_e (__cdecl* core_create)(ov_core_t**) = nullptr;
        void (__cdecl* core_free)(ov_core_t*) = nullptr;
        ov_status_e (__cdecl* core_set_properties)(const ov_core_t*, const char*, const size_t, const ov_property_t*) = nullptr;
        ov_status_e (__cdecl* core_get_property)(const ov_core_t*, const char*, const char*, char**) = nullptr;
        ov_status_e (__cdecl* core_get_available_devices)(const ov_core_t*, ov_available_devices_t*) = nullptr;
        void (__cdecl* available_devices_free)(ov_available_devices_t*) = nullptr;
        ov_status_e (__cdecl* core_compile_model_from_file_unicode_props)(
            const ov_core_t*, const wchar_t*, const char*, const size_t, const ov_property_t*, ov_compiled_model_t**) = nullptr;

        void (__cdecl* compiled_model_free)(ov_compiled_model_t*) = nullptr;
        ov_status_e (__cdecl* compiled_model_create_infer_request)(const ov_compiled_model_t*, ov_infer_request_t**) = nullptr;
        ov_status_e (__cdecl* compiled_model_input_by_name)(const ov_compiled_model_t*, const char*, ov_output_const_port_t**) = nullptr;
        ov_status_e (__cdecl* compiled_model_output_by_name)(const ov_compiled_model_t*, const char*, ov_output_const_port_t**) = nullptr;

        ov_status_e (__cdecl* const_port_get_shape)(const ov_output_const_port_t*, ov_shape_t*) = nullptr;
        void (__cdecl* output_const_port_free)(ov_output_const_port_t*) = nullptr;

        void (__cdecl* infer_request_free)(ov_infer_request_t*) = nullptr;
        ov_status_e (__cdecl* infer_request_set_tensor_by_const_port)(
            ov_infer_request_t*, const ov_output_const_port_t*, const ov_tensor_t*) = nullptr;
        ov_status_e (__cdecl* infer_request_get_tensor_by_const_port)(
            const ov_infer_request_t*, const ov_output_const_port_t*, ov_tensor_t**) = nullptr;
        ov_status_e (__cdecl* infer_request_infer)(ov_infer_request_t*) = nullptr;

        ov_status_e (__cdecl* shape_create)(const int64_t, const int64_t*, ov_shape_t*) = nullptr;
        ov_status_e (__cdecl* shape_free)(ov_shape_t*) = nullptr;

        ov_status_e (__cdecl* tensor_create_from_host_ptr)(
            const ov_element_type_e, const ov_shape_t, void*, ov_tensor_t**) = nullptr;
        ov_status_e (__cdecl* tensor_create)(const ov_element_type_e, const ov_shape_t, ov_tensor_t**) = nullptr;
        ov_status_e (__cdecl* tensor_get_shape)(const ov_tensor_t*, ov_shape_t*) = nullptr;
        ov_status_e (__cdecl* tensor_get_element_type)(const ov_tensor_t*, ov_element_type_e*) = nullptr;
        ov_status_e (__cdecl* tensor_get_size)(const ov_tensor_t*, size_t*) = nullptr;
        ov_status_e (__cdecl* tensor_get_byte_size)(const ov_tensor_t*, size_t*) = nullptr;
        ov_status_e (__cdecl* tensor_data)(const ov_tensor_t*, void**) = nullptr;
        void (__cdecl* tensor_free)(ov_tensor_t*) = nullptr;
    };

    OpenVinoRuntime() = default;
    ~OpenVinoRuntime();

    OpenVinoRuntime(const OpenVinoRuntime&) = delete;
    OpenVinoRuntime& operator=(const OpenVinoRuntime&) = delete;

    const ApiTable& api() const noexcept { return m_api; }
    QString format_ov_status(ov_status_e status, const QString& context) const;

    bool load_ov_dll_locked(const QString& app_dir);
    void configure_cache_dir_locked();
    void enumerate_devices_locked();
    void resolve_active_device_locked();
    void locate_model_pack_locked();
    void parse_manifest_locked();

    mutable std::mutex m_mutex;
    QString m_app_dir;
    QString m_model_pack_dir;
    QString m_cache_dir;
    QString m_version_full;
    QString m_version_short;
    QString m_last_error;

    OvDevicePref m_device_pref = OvDevicePref::AutoGpu;
    OvDeviceChoice m_intel_dgpu;
    OvDeviceChoice m_intel_igpu;
    OvDeviceChoice m_cpu_device;
    OvDeviceChoice m_active_device;
    bool m_has_intel_dgpu = false;
    bool m_has_intel_igpu = false;
    bool m_cpu_supports_scheduling_core_type = false;
    bool m_cpu_supports_denormals_opt = false;

    QMap<QString, OvManifestEntry> m_manifest;

    void* m_dll_handle = nullptr; // HMODULE
    ApiTable m_api{};
    ov_core_t* m_core = nullptr;
};

} // namespace axis_engine

#endif // ENGINE_OPENVINO_RUNTIME_H
