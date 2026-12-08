#pragma once

namespace Slic3r::Compute {

// Gives the global dispatcher the wgpu backend, when the environment asks for it:
//   ORCA_COMPUTE_BACKEND          "auto" for Preference::Auto and "gpu" for Preference::GpuPreferred.
//                                 Unset or "cpu", nothing is set up and the CPU runs every op.
//   ORCA_COMPUTE_DEVICE           only a device whose name contains this
//   ORCA_COMPUTE_SOFTWARE_DEVICE  "1" to take a software device as well, which is slower than the CPU code
// The device is started by the first op that is offered to the backend, and not here.
void setup_gpu_compute_from_environment();

} // namespace Slic3r::Compute
