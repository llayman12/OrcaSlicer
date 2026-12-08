# Spike: the occlusion ray cast as a Vulkan compute shader

A standalone program that asks one question: can a compute shader give the answers of
`Compute::count_occluded_rays()`, ray for ray? It is a spike, not part of OrcaSlicer's build, and it adds no
dependency to the project. The findings are in `docs/compute-backend/SPIKE_VULKAN.md`.

For each mesh the program builds the query the seam placer builds, with libslic3r's own code: the AABB tree,
30,000 samples on the surface and 25 ray directions per sample. It runs the CPU op on it, then two shaders on
the same rays, and compares every ray. A second set of rays is aimed at vertices and edge midpoints of the
mesh, where the answer hangs on the last bit of the arithmetic.

| Shader | What it does |
|---|---|
| `first_hit_f64.comp` | Repeats the CPU code's search in double precision, operation by operation, and returns the triangle each ray reaches first. Needs a device with 64-bit floats in shaders. |
| `occluded_f32.comp` | Works in single precision with a bound on the rounding error of every value. It answers the rays whose answer no rounding can change and marks the rest for the CPU code. |

The meshes are `blob:<triangles>` (a generated bumpy sphere), `boxes` (a cube under an overhanging plate) and
`obj:<path>` (an OBJ file, for instance one of `tests/data`).

## Build and run

It needs a C++17 compiler, glslang, the Vulkan headers and loader, a Vulkan driver, TBB, the Boost headers,
cereal, and Eigen in the version `deps/Eigen/Eigen.cmake` pins. On Ubuntu 24.04:

```bash
sudo apt-get install libvulkan-dev mesa-vulkan-drivers glslang-tools libtbb-dev libboost-dev libcereal-dev
```

```bash
EIGEN_DIR=/path/to/eigen-5.0.1 GLSLANG=glslangValidator tools/compute-spike/vulkan-occluded-rays/build.sh /tmp/spike
```

```bash
/tmp/spike/spike --shaders /tmp/spike --mesh blob:16000 --mesh boxes --mesh obj:tests/data/frog_legs.obj
```

`--device NAME` picks a Vulkan device by a part of its name; the program lists the devices it sees.
`--vulkan optional` goes on without the Vulkan shaders when there is no Vulkan device, and `--vulkan off` does
not look for one; both are for a build with wgpu.
`--margins 0,16` sets the error margins the single-precision shader is run with, and `--json FILE` writes the
numbers. The exit status is 0 when every answer that has to equal the CPU's does: all of the double-precision
shader's, and those the single-precision shader gives at a margin of 16 or more. `--mirror report` takes the
double-precision shader out of that: on arm64 the compiler fuses multiplications and additions of the CPU
code, and the shader that repeats its operations one by one then differs from it
(`docs/compute-backend/SPIKE_ARM64.md`).

With `WGPU_DIR` set to an unpacked [wgpu-native](https://github.com/gfx-rs/wgpu-native) release, `build.sh`
also builds in the WGSL translation of the single-precision shader and libslic3r's wgpu backend. The program
then runs the WGSL shader through wgpu beside the Vulkan one, and the backend on the query of the op. See
`../wgpu-occluded-rays/README.md`.

`.github/workflows/compute_spike_vulkan.yml` runs this on Mesa's software driver with GCC and with Clang, for
x86-64 and for arm64. It also runs both shaders on SwiftShader, and the WGSL shader on macOS runners, on Metal, and on
Windows runners, on Direct3D 12.
