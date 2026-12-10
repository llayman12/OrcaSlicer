#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <string>

#include "libslic3r/Compute/Backend.hpp"
#include "libslic3r/Compute/OccludedRays.hpp"

namespace Slic3r::Compute {

// What one op cost the wgpu backend.
struct WgpuOpStats
{
    const char *op = "";
    size_t      rays = 0;
    // The rays the shader left to the CPU code.
    size_t      uncertain_rays = 0;
    // Deriving the rays and laying them and the mesh out for the device.
    double      pack_seconds = 0.;
    // From the upload to having the states, the wait for another op on the device included.
    double      device_seconds = 0.;
    // Counting the states and running the CPU code on the uncertain rays.
    double      resolve_seconds = 0.;
};

struct WgpuBackendOptions
{
    // A software device, such as Mesa's llvmpipe or Windows' WARP, runs the shader on the CPU and is slower than
    // the CPU code. It is taken only when asked for, which the tests do: they then need no GPU.
    bool        allow_software_device = false;
    // When not empty, only a device whose name contains this.
    std::string device_name;
    // The device is given up on when a batch of rays takes it longer than this. With 0 it is given no time at all.
    double      timeout_seconds = 60.;
    // The most rays one run of the shader gets, which bounds the memory an op takes: 64 MiB here and on the device.
    size_t      max_rays_per_batch = size_t(1) << 21;
    // The smallest queries the backend calls Fit::Faster, on a device that is not a software device: see
    // large_enough_for_wgpu(). From the runs in docs/compute-backend: meshes of 12 and 24 triangles were no
    // faster on any GPU, and meshes of 3,500 triangles and more were faster on all of them but one.
    size_t      faster_from_triangles = 1000;
    size_t      faster_from_rays      = 100000;
    // Receives the warnings and errors of wgpu, each as one line.
    std::function<void(const std::string &)> log;
    // Called after every op the backend has answered. May be called from several threads at once.
    std::function<void(const WgpuOpStats &)> stats;
};

// A backend that runs the ops as compute shaders through wgpu: on Vulkan on Linux, on Metal on macOS and on
// Direct3D 12 on Windows. Picks a discrete GPU before an integrated one.
// Returns null when there is no device to use, and says why in `why_not`.
std::shared_ptr<Backend> make_wgpu_backend(const WgpuBackendOptions &options, std::string &why_not);

// Whether a query is large enough for the backend to expect to beat the CPU on a GPU: a mesh of at least
// `faster_from_triangles` triangles and at least `faster_from_rays` rays. It needs no device, so the
// application asks it before starting one, and a model too small to gain starts none.
bool large_enough_for_wgpu(const OccludedRaysQuery &query, const WgpuBackendOptions &options = {});

} // namespace Slic3r::Compute
