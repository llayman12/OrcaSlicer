# The occlusion spike: where it has run

One page over the spike reports. The spike asks whether a GPU can give the answers of
`Compute::count_occluded_rays()`, the seam placer's visibility ray cast, ray for ray.

## The answer so far

A single-precision shader that carries a bound on its own rounding error answers the rays whose answer no
rounding can change and hands the rest back to the CPU code. Run with the margin its bounds are derived for,
16, it has given no wrong answer on any system below, and it hands back about 0.003% of the seam placer's rays.
Every system ran the same five meshes: 3.75 million seam placer rays and 937,500 rays aimed at vertices and
edges, where the answer hangs on the last bit.

Two of the systems reach a real GPU, both Macs and both through a virtual machine. The others run the shader
on a software device. No system has an Intel, AMD or NVIDIA GPU with its vendor's driver.

## Where it has run

All on GitHub Actions runners. "Wrong" counts the answers the shader committed to that were not the CPU's, at
margins of 4 and more; "left" is the number of seam placer rays handed back at a margin of 16.

| System | Device | From the shader to the device | CPU code built by | Wrong | Left | Report |
|---|---|---|---|---|---|---|
| Linux x86-64 | Mesa `llvmpipe`, software | GLSL to Vulkan; WGSL through wgpu to Vulkan | GCC 13, Clang 18 | 0 | 122 | `SPIKE_VULKAN.md`, `SPIKE_WGPU.md` |
| Linux x86-64 | SwiftShader, software | the same two | GCC 13 | 0 | 121 | `SPIKE_VULKAN.md` |
| Linux arm64 | Mesa `llvmpipe`, software | the same two | GCC 13, Clang 18, five builds | 0 | 120 to 122 | `SPIKE_ARM64.md` |
| macOS 15, Intel | the runner's virtual GPU | WGSL through wgpu to Metal | Apple clang 17 | 0 | 123 | `SPIKE_METAL.md` |
| macOS 26, Apple Silicon | the runner's virtual GPU | WGSL through wgpu to Metal; GLSL to Vulkan on MoltenVK | Apple clang 21 | 0 | 123 | `SPIKE_METAL.md` |
| Windows Server 2025, x64 | WARP, software | WGSL through wgpu to Direct3D 12, by FXC and by DXC | GCC 16, clang-cl 22, cl 19.52 | 0 | 121 | `SPIKE_DIRECT3D.md` |
| Windows 11, arm64 | WARP, software | WGSL through wgpu to Direct3D 12, by FXC | clang-cl 22 | 0 | 121 | `SPIKE_DIRECT3D.md` |

## What else the runs showed

- **Without bounds the answer depends on the device.** Against the same x86-64 CPU code, single precision
  alone was wrong on 95,584 of the aimed rays on Direct3D 12, 100,161 on Mesa and 176,947 on Metal.
- **The two APIs do not differ in correctness.** On the software Vulkan drivers every ray got the same state
  from the WGSL shader through wgpu as from the Vulkan shader, 28 million comparisons per run. On Metal, where
  the Vulkan shader goes through MoltenVK, the two differed on 14 of the 937,500 aimed rays at a margin of 16
  and on no seam placer ray, and neither was wrong.
- **The CPU code is the same on every x86-64 compiler tried** for the seam placer's query: same sample points,
  same answers, bit for bit, with GCC, Clang, Apple clang, clang-cl and cl.
- **On arm64 it is not.** The compiler and Eigen both use the fused multiply-add there, and the CPU code places
  some samples elsewhere and answers some rays differently. The three Clang builds, on Linux, Windows and
  macOS, agree with each other bit for bit, and GCC's differs from them. The shader with bounds is never wrong
  against any of them. A shader that mirrors the CPU code in double precision is: it differed on 15 to 16% of
  the aimed rays.
- **The G-code gate has to compare within one build.** An arm64 build's CPU path already differs from an x86-64
  build's, so G-code from one cannot be the reference for the other.

## Speed

The only figures from a GPU are from the two Mac runners, whose GPU is a virtual machine's view of the host's.
On the Apple Silicon one, with three CPU cores, the seam placer's query for a real mesh took 0.25 to 0.48
seconds on the CPU. The shader's cast with its read-back took 0.02 to 0.05 seconds and the upload 0.02 to
0.07, three to six times as fast together. For a mesh of 24 triangles the CPU was faster than the upload
alone. The software devices were slower than the CPU on every system, from a fifth slower on Mesa to about
ten times slower on SwiftShader and on WARP.

These are one run on a shared machine. They say the op is worth a GPU's time and that the upload has to be
counted, and no more than that.

## What has not run

- **An Intel, AMD or NVIDIA GPU with its vendor's driver**, on Linux or Windows, and any GPU outside a
  virtual machine. That is where the speed figure and the cost of uploading 24 MB of rays per object have to
  come from.
- **Vulkan on the Intel Mac.** MoltenVK, the layer that puts Vulkan on Metal, aborted on that runner's virtual
  GPU. It ran on the Apple Silicon runner.
- Negative volumes, and the written derivation of the bounds.

## What bears on the choice of API

The choice is open. What the runs add to it:

- One WGSL shader ran correctly on the native API of each system: Vulkan, Metal and Direct3D 12. With Vulkan
  used directly, macOS needs MoltenVK, which ran on one of the two Mac runners and aborted on the other, in a
  way the application cannot catch.
- wgpu took 7 to 10% longer than Vulkan on the software driver. On the Apple Silicon runner its cast took
  0.005 to 0.010 seconds longer per object than the Vulkan shader's through MoltenVK.
- wgpu-native is a prebuilt Rust library, 7 to 9 MB as a shared library. On Windows it needs nothing else with FXC;
  DXC would add 31 MB, gave the same counts on x64, and cannot be loaded on arm64 as Microsoft releases it.
- Speed on a GPU with a vendor's Vulkan or Direct3D driver is unmeasured for both.
