#include "WgpuBackend.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include <admesh/stl.h>
#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>
#include <webgpu/webgpu.h>
#include <webgpu/wgpu.h>

#include "libslic3r/AABBTreeIndirect.hpp"
#include "libslic3r/Compute/Backend.hpp"
#include "libslic3r/Compute/OccludedRays.hpp"
#include "libslic3r/Compute/OccludedRaysWgsl.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/TriangleSetSampling.hpp"

namespace Slic3r::Compute {

namespace {

using Clock = std::chrono::steady_clock;

double seconds_since(Clock::time_point start) { return std::chrono::duration<double>(Clock::now() - start).count(); }

WGPUStringView view(const std::string &text) { return { text.data(), text.size() }; }

std::string text_of(WGPUStringView view)
{
    if (view.data == nullptr)
        return {};
    return view.length == WGPU_STRLEN ? std::string(view.data) : std::string(view.data, view.length);
}

// A handle of wgpu, released when it goes out of scope.
#define SLIC3R_WGPU_HANDLE(Name)                                                                \
    struct Name##Release                                                                        \
    {                                                                                           \
        void operator()(WGPU##Name handle) const { wgpu##Name##Release(handle); }               \
    };                                                                                          \
    using Name##Handle = std::unique_ptr<std::remove_pointer_t<WGPU##Name>, Name##Release>

SLIC3R_WGPU_HANDLE(Instance);
SLIC3R_WGPU_HANDLE(Adapter);
SLIC3R_WGPU_HANDLE(Device);
SLIC3R_WGPU_HANDLE(Queue);
SLIC3R_WGPU_HANDLE(ShaderModule);
SLIC3R_WGPU_HANDLE(ComputePipeline);
SLIC3R_WGPU_HANDLE(BindGroupLayout);
SLIC3R_WGPU_HANDLE(BindGroup);
SLIC3R_WGPU_HANDLE(Buffer);
SLIC3R_WGPU_HANDLE(CommandEncoder);
SLIC3R_WGPU_HANDLE(ComputePassEncoder);
SLIC3R_WGPU_HANDLE(CommandBuffer);

#undef SLIC3R_WGPU_HANDLE

// The layouts the shader declares.
struct GpuNode
{
    float   bmin[3];
    int32_t idx;
    float   bmax[3];
    int32_t unused;
};
struct GpuVec4
{
    float x, y, z, w;
};
struct GpuParams
{
    float    kappa;
    uint32_t ray_count;
};

constexpr uint32_t rays_per_workgroup = 64; // @workgroup_size of the shader
// The buffer sizes asked of the device where it has them, beyond the 128 MiB every WebGPU device has: enough for
// a mesh of 16 million triangles.
constexpr uint64_t wanted_buffer_bytes = uint64_t(1) << 30;

// wgpu has one log for the process.
std::mutex                               g_log_mutex;
std::function<void(const std::string &)> g_log;

void on_wgpu_log(WGPULogLevel, WGPUStringView message, void *)
{
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (g_log)
        g_log("wgpu: " + text_of(message));
}

// The first error wgpu reported. wgpu reports through callbacks, which must not throw.
class Errors
{
public:
    void report(std::string message)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_first.empty())
            m_first = message.empty() ? "an error without a message" : std::move(message);
    }
    std::string take()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        std::string first;
        first.swap(m_first);
        return first;
    }

private:
    std::mutex  m_mutex;
    std::string m_first;
};

const char *backend_name(WGPUBackendType type)
{
    switch (type) {
    case WGPUBackendType_Vulkan: return "Vulkan";
    case WGPUBackendType_Metal: return "Metal";
    case WGPUBackendType_D3D12: return "Direct3D 12";
    default: return "an unexpected API";
    }
}

// How much a device is wanted. 0: not at all.
int rank_of(WGPUAdapterType type, bool allow_software)
{
    switch (type) {
    case WGPUAdapterType_DiscreteGPU: return 4;
    case WGPUAdapterType_IntegratedGPU: return 3;
    case WGPUAdapterType_CPU: return allow_software ? 1 : 0;
    // A virtual machine's GPU, for one.
    default: return 2;
    }
}

// Whether the shader can take this value: finite, and within the range its FAR and TINY are sized for.
bool usable(const Vec3f &v)
{
    return std::abs(v.x()) <= occluded_rays_coordinate_limit && std::abs(v.y()) <= occluded_rays_coordinate_limit &&
           std::abs(v.z()) <= occluded_rays_coordinate_limit;
}

std::vector<GpuNode> pack_nodes(const AABBTreeIndirect::Tree<3, float> &tree)
{
    std::vector<GpuNode> nodes(tree.nodes().size());
    tbb::parallel_for(tbb::blocked_range<size_t>(0, nodes.size()), [&nodes, &tree](const tbb::blocked_range<size_t> &range) {
        for (size_t i = range.begin(); i < range.end(); ++i) {
            const auto &node = tree.nodes()[i];
            if (! node.is_valid())
                // The shader skips it before it reads the box, which is not a finite one.
                nodes[i] = { { 0.f, 0.f, 0.f }, occluded_rays_invalid_node, { 0.f, 0.f, 0.f }, 0 };
            else
                nodes[i] = { { node.bbox.min().x(), node.bbox.min().y(), node.bbox.min().z() },
                             node.is_inner() ? occluded_rays_inner_node : int32_t(node.idx),
                             { node.bbox.max().x(), node.bbox.max().y(), node.bbox.max().z() },
                             0 };
        }
    });
    return nodes;
}

std::vector<GpuVec4> pack_triangles(const indexed_triangle_set &mesh)
{
    std::vector<GpuVec4> vertices(mesh.indices.size() * 3);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, mesh.indices.size()), [&vertices, &mesh](const tbb::blocked_range<size_t> &range) {
        for (size_t face = range.begin(); face < range.end(); ++face)
            for (int corner = 0; corner < 3; ++corner) {
                const Vec3f &v = mesh.vertices[mesh.indices[face][corner]];
                vertices[3 * face + corner] = { v.x(), v.y(), v.z(), 0.f };
            }
    });
    return vertices;
}

class WgpuBackend final : public Backend
{
public:
    // Throws std::runtime_error when there is no device to use.
    explicit WgpuBackend(WgpuBackendOptions options);
    ~WgpuBackend() override;
    WgpuBackend(const WgpuBackend &)            = delete;
    WgpuBackend &operator=(const WgpuBackend &) = delete;

    std::string name() const override { return m_name; }
    Fit         fit(const OccludedRaysQuery &query) const override;
    bool        count_occluded_rays(const OccludedRaysQuery &query, std::vector<int> &counts) override;

private:
    // The buffers of a mesh on the device, for the batches of one op.
    struct MeshBuffers
    {
        BufferHandle nodes;
        BufferHandle vertices;
    };
    // The buffers of one batch of rays.
    struct BatchBuffers
    {
        BufferHandle    rays;
        BufferHandle    states;
        BufferHandle    params;
        BufferHandle    readback;
        BindGroupHandle bind_group;
    };

    // Throws when wgpu has reported an error since the last call.
    void         check(const char *what);
    BufferHandle make_buffer(WGPUBufferUsage usage, const void *data, size_t bytes);
    // Uploads the mesh if `mesh` does not hold it yet, runs the shader over the rays and reads the state of
    // each ray. One batch at a time is on the device.
    void run_batch(const std::vector<GpuNode> &nodes, const std::vector<GpuVec4> &vertices, MeshBuffers &mesh,
                   const std::vector<GpuVec4> &rays, size_t ray_count, std::vector<int32_t> &states);

    static void on_error(WGPUDevice const *, WGPUErrorType, WGPUStringView message, void *self, void *);
    static void on_lost(WGPUDevice const *, WGPUDeviceLostReason reason, WGPUStringView message, void *self, void *);
    static void on_device(WGPURequestDeviceStatus status, WGPUDevice device, WGPUStringView message, void *self, void *request);
    static void on_map(WGPUMapAsyncStatus status, WGPUStringView, void *result, void *);

    const WgpuBackendOptions m_options;
    std::string              m_name;
    bool                     m_software = false;
    // The most bytes a buffer the shader reads may have, and the most rays one run of the shader may get.
    uint64_t                 m_max_buffer_bytes   = 0;
    size_t                   m_max_rays_per_batch = 0;

    Errors            m_errors;
    // Set when the device is lost or did not answer in time. No op is run on it from then on.
    std::atomic<bool> m_given_up{ false };
    // Set with m_given_up when the device did not answer: no call into the driver is safe then, releases included.
    std::atomic<bool> m_abandoned{ false };

    std::mutex            m_device_mutex;
    InstanceHandle        m_instance;
    AdapterHandle         m_adapter;
    DeviceHandle          m_device;
    QueueHandle           m_queue;
    ComputePipelineHandle m_pipeline;
    BindGroupLayoutHandle m_layout;
};

void WgpuBackend::on_error(WGPUDevice const *, WGPUErrorType, WGPUStringView message, void *self, void *)
{
    static_cast<WgpuBackend *>(self)->m_errors.report(text_of(message));
}

void WgpuBackend::on_lost(WGPUDevice const *, WGPUDeviceLostReason reason, WGPUStringView message, void *self, void *)
{
    // The backend releasing its own device ends here as well.
    if (reason == WGPUDeviceLostReason_Destroyed || reason == WGPUDeviceLostReason_CallbackCancelled)
        return;
    WgpuBackend *backend = static_cast<WgpuBackend *>(self);
    backend->m_given_up = true;
    backend->m_errors.report("the device was lost: " + text_of(message));
}

void WgpuBackend::on_device(WGPURequestDeviceStatus status, WGPUDevice device, WGPUStringView message, void *self, void *request)
{
    if (status == WGPURequestDeviceStatus_Success)
        *static_cast<WGPUDevice *>(request) = device;
    else
        static_cast<WgpuBackend *>(self)->m_errors.report(text_of(message));
}

void WgpuBackend::on_map(WGPUMapAsyncStatus status, WGPUStringView, void *result, void *)
{
    *static_cast<std::atomic<uint32_t> *>(result) = uint32_t(status);
}

void WgpuBackend::check(const char *what)
{
    const std::string error = m_errors.take();
    if (! error.empty())
        throw std::runtime_error(std::string(what) + " failed: " + error);
}

WgpuBackend::WgpuBackend(WgpuBackendOptions options) : m_options(std::move(options))
{
    {
        std::lock_guard<std::mutex> lock(g_log_mutex);
        g_log = m_options.log;
    }
    wgpuSetLogCallback(on_wgpu_log, nullptr);
    wgpuSetLogLevel(WGPULogLevel_Warn);

    // The API each system has drivers for without anything installed beside them. On Direct3D 12 the shader is
    // built by FXC, which is part of Windows.
    WGPUInstanceExtras extras{};
    extras.chain.sType = WGPUSType(WGPUSType_InstanceExtras);
#if defined(_WIN32)
    extras.backends           = WGPUInstanceBackend_DX12;
    extras.dx12ShaderCompiler = WGPUDx12Compiler_Fxc;
#elif defined(__APPLE__)
    extras.backends = WGPUInstanceBackend_Metal;
#else
    extras.backends = WGPUInstanceBackend_Vulkan;
#endif
    extras.flags = WGPUInstanceFlag_Default;
    WGPUInstanceDescriptor instance_info = WGPU_INSTANCE_DESCRIPTOR_INIT;
    instance_info.nextInChain = &extras.chain;
    m_instance.reset(wgpuCreateInstance(&instance_info));
    if (! m_instance)
        throw std::runtime_error("wgpu made no instance");

    // The best device that may be used.
    std::vector<WGPUAdapter> adapters(wgpuInstanceEnumerateAdapters(m_instance.get(), nullptr, nullptr));
    wgpuInstanceEnumerateAdapters(m_instance.get(), nullptr, adapters.data());
    int         best_rank = 0;
    std::string seen;
    for (WGPUAdapter found : adapters) {
        AdapterHandle   adapter(found);
        WGPUAdapterInfo info = WGPU_ADAPTER_INFO_INIT;
        wgpuAdapterGetInfo(adapter.get(), &info);
        const std::string device = text_of(info.device);
        const bool        named  = m_options.device_name.empty() || device.find(m_options.device_name) != std::string::npos;
        const int         rank   = named ? rank_of(info.adapterType, m_options.allow_software_device) : 0;
        seen += (seen.empty() ? "" : ", ") + device + (info.adapterType == WGPUAdapterType_CPU ? " (a software device)" : "");
        if (rank > best_rank) {
            best_rank  = rank;
            m_adapter  = std::move(adapter);
            m_software = info.adapterType == WGPUAdapterType_CPU;
            m_name     = std::string("wgpu on ") + backend_name(info.backendType) + ", " + device;
        }
        wgpuAdapterInfoFreeMembers(info);
    }
    if (! m_adapter)
        throw std::runtime_error(seen.empty() ? "there is no device" : "there is no device to use among: " + seen);

    // Larger buffers than every device has, where this one has them.
    WGPULimits required = WGPU_LIMITS_INIT;
    {
        WGPULimits supported = WGPU_LIMITS_INIT;
        if (wgpuAdapterGetLimits(m_adapter.get(), &supported) == WGPUStatus_Success) {
            required.maxBufferSize               = std::min(supported.maxBufferSize, wanted_buffer_bytes);
            required.maxStorageBufferBindingSize = std::min(supported.maxStorageBufferBindingSize, wanted_buffer_bytes) & ~uint64_t(3);
        }
    }
    WGPUDeviceDescriptor device_info = WGPU_DEVICE_DESCRIPTOR_INIT;
    device_info.requiredLimits                        = &required;
    device_info.uncapturedErrorCallbackInfo.callback  = on_error;
    device_info.uncapturedErrorCallbackInfo.userdata1 = this;
    device_info.deviceLostCallbackInfo.mode           = WGPUCallbackMode_AllowSpontaneous;
    device_info.deviceLostCallbackInfo.callback       = on_lost;
    device_info.deviceLostCallbackInfo.userdata1      = this;
    WGPUDevice                    device = nullptr;
    WGPURequestDeviceCallbackInfo on_device_info = WGPU_REQUEST_DEVICE_CALLBACK_INFO_INIT;
    on_device_info.mode      = WGPUCallbackMode_AllowSpontaneous;
    on_device_info.callback  = on_device;
    on_device_info.userdata1 = this;
    on_device_info.userdata2 = &device;
    wgpuAdapterRequestDevice(m_adapter.get(), &device_info, on_device_info);
    if (device == nullptr)
        wgpuInstanceProcessEvents(m_instance.get());
    m_device.reset(device);
    if (! m_device)
        throw std::runtime_error(m_name + " gave no device: " + m_errors.take());
    m_queue.reset(wgpuDeviceGetQueue(m_device.get()));

    WGPULimits limits = WGPU_LIMITS_INIT;
    if (wgpuDeviceGetLimits(m_device.get(), &limits) != WGPUStatus_Success)
        throw std::runtime_error(m_name + " did not tell its limits");
    m_max_buffer_bytes   = std::min(limits.maxBufferSize, limits.maxStorageBufferBindingSize);
    m_max_rays_per_batch = size_t(std::min<uint64_t>({ uint64_t(m_options.max_rays_per_batch),
                                                       uint64_t(limits.maxComputeWorkgroupsPerDimension) * rays_per_workgroup,
                                                       m_max_buffer_bytes / (2 * sizeof(GpuVec4)) }));

    const std::string    wgsl(occluded_rays_wgsl);
    WGPUShaderSourceWGSL source = WGPU_SHADER_SOURCE_WGSL_INIT;
    source.code = view(wgsl);
    WGPUShaderModuleDescriptor module_info = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    module_info.nextInChain = &source.chain;
    const ShaderModuleHandle module(wgpuDeviceCreateShaderModule(m_device.get(), &module_info));
    this->check("compiling the shader");

    const std::string             entry_point = "main";
    WGPUComputePipelineDescriptor pipeline_info = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
    pipeline_info.compute.module     = module.get();
    pipeline_info.compute.entryPoint = view(entry_point);
    m_pipeline.reset(wgpuDeviceCreateComputePipeline(m_device.get(), &pipeline_info));
    this->check("creating the pipeline");
    m_layout.reset(wgpuComputePipelineGetBindGroupLayout(m_pipeline.get(), 0));
    this->check("reading the layout of the pipeline");
}

WgpuBackend::~WgpuBackend()
{
    if (m_abandoned) {
        // The driver may never return from a call again, so the handles are left as they are.
        (void) m_layout.release();
        (void) m_pipeline.release();
        (void) m_queue.release();
        (void) m_device.release();
        (void) m_adapter.release();
        (void) m_instance.release();
        return;
    }
    // In this order, and before the members the callbacks write to are gone.
    m_layout.reset();
    m_pipeline.reset();
    m_queue.reset();
    m_device.reset();
    m_adapter.reset();
    m_instance.reset();
}

Fit WgpuBackend::fit(const OccludedRaysQuery &query) const
{
    if (m_given_up)
        return Fit::Unsupported;
    const size_t triangles  = query.mesh.indices.size();
    const size_t samples    = query.samples.positions.size();
    const size_t directions = query.directions.size();
    // With negative volumes the CPU code walks every triangle a ray passes, and the shader only knows the first.
    if (query.negative_volumes_start_index < triangles)
        return Fit::Unsupported;
    const auto &nodes = query.tree.nodes();
    if (triangles == 0 || samples == 0 || directions == 0 || nodes.empty())
        return Fit::Unsupported;
    if (nodes.size() > m_max_buffer_bytes / sizeof(GpuNode) || triangles > m_max_buffer_bytes / (3 * sizeof(GpuVec4)) ||
        directions > m_max_rays_per_batch)
        return Fit::Unsupported;
    // The root's box holds the mesh.
    if (! nodes.front().is_valid() || ! usable(nodes.front().bbox.min()) || ! usable(nodes.front().bbox.max()))
        return Fit::Unsupported;
    if (m_software || ! large_enough_for_wgpu(query, m_options))
        return Fit::Supported;
    return Fit::Faster;
}

BufferHandle WgpuBackend::make_buffer(WGPUBufferUsage usage, const void *data, size_t bytes)
{
    WGPUBufferDescriptor info = WGPU_BUFFER_DESCRIPTOR_INIT;
    info.usage = usage;
    info.size  = bytes;
    BufferHandle buffer(wgpuDeviceCreateBuffer(m_device.get(), &info));
    if (buffer && data != nullptr)
        wgpuQueueWriteBuffer(m_queue.get(), buffer.get(), 0, data, bytes);
    this->check("creating a buffer");
    if (! buffer)
        throw std::runtime_error("creating a buffer failed");
    return buffer;
}

void WgpuBackend::run_batch(const std::vector<GpuNode> &nodes, const std::vector<GpuVec4> &vertices, MeshBuffers &mesh,
                            const std::vector<GpuVec4> &rays, size_t ray_count, std::vector<int32_t> &states)
{
    std::lock_guard<std::mutex> lock(m_device_mutex);
    if (m_given_up)
        throw std::runtime_error("the device was given up on");
    // An error of an op before this one is not this op's.
    (void) m_errors.take();

    if (! mesh.nodes) {
        mesh.nodes    = this->make_buffer(WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst, nodes.data(), nodes.size() * sizeof(GpuNode));
        mesh.vertices = this->make_buffer(WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst, vertices.data(),
                                          vertices.size() * sizeof(GpuVec4));
    }

    const size_t    state_bytes = ray_count * sizeof(int32_t);
    const GpuParams params{ occluded_rays_margin * 0x1p-24f, uint32_t(ray_count) };
    // No valid state, so that a ray the shader does not write shows.
    states.assign(ray_count, -1);
    BatchBuffers batch;
    batch.rays     = this->make_buffer(WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst, rays.data(), ray_count * 2 * sizeof(GpuVec4));
    batch.states   = this->make_buffer(WGPUBufferUsage_Storage | WGPUBufferUsage_CopySrc | WGPUBufferUsage_CopyDst, states.data(),
                                       state_bytes);
    batch.params   = this->make_buffer(WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst, &params, sizeof(params));
    batch.readback = this->make_buffer(WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst, nullptr, state_bytes);

    const WGPUBuffer   bound[5] = { mesh.nodes.get(), mesh.vertices.get(), batch.rays.get(), batch.states.get(), batch.params.get() };
    WGPUBindGroupEntry entries[5];
    for (uint32_t binding = 0; binding < 5; ++binding) {
        entries[binding]         = WGPU_BIND_GROUP_ENTRY_INIT;
        entries[binding].binding = binding;
        entries[binding].buffer  = bound[binding];
    }
    WGPUBindGroupDescriptor group_info = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    group_info.layout     = m_layout.get();
    group_info.entryCount = 5;
    group_info.entries    = entries;
    batch.bind_group.reset(wgpuDeviceCreateBindGroup(m_device.get(), &group_info));
    this->check("binding the buffers");

    CommandBufferHandle commands;
    {
        const CommandEncoderHandle     encoder(wgpuDeviceCreateCommandEncoder(m_device.get(), nullptr));
        const ComputePassEncoderHandle pass(wgpuCommandEncoderBeginComputePass(encoder.get(), nullptr));
        wgpuComputePassEncoderSetPipeline(pass.get(), m_pipeline.get());
        wgpuComputePassEncoderSetBindGroup(pass.get(), 0, batch.bind_group.get(), 0, nullptr);
        wgpuComputePassEncoderDispatchWorkgroups(pass.get(), uint32_t((ray_count + rays_per_workgroup - 1) / rays_per_workgroup), 1, 1);
        wgpuComputePassEncoderEnd(pass.get());
        wgpuCommandEncoderCopyBufferToBuffer(encoder.get(), batch.states.get(), 0, batch.readback.get(), 0, state_bytes);
        commands.reset(wgpuCommandEncoderFinish(encoder.get(), nullptr));
    }
    this->check("encoding the pass");

    const WGPUCommandBuffer submitted = commands.get();
    wgpuQueueSubmit(m_queue.get(), 1, &submitted);
    // On the heap, as wgpu may write to it after a wait that was given up.
    auto                      mapped = std::make_unique<std::atomic<uint32_t>>(0);
    WGPUBufferMapCallbackInfo on_map_info = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
    on_map_info.mode      = WGPUCallbackMode_AllowSpontaneous;
    on_map_info.callback  = on_map;
    on_map_info.userdata1 = mapped.get();
    wgpuBufferMapAsync(batch.readback.get(), WGPUMapMode_Read, 0, state_bytes, on_map_info);

    // The work is waited for without blocking in the driver, so that a driver that hangs costs the time below
    // and not the slicing.
    const Clock::time_point start = Clock::now();
    while (true) {
        const double waited = seconds_since(start);
        if (waited >= m_options.timeout_seconds) {
            m_given_up  = true;
            m_abandoned = true;
            // Nothing of this batch is released: the device still works on it, or hangs in it.
            (void) mapped.release();
            (void) commands.release();
            (void) batch.rays.release();
            (void) batch.states.release();
            (void) batch.params.release();
            (void) batch.readback.release();
            (void) batch.bind_group.release();
            (void) mesh.nodes.release();
            (void) mesh.vertices.release();
            throw std::runtime_error("the device did not answer in " + std::to_string(int(m_options.timeout_seconds)) + " s");
        }
        wgpuDevicePoll(m_device.get(), false, nullptr);
        if (*mapped != 0 || m_given_up)
            break;
        std::this_thread::sleep_for(std::chrono::microseconds(waited < 0.005 ? 50 : 500));
    }
    this->check("running the shader");
    if (*mapped != uint32_t(WGPUMapAsyncStatus_Success))
        throw std::runtime_error("the states could not be read");

    const void *read = wgpuBufferGetConstMappedRange(batch.readback.get(), 0, state_bytes);
    if (read == nullptr)
        throw std::runtime_error("the states could not be read");
    std::memcpy(states.data(), read, state_bytes);
    wgpuBufferUnmap(batch.readback.get());
}

bool WgpuBackend::count_occluded_rays(const OccludedRaysQuery &query, std::vector<int> &counts)
{
    if (this->fit(query) == Fit::Unsupported)
        return false;

    const TriangleSetSamples &samples         = query.samples;
    const std::vector<Vec3f> &directions      = query.directions;
    const size_t              sample_count    = samples.positions.size();
    const size_t              direction_count = directions.size();
    WgpuOpStats               stats;
    stats.op   = "count_occluded_rays";
    stats.rays = sample_count * direction_count;

    Clock::time_point    start    = Clock::now();
    std::vector<GpuNode> nodes    = pack_nodes(query.tree);
    std::vector<GpuVec4> vertices = pack_triangles(query.mesh);
    stats.pack_seconds += seconds_since(start);

    counts.assign(sample_count, 0);
    MeshBuffers           mesh;
    std::vector<GpuVec4>  rays;
    std::vector<int32_t>  states;
    std::atomic<size_t>   uncertain_rays{ 0 };
    std::atomic<bool>     stateless_ray{ false };
    const size_t          samples_per_batch = std::max<size_t>(1, m_max_rays_per_batch / direction_count);
    std::exception_ptr    failure;
    try {
        for (size_t first = 0; first < sample_count; first += samples_per_batch) {
            const size_t batch_samples = std::min(samples_per_batch, sample_count - first);
            const size_t ray_count     = batch_samples * direction_count;

            // Ray s * direction_count + d is the ray of sample first + s along directions[d]: origin, then direction.
            start = Clock::now();
            rays.resize(ray_count * 2);
            tbb::parallel_for(tbb::blocked_range<size_t>(0, batch_samples),
                              [&samples, &directions, &rays, first, direction_count](const tbb::blocked_range<size_t> &range) {
                std::vector<Vec3f> world_directions(direction_count);
                for (size_t s = range.begin(); s < range.end(); ++s) {
                    const Vec3f origin    = occluded_rays_of_sample(samples.positions[first + s], samples.normals[first + s], directions,
                                                                    world_directions.data());
                    const bool  origin_ok = usable(origin);
                    GpuVec4    *out       = rays.data() + 2 * s * direction_count;
                    for (size_t d = 0; d < direction_count; ++d, out += 2) {
                        const Vec3f &direction = world_directions[d];
                        if (origin_ok && usable(direction)) {
                            out[0] = { origin.x(), origin.y(), origin.z(), 0.f };
                            out[1] = { direction.x(), direction.y(), direction.z(), 0.f };
                        } else
                            // A ray without a direction is one the shader leaves to the CPU code.
                            out[0] = out[1] = { 0.f, 0.f, 0.f, 0.f };
                    }
                }
            });
            stats.pack_seconds += seconds_since(start);

            start = Clock::now();
            this->run_batch(nodes, vertices, mesh, rays, ray_count, states);
            stats.device_seconds += seconds_since(start);

            // The count of a sample: the rays the shader calls occluded, and of the rays it could not decide those
            // the CPU code calls occluded.
            start = Clock::now();
            tbb::parallel_for(tbb::blocked_range<size_t>(0, batch_samples),
                              [&query, &samples, &directions, &states, &counts, &uncertain_rays, &stateless_ray, first,
                               direction_count](const tbb::blocked_range<size_t> &range) {
                std::vector<Vec3f> world_directions(direction_count);
                size_t             uncertain = 0;
                for (size_t s = range.begin(); s < range.end(); ++s) {
                    const int32_t *sample_states   = states.data() + s * direction_count;
                    int            count           = 0;
                    size_t         uncertain_here  = 0;
                    for (size_t d = 0; d < direction_count; ++d) {
                        if (sample_states[d] == occluded_rays_state_occluded)
                            ++count;
                        else if (sample_states[d] == occluded_rays_state_uncertain)
                            ++uncertain_here;
                        else if (sample_states[d] != occluded_rays_state_not_occluded)
                            stateless_ray = true;
                    }
                    if (uncertain_here > 0) {
                        const Vec3f origin = occluded_rays_of_sample(samples.positions[first + s], samples.normals[first + s],
                                                                     directions, world_directions.data());
                        for (size_t d = 0; d < direction_count; ++d)
                            if (sample_states[d] == occluded_rays_state_uncertain &&
                                mesh_occludes_ray(query.mesh, query.tree, origin, world_directions[d]))
                                ++count;
                        uncertain += uncertain_here;
                    }
                    counts[first + s] = count;
                }
                uncertain_rays += uncertain;
            });
            stats.resolve_seconds += seconds_since(start);
            if (stateless_ray)
                throw std::runtime_error("the shader left rays without a state");
        }
    } catch (...) {
        failure = std::current_exception();
    }

    if (! m_abandoned) {
        // With the device to itself, as every use of the device is.
        std::lock_guard<std::mutex> lock(m_device_mutex);
        mesh.nodes.reset();
        mesh.vertices.reset();
    }
    if (failure)
        std::rethrow_exception(failure);

    stats.uncertain_rays = uncertain_rays;
    if (m_options.stats)
        m_options.stats(stats);
    return true;
}

} // namespace

std::shared_ptr<Backend> make_wgpu_backend(const WgpuBackendOptions &options, std::string &why_not)
{
    try {
        return std::make_shared<WgpuBackend>(options);
    } catch (const std::exception &e) {
        why_not = e.what();
        return nullptr;
    }
}

bool large_enough_for_wgpu(const OccludedRaysQuery &query, const WgpuBackendOptions &options)
{
    return query.mesh.indices.size() >= options.faster_from_triangles &&
           query.samples.positions.size() * query.directions.size() >= options.faster_from_rays;
}

} // namespace Slic3r::Compute
