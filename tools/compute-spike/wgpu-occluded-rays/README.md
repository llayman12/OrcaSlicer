# Spike: the occlusion ray cast through wgpu

The single-precision shader of `../vulkan-occluded-rays` in WGSL, run through wgpu. It asks whether the
shader survives the translation: does wgpu's shader compiler give every ray the state the Vulkan shader gives
it, and is every answer still the CPU's? It is a spike, not part of OrcaSlicer's build, and it adds no
dependency to the project. The findings are in `docs/compute-backend/SPIKE_WGPU.md`.

| File | What it is |
|---|---|
| `wgpu_runner.cpp` | Runs the shader with [wgpu-native](https://github.com/gfx-rs/wgpu-native), the C library of wgpu. |

The shader itself is the one libslic3r's wgpu backend runs, `src/libslic3r/Compute/OccludedRaysWgsl.hpp`:
`occluded_f32.comp` of the Vulkan spike, statement for statement.

There is no program of its own here. The spike program of `../vulkan-occluded-rays` runs both shaders on the
same rays, so that their states can be compared ray by ray. It then runs the backend itself on the query of
the op, twice, and prints whether every count is the op's, how many rays the backend left to the CPU code and
what it took: laying out the rays and the mesh, the device, and the counting. The exit status is not 0 when a
count differs. `--backend off` leaves the backend out.

## Build and run

Unpack a wgpu-native release (the workflow names the version it uses) and pass its folder to the build of the
Vulkan spike, with the tools and variables its README lists:

```bash
WGPU_DIR=/path/to/wgpu-linux-x86_64-release tools/compute-spike/vulkan-occluded-rays/build.sh /tmp/spike
```

```bash
/tmp/spike/spike --shaders /tmp/spike --mesh blob:16000 --mesh boxes
```

wgpu uses one backend: Vulkan on Linux, Metal on macOS and Direct3D 12 on Windows, or the one
`--wgpu-backend vulkan|metal|dx12|dx12-dxc` names. `dx12` compiles the shader with FXC, which is part of
Windows, and `dx12-dxc` with DXC, whose `dxcompiler.dll` and `dxil.dll` have to be beside the program. That works
on x64 only: the libraries the DXC release has for arm64 are ARM64EC images, which a native arm64 program cannot
load. On Linux
`--device NAME` therefore picks the same device for both shaders. For each margin the program prints a line for the WGSL shader with the rays it left to the CPU code,
its wrong answers, and the number of rays whose state is not the Vulkan shader's.

On macOS the libraries come from Homebrew, and the build takes their paths from two variables:

```bash
brew install tbb boost cereal glslang vulkan-headers vulkan-loader molten-vk
```

```bash
CXX=clang++ SPIKE_CXXFLAGS="-isystem $(brew --prefix)/include" SPIKE_LIBS="-L$(brew --prefix)/lib -ltbb -lvulkan" \
  EIGEN_DIR=/path/to/eigen-5.0.1 WGPU_DIR=/path/to/wgpu-macos-aarch64-release \
  tools/compute-spike/vulkan-occluded-rays/build.sh /tmp/spike
```

`--vulkan off` runs the WGSL shader alone. With MoltenVK installed and `VK_ICD_FILENAMES` pointing at its
`MoltenVK_icd.json`, the Vulkan shader runs on Metal as well and the two are compared.

On Windows the same script builds in an MSYS2 UCRT64 shell, against the `gnu` release of wgpu-native, whose
`wgpu_native.dll` it copies beside the program:

```bash
pacman -S --needed unzip mingw-w64-ucrt-x86_64-{gcc,tbb,boost,cereal,openssl,glslang,vulkan-headers,vulkan-loader}
```

```bash
SPIKE_CXXFLAGS="-D_USE_MATH_DEFINES -DNOMINMAX" SPIKE_LIBS="-ltbb12 -lvulkan-1" \
  EIGEN_DIR=/path/to/eigen-5.0.1 WGPU_DIR=/path/to/wgpu-windows-x86_64-gnu-release \
  tools/compute-spike/vulkan-occluded-rays/build.sh /tmp/spike
```

The workflow also builds the program with Visual Studio's clang-cl and cl, by a compiler command of its own.
