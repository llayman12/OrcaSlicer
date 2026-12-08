# Spike: the occlusion shader on Metal

`SPIKE_WGPU.md` showed the single-precision shader giving the Vulkan shader's states through wgpu, and left open
what happens on wgpu's other backends, where another vendor's compiler builds the shader. This spike runs the
same WGSL shader through wgpu's Metal backend on a macOS runner of GitHub Actions and compares every ray with
the CPU.

## Findings

- **The shader is correct on Metal.** With error bounds at a margin of 4 or more it gave no wrong answer on
  4.7 million rays, and it left 0.003% of the seam placer's rays to the CPU at a margin of 16, as on Mesa.
- **Metal rounds differently from Mesa, and the bounds absorb it.** The rays and the CPU's answers are bit for
  bit those of the Linux runs. The shader's states are not: a few rays near a bound are certain on one device
  and uncertain on the other. None is answered wrongly on either.
- **Without bounds the answer depends on the device.** On the same 937,500 aimed rays, single precision
  without bounds answered 100,161 wrongly on Mesa and 176,947 on Metal.
- **First speed figure, on weak hardware.** For the four real meshes the cast took 0.1 to 0.2 seconds on the
  runner's virtual GPU, two to seven times as fast as the CPU op on its four cores. Uploading the tree, the
  triangles and the rays took another 0.2 to 0.9 seconds, which uses up most of that gain.
- **Vulkan did not start on that machine.** MoltenVK, the layer that puts Vulkan on Metal, aborted while it
  probed the virtual GPU, so the Vulkan shader could not be compared there.
- **Apple's own GPUs are still untested.** GitHub assigned no arm64 macOS runner in any attempt.

## What was run

The program and the shader are those of `SPIKE_WGPU.md`, built with Apple's compiler. wgpu used its Metal
backend, so the WGSL shader went through wgpu's translation to Metal's shading language and then through
Apple's shader compiler. The meshes and rays are the same: five meshes, 3.75 million seam placer rays and
937,500 rays aimed at vertices and edges, each at the margins 0, 1, 4, 16, 64 and 256.

| | |
|---|---|
| Runner | GitHub Actions `macos-15-intel`: macOS 15.7.9, Intel Core i7-8700B, 4 virtual cores |
| GPU | "Apple Paravirtual device", the virtual machine's view of the host's GPU |
| Compiler of the CPU code | Apple clang 17.0.0 |
| wgpu | wgpu-native 29.0.1.1, Metal backend |

The results carry a hash of each set of rays and one of the CPU's answers to them. For all five meshes and
both sets of rays, both hashes are the same on this runner as on Linux with GCC and with Clang. The machines
therefore cast the same rays and their CPU code gave the same answers, so their shader results can be set
side by side. Three runs on the macOS runner gave the same counts.

The arm64 macOS runners, which have Apple's own GPU, were asked for in every run and never assigned: GitHub
reported them short and cancelled each job after 15 minutes in its queue.

## Results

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

## Speed

Seconds on the runner for the 750,000 seam placer rays of each mesh, at a margin of 16, over three runs:

| Mesh | CPU op, 4 cores | Shader and reading the states | Upload |
|---|---:|---:|---:|
| `blob:16000` | 0.30 to 0.58 | 0.09 | 0.25 to 0.30 |
| `boxes` | 0.02 to 0.09 | 0.03 | 0.26 |
| `frog_legs.obj` | 0.30 to 1.04 | 0.13 to 0.14 | 0.27 to 0.41 |
| `extruder_idler.obj` | 0.77 to 1.51 | 0.20 to 0.22 | 0.23 to 0.26 |
| `blob:200000` | 0.77 to 0.83 | 0.17 to 0.18 | 0.42 to 0.93 |

The spread of the CPU figures shows how noisy a shared runner is. Read with that:

- The host is an Intel Mac of 2018, going by its processor, and the GPU is a virtual machine's view of its
  graphics. The figures say a GPU can do this work faster than four CPU cores, and nothing about how much
  faster a current one is.
- The CPU op derives the rays as well as casting them. The shader's figure has the cast and the read-back. It
  leaves out the derivation of the rays, which stays on the CPU, and the CPU re-test of the uncertain rays,
  which is a few dozen rays.
- The upload costs more than the cast. For `boxes` the tree and the triangles are a few kilobytes and it
  still took 0.26 seconds, so it is the rays, 24 MB per object. A backend that derived the rays on the device
  would upload 30,000 samples in their place, at the price of a second place where rounding has to be bounded.
  Whether the upload is this slow outside a virtual machine is not known.

## MoltenVK

The job also installs MoltenVK 1.4.2, to run the Vulkan shader on the same GPU and compare the two shaders ray
by ray. The program died in its request for a Vulkan instance: MoltenVK probes the device by creating a Metal
argument encoder, and the virtual GPU's driver aborts in that call. So there is no Vulkan result from this
machine.

This is one virtual GPU and says little about Macs in general. It does show the shape of the Vulkan route on
macOS: a second layer between the shader and Metal, with failures of its own that the application cannot
catch.

## Still open

- Apple's own GPUs (arm64 Macs), where the CPU code is also built for another processor.
- Direct3D 12 on Windows.
- Speed on a current GPU, and what the upload costs there.
- What `SPIKE_VULKAN.md` lists: negative volumes and the derivation of the bounds.
