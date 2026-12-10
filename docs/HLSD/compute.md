# Compute ops — High Level Design

## Purpose and scope

A few steps of slicing are large batches of the same small computation, with no dependency between the
items of a batch. `src/libslic3r/Compute/` states each such step as an op: a function from plain data to
plain data, with no `Print` or `PrintObject` in its signature, so it can be tested on its own and run
somewhere other than the CPU.

Each op has CPU code, which defines its result. A backend is another way to compute the same result, such
as a GPU. A build with the CMake option `ORCA_ENABLE_GPU_COMPUTE` has one backend, which runs the ops as
compute shaders through wgpu. The option is off by default: libslic3r then holds the interface of a backend
and no backend, and every op runs on the CPU.

Where an op runs is never a print setting. It changes no config, no config hash and no project file, and
it must not change the G-code: a backend has to return what the CPU code returns for the same query.

## An op

An op is a query struct and a free function over it, declared in one header:

| Op | Used by | Header |
|---|---|---|
| `count_occluded_rays` | the seam placer's visibility of each point of the surface | `OccludedRays.hpp` |

The result of an op holds no value a backend could round differently from the CPU. The seam placer needs a
visibility per sample, a float that drops by one step for every ray the mesh blocks. The op returns the
number of blocked rays, an integer, and the seam placer does the float arithmetic itself, in the order it
always has. Two backends that agree on which rays are blocked therefore give the same seams. The same rule
shapes any further op: integers and choices cross the boundary, and sums of floats stay with the caller or
are specified to the last bit.

Agreeing on which rays are blocked is still the backend's burden. The CPU code tests a ray against the
triangles in double precision, takes the first triangle hit when there are no negative volumes, and walks
every hit in order when there are. A backend has to match it for rays that graze an edge too, by computing
in the same precision or by handing the rays it cannot decide back to the CPU code.

## Dispatch and fallback

Callers reach an op through `Dispatcher`, and the slicing pipeline through `Dispatcher::global()`. For each
call it picks the backend or the CPU code:

- With no backend set, or under `Preference::CpuOnly`, the CPU code runs.
- Otherwise the backend is asked how the query fits it, and answers `Fit::Unsupported`, `Fit::Supported` or
  `Fit::Faster`. The backend knows what it cannot compute and what a query costs it, a small batch being
  quicker on the CPU than the transfer to a device, so those rules live there and not in the dispatcher.
- Under `Preference::Auto` the backend runs the queries it calls faster.
- Under `Preference::GpuPreferred` it runs every query it supports.

A query the backend does not support runs on the CPU, and that is no failure of the backend.

A backend is set as an object, or as a factory the dispatcher calls once, at the first op that may go to a
backend. Making a backend can mean starting a GPU device, which a session that never slices, or slices
under `Preference::CpuOnly`, then never pays for. A factory that returns nothing or throws leaves every op
to the CPU. A factory can come with a test of the query that needs no device: under `Preference::Auto` an
op it rejects runs on the CPU without making the backend, so slicing only small models starts no device.
Once the backend is made, its own `fit()` decides.

A backend fails by returning false, by throwing a `std::exception`, or by returning a result of the wrong
size. The dispatcher then logs a warning and runs the same query on the CPU, so the caller gets its result
either way and slicing never fails because of a backend. After `Dispatcher::max_backend_failures` failures
the backend is left alone for the rest of the session, until one is set again: a device that is lost or
out of memory tends to stay so, and each failure costs the time of the failed attempt.

The seam placer handles the objects of a print in parallel, so the dispatcher and a backend are called from
several threads at once.

For every op the dispatcher writes one line to the log at level info: where the op ran, the number of its
items and the time it took.

## The wgpu backend

`WgpuBackend` runs an op as a compute shader through [wgpu-native](https://github.com/gfx-rs/wgpu-native),
the C library of wgpu: on Vulkan on Linux, on Metal on macOS and on Direct3D 12 on Windows. One shader in
WGSL, held as a string in `OccludedRaysWgsl.hpp`, serves all three. `cmake/modules/WgpuNative.cmake` takes
the library from `WGPU_NATIVE_DIR`, or downloads a pinned release and verifies its hash, and links it
statically, so the application ships no further file.

It picks a discrete GPU before an integrated one, and takes a software device such as Mesa's llvmpipe only
when told to, as that runs the shader on the CPU and is slower than the CPU code.

### Giving the CPU's answer

GPUs compute in single precision, and Metal has no double precision at all, so the shader cannot repeat
the CPU code's arithmetic. It does not try to. For every value it computes it carries a bound on the
rounding error, and it gives each ray one of three states:

- occluded or not occluded, when no rounding within the bounds could change the answer;
- uncertain otherwise, which is the case for a ray that grazes an edge or a vertex, or a box of the tree.

The backend then runs the CPU code on the uncertain rays. On the meshes measured these are a few dozen rays
of 750,000, so the CPU's share is small, and every count is the count the CPU code alone would give.

Two functions of `OccludedRays.hpp` make that exact and not merely close. `occluded_rays_of_sample()`
derives the rays of a sample, and `mesh_occludes_ray()` is the CPU's test of one ray. The CPU op and the
backend both call them, and neither is inlined, so a build holds one copy of their arithmetic. That matters
where a compiler may fuse a multiplication and an addition into one instruction with one rounding, as on
arm64: two copies of the same source can then round differently.

The bounds hold for coordinates up to `occluded_rays_coordinate_limit`. A ray beyond it, or one that is not
a number, is not sent to the device and goes to the CPU code like an uncertain one, since shader compilers
may assume that no value is a NaN.

### What it leaves to the CPU

`fit()` answers `Fit::Unsupported` for:

- a query with negative volumes, where the CPU code walks every triangle a ray passes and the shader only
  knows the first;
- a mesh beyond the coordinate limit, or one whose tree or triangles exceed the buffer size of the device;
- a query without triangles, samples or directions;
- any query once the device is lost or was given up on.

It answers `Fit::Supported` on a software device, and for a query below `faster_from_triangles` or
`faster_from_rays`, and `Fit::Faster` otherwise.

### Failure

The rays go to the device in batches of at most `max_rays_per_batch`, which bounds the memory of an op,
and one batch has the device at a time. The backend waits for a batch by polling without blocking in the
driver. A batch that takes longer than `timeout_seconds` means a driver that hangs: the backend throws,
answers `Fit::Unsupported` from then on, and releases nothing it holds on the device, since no call into
that driver can be trusted to return. An error wgpu reports, a lost device and a state the shader did not
write are thrown as well. The dispatcher turns each into a log line and a run on the CPU.

Two failures are out of the backend's reach. A panic inside wgpu-native ends the process. A driver that
hangs inside a call that has to block, as when a buffer is created, hangs the op with it.

### Turning it on

A build with the option has a setting in Preferences, under General > Features: **Compute backend**, stored
as `compute_backend` in the app configuration.

| Stored | Shown | Meaning |
|---|---|---|
| `auto`, or nothing stored | Auto | `Preference::Auto`. Each object's query goes to the GPU when it is large enough to gain, and the device starts at the first such query. |
| `cpu` | CPU only | `Preference::CpuOnly`. No device is started. |
| `gpu` | GPU preferred | `Preference::GpuPreferred` |

The wgpu backend calls a query faster when its mesh has at least 1,000 triangles and it casts at least
100,000 rays, on a device that is not a software one (`large_enough_for_wgpu()`). Both come from the
measurements: no GPU beat the CPU on a mesh of 12 or 24 triangles, where the transfer and the start of the
shader cost more than the cast, and real models were faster on the GPU on all but one of the GPUs measured.
The rule needs no device, so the application asks it before starting one. It is the same for every device,
and on one virtual GPU it called queries faster that were not.

`apply_compute_backend_setting()` makes the dispatcher follow it. The GUI calls it once the app
configuration is loaded and again whenever the setting changes, and the next slice follows the change. A
change also gives a backend that failed three times another three tries. The setting needs no restart and
invalidates nothing, as the G-code does not depend on it.

Three environment variables stand beside the setting:

| Variable | Meaning |
|---|---|
| `ORCA_COMPUTE_BACKEND` | `cpu`, `auto` or `gpu`: takes the setting's place. The command line has no setting, so there the variable alone says where the ops run, and without it they run as under Auto. |
| `ORCA_COMPUTE_DEVICE` | Only a device whose name contains this. |
| `ORCA_COMPUTE_SOFTWARE_DEVICE` | `1` to take a software device as well. |

The process has one wgpu backend, which every dispatcher that follows the setting shares. It is made by the
first op that is offered to it, so its device starts then and not with the application; under Auto that is
the first op large enough for it. The log names the
device and the time it took to start, which that op waits for and which is not in the op's own time. At
level debug it has the rays each op left to the CPU and the parts of its time. A machine without a usable
device is found out once: the log says why, and every op runs on the CPU. The backend is never released: it
lives to the end of the process, where a graphics driver may have taken its own state down already.
