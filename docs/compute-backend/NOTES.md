# Compute backend: verification notes

Each claim in the handoff tagged **[verify]** is marked confirmed or corrected here, with the code that settles it. Paths and line numbers are for the baseline commit in `BASELINE.md`.

Nothing here was measured. Every statement about cost is from reading code, not from a profile. Measurements go in `PROFILE.md`.

## Repo rules that change the plan

| Rule | Source | Effect on this work |
|---|---|---|
| `CLAUDE.md` is one line, `@AGENTS.md`. All rules are in `AGENTS.md`. | `CLAUDE.md` | Read `AGENTS.md`, `CONTRIBUTING.md` and `tests/AGENTS.md`. |
| Design docs go in `docs/HLSD/<subsystem>.md` and describe the design as it stands, with no phases or status. Planning and investigation output goes in `docs/superpowers/`, which is gitignored, and is never committed. | `AGENTS.md:36-39`, `.gitignore:56` | `docs/compute-backend/` holds investigation output, so by upstream's rule it must not reach an upstream PR. The upstream-facing doc is `docs/HLSD/compute-backend.md`. |
| Pick the test suite by the production code under test. One file per subsystem, `test_<subsystem>.cpp`, listed in that suite's `CMakeLists.txt`. | `tests/AGENTS.md` | The handoff's `tests/compute/` directory does not fit. Parity tests for `libslic3r` ops go in `tests/libslic3r/test_compute_backend.cpp`. End-to-end G-code parity goes in `tests/fff_print/`. |
| Tests are Catch2. | `AGENTS.md:22`, `tests/CATCH2.md` | Confirms the handoff. |
| Include what you use. `scripts/run_clang_tidy.sh` checks changed lines. | `AGENTS.md:45` | Run it before every commit that touches C++. |
| New behavior is off by default, and output must not change when it is off. A performance PR needs measurements and proof that output did not change. A refactor PR needs proof that behavior did not change. | `CONTRIBUTING.md:39-40`, `:52` | Matches handoff §3. The `/bot add-label check-gcode` CI comment (`CONTRIBUTING.md:88`) compares sliced G-code of shipped presets against the base branch, which is a free second check on Phase 1. |
| Rewrites of working code are not reviewed. Open an issue first and wait for a maintainer to agree. | `CONTRIBUTING.md:104` | The Phase 1 CPU wrapper must be thin. Moving `slice_make_lines` behind an interface is fine. Restructuring `TriangleMeshSlicer.cpp` is not. |
| An agent must not open PRs or post comments on its own. | `CONTRIBUTING.md:67` | Matches handoff §10. |
| Repo skills: `orca-profiles`, `orca-translations`, `orca-wxwidgets`. | `.claude/skills/` | `orca-wxwidgets` applies to the Preferences dropdown. `orca-translations` applies to its label strings. |

## The [verify] items

### §4 Integer coordinates: confirmed, with one correction

- `coord_t` is `int64_t`. `src/libslic3r/libslic3r.h:48`.
- `coordf_t` is `double`. `libslic3r.h:51`.
- **Correction:** `SCALING_FACTOR` is not a constant. It is `extern double SCALING_FACTOR` (`libslic3r.h:80`), defined in `libslic3r.cpp:3` as `SCALING_FACTOR_INTERNAL` (1e-6, 1 nm). The GUI switches it to `SCALING_FACTOR_INTERNAL_LARGE_PRINTER` (1e-5, 10 nm) for large beds, in `src/slic3r/GUI/Plater.cpp:15674-15676`. `LARGE_BED_THRESHOLD` is 2147 (`libslic3r.h:67`). A kernel must take the scaling factor as a runtime input and must never bake in 1e-6.
- 128-bit intermediates already exist on CPU: `src/libslic3r/Int128.hpp`, used in `Point.cpp`, `Geometry/ConvexHull.cpp`, `MinAreaBoundingBox.cpp` and `Arrange.cpp`. Exact predicates on `coord_t` need more than 64 bits, so `shaderInt64` alone does not cover them.

### §4 "Mesh slicing uses doubles on CPU": corrected

The inputs are 32-bit floats. Only the interpolation is done in double.

- `stl_vertex` is `Eigen::Matrix<float, 3, 1>`. `deps_src/admesh/stl.h:42`.
- Before slicing, vertices are transformed to float with XY multiplied by `1 / SCALING_FACTOR` and Z left unscaled. `TriangleMeshSlicer.cpp:1960-1966` (`make_trafo_for_slicing`) and `:1973` (`transform_mesh_vertices_for_slicing`).
- Layer heights are `std::vector<float>`, and `slice_z` is `float`. `TriangleMeshSlicer.cpp:250`, `:575`.
- The plane tests are exact float equality: `a->z() == slice_z` at `:282`, `:326`, `:335`. Which layers a facet touches comes from `std::lower_bound` / `std::upper_bound` on the float zs, `:586-587`.
- The general case computes `t` in double and rounds with `floor(x + 0.5)` into `coord_t`: `:353` and `:369-370`.
- Degenerate cases a kernel must copy exactly: a horizontal edge on the plane (`:282-324`, with top or bottom ownership decided at `:303-314`), a single vertex on the plane (`:326-343`), `t <= 0` and `t >= 1` snapping to a vertex (`:354-367`), and edge endpoints sorted by vertex id before interpolating (`:348-351`). Horizontal facets are skipped by the caller, `:593`.

What this means for stage A:

- The stage A kernel does not need int64 for its inputs. It needs IEEE float32 compares, one float64 divide and two float64 multiply-adds per intersection point, then a floor into int64.
- Handoff §4 says kernels must not use `double`. That conflicts with the byte-identity gate for stage A, because the CPU reference does. On a device without float64 (the handoff names Apple GPUs), the kernel must emulate IEEE double divide and multiply-add in integer code. That is where 64-bit integers are needed.
- Not checked yet: whether the compiler contracts `b + (a - b) * t` at `:369` into a fused multiply-add on arm64. If it does, CPU output already differs by platform in the last bit before the floor, and parity must be defined per platform. Check the compile flags and the disassembly once there is a build.

### §6 stage A location: confirmed

- `src/libslic3r/TriangleMeshSlicer.cpp` (2698 lines) and `.hpp` (142 lines). `src/libslic3r/PrintObjectSlice.cpp` (1823 lines) calls it.
- The data-parallel part is `slice_make_lines`, `:603-635`: a `tbb::parallel_for` over faces that calls `slice_facet_at_zs` (`:568-600`), which calls `slice_facet` (`:248-412`) once per layer the facet spans.
- Threads append to per-layer vectors under one of 64 mutexes (`:596`, `:612`). The lines of each layer are then sorted into a canonical order (`:623-633`). Because of that sort, a GPU kernel may emit segments in any order and still match, as long as the same sort runs afterwards.
- Chaining stays serial per layer and is not a GPU candidate: `chain_lines_by_triangle_connectivity` (`:1180`), `chain_open_polylines_exact` (`:1310`), `chain_open_polylines_close_gaps` (`:1409`), `make_loops` (`:1514`).
- There is a second path, `slice_facet_with_slabs` (`:690`) and `slice_slabs_make_lines` (`:1014`), used by `slice_mesh_slabs`. It is larger and more branchy. Leave it on CPU.

### §6 stage B location: confirmed, and byte-identity looks out of reach

- `src/libslic3r/Fill/FillGyroid.cpp` has two branches, chosen at `:350-373`:
  - `params.gyroid_optimized`: a float scalar field `GyroidField` contoured by marching squares, `get_gyroid_polylines` at `:101`. The field is `gyroid(float, float, float)` at `:25`, built from `std::sin` and `std::cos`.
  - otherwise: the analytical wave generator `make_gyroid_waves` at `:258`, using double `sin`, `cos` and `asin`. The comment at `:245` says this branch is byte-identical to the previous behavior.
- Other TPMS fills: `FillTpmsFK.cpp` uses the same marching-squares code (`:99`). `FillTpmsD.cpp` uses an analytical generator (`make_waves`, `:33`).
- Marching squares is `src/libslic3r/MarchingSquares.hpp`, entered through `execute_with_policy` (`:621`). It already takes an execution policy and is called with `ex_tbb`. `Fill/AdaptiveInfillField.cpp:759` and `:796` use it too.
- Shader languages do not specify the exact result of `sin` and `cos`. A GPU field evaluation will not match `std::sin` bit for bit, and the field sign decides where the contour goes. So stage B cannot pass the byte-identity gate. It needs the tolerance allow-list from handoff §3.1, which is open question 3. Making both sides share one hand-written `sin` would change CPU output, which handoff §10 forbids.

### §6 stage C location: confirmed

- `src/libslic3r/GCode/SeamPlacer.cpp` (2689 lines). `raycast_visibility` is at `:163`, with a `tbb::parallel_for` over samples at `:188`.
- Rays go through `AABBTreeIndirect::intersect_ray_first_hit` (`:217`) and `intersect_ray_all_hits` (`:232`). The tree is `Tree<3, float>`, but the ray origin and direction are cast to double first (`:215-216`).
- Each hit subtracts a fixed step from a float visibility value (`:220`). The order inside one sample is serial, so there is no cross-thread float reduction.
- Risk: a ray that grazes an edge can hit on CPU and miss on GPU. Visibility feeds seam scoring, so one flipped hit can move a seam and change G-code.
- Seam code also lives in `GCode/PreciseSeam.*` and `GCode/SeamContour.*`. Neither was read for this pass.

### §6 stage D location: confirmed, but the description is wrong

- Files are in `src/libslic3r/Support/`: `TreeSupport.cpp` (4096 lines), `TreeSupport3D.cpp` (4366), `TreeModelVolumes.cpp` (945), `SupportMaterial.cpp` (3512), `SupportCommon.cpp` (2201), `SupportSpotsGenerator.cpp` (1295).
- **Correction:** the handoff describes "grid distance fields" and "overhang area rasterization". The tree-support code is polygon based. A rough count of Clipper wrapper calls (`offset`, `union_`, `diff`, `intersection`, and so on) gives 23 in `TreeModelVolumes.cpp`, 67 in `TreeSupport3D.cpp` and 97 in `TreeSupport.cpp`. The words "distance field", "EdgeGrid", "voxel" or "raster" appear twice in `TreeSupport3D.cpp` and not at all in the other two. The avoidance and collision caches are built from polygon offsets, so there is no inner distance-field step to port. Stage D is the Clipper research track of §7 under another name.

### §6 stage E location: corrected

- Fuzzy skin has its own files: `src/libslic3r/Feature/FuzzySkin/FuzzySkin.cpp` and `.hpp`. `PerimeterGenerator.cpp` calls into them.

### §6 stage F: not verified

- "Various" names no code, so there is nothing to check. `tbb::parallel_*` call counts per file, as a rough map of where parallel work lives: `PrintObject.cpp` 40, `MultiMaterialSegmentation.cpp` 20, `Support/TreeModelVolumes.cpp` 14, `Support/TreeSupport3D.cpp` 13, `Support/TreeSupport.cpp` 10, `PrintObjectSlice.cpp` 10, `GCode.cpp` 8, `TriangleMeshSlicer.cpp` 7, `GCode/SeamPlacer.cpp` 5.

### §4 Vulkan `shaderInt64` on MoltenVK: not verified

- Needs the target hardware. No suitable GPU was available for this pass, and GitHub-hosted runners have none.

### §7 Clipper: corrected

- Upstream already uses Clipper2, vendored in `deps_src/clipper2` with six local changes. `docs/HLSD/polygon-clipping.md` lists them and says: "Clipping is one of the largest costs of slicing, and nearly all of it goes through `ClipperUtils`."
- Only `ClipperUtils` and `ClipperZUtils` call Clipper2. A GPU clipping experiment has one seam to cut at.
- If the profile agrees with that doc, the stages in scope for v1 (A, B, C) may all be small next to clipping. Handoff §6 already sets a 10% bar, so this is a risk to the project's payoff and not a change of plan.

### §8 Architecture sketch: one thing to reuse

- `src/libslic3r/Execution/` already has an execution-policy layer (`Execution.hpp`, `ExecutionSeq.hpp`, `ExecutionTBB.hpp`) with `for_each`, `reduce` and `max_concurrency` over policies `ex_seq` and `ex_tbb`. Marching squares is written against it.
- It abstracts loops, not whole operations, so it does not replace the op-level `Dispatcher` in the handoff. Reviewers will ask how the two relate. Stage B's CPU side already goes through it.

## CLI flags for the corpus harness

Read from the code. None of this has been run.

| Flag | Meaning | Source |
|---|---|---|
| `--slice N` | Slice plates. `0` is all plates, `i` is plate i. | `src/libslic3r/PrintConfig.cpp:13067` |
| `--outputdir DIR` | Where exported files go. | `PrintConfig.cpp:13468` |
| `--export-3mf FILE` | Write the sliced project. | `PrintConfig.cpp:13021` |
| `--export-statistics` | Write `plate_N.statistics.json` next to the G-code. | `PrintConfig.cpp:13474` |
| `--debug LEVEL` | 0 fatal to 5 trace. Default 1, but a `dev`, `alpha` or `beta` build raises 0 and 1 to `info` (`src/libslic3r/utils.cpp:186-193`). | `PrintConfig.cpp:13481` |
| `--logfile FILE` | Send the log to a file. Needed to see any log at all: see below. | `PrintConfig.cpp:13488` |
| `--pipe FIFO` | Write one JSON status line per slicing stage to a FIFO. | `PrintConfig.cpp:13175` |
| `--arrange N` | 0 off, 1 on, other values auto. | `PrintConfig.cpp:13220` |
| `--repetitions N` | Copies of the model. Refused with `--slice 0`; it needs a plate number (`src/OrcaSlicer.cpp:5043-5047`). | `PrintConfig.cpp:13227` |
| `--load-settings`, `--load-filaments` | Override the project's presets. | `PrintConfig.cpp:13359`, `:13365` |

- G-code is written as `<outputdir>/plate_<N>.gcode`. `src/OrcaSlicer.cpp:7288`.
- The CLI writes `<outputdir>/result.json` with `prepare_time`, `export_time` and, per plate, `sliced_time` and `sliced_time_with_cache`. `OrcaSlicer.cpp:553-583`. The comment at `:529` says it is written on Linux only.
- The CLI prints no log to the console. Every CLI option is given its default (`OrcaSlicer.cpp:8333-8335`), so the `logfile` option always exists and `set_logging_file()` is always called (`:1599-1602`). With no `--logfile` that adds a Boost file sink with an empty name, which replaces Boost's default console sink and writes to a file Boost names in the working folder.
- That file sink has no format (`utils.cpp:201-204`), so CLI log lines carry no time. The timestamped format is the GUI's sink, `set_log_path_and_level()` (`utils.cpp:500-554`), which only `GUI_App.cpp:2819` and `:2821` call.
- `--pipe` gives the stage boundaries instead. The CLI writes each slicing status to the FIFO as it happens (`OrcaSlicer.cpp:315-343`, `:1695-1705`, `:7162-7163`), and a reader can stamp the lines. A status is only passed on when its percentage is above the last one (`:381-385`), so stages that repeat per object are seen once.
- No thread-count flag was found in `OrcaSlicer.cpp`, `Thread.cpp` or the CLI definitions. The search was a grep for a few names, so this is not settled.
- `tests/cli/` has shell tests that drive the built binary. They show the invocation style the project uses.

## Profiling options already in the tree

- `SLIC3R_PROFILE` CMake option (`CMakeLists.txt:116`) links the Shiny profiler from `deps_src/Shiny`. Only a few functions are instrumented: `GCodeReader.cpp:56`, `:137`, `GCode.cpp:3417`, and `ClipperUtils.cpp:40-45` behind a second define, `CLIPPER_UTILS_PROFILE`. It would need more `PROFILE_FUNC()` sites to give a per-stage table.
- The slicing status gives the pipeline's own stage list with no code change: "Slicing mesh" at 5% (`PrintObjectSlice.cpp:898`), "Generating walls" 15% (`PrintObject.cpp:549`), "Generating infill regions" 25% (`:651`), "Generating infill toolpath" 35% (`:841`), "Generating support" 50-70% (`:1026`, `Support/TreeSupport.cpp:1916-1952`), "Generating skirt & brim" 70% (`Print.cpp:3923`), "Optimizing toolpath" 75% (`PrintObject.cpp:1088`) and G-code export at 80% (`Print.cpp:4274`). `tools/compute-bench/run_corpus.py` times these through `--pipe`. An earlier version of this note said the log lines carry times; that is true of the GUI's log only.
- `perf record` gives function-level attribution with no code change. The CI AppImage is a Release build, so inlined functions are counted under their callers; a `RelWithDebInfo` build (`build_linux.sh -e`) would separate them.
- Tracy is not in the tree. Adding it is a new third-party dependency, which needs the owner's approval under handoff §10. The two options above should come first.

## Build

Builds run on GitHub Actions in the fork, through `.github/workflows/compute_bench.yml`. No local build exists.

What upstream's CI gives us, all reused and none of it changed:

- `build_check_cache.yml` is a reusable workflow that builds the dependencies (cached by a hash of `deps/**`) and then OrcaSlicer for one OS. `compute_bench.yml` calls it for `ubuntu-24.04` only. `build_all.yml` would build six targets on every run.
- The Linux build is `./build_linux.sh -istrlLP` with Clang and lld (`build_orca.yml:791-804`). It passes `-DSLIC3R_GLIBCXX_ASSERTIONS=ON`, so the binary has libstdc++ assertions on. The nightly AppImage is this same artifact, so it is what Linux users run, but it is slower than a plain Release build.
- The AppImage is uploaded as `OrcaSlicer_Linux_ubuntu_2404_V<version>`. `mcp_sweep.yml` shows how to run it on a clean runner: extract it, run `squashfs-root/AppRun`, and install `libopengl0 libgl1 libegl1 libgl1-mesa-dri libwebkit2gtk-4.1-0`.
- The Linux build also runs upstream's external regression tests from `OrcaSlicer/orca-test-repo` (`build_orca.yml:838-846`). Every build of our branch gets that check for free.
- `ORCA_SOURCE_DATE_EPOCH` fixes the clock and the `random()` seed of custom G-code (`src/libslic3r/SourceDateEpoch.hpp`, used at `build_all.yml:297`). It does not fix the "generated by ... on <date>" header line, so the raw SHA-256 of two slices still differs and the fingerprint below is the comparison to use.
- `scripts/gcode_fingerprint.py` hashes G-code after dropping the lines that change without the print changing: the "generated by" timestamp, the config block, and object label ids. `compare` lists the slices that differ between two runs. This is the Phase 1 G-code diff harness, already written and already trusted by reviewers.
- That script marks fuzzy skin and random infill rotation as output that "cannot repeat yet". Fuzzy skin is therefore not deterministic on CPU today, and the byte-identity gate cannot apply to stage E.

Limits of hosted runners:

- No GPU. Phase 2 and later need real hardware. Software Vulkan (lavapipe) on a runner can check parity but not speed.
- Shared 4-vCPU machines. Wall time varies from run to run by more than the ±2% gate of handoff §3.4. Actions can show byte-identity and rough stage shares. It cannot settle the ±2% question.
- The corpus presets are standalone JSON files passed with `--load-settings`, as `tests/cli` does. The handoff asks for fixed `.3mf` projects; `--export-3mf` can produce those once the cases are settled.

For a local build later:

- Linux: `./build_linux.sh -u` once, then `./build_linux.sh -dsi`. Add `-t` for tests and `-e` for `RelWithDebInfo`. `-j N` limits cores. The script refuses to run with 10 GiB or less of available memory (`build_linux.sh:172-184`).
- Dependencies build into `deps/build/` and are gitignored. Cache that directory between runs.
- Tests are off by default (`BUILD_TESTS`, `CMakeLists.txt:322`). Run them with `ctest --test-dir build/tests -C Release`. The `-C` is required because the generator is Ninja Multi-Config.

## Corpus: what the repo already ships

`resources/handy_models/` is distributed with OrcaSlicer, so using it adds no licensing question:

| File | Size | Covers |
|---|---|---|
| `3DBenchy.drc` | 583 KB | Benchy |
| `Stanford_Bunny.drc` | 191 KB | small organic shape, not the ≥2M-triangle model |
| `OrcaSliced.3mf` | 3.2 MB | multi-part project, used by the 3D scene benchmark |
| `OrcaBadge.3mf` | 817 KB | project file |
| `Orca_stringhell.drc`, `OrcaToleranceTest.drc`, `ksr_fdmtest_v4.drc`, `Voron_Design_Cube_v7.drc`, `OrcaCube_v2.drc`, `calicat.drc`, `OrcaPlug_v2.drc` | 6 KB to 95 KB | small parts for the 50+ part plate |

The corpus in `tools/compute-bench/corpus.json` fills every slot of handoff §9 from these files and from shapes the harness generates:

- `OrcaSliced.3mf` is the multi-material case. It holds three objects whose parts use extruders 1 to 3, and no settings. The objects sit on top of each other, so the CLI reports a path conflict (`-101`) unless it is run with `--arrange 1`.
- The 2M-triangle model and the Gyroid box are generated, and the 50+ part plate is `OrcaCube_v2.drc` with `--clone-objects 64`. `--repetitions` does not work for a mesh file: the CLI resets the plate number to 0 for anything that is not a 3MF project (`src/OrcaSlicer.cpp:2103-2107`).
- The bunny with tree supports stands in for the support-heavy figurine.

`tools/compute-bench/baseline.tsv` holds the fingerprint of each case's G-code as the build of the baseline commit in `BASELINE.md` slices it, written by `scripts/gcode_fingerprint.py fingerprint`. The Compute bench workflow fails when a case no longer matches it. The fingerprint leaves out the line with the date, the config block and the object id comments, and covers every other byte. Take a new baseline from a build of the new upstream commit after a rebase, and from a build without the compute changes when the corpus or its presets change; never from the branch under test.

Still to source, with a licence check for each: a scanned sculpture of 2M triangles or more, and a figurine that needs heavy tree support. `docs/compute-backend/PROFILE.md` has the baseline measured on the corpus as it is.
