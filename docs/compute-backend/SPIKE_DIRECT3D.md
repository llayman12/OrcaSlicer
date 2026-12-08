# Spike: the occlusion shader on Direct3D 12

`SPIKE_METAL.md` ran the single-precision shader through wgpu's Metal backend. Windows is the third system, and
there wgpu's own backend is Direct3D 12, where Microsoft's compilers build the shader. This spike runs the same
WGSL shader through that backend on Windows runners of GitHub Actions and compares every ray with the CPU.

## Findings

- **The shader is correct on Direct3D 12.** With error bounds at a margin of 4 or more it gave no wrong answer
  on 4.7 million rays, and it left 0.003% of the seam placer's rays to the CPU at a margin of 16, as on Mesa and
  on Metal.
- **Both of Microsoft's shader compilers give the same result.** FXC, which is part of Windows, and DXC, which
  an application has to ship, agreed in every count at every margin.
- **Direct3D 12 rounds differently from Mesa and from Metal, and the bounds absorb it.** The rays and the CPU's
  answers are bit for bit those of the Linux runs. Without bounds the shader answered 95,584 of the 937,500
  aimed rays wrongly, where Mesa answered 100,161 wrongly and Metal 176,947.
- **On Windows for arm64 the shader is correct too**, against CPU code that is not the x64 build's: clang-cl
  fuses multiplications and additions there, as `SPIKE_ARM64.md` describes for Linux. Only FXC ran there: the
  DXC libraries Microsoft releases for arm64 cannot be loaded by a native arm64 program.
- **No speed figure.** The runners have no GPU. Direct3D 12 ran on Windows' software device, which took several
  times as long as the CPU code.

## What was run

The program and the shader are those of `SPIKE_WGPU.md`. wgpu used its Direct3D 12 backend, so the WGSL shader
went through wgpu's translation to HLSL, Direct3D's shading language, and then through FXC or DXC. The meshes
and rays are the same: five meshes, 3.75 million seam placer rays and 937,500 rays aimed at vertices and edges,
each at the margins 0, 1, 4, 16, 64 and 256. The Vulkan shader did not run: the runner has no Vulkan driver.

| | |
|---|---|
| Runner, x64 | GitHub Actions `windows-2025`: Windows Server 2025, AMD EPYC 9V45, 4 virtual cores |
| Runner, arm64 | GitHub Actions `windows-11-vs2026-arm`: Windows 11 Enterprise, Cobalt 200, 4 virtual cores |
| Direct3D 12 device | "Microsoft Basic Render Driver", the software device of Windows (WARP) |
| wgpu | wgpu-native 29.0.1.1, Direct3D 12 backend |
| Shader compilers | FXC as Windows has it, and DXC 1.9.2607 |

wgpu loads DXC only when it is given the name of `dxcompiler.dll`. Asked for DXC without one, the released
library looks for a copy linked into itself, finds none and reports no adapter at all.

The CPU code was built three times on the x64 runner: by GCC 16.2.0 from MSYS2, and by the two compilers of
OrcaSlicer's Windows build, Visual Studio's clang-cl 22.1.3, which builds the releases, and cl 19.52. On the
arm64 runner clang-cl built it. The Visual Studio builds use `/O2` and the default floating-point model, as
the Release build does.

The results carry a hash of each set of rays and one of the CPU's answers to them. For the seam placer's rays
both hashes are the same in all three x64 builds as on Linux, for all five meshes: OrcaSlicer's sampling places the
same points and its ray cast gives the same answers, whichever of the six x86-64 compilers on the runners built
it. The aimed rays are another matter. The spike draws them itself with the C++ library's random numbers for
`float`, and the two builds that use Microsoft's C++ library drew other rays than the builds on GCC's and
Apple's libraries. clang-cl and cl drew the same rays as each other, and their CPU code gave the same answers.

Two runs of the workflow gave the same hashes and the same counts in every build, on x64 and on arm64.

## Results on x64

Totals over the five meshes, with FXC and with DXC alike, against the CPU code built by GCC:

| Margin | Seam placer: left to the CPU | wrong | Aimed: left to the CPU | wrong |
|---|---|---|---|---|
| 0 | 4 (0.0001%) | 0 | 6.9% | 95,584 |
| 1 | 10 (0.0003%) | 0 | 70.3% | 56 |
| 4 | 32 (0.0009%) | 0 | 80.4% | 0 |
| 16 | 121 (0.0032%) | 0 | 89.4% | 0 |
| 64 | 662 (0.018%) | 0 | 92.2% | 0 |
| 256 | 3,130 (0.083%) | 0 | 92.5% | 0 |

Against the CPU code built by clang-cl and by cl the seam placer's columns are the same, number for number.
On their own aimed rays the shader was wrong 95,537 times at a margin of 0, 56 times at a margin of 1 and never
from a margin of 4 on.

The rays left to the CPU at a margin of 16 number 122 on Mesa, 123 on Metal and 121 here. Of the 30
combinations of mesh and margin, the count for the seam placer's rays differs from Mesa's in 5, by one ray
each, and from Metal's in 9, by at most two. The three devices disagree only about rays next to a bound, and
none of them answers such a ray wrongly once the bounds are on.

## Results on arm64

For the seam placer's rays both hashes of the clang-cl build equal those of the Clang build on arm64 Linux, for
all five meshes. Clang 18 on Linux and clang-cl 22 on Windows evidently fuse the same operations, so the two
arm64 builds agree with each other, bit for bit, and differ from every x86-64 build. For three of the five meshes the CPU
code finds another number of rays occluded than on x64, as in the table of `SPIKE_ARM64.md`.

Against that CPU code, with FXC:

| Margin | Seam placer: left to the CPU | wrong | Aimed: left to the CPU | wrong |
|---|---|---|---|---|
| 0 | 4 (0.0001%) | 0 | 6.9% | 129,713 |
| 1 | 9 (0.0002%) | 0 | 70.3% | 109 |
| 4 | 32 (0.0009%) | 0 | 80.4% | 0 |
| 16 | 121 (0.0032%) | 0 | 89.4% | 0 |
| 64 | 662 (0.018%) | 0 | 92.2% | 0 |
| 256 | 3,136 (0.084%) | 0 | 92.5% | 0 |

Without bounds the shader is wrong more often than against the x64 CPU code, 129,713 times to 95,537, as on
Linux: the fused reference is further from the shader's arithmetic. From a margin of 4 on it is never wrong.

DXC did not run on arm64. Windows refused to load `dxcompiler.dll` into the program, with error 193, "not a
valid Win32 application". The two libraries in the `bin/arm64` folder of the DXC release are ARM64EC images:
their headers name x64 as the machine, and they carry the metadata of arm64 code made to be called from x64
programs. A native arm64 process, which the spike with wgpu-native's arm64 library is, cannot load such a
library. Asked for DXC, wgpu does not fall back to FXC either: it reports no adapter, and gives the reason only
in its debug messages. So with wgpu-native and DXC as they are released, Windows on arm64 has FXC and nothing
else.

## Time

Seconds for the seam placer's query, 750,000 rays, on the software device, over all runs and builds:

| Mesh | CPU op, 4 cores | Shader and read-back, FXC | Shader and read-back, DXC | Upload |
|---|---|---|---|---|
| `blob:16000` | 0.16 to 0.24 | 1.8 to 2.1 | 1.3 to 1.4 | 3.5 to 3.7 |
| `boxes` | 0.01 to 0.02 | 0.6 | 0.5 | 3.2 to 3.3 |
| `frog_legs.obj` | 0.20 to 0.29 | 2.2 to 2.6 | 1.7 | 3.6 to 4.0 |
| `extruder_idler.obj` | 0.38 to 0.55 | 3.7 to 5.0 | 2.7 to 2.9 | 3.3 to 3.4 |
| `blob:200000` | 0.23 to 0.52 | 2.6 to 3.1 | 2.0 to 2.4 | 6.8 to 7.1 |

These say nothing about a GPU. They do show that the software device is no fallback worth having: on a
machine without a usable GPU the CPU code is the faster path, by a wide margin.

## What Windows adds to the dependency

wgpu-native's library for Windows is 9 MB for x64 and 7 MB for arm64. With FXC nothing else is needed. DXC
would add `dxcompiler.dll` and `dxil.dll`, 31 MB together for x64, and for arm64 the released libraries do not
load at all. For this shader the two compilers gave the same counts, so correctness is no reason to ship DXC. On the software device the shader DXC
built took about three quarters of the time of FXC's on four meshes and nine tenths on `boxes`, which may or may
not carry over to a GPU.

## Still open

- **A real GPU on Windows.** Correctness on the software device says the translation to HLSL and both
  compilers keep the shader's arithmetic within its bounds. A vendor's driver compiles the result once more.
- **Speed**, as for the other backends: no runner here has a GPU of its own.
