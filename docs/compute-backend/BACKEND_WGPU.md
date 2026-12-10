# The wgpu backend of the occlusion op

The spikes asked whether a GPU can give the answers of `Compute::count_occluded_rays()`, the seam placer's
visibility ray cast. This reports the backend built on that: the op on a GPU through wgpu, inside `libslic3r`,
behind the CMake option `ORCA_ENABLE_GPU_COMPUTE`. It covers where the backend gave the CPU's answer, what
shows that the CPU path is unchanged, and what the time measurements say and do not say.

The design is in `docs/HLSD/compute.md`. The commits are `0e2b431fa` to `0365e5c1d` on
`feature/compute-backend` for the backend, and `1cae11423` to `b6701e9a8` for the Preferences setting and the
checks on macOS and Windows.

## Findings

- **The backend gave the CPU's count for every sample on every system it ran on.** That is 14 builds on
  hosted runners (Linux x86-64 and arm64, macOS on Intel and Apple Silicon, Windows x64 and arm64) and one
  Linux machine with an Intel GPU, five meshes each, 30,000 samples and 750,000 rays per mesh. It left 120 to
  123 of the 3.75 million rays to the CPU.
- **G-code is byte-identical with the ray casts on the backend.** The Linux build with the option on sliced
  the corpus of seven cases on the CPU and with the ray casts on the backend: on Mesa's software driver in
  CI, 72 ops per run, and on the Intel GPU, 160 ops over seven passes. Every slice gave the baseline's G-code,
  and the backend failed at no op.
- **The same holds for the application on macOS and Windows.** Built with the option on, it sliced the corpus
  on the CPU and with every ray cast on the backend, and the two G-codes were the same for all seven cases: on
  the Apple Silicon runner's virtual GPU through Metal, on the Windows runner's software device through
  Direct3D 12, and on a laptop's Intel Iris Xe under Windows 11, the first current GPU and the first real GPU
  on Windows.
- **The CPU path gives what it gave before.** The op's counts hash the same before and after the change in
  all 100 comparisons, and the build with the option off slices the corpus to the baseline's G-code.
- **On the Intel GPU of 2014 the plate of 64 cubes slices 1.9 times as fast and the three-object project
  1.26 times.** The other five cases are within the machine's noise: the Benchy at 1.13 times, the rest at
  0.98 to 1.05. That machine has two cores, so its CPU is the weak side of the comparison.
- **On a current laptop, an Intel Iris Xe against 12 cores under Windows, the ray cast itself is 2.5 to 3.9
  times as fast on the GPU**, and the plate of 64 cubes slices 1.4 to 1.7 times as fast. The other cases are
  inside that laptop's noise, which reached 1.2 times between modes doing the same work. Making the backend
  costs about half a second there, once per process.
- **A large, detailed model goes to the GPU on Auto and its slice does not change.** A lamp of 291,200
  triangles casts its rays 2.2 to 3.7 times as fast on the GPU, but the cast is 2 to 4% of its slice. On the
  laptop the 0.37 s it saves are the 0.38 s the device takes to start.
- **For four of the seven corpus cases no backend of this op can matter.** The ray cast is 0.1 to 2.3% of
  those slices on a runner's four cores. It is about a fifth of the Benchy's, about half of the three-object
  project's and about three quarters of the plate of 64 cubes'.
- **The op alone is 1.6 to 2.2 times as fast on a 2014 Intel GPU as on its two CPU cores, and 3 to 6 times
  as fast on the Apple Silicon runners' virtual GPU as on their three.** On a mesh of 24 triangles the CPU is
  faster everywhere.
- **The rule that says when the backend is faster is wrong on one of the four GPUs.** On the Intel Mac
  runner's virtual GPU it called itself faster for all four real meshes and was slower for two.

## What was built

| Part | Where |
|---|---|
| The rays of a sample and the test of one ray, as two functions that the CPU op and the backend both call | `src/libslic3r/Compute/OccludedRays.cpp` |
| A backend says how a query fits it (`Fit`), and is made on first use | `Compute/Backend.hpp`, `Compute/Dispatcher.cpp` |
| The wgpu backend: single-precision WGSL shader with error bounds, uncertain rays re-tested by the CPU function | `Compute/WgpuBackend.cpp`, `Compute/OccludedRaysWgsl.hpp` |
| The Preferences setting "Compute backend" (Auto, CPU only, GPU preferred; app-config key `compute_backend`), applied at start-up and on change. `ORCA_COMPUTE_BACKEND` takes its place where set, and is all the command line follows; `ORCA_COMPUTE_DEVICE` and `ORCA_COMPUTE_SOFTWARE_DEVICE` pick the device | `Compute/Setup.cpp`, `src/OrcaSlicer.cpp`, `GUI/GUI_App.cpp`, `GUI/Operations/PreferenceOps.cpp` |
| The CMake option, off by default, and wgpu-native v29.0.1.1 as a pinned download checked by SHA-256, or a directory given with `WGPU_NATIVE_DIR` | `CMakeLists.txt`, `cmake/modules/WgpuNative.cmake` |
| Unit tests of the dispatcher and of the backend | `tests/libslic3r/test_compute.cpp` |
| CI: the spike runs the backend against the op on every system; a second bench workflow builds with the option on, runs the backend's tests on a software device and slices the corpus on the CPU and on the backend; a third does the same for the macOS arm64 and Windows x64 applications | `.github/workflows/compute_spike_vulkan.yml`, `compute_bench.yml`, `compute_bench_gpu.yml`, `compute_backend_os.yml` |
| A script that times the corpus on a Windows machine with a GPU, on the CPU, on Auto and on the GPU in turns, and checks the G-code; a workflow runs it on a runner when it changes | `tools/compute-timing/time_on_windows.ps1`, `.github/workflows/compute_timing_check.yml` |

With the option off, none of the wgpu sources are compiled, nothing is downloaded, the Preferences row does
not exist, and the lines in `OrcaSlicer.cpp`, `GUI_App.cpp` and `PreferenceOps.cpp` are inside
`#ifdef ORCA_GPU_COMPUTE`. With it on and the setting never saved, the ops run as under Auto: an object
whose mesh has at least 1,000 triangles and whose ray cast has at least 100,000 rays goes to the GPU, and
the device starts at the first such object. The command line follows the same default unless
`ORCA_COMPUTE_BACKEND` says otherwise.

## Where the backend gave the CPU's answer

Run [48175486170](https://github.com/llayman12/OrcaSlicer/actions/runs/48175486170) at `403d44df7`, 14 jobs,
all green, and one run on the machine with the Intel GPU. The spike program compiles `WgpuBackend.cpp` and
`OccludedRays.cpp` from `libslic3r` as they are, runs the backend twice per mesh and compares every sample's
count with the CPU op's. "Left" is the number of the 3.75 million rays the backend handed to the CPU code.

| System | Device | CPU code built by | Counts that differ | Left |
|---|---|---|---:|---:|
| Linux x86-64 | Mesa `llvmpipe`, software, Vulkan | GCC 13, Clang 18 | 0 | 122 |
| Linux x86-64 | SwiftShader, software, Vulkan | GCC 13 | 0 | 121 |
| Linux arm64 | Mesa `llvmpipe`, software, Vulkan | GCC 13 and Clang 18, five builds | 0 | 120 to 122 |
| macOS 15, Intel | the runner's virtual GPU, Metal | Apple clang 17 | 0 | 123 |
| macOS 15, Apple Silicon | the runner's virtual GPU, Metal | Apple clang 17 | 0 | 123 |
| macOS 26, Apple Silicon | the runner's virtual GPU, Metal | Apple clang 21 | 0 | 123 |
| Windows Server 2025, x64 | WARP, software, Direct3D 12 | GCC 16, clang-cl 22, cl 19.52 | 0 | 121 |
| Windows 11, arm64 | WARP, software, Direct3D 12 | clang-cl 22 | 0 | 121 |
| Linux x86-64 | Intel HD Graphics 5300, Mesa `hasvk`, Vulkan | GCC 15 | 0 | 123 |

The two commits after `403d44df7` only add log lines. Run
[48190330397](https://github.com/llayman12/OrcaSlicer/actions/runs/48190330397) at `0365e5c1d` repeated the
hosted rows in 13 of its 14 jobs, all green. The macOS 26 job got no runner.

Two things this table is not:

- **It is not the application on macOS or Windows.** There the backend's source ran inside the spike program.
  The three Visual Studio jobs also link the spike statically against `wgpu_native.lib` with the system
  libraries that `WgpuNative.cmake` lists, and that program ran. The application is the next section.
- **It is not a current GPU.** The Macs' GPUs are a virtual machine's view of the host's. The one current GPU
  that has run, an Intel Iris Xe, ran the application only (below). No AMD or NVIDIA GPU has run.

## The application on macOS and Windows

`compute_backend_os.yml` builds the application with the option on for macOS arm64 and Windows x64, with the
release build's own scripts and compilers (Apple clang, and MSVC for Windows). Each build then runs the
backend's tests and slices the corpus twice with the command line, once on the CPU and once with every ray
cast on the backend, and compares the two G-codes. A platform's G-code is not compared with Linux's baseline:
its compiler and math library give their own.

| Build | Device | Run | Backend tests | Ops on the backend | G-code, backend against CPU |
|---|---|---|---|---:|---|
| Windows x64 | WARP, software, Direct3D 12 | [48353595284](https://github.com/llayman12/OrcaSlicer/actions/runs/48353595284) at `0966426bf` | pass | | |
| Windows x64 | WARP, software, Direct3D 12 | [48386943656](https://github.com/llayman12/OrcaSlicer/actions/runs/48386943656) at `984010009` | pass | 72 | the same for all 7 cases |
| Windows x64 | WARP, software, Direct3D 12 | [48418241618](https://github.com/llayman12/OrcaSlicer/actions/runs/48418241618) at `b6701e9a8`, tests and slices in one job | pass, 25 cases | 72 | the same for all 7 cases |
| macOS arm64 | the runner's virtual GPU, Metal | [48386943656](https://github.com/llayman12/OrcaSlicer/actions/runs/48386943656) at `984010009` | no runner in five tries | 72 | the same for all 7 cases |
| macOS arm64 | the runner's virtual GPU, Metal | [48418241618](https://github.com/llayman12/OrcaSlicer/actions/runs/48418241618) at `b6701e9a8`, tests and slices in one job | pass, 25 cases | 72 | the same for all 7 cases |
| Windows 11 x64, laptop | Intel Iris Xe, driver 32.0.101.7088, Direct3D 12 | the portable build of 48386943656, by hand | | 72 per mode | the same for all 7 cases, on Auto and on the GPU |

- **Both builds compile the GUI with the setting.** The Linux builds' unit tests pass with the new row, the
  preferences table's test among them (runs 48353395274 and 48353403697 at `2f1119055`).
- **The command line on macOS and Windows reports no stages.** The slicer writes its status to `--pipe` on
  Linux only, so the corpus runner records only the wall time of each slice there.
- **Hosted macOS arm64 runners were scarce.** A job that gets no runner in 15 minutes is cancelled. The
  builds needed one or two reruns, and the backend tests, in a job of their own then, got none in five; in
  the same job as the slices they ran on its second try.
- **The laptop is the first real GPU on Windows.** On Auto it left the two Gyroid boxes, 12 triangles each, to
  the CPU and put the other five cases' ray casts on the GPU, as its rule says. Its times are under Time.

## The CPU path

Handoff §10: "Never change slicing output on the CPU path." The change moved the op's ray set-up and ray
test into two functions, `occluded_rays_of_sample()` and `mesh_occludes_ray()`, marked `BOOST_NOINLINE` so
that the CPU op and the backend run the same machine code for them. Three checks:

- **The op's counts.** The spike hashes the counts the CPU op gives for each mesh. Run
  [48174161856](https://github.com/llayman12/OrcaSlicer/actions/runs/48174161856) and an earlier one at
  `eedbb93f9`, before the change, against run 48175486170 after it: the hash is the same in all 100
  comparisons, every mesh in every result file of the 14 builds. The x86-64 builds and the arm64 builds
  without contraction share one set of hashes; arm64 Clang and arm64 GCC each have their own for three of the
  five meshes, as before the change (`SPIKE_ARM64.md`).
- **G-code, option off.** Runs [48175486438](https://github.com/llayman12/OrcaSlicer/actions/runs/48175486438),
  [48186234948](https://github.com/llayman12/OrcaSlicer/actions/runs/48186234948) and
  [48190330555](https://github.com/llayman12/OrcaSlicer/actions/runs/48190330555): "G-code is the same for
  all 7 compared slices" against `tools/compute-bench/baseline.tsv`, and the unit tests pass.
- **G-code, option on, backend not set up.** Runs
  [48175486676](https://github.com/llayman12/OrcaSlicer/actions/runs/48175486676),
  [48186235118](https://github.com/llayman12/OrcaSlicer/actions/runs/48186235118) and
  [48190330592](https://github.com/llayman12/OrcaSlicer/actions/runs/48190330592): the same. Each of these
  runs also sliced the corpus with every op on the backend and got the baseline's G-code again.

### CPU time against the baseline

Handoff §3.4 asks that CPU-only slicing stays within ±2% of the baseline. The figures are the seconds of CPU
`perf` sampled over one slice, against the second baseline run of `PROFILE.md`. The two baseline runs differ
from each other by up to 1.2%.

| Case | Baseline | Option on, `403d44df7` | | Option on, `99622cadf` | |
|---|---:|---:|---:|---:|---:|
| `benchy` | 5.41 | 5.42 | +0.2% | 5.41 | 0.0% |
| `bunny_tree_support` | 32.01 | 32.01 | 0.0% | 32.06 | +0.2% |
| `blob_2m_triangles` | 15.57 | 15.43 | -0.9% | 15.44 | -0.8% |
| `box_gyroid` | 6.77 | 6.84 | +1.0% | 6.80 | +0.4% |
| `box_gyroid_optimized` | 13.67 | 13.62 | -0.4% | 13.59 | -0.6% |
| `plate_64_cubes` | 129.58 | 130.72 | +0.9% | 132.12 | +2.0% |
| `orcasliced_3_filaments` | 29.24 | 29.37 | +0.4% | 29.75 | +1.7% |

Every case is within 2%, and one is at the limit in one run. The two cases that moved most are the two where
the ray cast is the largest share. The only change between the two commits is one log line per op, so the
difference between the two columns is the runner's, and it is as large as the difference from the baseline.
The builds with the option off landed on a slower kind of runner all three times, 18 to 47% above the
baseline on every case, and say nothing here.

Split by `perf`'s share for the ray cast, for the two cases where it is large:

| Case | | Baseline | `403d44df7` | | `99622cadf` | |
|---|---|---:|---:|---:|---:|---:|
| `plate_64_cubes` | ray cast | 103.7 | 104.4 | +0.8% | 105.8 | +2.0% |
| | the rest | 25.9 | 26.3 | +1.4% | 26.4 | +1.7% |
| `orcasliced_3_filaments` | ray cast | 15.2 | 15.3 | +0.7% | 15.7 | +3.4% |
| | the rest | 14.1 | 14.1 | +0.2% | 14.1 | 0.0% |

**Whether the two functions cost the ray cast about 1% is not settled.** Its seconds are above the baseline's
in all four figures, and so is the rest in three of them. Two runs cannot tell such a cost from the runner's
spread, and nothing else measured can:

- A third run, [48190330592](https://github.com/llayman12/OrcaSlicer/actions/runs/48190330592) at
  `0365e5c1d`, landed on a kind of runner where every case took 7 to 12% more CPU time than the baseline, the
  ray cast and the rest alike.
- On the machine with the Intel GPU the spike built before and after the change ran the op in turns, 12
  rounds. One binary's time for one mesh ranged over a factor of four, and the fastest run and the median
  disagree on which build is faster.
- Instruction counts would settle it. `perf` is closed to users on that machine, and the bench does not
  record them, for the baseline either.

## Tests

`tests/libslic3r/test_compute.cpp` has 28 test cases, 11 of them compiled only with the option on: the wgpu
backend's and the setting's. The dispatcher's tests check that Auto starts no backend for a query its factory
calls not worth one, and that GPU preferred does. The backend's tests check the size rule at its two limits
and compare its counts with the CPU op's for a field of boxes, with batches small enough that one op takes
many runs of the shader, with samples it cannot send to the device (far from the
mesh, a zero normal, a NaN position), and from several threads at once. They check that it leaves a query
with negative volumes and a mesh beyond ±1e6 to the CPU, that a device given no time to answer is given up on
and the CPU answers, and that no backend is made of a device the machine does not have.

- CI runs them in the builds with the option on: on Mesa's software driver for Linux, on WARP for Windows and
  on the runner's virtual GPU through Metal for macOS. There a missing device fails the job instead of
  skipping the tests.
- On the machine with the Intel GPU they pass on the GPU and on the software driver, 25 times in a row on
  each in random order.
- **A fault planted in the backend is caught in six of seven cases.** Each of seven one-line faults was
  compiled in and the tests run: dropping the uncertain rays, packing the wrong samples into a batch, not
  counting occluded rays, writing counts to the wrong sample, accepting negative volumes, accepting a far
  mesh, and sending unusable rays to the device as they are. The last one passes, on both drivers: the
  shader's own bounds turn a NaN ray into "uncertain". The guard stays, as the answer must not rest on how a
  shader compiler treats NaN.

Not tested: the timeout against a driver that really hangs, a device lost in the middle of an op, and a
device out of memory. The timeout is tested with a limit of zero seconds only.

## Time

### Whole slices on the Intel GPU

The application is the AppImage that CI built at `0365e5c1d` with the option on, extracted on the machine
with the Intel HD Graphics 5300: two cores, four threads, 4.5 watts. The GUI's libraries, which the binary
links even for a command-line slice, were unpacked from the distribution's packages into a folder and found
through `LD_LIBRARY_PATH`; nothing was installed. The corpus was sliced on the CPU and with
`ORCA_COMPUTE_BACKEND=auto`, in turns, twice for every case and seven times for the Benchy and the
three-object project. Seconds of wall time, median and range:

| Case | Passes | CPU | Backend on Auto | CPU over backend | Ops on the GPU |
|---|---:|---:|---:|---:|---:|
| `benchy` | 7 | 8.6 (5.9 to 11.9) | 7.7 (5.9 to 9.2) | 1.13 | 1 |
| `bunny_tree_support` | 2 | 53.4 (52.8, 54.0) | 52.0 (50.5, 53.4) | 1.03 | 1 |
| `blob_2m_triangles` | 2 | 31.2 (30.3, 32.1) | 30.1 (28.5, 31.6) | 1.04 | 1 |
| `box_gyroid` | 2 | 17.7 (14.9, 20.5) | 18.1 (17.1, 19.2) | 0.98 | 0 |
| `box_gyroid_optimized` | 2 | 24.7 (24.5, 24.9) | 23.6 (21.9, 25.4) | 1.05 | 0 |
| `plate_64_cubes` | 2 | 187.3 (182.9, 191.8) | 96.4 (94.3, 98.5) | 1.94 | 64 |
| `orcasliced_3_filaments` | 7 | 44.2 (41.0 to 46.2) | 35.1 (33.6 to 38.8) | 1.26 | 3 |

- **Every slice gave the baseline's G-code**, on the CPU and with the backend, 48 slices in all. The baseline
  is the fingerprint of a CI build's slices on a runner, so the CPU path of this build gives the same G-code
  on a second processor as well.
- **The backend answered 160 ops and failed at none.** Auto left the two Gyroid boxes, 12 triangles each, to
  the CPU, as its rule says.
- **The plate's gain is far outside the noise, the project's is clear, the Benchy's is not.** `box_gyroid`
  runs the same code both ways and moved between 14.9 and 20.5 s, so a ratio within about 15% of 1 means
  nothing on this machine. The project's seven pairs gave 1.11 to 1.34, the Benchy's 0.99 to 1.30.
- **Where the time went on the plate.** Four objects are handled at once. On the CPU each ray cast took a
  median of 8.2 s, four of them sharing two cores. On the GPU each took 2.9 s, four of them queued on one
  device, and the G-code stage fell from 180 s to 90 s.
- **The machine is the least favourable to its CPU.** Two cores of a 4.5-watt processor are slow against any
  desktop, and its GPU is slow against any current one. The ratio on a machine people slice on can be
  higher or lower, and is not known.

### Whole slices on an Intel Iris Xe laptop under Windows

The portable Windows build of run 48386943656, on a laptop with an Intel Core i7-1360P (4 performance and 8
efficient cores, 16 threads), its Intel Iris Xe GPU (driver 32.0.101.7088), 16 GB and Windows 11, plugged in,
in Windows' Best performance mode. `time_on_windows.ps1` sliced the corpus with the command line in three
rounds, each round once on the CPU, once on Auto and once with every op on the GPU. Each slice is a process
of its own. Best of the three rounds, seconds:

| Case | Slice: CPU | Auto | GPU | CPU over Auto | CPU over GPU | Ray casts: CPU | GPU | CPU over GPU | Auto put on the GPU |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---|
| `benchy` | 2.85 | 2.69 | 2.66 | 1.06 | 1.07 | 0.323 | 0.082 | 3.91 | 1 of 1 |
| `bunny_tree_support` | 12.83 | 10.99 | 11.65 | 1.17 | 1.10 | 0.170 | 0.056 | 3.04 | 1 of 1 |
| `blob_2m_triangles` | 8.55 | 7.38 | 7.51 | 1.16 | 1.14 | 0.064 | 0.041 | 1.56 | 1 of 1 |
| `box_gyroid` | 4.50 | 4.25 | 4.29 | 1.06 | 1.05 | 0.003 | 0.038 | 0.08 | 0 of 1 |
| `box_gyroid_optimized` | 6.13 | 5.45 | 5.46 | 1.12 | 1.12 | 0.003 | 0.038 | 0.09 | 0 of 1 |
| `plate_64_cubes` | 33.89 | 20.15 | 23.56 | 1.68 | 1.44 | 58.6 | 23.5 | 2.49 | 64 of 64 |
| `orcasliced_3_filaments` | 10.53 | 8.30 | 10.14 | 1.27 | 1.04 | 9.60 | 2.91 | 3.30 | 3 of 3 |

The ray casts' times are the ops' own, summed over a slice's ops, which overlap where a slice has several.

- **Every slice gave the G-code of the first CPU slice**: the other two on the CPU and all six on Auto and on
  the GPU.
- **The ray cast is 2.5 to 3.9 times as fast on the GPU as on the 12 cores**, for every case with a mesh of
  real size but the 2-million-triangle blob, whose cast takes the CPU 64 ms and the GPU 41. On 12 triangles
  the GPU takes 13 times the CPU's 3 ms, and Auto left those to the CPU, as its rule says.
- **The slices vary far more than the ray casts can explain.** Between the rounds of one mode a case's slice
  varied by 1.4 to 3.5 times. Work that was the same in two modes came out different: the Gyroid boxes run
  the CPU's op on the CPU and on Auto and differ by 1.06 and 1.12 times, and the plate and the project put
  every op on the GPU on Auto and in GPU mode and differ by 1.17 and 1.22 times. A ratio within about 20% of
  1 means nothing here.
- **What the ray casts allow.** The Benchy saves 0.24 s of ray cast, the bunny 0.11 s and the blob 0.02 s:
  at most 1.09, 1.01 and 1.00 times, before the backend's start-up of about half a second (below). Their
  ratios of 1.06 to 1.17 are the noise. The plate's gain, 1.44 to 1.68 times, is far outside it. The project's,
  1.04 to 1.27 times, is not.
- **Against the 2014 Intel machine.** The GPU's lead over the CPU in the op itself is larger here, 2.5 to 3.9
  times against 1.6 to 2.2, although the CPU has 12 cores in place of 2. The whole-slice gains are about the
  same: the plate 1.4 to 1.7 times against 1.9, the project unresolved against 1.26.

### A large, detailed model

A lamp of 291,200 triangles and 144 by 144 by 139 mm that the owner supplied (not in the corpus or the
repository), sliced with the corpus's settings. First on the machine with the Intel HD Graphics 5300, the CI
build of `0365e5c1d`, on the CPU and on Auto in turns, two rounds:

| | Round 1 | Round 2 |
|---|---:|---:|
| Slice on the CPU, s | 134.5 | 145.2 |
| Slice on Auto, s | 136.1 | 132.6 |
| Ray cast on the CPU, s | 5.34 | 3.70 |
| Ray cast on the GPU, s | 2.15 | 1.70 |
| G-code stage on the CPU, s | 30.1 | 30.7 |
| G-code stage on Auto, s | 26.4 | 24.4 |

- **Auto put its one ray cast on the GPU**, as its mesh is far above the rule's 1,000 triangles, and the
  G-code was the CPU's in all three comparisons.
- **The cast is 2.2 to 2.5 times as fast on the GPU, and the slice does not change measurably.** The cast is
  3 to 4% of a slice that spends 46 s on walls, 47 s on infill and 30 s on G-code. Its 2 to 3 s saved are
  inside the 11 s the CPU slices differed by.
- **What a detailed model shows about this op.** Every object casts 750,000 rays, the Benchy as the lamp, so
  the cast grows with the mesh's detail only through the depth of its tree, while walls and infill grow with
  the model's size and detail. The larger the model, the smaller the cast's share. The op gains on plates of
  many objects, which cast once each.

Then on the Iris Xe laptop, the build of run 48386943656, with `time_on_windows.ps1 -Model <the lamp>
-OnlyModels`: three rounds, each once on the CPU, on Auto and with every op on the GPU, each slice a process
of its own. Best of the rounds, seconds:

| Slice: CPU | Auto | GPU | Ray cast: CPU | GPU | CPU over GPU | Making the backend, median | Auto put on the GPU |
|---:|---:|---:|---:|---:|---:|---:|---|
| 23.99 | 24.77 | 24.80 | 0.505 | 0.137 | 3.68 | 0.379 (0.331 to 0.488) | 1 of 1 |

- **Every slice gave the G-code of the first CPU slice**, the other two on the CPU and all six on Auto and on
  the GPU.
- **The cast is 2% of the slice and its gain is the start-up.** It saves 0.37 s, and making the backend took
  0.38 s in the same processes, so a process that slices the lamp once, as the command line does, gains
  nothing. The slices' 0.97 times is inside a spread of 1.77 times between the rounds of one mode.
- **In the application the start-up comes once per session**, so each later slice of the lamp would save the
  0.37 s, about 1.5% of its slice, which this laptop cannot measure.
- **The laptop's CPU is the fast side here.** Its 12 cores cast the lamp's rays in 0.5 s, against 3.7 to 5.3
  s on the 2014 machine's two; the GPU's lead in the cast is larger on the laptop, 3.7 against 2.2 to 2.5
  times.

### The op alone

Seconds for one object's 750,000 rays: the CPU op with all the machine's cores, and the backend's second
run, with packing the rays, the upload, the cast, the read-back and the CPU's re-test of the uncertain rays.
One run each, on shared machines for all but the first row.

| Machine | | `blob:16000` | `frog_legs` | `extruder_idler` | `blob:200000` | 24 triangles |
|---|---|---:|---:|---:|---:|---:|
| Intel HD Graphics 5300, 2 cores | CPU | 0.576 | 0.732 | 1.548 | 1.731 | 0.042 |
| | backend | 0.342 | 0.454 | 0.694 | 0.830 | 0.059 |
| macOS 15, Apple Silicon runner, virtual GPU, 3 cores | CPU | 0.198 | 0.262 | 0.494 | 0.359 | 0.019 |
| | backend | 0.056 | 0.087 | 0.084 | 0.124 | 0.046 |
| macOS 26, Apple Silicon runner, virtual GPU, 3 cores | CPU | 0.266 | 0.223 | 0.510 | 0.291 | 0.011 |
| | backend | 0.050 | 0.069 | 0.083 | 0.076 | 0.035 |
| macOS 15, Intel runner, virtual GPU, 4 cores | CPU | 0.220 | 0.404 | 0.643 | 0.499 | 0.017 |
| | backend | 0.287 | 0.327 | 0.374 | 0.596 | 0.242 |
| Linux x86-64 runner, `llvmpipe`, 4 cores | CPU | 0.178 | 0.281 | 0.438 | 0.287 | 0.014 |
| | backend | 0.256 | 0.356 | 0.598 | 0.500 | 0.032 |

- On the Intel GPU the backend is 1.6 to 2.2 times as fast as the CPU for the four real meshes, on the Apple
  Silicon runners 2.9 to 6.1 times.
- For 24 triangles the CPU is faster on every machine. The backend says so itself: it answers
  `Fit::Supported` below 1,000 triangles or 100,000 rays, and `Preference::Auto` then leaves the query to the
  CPU.
- On the Intel Mac runner it answered `Fit::Faster` for the four real meshes and was slower for two of them.
  Its two thresholds were set on the Intel GPU's figures. A rule that holds across devices has to measure the
  device, or be told.
- A software device is never faster: `llvmpipe` takes 1.3 to 3 times the CPU's time, SwiftShader 14 to 16
  times, WARP 5 to 40 times. The backend takes no software device unless told to, and answers
  `Fit::Supported` on one.

### The op inside a slice

The dispatcher logs each op's time, and the bench adds them up per slice. The table is the build with the
option on, slicing on the CPU, on a 4-vCPU runner. The seam placer handles up to four objects at once, so
where a slice has several ops their times overlap, and the last column is an estimate: the longest op for the
three objects, a quarter of the sum for the 64.

| Case | Slice, s | Ops | Op time, summed, s | Each op, s | Share of the slice, about |
|---|---:|---:|---:|---|---:|
| `benchy` | 1.97 | 1 | 0.433 | | 22% |
| `bunny_tree_support` | 10.62 | 1 | 0.244 | | 2.3% |
| `blob_2m_triangles` | 6.75 | 1 | 0.149 | | 2.2% |
| `box_gyroid` | 3.47 | 1 | 0.004 | | 0.1% |
| `box_gyroid_optimized` | 5.08 | 1 | 0.004 | | 0.1% |
| `plate_64_cubes` | 36.87 | 64 | 107.6 | 1.65 to 1.73 | 73% |
| `orcasliced_3_filaments` | 8.69 | 3 | 8.96 | 0.99, 3.97, 4.00 | 46% |

Run [48186235118](https://github.com/llayman12/OrcaSlicer/actions/runs/48186235118), first slice of each
case. In the build with the option off, on a slower runner, the Benchy's share was 20%.

What follows from the shares, whatever the device:

- **Four cases cannot gain.** With the ray cast at 0.1 to 2.3% of the slice, an op that took no time at all
  would make these slices 1.00 to 1.02 times as fast.
- **The Benchy can gain little.** With 20 to 22% of the slice in the op, an op that took no time gives 1.25
  to 1.28 times. To reach 1.2 times the op has to be four to six times as fast as the runner's four cores, with
  the device's start-up counted.
- **The three-object project and the plate of cubes can gain.** An op that took no time gives about 1.8 and
  about 3.7 times.
- **The plate has a cheaper fix.** Its 64 objects are one mesh, and the visibility is computed 64 times.
  Sharing it between identical objects is a CPU-only change that removes 63 of the 64 ops on every machine
  (`PROFILE.md`). With it the plate's share falls to that of a single object.

These are shares on one runner's four cores. The slices on the Intel GPU above agree with them in which
cases gain and which do not.

### Start-up

The backend is made on the first op of a process, and the op's logged time starts after that. Each slice
of the bench is a process of its own.

| Run | First slice with the backend: G-code stage, backend against CPU | Making the backend, first slice | Later slices |
|---|---|---:|---:|
| 48175486676 | 6.45 s against 0.70 s | not timed | not timed |
| 48186235118 | 7.47 s against 0.71 s | not timed | not timed |
| 48190330592 | 1.39 s against 0.79 s | 0.33 s | 0.05 s |

In two of three runs the first use of the backend on the machine cost about 6 seconds that are not in the
op, whose own time was 0.7 s. The time of making the backend was only logged from the third run on, where
the 6 seconds did not occur, so where they went is not measured. Loading the Vulkan driver from disk for the
first time is the likely place: Mesa's software driver brings LLVM with it, and the job had installed it just
before. On the Intel GPU, in the application, making the backend took 0.04 to 0.13 s in each of 24 processes, the
first one included. In those runs Auto made the backend before asking whether the query suited it, so the
Gyroid boxes paid that as well. Auto now asks the size rule first and starts no device for them.

On the Iris Xe laptop under Windows, making the backend took a median of 0.55 s, 0.33 to 0.73 s, in 21
processes, and 0.16 to 0.18 s on the Windows runner's software device. Where the half second goes is not
measured. The shader is compiled by FXC there, and then by the GPU's driver; DXC or a pipeline cache might
shorten it, and neither has been tried. The application makes the backend once per process, at the first op
that may use it, so a session pays it once. A command-line slice is a process of its own and pays it every
time, which for the Benchy is more than the 0.24 s the op saves and for the lamp about the 0.37 s it saves.

This matters for the default of the setting. A first slice that waits seconds for a driver is a regression
against the CPU for a Benchy, whatever the op gains, and it has been seen on the software driver only. Half
a second on the first slice of a session has been seen on a real GPU under Windows.

### A slice on a software device

Run 48186235118 also sliced the corpus with every op on the backend, on `llvmpipe`, to compare the G-code. Its times
show what a software device costs, and why the backend takes none by default: the plate took 45.7 s against
36.9 s on the CPU and the three-object project 10.7 s against 8.7 s. The other cases, with one op each, took
0.1 to 0.2 s longer, apart from the first slice.

## The handoff's 1.2 times rule

Handoff §9: "If stage A gives <1.2× end-to-end gain on any model, record that honestly and move on to the
next ranked stage. Don't polish it." The op here is the seam placer's ray cast, which the profile ranked
first in place of stage A.

- On the 2014 Intel GPU the gain is 1.94 times on the plate of cubes and 1.26 times on the three-object
  project, and below 1.2 times on the other five cases. On the Iris Xe laptop it is 1.4 to 1.7 times on the
  plate, and the rest are inside the noise.
- From the shares, four of those five stay below 1.2 times on any device. The Benchy would need an op four
  to six times as fast as a runner's four cores.
- The rule can be read two ways. If it asks for 1.2 times on at least one model, this op passes on two. If
  it asks for 1.2 times on every model, it fails on five. Either way the backend is not polished further
  here: the threshold rule, the start-up time and the 60-second timeout are left as they are.

## Limits

- **A panic inside wgpu-native ends the process.** The backend catches what wgpu reports as an error. A Rust
  panic in the library aborts, and no fallback runs. No run has shown one.
- **A driver that hangs inside a blocking call hangs the op.** The timeout covers a device that does not
  answer a poll. It cannot interrupt a call that does not return.
- **Queries with negative volumes and meshes beyond ±1e6 go to the CPU.**
- **The first build with the option on is a full rebuild.** `ORCA_GPU_COMPUTE` is a public definition of
  `libslic3r`, so it changes the precompiled header. In CI that build took about 50 minutes and the next
  about 10.
- **wgpu-native is downloaded at configure time**, which a build without network access cannot do; it needs
  `WGPU_NATIVE_DIR`. The handoff's deps/ integration is not done.

## What has not run

- An AMD or NVIDIA GPU, and a discrete GPU of any make.
- A slice in the running application, timed or compared. The Preferences row has been opened once: the
  owner started the Windows build of `287087b13` (run 48485031848), with a settings folder of its own, and
  reported that it works.

## Open, and whose decision

- **A machine with a discrete GPU to time on.** The two real GPUs timed are integrated Intel ones. The
  owner's.
- **The default of the setting is Auto**, the owner's decision of 2026-12-09: "the decision to be made
  automatically by the size and complexity of the model". Auto asks the size rule before it starts a device,
  so a session that slices only small models starts none. The rule is the same on every device and was
  wrong on one of four GPUs. Upstream may still ask for CPU only, as its guide wants new behaviour off by
  default; the CMake option is off by default either way.
- **Whether Auto should weigh the device's start-up.** The size rule asks whether the op is faster on the
  GPU, not whether it saves more than starting the device costs. For the lamp on the laptop the two are
  equal, so its first slice of a session gains nothing and the later ones gain the op's saving. Starting the
  device in the background when the application opens would take the start-up off every slice. The owner's.
- **Sharing seam visibility between identical objects on the CPU**: outside the compute layer, and it changes
  nothing in the G-code if nothing object-specific feeds the ray cast, which is not yet confirmed in the code.
- **The next stage.** The profile's second is the Gyroid field, which cannot be byte-identical and needs the
  tolerance decision of handoff §11.
