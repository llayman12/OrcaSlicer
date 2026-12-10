#pragma once

#include <optional>
#include <string>

#include "libslic3r/Compute/Dispatcher.hpp"

namespace Slic3r::Compute {

// The preference a text of the application's "compute_backend" setting names: "cpu", "auto" or "gpu". None for
// any other text.
std::optional<Preference> preference_of_setting(const std::string &text);

// Where the ops run, for the application's setting and the ORCA_COMPUTE_BACKEND environment variable. The
// variable takes the setting's place where it names a preference: the command line has no setting, and a
// backend can be tried without changing one. A setting that names none, such as one never stored, is Auto: the
// size of each object's query decides where it runs.
Preference compute_preference(const std::string &setting, const std::string &environment);

// Makes `dispatcher` follow the setting: compute_preference() of `setting` and the environment, and the wgpu
// backend of the application where that is not the CPU alone. The device is started by the first op that is
// offered to the backend, and not here: a setting of "cpu" starts none, and under Auto only an op that
// large_enough_for_wgpu() accepts starts it, so slicing small models never does. Called at the start of the
// application and whenever the setting changes; the next op follows it. A backend that failed too often is
// tried again after a change.
//
// Two more environment variables choose the device, read when it is started:
//   ORCA_COMPUTE_DEVICE           only a device whose name contains this
//   ORCA_COMPUTE_SOFTWARE_DEVICE  "1" to take a software device as well, which is slower than the CPU code
void apply_compute_backend_setting(const std::string &setting, Dispatcher &dispatcher = Dispatcher::global());

} // namespace Slic3r::Compute
