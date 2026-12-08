# Compute ops — High Level Design

## Purpose and scope

A few steps of slicing are large batches of the same small computation, with no dependency between the
items of a batch. `src/libslic3r/Compute/` states each such step as an op: a function from plain data to
plain data, with no `Print` or `PrintObject` in its signature, so it can be tested on its own and run
somewhere other than the CPU.

Each op has CPU code, which defines its result. A backend is another way to compute the same result, such
as a GPU. libslic3r holds the interface of a backend and no backend itself, so today every op runs on the
CPU.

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
to the CPU.

A backend fails by returning false, by throwing a `std::exception`, or by returning a result of the wrong
size. The dispatcher then logs a warning and runs the same query on the CPU, so the caller gets its result
either way and slicing never fails because of a backend. After `Dispatcher::max_backend_failures` failures
the backend is left alone for the rest of the session, until one is set again: a device that is lost or
out of memory tends to stay so, and each failure costs the time of the failed attempt.

The seam placer handles the objects of a print in parallel, so the dispatcher and a backend are called from
several threads at once.
