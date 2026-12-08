# Spike: the occlusion shader on an Intel GPU

Every earlier run of the spike was on a hosted runner: on a software device, or on a virtual machine's view of
a Mac's GPU. This one runs both shaders on a GPU the program reaches directly, an Intel HD Graphics 5300 with
Mesa's driver on Linux, and compares every ray with the CPU. The GPU is the integrated one of a 4.5-watt
processor of 2014, so its speed is a floor and says little about a current GPU.

## Findings

- **The shader is correct on a GPU with its own driver.** With error bounds at a margin of 4 or more it gave no
  wrong answer on 4.7 million rays, in each of three runs, and it left 0.003% of the seam placer's rays to the
  CPU at a margin of 16, as on every other system.
- **The GPU rounds differently from the software driver on the same machine, and the bounds absorb it.** With
  the same program, the same rays and the same CPU answers, single precision without bounds answered 183,860 of
  the 937,500 aimed rays wrongly on the GPU and 100,161 on Mesa's software driver.
- **The two shaders gave every ray the same state**, the GLSL shader on Vulkan directly and the WGSL shader
  through wgpu, and they took the same time on the four real meshes, within 4%.
- **Even this GPU is faster than its processor.** The cast took 0.3 to 0.7 seconds for the four real meshes and
  the CPU op 0.5 to 2.1 seconds on the processor's two cores: one and a half to three times as fast. The
  software driver took 2 to 4 seconds for the same cast on the same machine.
- **The upload is cheap on an integrated GPU.** The 24 MB of rays of one object took less than 0.02 seconds.

## What was run

The program and the shaders are those of `SPIKE_WGPU.md`. The meshes and rays are the same: five meshes, 3.75
million seam placer rays and 937,500 rays aimed at vertices and edges, each at the margins 0, 1, 4, 16, 64 and
256.

| | |
|---|---|
| Processor | Intel Core M-5Y31 of 2014: 2 cores, 4 threads, 4.5 watts |
| GPU | Intel HD Graphics 5300 (Broadwell GT2), integrated, using the processor's memory |
| System | Ubuntu 26.04, Linux 7.0 |
| Driver | Mesa 26.0.8, `hasvk`, its Vulkan driver for Intel GPUs of this age; the device reports Vulkan 1.3 |
| Compiler of the CPU code | GCC 15.2 |
| wgpu | wgpu-native 29.0.1.1, Vulkan backend |

The program ran three times on the GPU and once on `llvmpipe`, Mesa's software driver, on the same machine.
`VK_DRIVER_FILES` chose between the two drivers. wgpu took the GPU as it found it, without being told to
accept a device that does not conform.

The hash of each set of rays and that of the CPU's answers are the same as on the x86-64 runners, for all five
meshes and both sets of rays. GCC 15 therefore gives the CPU code that GCC 13 and Clang 18 gave there, and the
shader results can be set side by side.

On Ubuntu the GPU is only there for a user in the group `render`. Without that the Vulkan loader lists the
software driver alone, with no error, and both shaders run on it. A backend therefore has to tell a software
device from a GPU, and leave the op on the CPU when a software device is all there is: on this machine it took
two to four times as long as the CPU op.

## Results

All five meshes together. The three runs gave the same counts.

| Margin | Seam placer rays left to the CPU | Wrong answers, seam placer | Aimed rays left to the CPU | Wrong answers, aimed |
|---:|---:|---:|---:|---:|
| 0 (no bounds) | 4 (0.0001%) | 0 of 3,750,000 | 5.1% | 183,860 of 937,500 |
| 1 | 10 (0.0003%) | 0 | 70.4% | 10 |
| 4 | 32 (0.0009%) | 0 | 80.4% | 0 |
| 16 | 123 (0.0033%) | 0 | 89.4% | 0 |
| 64 | 662 (0.018%) | 0 | 92.2% | 0 |
| 256 | 3,132 (0.084%) | 0 | 92.5% | 0 |

The WGSL shader through wgpu gave every ray the state the Vulkan shader gave it, at every margin: 28 million
comparisons per run, none unlike.

Against the software driver on the same machine, on the same rays:

| | Mesa llvmpipe | Intel HD Graphics 5300 |
|---|---:|---:|
| Seam placer rays left to the CPU at a margin of 16 | 122 | 123 |
| Aimed rays answered wrongly at a margin of 0 | 100,161 | 183,860 |
| Aimed rays answered wrongly at a margin of 1 | 57 | 10 |
| Wrong answers at a margin of 4 or more | 0 | 0 |

Of the 30 counts of seam placer rays left to the CPU (five meshes at six margins), 8 differ between the two
drivers, each by one or two rays. Of the 30 for the aimed rays, 23 differ. The software driver's counts are
those of the Linux runners in all 60 combinations, although its LLVM is a version newer.

Of the other systems, Metal on the Intel Mac runner is the nearest to this GPU. The counts of seam placer rays
left to the CPU are the same in all 30 combinations, and those of the aimed rays in 20 of 30. Without bounds
the two were wrong on 183,860 and on 176,947 aimed rays. Whether that runner's host has an Intel GPU as well
was not looked into.

The double-precision shader of `SPIKE_VULKAN.md` ran too, as this GPU has 64-bit floats. It returned the CPU's
triangle for every one of the 4.7 million rays, as it does on Mesa's software driver against x86-64 CPU code.

## Speed

Seconds for the 750,000 seam placer rays of each mesh, at a margin of 16. The first four columns are over the
three runs on the GPU and the last is the one run on the software driver.

| Mesh | CPU op, 2 cores | Vulkan shader and reading the states | The same through wgpu | Upload | Vulkan shader on `llvmpipe` |
|---|---:|---:|---:|---:|---:|
| `blob:16000` | 0.46 to 0.78 | 0.31 | 0.31 to 0.32 | 0.06 to 0.07 | 2.2 |
| `boxes` | 0.04 to 0.07 | 0.02 | 0.03 | 0.01 to 0.02 | 0.23 |
| `frog_legs.obj` | 0.66 to 1.11 | 0.44 to 0.45 | 0.44 | 0.02 | 2.2 |
| `extruder_idler.obj` | 1.33 to 2.13 | 0.69 | 0.68 | 0.02 | 4.2 |
| `blob:200000` | 1.08 to 1.32 | 0.71 | 0.69 | 0.09 | 4.0 |

Read with this:

- The GPU's figures repeat within 3% from run to run. The CPU's vary by up to 1.7 times. The processor's 4.5
  watts are for its cores and the GPU together, and the machine was not idle: its load average before the runs
  was 0.7 to 0.8, so the CPU op had somewhat less than the four hardware threads.
- The CPU op derives the rays as well as casting them. The shader's figure has the cast and the read-back. It
  leaves out the derivation of the rays, which stays on the CPU, and the CPU re-test of the uncertain rays,
  which is a few dozen rays.
- For the four real meshes the cast was one and a half to three times as fast as the CPU op, and the cast and
  the upload together 1.2 to 3 times.
- `boxes`, with 24 triangles, comes out even: 0.04 to 0.05 seconds for the cast and the upload, 0.04 to 0.07
  for the CPU op.
- The upload of the rays, 24 MB, took 0.015 to 0.018 seconds, where the Intel Mac runner's virtual GPU took
  0.26. This GPU uses the processor's memory, so nothing crosses a bus. The first upload of a run takes 0.05 to
  0.07 seconds longer, whichever mesh it is for, and `blob:200000` adds its tree and its triangles.
- wgpu and Vulkan took the same time: wgpu between 3% more and 4% less on the four real meshes, and 0.009
  seconds more on `boxes`.
- The software driver took five to seven times as long as the GPU on the four real meshes, and two to four
  times as long as the CPU op. On the Linux runners, with four cores, it took 1.2 to 2.2 times as long as the
  CPU op.
- The double-precision shader took 0.43 to 0.99 seconds on the four real meshes, up to one and a half times
  the single-precision shader's time.

This is the slow end of what a GPU does. The CPU op took three to five times as long here as on the four-core
Linux runner, and the M1's GPU did the same cast in 0.03 to 0.05 seconds through its virtual machine, more than
ten times as fast as this one.

## Still open

- A current GPU, and a discrete one, where the rays cross to memory of the GPU's own.
- An AMD or NVIDIA GPU, and any GPU on Windows: Direct3D 12 has only run on the software device.
- An Apple GPU outside a virtual machine.
- What `SPIKE_VULKAN.md` lists: negative volumes and the derivation of the bounds.
