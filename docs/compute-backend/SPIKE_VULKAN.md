# Spike: the occlusion ray cast on software Vulkan

Can a compute shader give the answers of `Compute::count_occluded_rays()`, ray for ray? The program in
`tools/compute-spike/vulkan-occluded-rays/` runs the CPU op and two shaders on the same rays and compares them.
It ran on Mesa's software Vulkan driver (llvmpipe) only, so it says what is correct there and nothing about
speed.

## Findings

- **Yes, a shader can match the CPU exactly, in two ways.** A shader that repeats the CPU code in double
  precision matched on all 4.7 million rays. A shader in single precision that answers only the rays it is
  sure of gave no wrong answer and left 0.003% of the seam placer's rays to the CPU code.
- **The double-precision copy is fragile, and the single-precision shader with a CPU re-test is the one to
  build on.** The copy depends on things no GPU standard promises. One of them already failed on the software
  driver, and only rays built to find it showed that.
- **Single precision without error bounds is wrong, and ordinary tests do not show it.** It answered all
  3.75 million seam placer rays correctly and 10.7% of the rays aimed at edges and vertices wrongly.
- **The design that works needs nothing an API lacks.** It uses 32-bit floats and storage buffers only, so it
  does not narrow the choice between Vulkan and wgpu, and it runs on Metal, which has no doubles.
- **Speed is still unknown.** On llvmpipe the shader takes about 2.5 times as long as the CPU code on the
  same cores, which is what a software driver is expected to do. That number needs a real GPU.

## What was compared

Each mesh gets the query the seam placer builds, with libslic3r's own code: the AABB tree
(`build_aabb_tree_over_indexed_triangle_set`), 30,000 samples (`sample_its_uniform_parallel`) and the seam
placer's 25 directions per sample, 750,000 rays. The program checks that these rays reproduce the counts of
`Compute::count_occluded_rays()` before it compares anything.

A second set of 187,500 rays per mesh is aimed at vertices and at the middle of edges, from outside the
surface. Two or more triangles are hit there at the same distance, or one is hit and its neighbour missed by a
rounding error, so the answer depends on the last bit of the arithmetic. The seam placer's own rays almost
never do that.

| Mesh | Triangles | What it stands for |
|---|---:|---|
| `blob:16000` | 15,624 | a bumpy sphere at the size the seam placer decimates to |
| `blob:200000` | 199,808 | the same with small triangles |
| `boxes` | 24 | a cube under an overhanging plate: large triangles along the axes |
| `tests/data/frog_legs.obj` | 18,334 | an organic model |
| `tests/data/extruder_idler.obj` | 3,586 | a mechanical part |

Not covered: meshes with negative volumes, which take another path through the CPU code (every hit of a ray,
not the first), and any driver other than llvmpipe.

It ran in three places, and the counts of all three are the same, row for row:

| Where | Driver | Compiler of the CPU code |
|---|---|---|
| A development machine | llvmpipe, Mesa 26.0.8, LLVM 21.1.8 | GCC 15.2.0 |
| GitHub Actions, `ubuntu-24.04` | llvmpipe, Mesa 25.2.8, LLVM 20.1.2 | GCC 13.3.0 |
| GitHub Actions, `ubuntu-24.04` | llvmpipe, Mesa 25.2.8, LLVM 20.1.2 | Clang 18.1.3 |

All three are x86-64, and the two compilers share one standard library, so this says little about the CPU
reference on other platforms. The workflow is `.github/workflows/compute_spike_vulkan.yml`.

## The double-precision copy

`first_hit_f64.comp` walks the same tree in the same order as `intersect_ray_first_hit()` and repeats its
arithmetic in doubles, one operation per statement, every value marked `precise`. It returns the triangle a
ray reaches first, and the CPU decides from that whether the ray is occluded.

| Rays | Count | Differ from the CPU |
|---|---:|---:|
| Seam placer, 5 meshes | 3,750,000 | 0 |
| At vertices and edges, 5 meshes | 937,500 | 0 |

It took one fix to get there. The first version matched on every seam placer ray and differed on 12% of the
aimed rays of the blob. A C++ port of the shader's steps matched the CPU code on every ray, so the steps were
right and the driver ran something else. Tracing one ray showed what: the CPU code keeps the distance of a hit
as a float, and Mesa's shader compiler had removed the conversion to float and back as if it changed nothing.
The shader now passes the bits of the float through an operation the compiler cannot fold away.

That is one dependency found by accident. A copy has more of them, and software Vulkan cannot test them:

- **Division.** The Vulkan specification lets a device round a division less exactly than IEEE 754 does. The
  copy divides once per triangle hit.
- **Conversions.** Nothing in GLSL forbids the removal described above. `precise` covers arithmetic only.
- **The CPU side.** The copy repeats the order in which Eigen 5.0.1 adds three products. An Eigen update, or
  a compiler that fuses a product and a sum into one instruction, changes the CPU result in the last bit.
  The x86-64 build cannot fuse, as it targets processors without that instruction. arm64 compilers are
  allowed to, so the reference may differ between the two.
- **Doubles.** Metal has no 64-bit floats, and neither has WGSL, the shading language of wgpu.

## Single precision with a CPU re-test

`occluded_f32.comp` computes every value the CPU code decides on together with a bound on its rounding error:
for a sum of products, a margin times 2^-24 times the same sum over absolute values. It gives a ray one of
three states. "Occluded" and "not occluded" are given only when no decision of the ray is within its bound, so
that no rounding, on this device or in the CPU code, could have made it go the other way. Every other ray is
"uncertain" and is cast again by the CPU code. The result is the CPU's by construction, on any device, as
long as the bounds hold.

The decisions are the ones of the CPU code: whether a ray is parallel to a triangle (the CPU's `eps`),
whether it passes inside each edge, whether the hit lies in front of the origin, which hit is nearest, and
which side of the triangle the ray comes from. Near-ties in distance are uncertain only when the tied
triangles face different ways, because the count needs the facing of the first hit and not its identity.

A margin of 8 covers the operations by my own count of the rounding steps; this is not a proof. The table has
all five meshes together, on llvmpipe:

| Margin | Seam placer rays left to the CPU | Wrong answers, seam placer | Aimed rays left to the CPU | Wrong answers, aimed |
|---:|---:|---:|---:|---:|
| 0 (no bounds) | 0.0001% | 0 of 3,750,000 | 6.7% | 100,161 of 937,500 |
| 1 | 0.0002% | 0 | 70.3% | 57 |
| 4 | 0.0009% | 0 | 80.4% | 0 |
| 16 | 0.0033% | 0 | 89.4% | 0 |
| 64 | 0.018% | 0 | 92.2% | 0 |
| 256 | 0.083% | 0 | 92.5% | 0 |

At a margin of 16 the mesh with the most uncertain rays is `blob:200000`, with 53 of 750,000 (0.007%). The
CPU re-test is therefore a negligible share of the work, and the margin can be raised well past the point
where wrong answers stop without the share mattering.

A second, different set of 937,500 aimed rays gave the same picture: no difference for the double-precision
copy, 99,991 wrong answers at a margin of 0, 46 at a margin of 1 and none from 4 up. It came from a fault in
the program, since fixed, that made the Clang build draw its random numbers in another order.

Two cases needed their own handling, and both are common in printed parts:

- **A fifth of the seam placer's directions lie in the plane of the sample's own triangle.** Such a ray is
  parallel to that triangle within rounding, so its side of the triangle cannot be told. The shader rules the
  triangle out by another test: a hit needs the ray to pass over the triangle, and a ray 0.01 mm above the
  plane does not. Without this, 17% of the blob's rays were uncertain at a margin of 16.
- **On a face that is square to an axis those rays have a direction component of exactly zero.** The CPU code
  then multiplies zero by infinity in its box test. The shader treats the axis on its own, and leaves a ray
  to the CPU only when it runs in the plane of a face of a box.

## What this means for the port

- The backend's answer for the op is per ray: occluded, not occluded, or uncertain. The backend itself casts
  the uncertain rays with the CPU code before it returns the counts, so `Compute::Backend` and the dispatcher
  stay as they are.
- The bounds are the correctness argument of the backend, so they need a derivation that is written down and
  reviewed, and the aimed rays belong in its tests: they are what tells a sound shader from a lucky one.
- The rays are derived on the CPU and uploaded as floats, as in the spike. Deriving them in the shader is a
  second place where rounding would have to match.
- Negative volumes can stay on the CPU at first: the dispatcher's `suits()` can decline those queries.

## A second Vulkan driver: SwiftShader

Run later, with the shaders as `SPIKE_WGPU.md` left them. SwiftShader is Google's software Vulkan driver, with
a shader compiler that shares nothing with Mesa's, and the Linux runner image has it as part of Google Chrome
158 ("SwiftShader Device (Subzero)", Vulkan 1.3). It has no 64-bit floats in shaders, like Metal and like any
device reached through WGSL, so the double-precision mirror did not run there.

On the same rays and against the same CPU answers as the Mesa run of that job:

| Margin | Seam placer: left to the CPU | wrong | Aimed: left to the CPU | wrong |
|---|---|---|---|---|
| 0 | 4 | 0 | 6.9% | 95,584 |
| 1 | 10 | 0 | 70.3% | 56 |
| 4 | 32 | 0 | 80.4% | 0 |
| 16 | 121 | 0 | 89.4% | 0 |
| 64 | 662 | 0 | 92.2% | 0 |
| 256 | 3,130 | 0 | 92.5% | 0 |

- The single-precision shader is correct on SwiftShader as well: no wrong answer from a margin of 4 on.
- The Vulkan shader and its WGSL translation through wgpu gave every ray the same state there too.
- These counts are, in all 60 combinations of mesh, set of rays and margin, the counts of Direct3D 12 on
  Windows' software device (`SPIKE_DIRECT3D.md`). Two unrelated software devices agree with each other, and
  Mesa and Metal each differ from them in about half of the combinations.
- SwiftShader took five to twelve times as long as Mesa for the cast.

## Still open

- **Speed on a real GPU**, including the upload of 750,000 rays per object and reading the states back. Done
  since on one old Intel GPU: see `SPIKE_INTEL_GPU.md`. A current GPU is still missing.
- **Drivers other than Mesa's llvmpipe**, on Windows and macOS above all. The single-precision shader is built
  not to depend on them, and that is what a run on each would confirm. Done since for SwiftShader, above, and
  for Metal and Direct3D 12, on hosted runners: see `SPIKE_METAL.md` and `SPIKE_DIRECT3D.md`. An Intel GPU
  with Mesa's driver has run too: see `SPIKE_INTEL_GPU.md`. An AMD or NVIDIA GPU is still missing.
- **CPU code built for arm64.** Done since: see `SPIKE_ARM64.md`. The double-precision shader does not equal
  the CPU code there, and the single-precision one with bounds still does.
- **The same shader through wgpu.** Done since: see `SPIKE_WGPU.md`. The shader described here used
  infinities, which WGSL does not promise, and was rewritten without them; its counts did not change.
