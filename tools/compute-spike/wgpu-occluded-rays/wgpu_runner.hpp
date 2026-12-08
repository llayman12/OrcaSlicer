#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// Runs occluded_f32.wgsl through wgpu (the wgpu-native library), for the spike of ../vulkan-occluded-rays.
class WgpuRunner
{
public:
    // Picks the first adapter of wgpu's `backend` ("vulkan", "metal", "dx12", or "dx12-dxc" for Direct3D 12 with
    // the DXC shader compiler) whose name holds `wanted_adapter`, and compiles the WGSL source `wgsl`.
    WgpuRunner(const std::string &backend, const std::string &wanted_adapter, const std::string &wgsl);
    ~WgpuRunner();
    WgpuRunner(const WgpuRunner &)            = delete;
    WgpuRunner &operator=(const WgpuRunner &) = delete;

    // The adapter in use, its backend and the version of wgpu-native.
    const std::string &description() const;

    // Uploads the buffers the shader reads, in the layouts it declares, for `ray_count` rays. Returns the seconds
    // until the device has them.
    double set_scene(const void *nodes, size_t node_bytes, const void *vertices, size_t vertex_bytes, const void *rays,
                     size_t ray_bytes, uint32_t ray_count);

    // Runs the shader over the rays of set_scene() and reads the state of each ray into `states`. Returns the
    // seconds from submitting the work to having the states.
    double run(float kappa, std::vector<int32_t> &states);

private:
    struct Impl;
    std::unique_ptr<Impl> m;
};
