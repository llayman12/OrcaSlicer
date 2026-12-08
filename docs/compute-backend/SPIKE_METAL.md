# Spike: the occlusion shader on Metal

`SPIKE_WGPU.md` showed the single-precision shader giving the Vulkan shader's states through wgpu, and left open
what happens on wgpu's other backends, where another vendor's compiler builds the shader. This spike runs the
same WGSL shader through wgpu's Metal backend on two macOS runners of GitHub Actions, one with an Intel
processor and one with Apple Silicon, and compares every ray with the CPU.

## Findings

- **The shader is correct on Metal.** On both runners, with error bounds at a margin of 4 or more, it gave no
  wrong answer on 4.7 million rays, and it left 0.003% of the seam placer's rays to the CPU at a margin of 16, as
  on Mesa.
- **Metal rounds differently from Mesa, and the bounds absorb it.** On the Intel runner the rays and the CPU's
  answers are bit for bit those of the Linux runs. The shader's states are not: a few rays near a bound are
  certain on one device and uncertain on the other. None is answered wrongly on either.
- **Without bounds the answer depends on the device.** On the same 937,500 aimed rays, single precision
  without bounds answered 100,161 wrongly on Mesa and 176,947 on Metal.
- **On Apple Silicon the CPU code is that of the other arm64 Clang builds.** Apple's compiler gave the rays and
  the answers of the Clang build on arm64 Linux, bit for bit, in all ten sets. `SPIKE_ARM64.md` describes how
  those differ from x86-64.
- **Vulkan through MoltenVK ran on one runner and aborted on the other.** Where it ran, the Vulkan shader was
  correct too, and for the first time the two shaders did not give every ray the same state: they differed on
  14 of the 937,500 aimed rays at a margin of 16, and on no seam placer ray.
- **First speed figures, both through a virtual machine.** On the Apple Silicon runner the cast took 0.02 to
  0.05 seconds for the four real meshes, at least seven times as fast as the CPU op on its three cores, and the
  upload 0.02 to 0.24 seconds. On the Intel runner the cast took 0.1 to 0.2 seconds and the upload 0.2 to 0.9.

## What was run

The program and the shader are those of `SPIKE_WGPU.md`, built with Apple's compiler. wgpu used its Metal
backend, so the WGSL shader went through wgpu's translation to Metal's shading language and then through
Apple's shader compiler. The meshes and rays are the same: five meshes, 3.75 million seam placer rays and
937,500 rays aimed at vertices and edges, each at the margins 0, 1, 4, 16, 64 and 256.

| | Intel | Apple Silicon |
|---|---|---|
| Runner | GitHub Actions `macos-15-intel`: macOS 15.7.9, Intel Core i7-8700B, 4 virtual cores | GitHub Actions `macos-26`: macOS 26.7.2, "Apple M1 (Virtual)", 3 cores |
| GPU | "Apple Paravirtual device", the virtual machine's view of the host's GPU | the same name |
| Compiler of the CPU code | Apple clang 17.0.0 | Apple clang 21.0.0 |
| wgpu | wgpu-native 29.0.1.1, Metal backend | the same |

The results carry a hash of each set of rays and one of the CPU's answers to them. On the Intel runner both
hashes are the same as on Linux with GCC and with Clang, for all five meshes and both sets of rays. The
machines therefore cast the same rays and their CPU code gave the same answers, so their shader results can be
set side by side. Three runs on that runner gave the same counts.

On the Apple Silicon runner both hashes are those of the Clang build on arm64 Linux, again for all ten sets.
GitHub was short of arm64 macOS runners: `macos-15` was asked for in every run and never assigned, and
`macos-26` was assigned once. The figures for Apple Silicon are from that one run, in which the program ran
twice, without and with MoltenVK, and gave the same counts both times.

## Results

### Intel

All five meshes together:

| Margin | Seam placer rays left to the CPU | Wrong answers, seam placer | Aimed rays left to the CPU | Wrong answers, aimed |
|---:|---:|---:|---:|---:|
| 0 (no bounds) | 0.0001% | 0 of 3,750,000 | 6.0% | 176,947 of 937,500 |
| 1 | 0.0003% | 0 | 70.4% | 10 |
| 4 | 0.0009% | 0 | 80.4% | 0 |
| 16 | 0.0033% | 0 | 89.4% | 0 |
| 64 | 0.018% | 0 | 92.2% | 0 |
| 256 | 0.084% | 0 | 92.5% | 0 |

Against the same shader on Mesa, on the same rays:

| | Mesa llvmpipe | Metal |
|---|---:|---:|
| Seam placer rays left to the CPU at a margin of 16 | 122 | 123 |
| Aimed rays answered wrongly at a margin of 0 | 100,161 | 176,947 |
| Aimed rays answered wrongly at a margin of 1 | 57 | 10 |
| Wrong answers at a margin of 4 or more | 0 | 0 |

Of the 30 counts of seam placer rays left to the CPU (five meshes at six margins), 8 differ between the two
devices, each by one or two rays. Of the 30 for the aimed rays, 23 differ.

The two compilers do not produce the same arithmetic. That is what the bounds are for, and it is the first
time the spike sees it happen, as every earlier run was on Mesa. A margin of 1 is not enough on either device.

### Apple Silicon

All five meshes together, against the arm64 CPU code:

| Margin | Seam placer rays left to the CPU | Wrong answers, seam placer | Aimed rays left to the CPU | Wrong answers, aimed |
|---:|---:|---:|---:|---:|
| 0 (no bounds) | 0.0001% | 0 of 3,750,000 | 6.3% | 200,351 of 937,500 |
| 1 | 0.0003% | 0 | 70.4% | 29 |
| 4 | 0.0009% | 0 | 80.4% | 0 |
| 16 | 0.0033% | 0 | 89.4% | 0 |
| 64 | 0.018% | 0 | 92.2% | 0 |
| 256 | 0.084% | 0 | 92.5% | 0 |

At a margin of 16 the shader left 123 seam placer rays to the CPU, as on the Intel runner.

The CPU code here uses the fused multiply-add, and without bounds the shader disagrees with it more often than
with the x86-64 code: 200,351 aimed rays to 176,947. `SPIKE_ARM64.md` shows the same on Mesa. From a margin of
4 on the shader is never wrong against either.

## Speed

Seconds for the 750,000 seam placer rays of each mesh, at a margin of 16. On the Intel runner, over three
runs:

| Mesh | CPU op, 4 cores | Shader and reading the states | Upload |
|---|---:|---:|---:|
| `blob:16000` | 0.30 to 0.58 | 0.09 | 0.25 to 0.30 |
| `boxes` | 0.02 to 0.09 | 0.03 | 0.26 |
| `frog_legs.obj` | 0.30 to 1.04 | 0.13 to 0.14 | 0.27 to 0.41 |
| `extruder_idler.obj` | 0.77 to 1.51 | 0.20 to 0.22 | 0.23 to 0.26 |
| `blob:200000` | 0.77 to 0.83 | 0.17 to 0.18 | 0.42 to 0.93 |

On the Apple Silicon runner, over the two times the program ran:

| Mesh | CPU op, 3 cores | Shader and reading the states | Upload |
|---|---:|---:|---:|
| `blob:16000` | 0.25 to 0.26 | 0.025 to 0.026 | 0.02 to 0.03 |
| `boxes` | 0.01 to 0.02 | 0.011 to 0.015 | 0.02 to 0.04 |
| `frog_legs.obj` | 0.25 to 0.46 | 0.034 | 0.02 to 0.03 |
| `extruder_idler.obj` | 0.48 to 0.83 | 0.044 to 0.048 | 0.03 to 0.13 |
| `blob:200000` | 0.37 to 0.81 | 0.037 to 0.040 | 0.07 to 0.24 |

The spread of the CPU figures shows how noisy a shared runner is. Read with that:

- Both GPUs are a virtual machine's view of the host's. The Intel host is a Mac of 2018, going by its
  processor, and the other an M1. The figures say a GPU can do this work faster than three or four CPU cores,
  and nothing about how much faster a current one is.
- The CPU op derives the rays as well as casting them. The shader's figure has the cast and the read-back. It
  leaves out the derivation of the rays, which stays on the CPU, and the CPU re-test of the uncertain rays,
  which is a few dozen rays.
- On the Apple Silicon runner the cast and the upload together took 0.05 to 0.11 seconds for the four real
  meshes the first time the program ran, against 0.25 to 0.48 for the CPU op: three to six times as fast.
- A mesh can be too small to be worth the trip. `boxes` has 24 triangles, the CPU op takes 0.01 seconds, and
  the upload alone takes longer than that on both runners.
- The upload is the rays, 24 MB per object: `boxes` has a tree and triangles of a few kilobytes and its upload
  costs what the others' do. It took 0.26 seconds on the Intel runner and 0.02 to 0.04 on the Apple Silicon
  one, so the cost belongs to the machine. Outside a virtual machine it has been measured once since, on an
  integrated Intel GPU: 0.02 seconds, see `SPIKE_INTEL_GPU.md`.
  A backend that derived the rays on the device would upload 30,000 samples in their place, at the price of a
  second place where rounding has to be bounded.

## MoltenVK

The job also installs MoltenVK 1.4.2, the layer that puts Vulkan on Metal, to run the Vulkan shader on the
same GPU and compare the two shaders ray by ray.

On the Intel runner the program died in its request for a Vulkan instance: MoltenVK probes the device by
creating a Metal argument encoder, and the virtual GPU's driver aborts in that call. So there is no Vulkan
result from that machine. It is one virtual GPU and says little about Macs in general. It does show the shape
of the Vulkan route on macOS: a second layer between the shader and Metal, with failures of its own that the
application cannot catch.

On the Apple Silicon runner MoltenVK started and the Vulkan shader ran. It was correct there as well:

| Margin | Seam placer rays left to the CPU | Wrong answers, seam placer | Wrong answers, aimed | Aimed rays where the two shaders' states differ |
|---:|---:|---:|---:|---:|
| 0 (no bounds) | 4 | 0 | 195,340 | 64,937 |
| 1 | 10 | 0 | 29 | 704 |
| 4 | 32 | 0 | 0 | 162 |
| 16 | 123 | 0 | 0 | 14 |
| 64 | 661 | 0 | 0 | 1 |
| 256 | 3,137 | 0 | 0 | 0 |

On the seam placer's rays the two shaders gave every ray the same state at every margin. On the aimed rays
they did not, which no earlier run had shown: on the software Vulkan drivers the WGSL shader through wgpu and
the Vulkan shader agreed on every ray. Here the two reach Metal by different translators, wgpu's and
MoltenVK's, and Apple's compiler makes different arithmetic of the two results. Which step causes it was not
looked into. With bounds it costs nothing: a ray that is certain in one and uncertain in the other is answered
correctly by both.

The Vulkan shader's cast took 0.005 to 0.036 seconds for the five meshes, 0.005 to 0.010 less than the WGSL
shader through wgpu in the same run.

## Still open

- An Apple GPU outside a virtual machine.
- Speed on a current GPU, and what the upload costs there.
- Direct3D 12 on Windows: done since on the software device, see `SPIKE_DIRECT3D.md`.
- What `SPIKE_VULKAN.md` lists: negative volumes and the derivation of the bounds.
