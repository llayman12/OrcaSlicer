# Spike: the occlusion shaders against arm64 CPU code

The earlier spikes compared the shaders with CPU code built for x86-64. OrcaSlicer is also built for arm64, on
Linux, on Windows and for Apple Silicon. An arm64 processor can multiply and add in one instruction that
rounds once (a fused multiply-add), and code that uses it does not compute what x86-64 code computes. This
spike builds the CPU code for arm64 Linux and runs the same comparison there. The last section says how the
arm64 builds for Windows and macOS compare.

## Findings

- **The single-precision shader with error bounds is as correct against arm64 CPU code as against x86-64 CPU
  code.** In all five arm64 builds it gave no wrong answer at a margin of 4 or more, on 4.7 million rays each,
  and it left 0.003% of the seam placer's rays to the CPU at a margin of 16.
- **The CPU code does not give the same answers on arm64 as on x86-64.** Built with the compilers' default
  flags, it places some visibility samples elsewhere and answers some rays differently. GCC and Clang also
  differ from each other on arm64.
- **Two things use the fused instruction:** the compiler, which may fuse a multiplication and an addition of the
  source ("contraction"), and Eigen, whose arm64 code calls the instruction itself. With both turned off, the
  arm64 build is bit for bit the x86-64 build: the same rays, the same CPU answers, the same shader counts.
- **A shader that mirrors the CPU code operation by operation is not exact on arm64.** The double-precision
  mirror of `SPIKE_VULKAN.md` picked another first triangle than the CPU code for 15 to 16% of the rays aimed
  at vertices and edges. On the seam placer's rays it still agreed everywhere.

## What this means for the design

- The error bounds do not depend on how the CPU code rounds. The shader commits to an answer only when its own
  rounding cannot change it, and such an answer is far from any case where one rounding of the CPU code
  matters. That is why the same shader is right against seven differently built CPU references. The derivation
  of the bounds is still to be written down.
- The rays the shader leaves open have to go back to the CPU code of the same build. Any second implementation
  of the test, on the GPU or the CPU, would disagree with it somewhere on arm64.
- The correctness gate compares the GPU path with the CPU path of the same build. G-code from an x86-64 build
  cannot be the reference for an arm64 build: the CPU path alone already differs between them.

## What was run

The program, the shaders, the meshes and the rays are those of `SPIKE_WGPU.md`: five meshes, 3.75 million seam
placer rays and 937,500 rays aimed at vertices and edges, each at the margins 0, 1, 4, 16, 64 and 256. Both
single-precision shaders ran, the Vulkan one and its WGSL translation through wgpu, and so did the
double-precision mirror.

| | |
|---|---|
| Runner | GitHub Actions `ubuntu-24.04-arm`: Neoverse-N2, 4 cores |
| Compilers of the CPU code | GCC 13.3.0 and Clang 18.1.3 |
| Vulkan device | Mesa 25.2.8 `llvmpipe` (LLVM 20.1.2, 128 bits), a software driver |
| wgpu | wgpu-native 29.0.1.1, Vulkan backend |

Five builds, next to the two x86-64 builds of the other spikes:

| Build | Flags added |
|---|---|
| GCC, Clang | none: what a build of OrcaSlicer gets |
| GCC, Clang, no contraction | `-ffp-contract=off` |
| GCC, no contraction, scalar Eigen | `-ffp-contract=off -DEIGEN_DONT_VECTORIZE` |

The results carry a hash of each set of rays and one of the CPU's answers to them, ten sets per build. Equal
hashes mean the same rays and the same answers, bit for bit.

## Results

"Same as x86-64" counts the ten sets of rays, five from the seam placer's query and five aimed.

| Build | Rays same as x86-64 | CPU answers same as x86-64 | Mirror differs from the CPU, aimed rays | Shader wrong at margin 4 or more | Left to the CPU at margin 16, seam placer |
|---|---|---|---|---|---|
| x86-64, GCC and Clang | reference | reference | 0 | 0 | 122 of 3,750,000 |
| arm64 GCC | 0 of 10 | 2 of 10 | 143,475 of 937,500 | 0 | 122 |
| arm64 Clang | 2 of 10 | 2 of 10 | 153,195 of 937,500 | 0 | 120 |
| arm64 GCC, no contraction | 2 of 10 | 6 of 10 | 0 | 0 | 122 |
| arm64 Clang, no contraction | 2 of 10 | 6 of 10 | 0 | 0 | 122 |
| arm64 GCC, no contraction, scalar Eigen | 10 of 10 | 10 of 10 | 0 | 0 | 122 |

The two builds without contraction are identical to each other in every hash and every count. Their rays
differ from x86-64 in the last bits, and their answers to the seam placer's rays are nevertheless the same for
all five meshes; the answers that differ are to aimed rays, which are built to sit on a decision. The last
build equals x86-64 in every count as well, at every margin, including the 100,161 wrong answers of single
precision without bounds: the software driver gives on arm64 the totals it gives on x86-64.

The mirror disagreed with the CPU code on no seam placer ray in any build, 3.75 million rays each.

### What the default builds change in the seam placer's query

Rays of the 750,000 per mesh that the CPU code finds occluded:

| Mesh | x86-64 | arm64 GCC | arm64 Clang |
|---|---|---|---|
| `blob:16000` | 137,365 | 137,365 | 137,365 |
| `boxes` | 54,599 | 54,599 | 54,599 |
| `frog_legs.obj` | 45,780 | 45,788 | 45,788 |
| `extruder_idler.obj` | 219,334 | 219,328 | 219,327 |
| `blob:200000` | 126,217 | 126,196 | 126,197 |

The rays are not the same ones: the sampling that places the 30,000 points on the mesh is arithmetic too, and
a sample that lands on another triangle takes its 25 rays with it. So the table shows how far two builds of the
same source drift apart, not 8 or 21 rays answered differently. One set does show that directly. The aimed
rays of `boxes` are bit for bit the same on x86-64 and in the arm64 Clang build, and the CPU code finds
133,143 of them occluded on x86-64 and 133,138 on arm64.

### Without bounds

Wrong answers of the single-precision shader on the 937,500 aimed rays, against the CPU code of the same build:

| Margin | x86-64 | arm64 GCC | arm64 Clang | arm64, no contraction |
|---|---|---|---|---|
| 0 | 100,161 | 129,048 | 132,030 | 100,084 |
| 1 | 57 | 112 | 116 | 61 |
| 4 and more | 0 | 0 | 0 | 0 |

A fused CPU reference is further from the shader's arithmetic, and a small margin shows it. The margin the
bounds are derived for is 16.

## The other arm64 systems

Both have run since, each with the Clang its system builds OrcaSlicer with.

- **Windows on arm64**, with clang-cl 22 and Direct3D 12: see `SPIKE_DIRECT3D.md`. Its CPU code cast the same
  seam placer rays and gave the same answers as the arm64 Clang build here, bit for bit, for all five meshes.
  Its aimed rays are other rays, because Microsoft's C++ library draws other random numbers.
- **Apple Silicon**, with Apple clang 21 and Metal: see `SPIKE_METAL.md`. Its CPU code equals the arm64 Clang
  build here in all ten sets, rays and answers.

So Clang 18 on Linux, clang-cl 22 on Windows and Apple clang 21 on macOS fuse the same operations in this code,
and GCC fuses others. The shader with bounds gave no wrong answer at a margin of 4 or more on either system.
