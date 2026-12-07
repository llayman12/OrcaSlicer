# Baseline profile

Where the baseline spends its time on the benchmark corpus, and what that means for the port list in handoff §6.

The CPU time does not go where §6 expected:

- **Triangle-plane intersection, the proposed first port, is under 1% of CPU time on every case**, including the 2-million-triangle model.
- **The seam placer's visibility ray cast is the largest GPU-shaped kernel.** It takes 31% to 80% of CPU time on three of the seven cases and 3% to 4% on two more.
- **Clipper2 and the Voronoi/Arachne wall generator take 23% to 57% of CPU time** on every case except the boxes and the cube plate. Neither is GPU-shaped.
- **Infill-heavy parts are bound by serial CPU code**: path simplification and G-code text handling.

## How it was measured

| | |
|---|---|
| Binary | Upstream `f939e2b1` (2.6.0-dev), the Linux x86_64 AppImage upstream's CI builds: Release, Clang, libstdc++ assertions on |
| Machine | GitHub-hosted `ubuntu-24.04` runner, 4 vCPUs, no GPU |
| Run | [47934017791](https://github.com/llayman12/OrcaSlicer/actions/runs/47934017791), harness at `5698375f1` |
| Presets | Slicer defaults: 0.4 mm nozzle, 0.2 mm layers, 2 walls, Arachne, 20% crosshatch infill, on a 350 x 350 x 300 mm bed. Cases override only what the table below lists |
| Wall time | Best of two runs |
| Stage time | Time between the slicing statuses the CLI writes to `--pipe` |
| CPU share | One more run under `perf record -e cpu-clock -F 999`, self time per function, grouped by function name |

`tools/compute-bench/run_corpus.py` produces all of it. The per-function lists are in the run's artifact under `perf/`.

Limits of these numbers:

- **Runner noise.** Four runs of the same binary gave 1.8 to 2.4 s for Benchy. Read the wall times as ±15%. The CPU shares moved by less than two points between the last two runs.
- **Self time.** A function the compiler inlined counts under its caller. A helper it did not inline counts under its own group: an allocation made by Clipper2 is in "Allocation", not in "Clipper2".
- **CPU share is not wall share.** A kernel that uses all four cores has a smaller share of wall time than of CPU time. Only the stage table is wall time.
- **Four cores.** On a machine with more cores the parallel stages shrink and the serial ones grow in share.
- **Assertions on.** The CI build checks every `std::vector` index. A plain Release build is faster by an amount not measured here.

## The cases

All seven slice and give the same G-code fingerprint on both runs, and the same on every CI run in which the case ran.

| Case | Model | Overrides | Triangles | Wall s | CPU s | Cores busy | G-code MB |
|---|---|---|---|---|---|---|---|
| benchy | `3DBenchy.drc` | | 225,154 | 1.8 | 5.4 | 3.1 | 3.6 |
| bunny_tree_support | `Stanford_Bunny.drc` | tree supports | 52,716 | 8.9 | 32.0 | 3.6 | 30.2 |
| blob_2m_triangles | generated bumpy sphere, 90 mm | | 2,000,000 | 6.7 | 15.6 | 2.3 | 17.5 |
| box_gyroid | generated 150 x 150 x 60 mm box | 15% Gyroid | 12 | 3.4 | 6.8 | 2.0 | 105.2 |
| box_gyroid_optimized | same box | 15% Gyroid, `gyroid_optimized` | 12 | 5.1 | 13.7 | 2.7 | 87.3 |
| plate_64_cubes | `OrcaCube_v2.drc` x 64, arranged | | 2,036,352 | 36.2 | 129.6 | 3.6 | 159.7 |
| orcasliced_3_filaments | `OrcaSliced.3mf`, 3 objects, arranged | 3 filaments, prime tower | 256,568 | 8.6 | 29.2 | 3.4 | 19.0 |

"Cores busy" is CPU seconds over wall seconds.

## Wall time by stage

Percent of wall time. The stages are the pipeline's own status messages, so "G-code export" includes seam placement, which runs inside it (`GCode.cpp:4522`).

| Stage | benchy | bunny tree | blob 2M | box gyroid | box gyroid opt. | plate 64 | orcasliced |
|---|---|---|---|---|---|---|---|
| Load and arrange | 15 | 1 | 27 | 3 | 2 | 1 | 11 |
| Slicing mesh | 7 | 1 | 16 | 0 | 0 | 0 | 2 |
| Walls | 16 | 23 | 17 | 0 | 0 | 1 | 11 |
| Infill regions | 10 | 7 | 5 | 0 | 1 | 0 | 3 |
| Infill toolpath | 8 | 13 | 12 | 5 | 40 | 0 | 11 |
| Support | 2 | 38 | 1 | 0 | 0 | 0 | 1 |
| Optimizing toolpath | 0 | 0 | 0 | 13 | 7 | 2 | 1 |
| G-code export | 40 | 16 | 21 | 78 | 49 | 95 | 57 |
| Other | 2 | 1 | 1 | 1 | 2 | 0 | 2 |

## CPU time by subsystem

Percent of CPU samples over all threads.

| Subsystem | benchy | bunny tree | blob 2M | box gyroid | box gyroid opt. | plate 64 | orcasliced |
|---|---|---|---|---|---|---|---|
| Mesh slicing: triangle-plane intersection | 0.4 | 0.5 | 0.6 | 0.0 | 0.0 | 0.0 | 0.2 |
| Mesh slicing: chaining and topology | 1.2 | 0.8 | 5.2 | 0.0 | 0.0 | 0.1 | 0.5 |
| Ray casts on the mesh (seam visibility) | 31.4 | 3.0 | 3.7 | 0.2 | 0.1 | 80.0 | 51.9 |
| Seam placement, other | 2.7 | 1.7 | 2.5 | 0.2 | 0.1 | 5.7 | 2.0 |
| Gyroid field and marching squares | 0.0 | 0.0 | 0.0 | 0.3 | 8.7 | 0.0 | 0.0 |
| libm (sin, cos and other math calls) | 3.1 | 4.6 | 3.8 | 2.4 | 21.5 | 0.3 | 2.0 |
| Tree and normal support | 0.0 | 0.9 | 0.0 | 0.0 | 0.0 | 0.0 | 0.0 |
| Clipper2 (polygon clipping, offsetting) | 16.7 | 31.9 | 13.3 | 3.9 | 4.7 | 0.3 | 9.3 |
| Voronoi diagram and Arachne walls | 17.0 | 25.1 | 31.9 | 0.1 | 0.1 | 0.5 | 14.0 |
| Path simplification (Douglas-Peucker) | 0.8 | 4.2 | 1.8 | 25.6 | 29.6 | 0.0 | 0.6 |
| G-code export and post-processing | 3.0 | 2.8 | 3.4 | 38.3 | 18.6 | 3.1 | 1.8 |
| Infill, other | 0.2 | 0.2 | 0.3 | 2.8 | 1.3 | 0.0 | 0.2 |
| Mesh load, repair and simplification | 4.0 | 0.4 | 12.5 | 0.0 | 0.0 | 0.6 | 2.0 |
| 2D line-tree queries (distance, containment) | 2.1 | 2.3 | 1.4 | 0.6 | 2.1 | 3.3 | 2.4 |
| Allocation and memory copies | 5.9 | 9.1 | 5.7 | 4.2 | 2.1 | 0.8 | 3.9 |
| TBB scheduler | 0.6 | 1.4 | 0.2 | 1.5 | 0.8 | 0.0 | 0.2 |
| Kernel | 2.2 | 2.0 | 4.0 | 11.0 | 5.8 | 1.0 | 1.2 |
| Other | 9.6 | 8.2 | 10.7 | 7.7 | 4.9 | 3.0 | 6.1 |

## The port list, revised

Ranked by what the profile supports. The letters are the stages of handoff §6.

### 1. Seam visibility ray casts (stage C): the first target

- **Share.** 80% of CPU time on the cube plate, 52% on the three-object project, 31% on Benchy, 3% to 4% on the two single large models.
- **Why it is a fixed cost per object.** Each print object casts 30,000 samples x 25 rays against its own mesh, decimated to about 16,000 triangles (`GCode/SeamPlacer.hpp:135-138`, `SeamPlacer.cpp:1200`, `:163-232`). That is 750,000 rays per object whatever its size. The measured cost is 0.6 to 5 CPU-seconds per object on this runner.
- **Why it suits a GPU.** The rays are independent, the mesh is small and read-only, and the output per sample is a count of rays that hit a front-facing triangle.
- **Byte-identity risk.** The CPU code tests in double precision (`GCode/SeamPlacer.cpp:215-217`). The result per ray is a yes or no, so a GPU that returns the same yes or no for every ray gives the same G-code. A float32 test will disagree on rays that graze an edge. A port needs either fp64 on the GPU or a float32 test that marks near-misses for a CPU re-test. Which triangle wins a tie at a shared edge also has to match. None of this is tested yet.
- **A cheaper fix exists for part of it.** The 64 cubes are identical, and the numbers are consistent with the visibility being computed 64 times: 64 x 1.6 CPU-seconds matches the 104 CPU-seconds measured, and `SeamPlacer::init` handles each print object on its own (`SeamPlacer.cpp:2303-2335`). Slicing already shares its layers between identical objects (`Print.cpp:3403-3426`). Sharing the visibility the same way is a CPU-only change. I have not confirmed in the code that nothing object-specific feeds the ray cast.

### 2. Gyroid field evaluation (stage B): second, and only with a tolerance

- **Share.** With `gyroid_optimized` on, the infill toolpath stage is 40% of wall time, and libm plus marching squares are 30% of CPU time. The libm samples are unnamed addresses, so that they are `sin` and `cos` is inferred from the code (`Fill/FillGyroid.cpp`, `MarchingSquares.hpp`).
- **Default Gyroid has nothing to port.** With the option off the same stage is 5% of wall time.
- **It cannot be byte-identical.** GPU `sin` and `cos` do not match libm to the last bit. This port depends on handoff open question 3.

### 3. Triangle-plane intersection (stage A): dropped as the first target

- **Share.** 0.6% of CPU time at 2 million triangles. A port that made it free would save under 1%.
- **The stage around it is not the kernel.** "Slicing mesh" is 16% of wall time on that model, but the time is in building edge topology and chaining segments into loops, which sort and walk and do not parallelise the same way.

### 4. Tree support (stage D): no kernel of its own

Support is 38% of wall time on the bunny. The functions named for tree support are 0.9% of CPU time; the rest of that stage is Clipper2, which is 32% of the case. This confirms the note in NOTES.md that tree support is polygon operations.

### 5. Clipper2 and Voronoi/Arachne (stage F): the largest CPU cost, not GPU-shaped

Together 57% of CPU time on the bunny, 45% on the blob, 34% on Benchy. Both are exact-integer sweep-line algorithms; the Voronoi predicates use multi-precision integers (`boost::polygon::detail::extended_int`). That they would not port to a GPU within the byte-identity rule is my judgement, not a measurement. They stay a research track.

### 6. Not on the handoff's list: serial code on infill-heavy parts

On the Gyroid box, Douglas-Peucker simplification is 26% of CPU time and G-code text handling 38%, with only 2.0 cores busy. `GCodeProcessor` parses the G-code text the exporter has just written (`process_G1`, `fast_float::from_chars`) to estimate print time. These are CPU bottlenecks and candidates for CPU work, not for a GPU backend.

### Not measured: fuzzy skin and the other per-vertex effects (stage E)

No case uses them, and upstream's fingerprint tool treats fuzzy skin as output that does not repeat.

## What is still missing

- **Real models.** The sculpture is a generated shape and the support case is the Stanford bunny. A scanned sculpture and a figurine with a real support load may shift the shares. The licence of each has to be checked first.
- **Wall share of the ray cast.** The profile gives its CPU share. Its wall share needs time-resolved samples or a timer around `raycast_visibility`.
- **Other machines.** One 4-vCPU x86_64 Linux runner. No macOS, no Windows, no machine with many cores.
- **A hard ±2% CPU regression gate.** The section below compares one run with one run. Wall time on hosted runners moved by a third between two earlier runs of the same binary, so a gate needs repeated runs, or a machine of our own.

## The compute layer against the baseline

Run [47939554602](https://github.com/llayman12/OrcaSlicer/actions/runs/47939554602) built `9f8d15cdd`, where the seam placer's ray cast goes through `Compute::Dispatcher` and no backend is set. The fingerprint of every case equals the baseline's, and the 4,867 unit tests the build runs pass.

CPU time is the seconds of CPU `perf` sampled over one slice, and wall time is the best of two runs. The two baseline columns are two runs of the same baseline binary, to show what the runner alone changes:

| Case | CPU s, baseline (run 47932573668) | CPU s, baseline (run 47934017791) | CPU s, compute layer | Change from the second baseline | Wall s, baseline | Wall s, compute layer |
|---|---:|---:|---:|---:|---:|---:|
| `benchy` | 5.42 | 5.41 | 5.37 | -0.7% | 1.77 | 1.77 |
| `bunny_tree_support` | 32.15 | 32.01 | 31.94 | -0.2% | 8.95 | 8.95 |
| `blob_2m_triangles` | 15.62 | 15.57 | 15.41 | -1.0% | 6.74 | 6.69 |
| `box_gyroid` | 6.85 | 6.77 | 6.78 | +0.1% | 3.42 | 3.42 |
| `box_gyroid_optimized` | 13.69 | 13.67 | 13.64 | -0.2% | 5.13 | 5.08 |
| `plate_64_cubes` | 130.92 | 129.58 | 129.46 | -0.1% | 36.21 | 36.11 |
| `orcasliced_3_filaments` | 29.59 | 29.24 | 29.25 | 0.0% | 8.59 | 8.59 |

Every case is within 1% of the baseline, which is also how far the two baseline runs are apart (up to 1.2%). The share of the ray cast is unchanged, 79.8% against 80.0% on the cube plate.
