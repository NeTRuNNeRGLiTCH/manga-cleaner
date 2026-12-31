#ifndef ENGINE_TRT_RTX_RUNTIME_H
#define ENGINE_TRT_RTX_RUNTIME_H

#include <QMap>
#include <QString>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <cuda_runtime_api.h>
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
#include "NvInferRuntime.h"
#ifdef _MSC_VER
#pragma warning(pop)
#endif

namespace axis_engine {

enum class SmArch {
    Unknown = 0,
    SM75_Turing = 75,
    SM86_Ampere = 86,
    SM89_Ada = 89,
    SM120_Blackwell = 120
};

struct GpuSmInfo {
    bool cuda_available = false;
    int major = 0;
    int minor = 0;
    int sm = 0;
    SmArch arch = SmArch::Unknown;
    QString folder_name;       // e.g. "sm89_ada"
    QString gpu_name;
    size_t total_vram_bytes = 0;
    size_t free_vram_bytes = 0;
};

struct ManifestEntry {
    QString key;
    QString file;
    QString sha256_16;
    double size_mib = 0.0;
};

// Fast IEEE-754 float32 <-> float16 (binary16) conversion helpers (round-to-nearest-even).
inline uint16_t float_to_half(float f) noexcept {
    uint32_t x = 0;
    std::memcpy(&x, &f, sizeof(x));
    const uint32_t sign = (x >> 16) & 0x8000u;
    const uint32_t abs_x = x & 0x7FFFFFFFu;
    if (abs_x >= 0x47800000u) {
        if (abs_x > 0x7F800000u) return static_cast<uint16_t>(sign | 0x7E00u); // NaN
        return static_cast<uint16_t>(sign | 0x7C00u); // Inf / overflow
    }
    if (abs_x < 0x38800000u) {
        if (abs_x < 0x33000000u) return static_cast<uint16_t>(sign); // < 2^-25 -> signed zero
        // IEEE-754 binary16 subnormal conversion (round-to-nearest-even):
        // exp_f32 in [102..112] -> shift in [24..14] so implicit 1 lands in bit [0..9].
        const uint32_t shift = 126u - (abs_x >> 23);
        const uint32_t mant = (abs_x & 0x007FFFFFu) | 0x00800000u;
        const uint32_t half_lsb = 1u << (shift - 1u);
        const uint32_t sticky = (mant & (half_lsb - 1u)) != 0u ? 1u : 0u;
        const uint32_t lsb = (mant >> shift) & 1u;
        const uint32_t round_up = ((mant & half_lsb) != 0u && (sticky != 0u || lsb != 0u)) ? 1u : 0u;
        return static_cast<uint16_t>(sign | ((mant >> shift) + round_up));
    }
    const uint32_t exp = ((abs_x >> 23) - 112u) << 10;
    const uint32_t mant = abs_x & 0x007FFFFFu;
    const uint32_t rounded = (mant + 0x00000FFFu + ((mant >> 13) & 1u)) >> 13;
    return static_cast<uint16_t>(sign | (exp + rounded));
}

inline float half_to_float(uint16_t h) noexcept {
    const uint32_t sign = static_cast<uint32_t>(h & 0x8000u) << 16;
    const uint32_t exp = (h >> 10) & 0x1Fu;
    const uint32_t mant = h & 0x03FFu;
    uint32_t out = 0;
    if (exp == 0) {
        if (mant == 0) {
            out = sign;
        }
        else {
            uint32_t m = mant;
            int e = -14;
            while ((m & 0x0400u) == 0) {
                m <<= 1;
                --e;
            }
            m &= 0x03FFu;
            out = sign | (static_cast<uint32_t>(e + 127) << 23) | (m << 13);
        }
    }
    else if (exp == 31) {
        out = sign | 0x7F800000u | (mant << 13);
    }
    else {
        out = sign | ((exp + 112u) << 23) | (mant << 13);
    }
    float f = 0.0f;
    std::memcpy(&f, &out, sizeof(f));
    return f;
}

// RAII GPU device buffer with lazy allocation & reuse (strictly avoids churn/fragmentation).
class GpuBuffer {
public:
    GpuBuffer() = default;
    ~GpuBuffer() { free(); }

    GpuBuffer(const GpuBuffer&) = delete;
    GpuBuffer& operator=(const GpuBuffer&) = delete;

    GpuBuffer(GpuBuffer&& other) noexcept
        : m_ptr(other.m_ptr), m_capacity(other.m_capacity) {
        other.m_ptr = nullptr;
        other.m_capacity = 0;
    }

    GpuBuffer& operator=(GpuBuffer&& other) noexcept {
        if (this != &other) {
            free();
            m_ptr = other.m_ptr;
            m_capacity = other.m_capacity;
            other.m_ptr = nullptr;
            other.m_capacity = 0;
        }
        return *this;
    }

    bool ensure(size_t bytes);
    void free() noexcept;

    void* data() const noexcept { return m_ptr; }
    size_t capacity() const noexcept { return m_capacity; }
    bool empty() const noexcept { return m_ptr == nullptr; }

    bool upload_async(const void* host_src, size_t bytes, cudaStream_t stream);
    bool download_async(void* host_dst, size_t bytes, cudaStream_t stream) const;
    bool zero_async(size_t bytes, cudaStream_t stream);

private:
    void* m_ptr = nullptr;
    size_t m_capacity = 0;
};

// Owns one deserialized TensorRT-RTX engine + runtime config + runtime cache + execution context.
// Unloading destroys every GPU resource immediately so peak VRAM stays strictly < 4 GB.
class TrtEngine {
public:
    TrtEngine() = default;
    ~TrtEngine() { unload(); }

    TrtEngine(const TrtEngine&) = delete;
    TrtEngine& operator=(const TrtEngine&) = delete;

    bool is_loaded() const noexcept { return m_engine != nullptr && m_context != nullptr; }
    size_t workspace_bytes() const noexcept;
    const QString& engine_key() const noexcept { return m_key; }

    nvinfer1::ICudaEngine* engine() const noexcept { return m_engine.get(); }
    nvinfer1::IExecutionContext* context() const noexcept { return m_context.get(); }
    cudaStream_t stream() const noexcept { return m_stream; }
    void* dummy_gpu_ptr() const noexcept { return m_dummy_buf.data(); }

    bool set_input_shape(const char* name, const nvinfer1::Dims& dims);
    bool set_tensor_address(const char* name, void* gpu_ptr);
    nvinfer1::Dims get_tensor_shape(const char* name) const;
    nvinfer1::DataType get_tensor_dtype(const char* name) const;

    bool enqueue();
    bool sync();
    bool enqueue_and_sync();

    bool save_cache_if_dirty();
    void unload() noexcept;

private:
    friend class TrtRtxRuntime;

    QString m_key;
    QString m_cache_path;
    bool m_use_cache = true;

    std::unique_ptr<nvinfer1::ICudaEngine> m_engine;
    std::unique_ptr<nvinfer1::IRuntimeConfig> m_runtime_config;
    std::unique_ptr<nvinfer1::IRuntimeCache> m_runtime_cache;
    std::unique_ptr<nvinfer1::IExecutionContext> m_context;
    cudaStream_t m_stream = nullptr;
    GpuBuffer m_dummy_buf;
};

// Process-wide TensorRT-RTX dynamic runtime & model pack locator.
class TrtRtxRuntime {
public:
    static TrtRtxRuntime& instance();

    // Initializes CUDA probe, dynamically loads tensorrt_rtx_1_8.dll, and scans model pack.
    bool init(const QString& app_dir);
    void rescan_models();

    bool is_runtime_ready() const noexcept { return m_runtime != nullptr; }
    int runtime_version() const noexcept { return m_dll_version; }
    QString last_error() const;
    GpuSmInfo gpu_info() const;

    QString model_pack_dir() const;
    QString cache_dir() const;
    QString resolve_model_file(const QString& filename) const;
    bool has_model_file(const QString& filename) const;
    ManifestEntry manifest_entry(const QString& key) const;

    // Loads & JIT-initializes a TensorRT-RTX engine with optional disk runtime cache + CUDA Graph.
    std::unique_ptr<TrtEngine> load_engine(
        const QString& engine_key,
        const QString& trt_filename,
        bool enable_cuda_graph,
        bool use_jit_cache,
        QString* err_out = nullptr);

    // Queries current free / total GPU VRAM in bytes.
    static bool query_vram(size_t& out_free, size_t& out_total);

    // Queries this process's local GPU VRAM usage in bytes via DXGI.
    static bool query_process_vram_bytes(size_t& out_used_bytes) noexcept;

    // Synchronizes device and trims CUDA default async memory pool + CUDA graph pool back to OS.
    static void trim_vram_pool() noexcept;

private:
    TrtRtxRuntime() = default;
    ~TrtRtxRuntime();

    bool load_trt_dll(const QString& app_dir);
    void detect_gpu_sm();
    void configure_vram_pool() noexcept;
    void locate_model_pack();
    void parse_manifest();

    mutable std::mutex m_mutex;
    QString m_app_dir;
    QString m_model_pack_dir;
    QString m_cache_dir;
    QString m_last_error;
    GpuSmInfo m_gpu;
    QMap<QString, ManifestEntry> m_manifest;

    void* m_dll_handle = nullptr; // HMODULE
    int m_dll_version = 0;
    std::unique_ptr<nvinfer1::ILogger> m_logger;
    std::unique_ptr<nvinfer1::IRuntime> m_runtime;
};

} // namespace axis_engine

#endif // ENGINE_TRT_RTX_RUNTIME_H
