#include "wgpu_runner.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

#include <webgpu/webgpu.h>
#include <webgpu/wgpu.h>

namespace {

WGPUStringView view(const std::string &text) { return { text.data(), text.size() }; }

std::string text_of(WGPUStringView view)
{
    if (view.data == nullptr)
        return {};
    return view.length == WGPU_STRLEN ? std::string(view.data) : std::string(view.data, view.length);
}

void on_log(WGPULogLevel, WGPUStringView message, void *) { std::fprintf(stderr, "wgpu: %s\n", text_of(message).c_str()); }

} // namespace

struct WgpuRunner::Impl
{
    WGPUInstance        instance    = nullptr;
    WGPUAdapter         adapter     = nullptr;
    WGPUDevice          device      = nullptr;
    WGPUQueue           queue       = nullptr;
    WGPUComputePipeline pipeline    = nullptr;
    WGPUBindGroupLayout layout      = nullptr;
    WGPUBindGroup       bind_group  = nullptr;
    // The buffers of the shader's bindings 0 to 4, and the one the states are copied to for reading.
    WGPUBuffer          bound[5]    = {};
    WGPUBuffer          readback    = nullptr;
    uint32_t            ray_count   = 0;
    std::string         description;
    // The first error wgpu reported. wgpu reports through callbacks, which must not throw.
    std::string         error;

    static void on_error(WGPUDevice const *, WGPUErrorType, WGPUStringView message, void *self, void *)
    {
        Impl *impl = static_cast<Impl *>(self);
        if (impl->error.empty())
            impl->error = text_of(message);
    }

    static void on_device(WGPURequestDeviceStatus status, WGPUDevice device, WGPUStringView message, void *self, void *)
    {
        Impl *impl = static_cast<Impl *>(self);
        if (status == WGPURequestDeviceStatus_Success)
            impl->device = device;
        else
            impl->error = text_of(message);
    }

    static void on_map(WGPUMapAsyncStatus status, WGPUStringView, void *result, void *)
    {
        *static_cast<WGPUMapAsyncStatus *>(result) = status;
    }

    void check(const char *what)
    {
        if (! error.empty())
            throw std::runtime_error(std::string("wgpu: ") + what + " failed: " + error);
    }

    WGPUBuffer make_buffer(WGPUBufferUsage usage, const void *data, size_t bytes)
    {
        WGPUBufferDescriptor info = WGPU_BUFFER_DESCRIPTOR_INIT;
        info.usage = usage;
        info.size  = bytes;
        WGPUBuffer buffer = wgpuDeviceCreateBuffer(device, &info);
        if (buffer != nullptr && data != nullptr)
            wgpuQueueWriteBuffer(queue, buffer, 0, data, bytes);
        check("creating a buffer");
        return buffer;
    }

    void release_scene()
    {
        if (bind_group != nullptr)
            wgpuBindGroupRelease(bind_group);
        bind_group = nullptr;
        for (WGPUBuffer &buffer : bound) {
            if (buffer != nullptr)
                wgpuBufferRelease(buffer);
            buffer = nullptr;
        }
        if (readback != nullptr)
            wgpuBufferRelease(readback);
        readback = nullptr;
    }
};

WgpuRunner::WgpuRunner(const std::string &backend, const std::string &wanted_adapter, const std::string &wgsl) : m(new Impl)
{
    // wgpu's warnings and errors, or more with SPIKE_WGPU_LOG=info|debug|trace. Why a backend did not start is
    // a debug message.
    const char       *wanted_log = std::getenv("SPIKE_WGPU_LOG");
    const std::string log        = wanted_log != nullptr ? wanted_log : "";
    wgpuSetLogCallback(on_log, nullptr);
    wgpuSetLogLevel(log == "trace" ? WGPULogLevel_Trace : log == "debug" ? WGPULogLevel_Debug :
                    log == "info" ? WGPULogLevel_Info : WGPULogLevel_Warn);

    // One backend, so that it is known what the shader ran on. On Linux that is Vulkan, where the adapters are
    // the devices the Vulkan shaders run on.
    WGPUInstanceExtras extras{};
    extras.chain.sType = WGPUSType(WGPUSType_InstanceExtras);
    if (backend == "vulkan")
        extras.backends = WGPUInstanceBackend_Vulkan;
    else if (backend == "metal")
        extras.backends = WGPUInstanceBackend_Metal;
    else if (backend == "dx12" || backend == "dx12-dxc") {
        // Direct3D 12 takes HLSL, and Windows has two compilers for it: FXC, which comes with Windows and is
        // wgpu's default, and DXC, whose dxcompiler.dll has to be found beside the program or on the PATH.
        extras.backends           = WGPUInstanceBackend_DX12;
        extras.dx12ShaderCompiler = backend == "dx12" ? WGPUDx12Compiler_Fxc : WGPUDx12Compiler_Dxc;
        // Named, because without a name wgpu looks for a DXC linked into it, which the release does not have.
        extras.dxcPath            = { "dxcompiler.dll", WGPU_STRLEN };
    } else
        throw std::runtime_error("wgpu: no backend named " + backend);
    extras.flags       = WGPUInstanceFlag_Default;
    WGPUInstanceDescriptor instance_info = WGPU_INSTANCE_DESCRIPTOR_INIT;
    instance_info.nextInChain = &extras.chain;
    m->instance = wgpuCreateInstance(&instance_info);
    if (m->instance == nullptr)
        throw std::runtime_error("wgpu: no instance");

    std::vector<WGPUAdapter> adapters(wgpuInstanceEnumerateAdapters(m->instance, nullptr, nullptr));
    wgpuInstanceEnumerateAdapters(m->instance, nullptr, adapters.data());
    for (WGPUAdapter adapter : adapters) {
        WGPUAdapterInfo info = WGPU_ADAPTER_INFO_INIT;
        wgpuAdapterGetInfo(adapter, &info);
        const std::string name = text_of(info.device);
        const char       *kind = info.adapterType == WGPUAdapterType_CPU ? "software" :
                                 info.adapterType == WGPUAdapterType_IntegratedGPU ? "integrated GPU" :
                                 info.adapterType == WGPUAdapterType_DiscreteGPU ? "discrete GPU" : "unknown kind";
        std::printf("wgpu adapter: %s (%s), %s\n", name.c_str(), kind, text_of(info.description).c_str());
        if (m->adapter == nullptr && name.find(wanted_adapter) != std::string::npos) {
            m->adapter = adapter;
            const uint32_t version = wgpuGetVersion();
            m->description = name + " (" + kind + "), " + backend + " backend, wgpu-native " + std::to_string(version >> 24) + "."
                             + std::to_string((version >> 16) & 0xFF) + "." + std::to_string((version >> 8) & 0xFF) + "."
                             + std::to_string(version & 0xFF);
        } else
            wgpuAdapterRelease(adapter);
        wgpuAdapterInfoFreeMembers(info);
    }
    if (m->adapter == nullptr)
        throw std::runtime_error("wgpu: no " + backend + " adapter" + (wanted_adapter.empty() ? "" : " named like " + wanted_adapter));
    std::printf("wgpu using:   %s\n", m->description.c_str());

    WGPUDeviceDescriptor device_info = WGPU_DEVICE_DESCRIPTOR_INIT;
    device_info.uncapturedErrorCallbackInfo.callback  = Impl::on_error;
    device_info.uncapturedErrorCallbackInfo.userdata1 = m.get();
    WGPURequestDeviceCallbackInfo on_device = WGPU_REQUEST_DEVICE_CALLBACK_INFO_INIT;
    on_device.mode      = WGPUCallbackMode_AllowSpontaneous;
    on_device.callback  = Impl::on_device;
    on_device.userdata1 = m.get();
    wgpuAdapterRequestDevice(m->adapter, &device_info, on_device);
    if (m->device == nullptr && m->error.empty())
        wgpuInstanceProcessEvents(m->instance);
    if (m->device == nullptr)
        throw std::runtime_error("wgpu: no device: " + m->error);
    m->queue = wgpuDeviceGetQueue(m->device);

    WGPUShaderSourceWGSL source = WGPU_SHADER_SOURCE_WGSL_INIT;
    source.code = view(wgsl);
    WGPUShaderModuleDescriptor module_info = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    module_info.nextInChain = &source.chain;
    WGPUShaderModule module = wgpuDeviceCreateShaderModule(m->device, &module_info);
    m->check("compiling the WGSL shader");

    const std::string             entry_point = "main";
    WGPUComputePipelineDescriptor pipeline_info = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
    pipeline_info.compute.module     = module;
    pipeline_info.compute.entryPoint = view(entry_point);
    m->pipeline = wgpuDeviceCreateComputePipeline(m->device, &pipeline_info);
    wgpuShaderModuleRelease(module);
    m->check("creating the pipeline");
    m->layout = wgpuComputePipelineGetBindGroupLayout(m->pipeline, 0);
    m->check("reading the pipeline's layout");
}

WgpuRunner::~WgpuRunner()
{
    m->release_scene();
    if (m->layout != nullptr)
        wgpuBindGroupLayoutRelease(m->layout);
    if (m->pipeline != nullptr)
        wgpuComputePipelineRelease(m->pipeline);
    if (m->queue != nullptr)
        wgpuQueueRelease(m->queue);
    if (m->device != nullptr)
        wgpuDeviceRelease(m->device);
    if (m->adapter != nullptr)
        wgpuAdapterRelease(m->adapter);
    if (m->instance != nullptr)
        wgpuInstanceRelease(m->instance);
}

const std::string &WgpuRunner::description() const { return m->description; }

double WgpuRunner::set_scene(const void *nodes, size_t node_bytes, const void *vertices, size_t vertex_bytes, const void *rays,
                             size_t ray_bytes, uint32_t ray_count)
{
    m->release_scene();
    m->ray_count = ray_count;
    const auto   start       = std::chrono::steady_clock::now();
    const size_t state_bytes = size_t(ray_count) * sizeof(int32_t);
    m->bound[0] = m->make_buffer(WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst, nodes, node_bytes);
    m->bound[1] = m->make_buffer(WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst, vertices, vertex_bytes);
    m->bound[2] = m->make_buffer(WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst, rays, ray_bytes);
    m->bound[3] = m->make_buffer(WGPUBufferUsage_Storage | WGPUBufferUsage_CopySrc | WGPUBufferUsage_CopyDst, nullptr, state_bytes);
    m->bound[4] = m->make_buffer(WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst, nullptr, 2 * sizeof(uint32_t));
    m->readback = m->make_buffer(WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst, nullptr, state_bytes);

    WGPUBindGroupEntry entries[5];
    for (uint32_t binding = 0; binding < 5; ++binding) {
        entries[binding]         = WGPU_BIND_GROUP_ENTRY_INIT;
        entries[binding].binding = binding;
        entries[binding].buffer  = m->bound[binding];
    }
    WGPUBindGroupDescriptor group_info = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    group_info.layout     = m->layout;
    group_info.entryCount = 5;
    group_info.entries    = entries;
    m->bind_group = wgpuDeviceCreateBindGroup(m->device, &group_info);
    // wgpu keeps the writes back until the next submission; an empty one sends them.
    wgpuQueueSubmit(m->queue, 0, nullptr);
    wgpuDevicePoll(m->device, true, nullptr);
    m->check("binding the buffers");
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

double WgpuRunner::run(float kappa, std::vector<int32_t> &states)
{
    const size_t state_bytes = size_t(m->ray_count) * sizeof(int32_t);
    struct
    {
        float    kappa;
        uint32_t ray_count;
    } params{ kappa, m->ray_count };
    wgpuQueueWriteBuffer(m->queue, m->bound[4], 0, &params, sizeof(params));
    // No valid state, so that a ray the shader does not write shows.
    states.assign(m->ray_count, -1);
    wgpuQueueWriteBuffer(m->queue, m->bound[3], 0, states.data(), state_bytes);

    WGPUCommandEncoder     encoder = wgpuDeviceCreateCommandEncoder(m->device, nullptr);
    WGPUComputePassEncoder pass    = wgpuCommandEncoderBeginComputePass(encoder, nullptr);
    wgpuComputePassEncoderSetPipeline(pass, m->pipeline);
    wgpuComputePassEncoderSetBindGroup(pass, 0, m->bind_group, 0, nullptr);
    wgpuComputePassEncoderDispatchWorkgroups(pass, (m->ray_count + 63) / 64, 1, 1);
    wgpuComputePassEncoderEnd(pass);
    wgpuComputePassEncoderRelease(pass);
    wgpuCommandEncoderCopyBufferToBuffer(encoder, m->bound[3], 0, m->readback, 0, state_bytes);
    WGPUCommandBuffer commands = wgpuCommandEncoderFinish(encoder, nullptr);
    wgpuCommandEncoderRelease(encoder);
    m->check("encoding the pass");

    const auto start = std::chrono::steady_clock::now();
    wgpuQueueSubmit(m->queue, 1, &commands);
    wgpuCommandBufferRelease(commands);
    WGPUMapAsyncStatus        mapped = WGPUMapAsyncStatus(0);
    WGPUBufferMapCallbackInfo on_map = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
    on_map.mode      = WGPUCallbackMode_AllowSpontaneous;
    on_map.callback  = Impl::on_map;
    on_map.userdata1 = &mapped;
    wgpuBufferMapAsync(m->readback, WGPUMapMode_Read, 0, state_bytes, on_map);
    // Blocks until the work is done, then calls on_map.
    wgpuDevicePoll(m->device, true, nullptr);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    m->check("running the shader");
    if (mapped != WGPUMapAsyncStatus_Success)
        throw std::runtime_error("wgpu: the states could not be read");

    std::memcpy(states.data(), wgpuBufferGetConstMappedRange(m->readback, 0, state_bytes), state_bytes);
    wgpuBufferUnmap(m->readback);
    return seconds;
}
