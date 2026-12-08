# Spike: the occlusion shader through wgpu

`SPIKE_VULKAN.md` ended with a single-precision shader that answers only the rays it is sure of, and with the
question whether that shader works through wgpu. This spike translates it to WGSL, runs it with wgpu on the
same rays, and compares every ray with the Vulkan shader and with the CPU. Like the Vulkan spike it ran on
Mesa's software driver (llvmpipe) only, so it says what is correct there and nothing about speed on a GPU.

## Findings

- **The shader survives the translation.** Through wgpu, every ray got the state the Vulkan shader gave it:
  4.7 million rays at six margins, 28 million comparisons, no difference. Its answers are therefore the CPU's
  wherever the Vulkan shader's are.
- **WGSL forced one change to the shader, and the Vulkan shader needed it too.** The shader used infinity for
  "no hit" and for rays along an axis. WGSL lets a device assume that infinities and NaNs do not occur, and so
  does Vulkan unless the shader asks for them to be kept. Both shaders now work without either.
- **Nothing else was in the way.** The WGSL shader needs no optional feature of WebGPU and stays inside its
  default limits.
- **Correctness does not separate Vulkan from wgpu.** The choice between them rests on what this spike did not
  measure: speed on real GPUs, the Metal and Direct3D backends of wgpu, and the cost of the dependency.

## What was run

`tools/compute-spike/wgpu-occluded-rays/occluded_f32.wgsl` is `occluded_f32.comp` of the Vulkan spike,
statement for statement. The spike program runs both on the same buffers: the Vulkan shader as before, and the
WGSL shader with [wgpu-native](https://github.com/gfx-rs/wgpu-native) 29.0.1.1, the C library of wgpu. wgpu
was limited to its Vulkan backend, so both ran on llvmpipe. What differs is the way there: wgpu's own shader
compiler (naga) turns the WGSL into the code the driver gets, and wgpu adds its own checks to it.

The rays and meshes are those of `SPIKE_VULKAN.md`: five meshes, 3.75 million seam placer rays and 937,500
rays aimed at vertices and edges, each at the margins 0, 1, 4, 16, 64 and 256.

| Where | Driver | Compiler of the CPU code |
|---|---|---|
| A development machine | llvmpipe, Mesa 26.0.8, LLVM 21.1.8 | GCC 15.2.0 |
| GitHub Actions, `ubuntu-24.04` | llvmpipe, Mesa 25.2.8, LLVM 20.1.2 | GCC 13.3.0 |
| GitHub Actions, `ubuntu-24.04` | llvmpipe, Mesa 25.2.8, LLVM 20.1.2 | Clang 18.1.3 |

| | Result, the same in all three runs |
|---|---|
| Rays whose state is not the Vulkan shader's | 0 of 28,125,000 (4,687,500 rays at six margins) |
| Wrong answers at a margin of 4 or more | 0 |
| Rays left to the CPU, wrong answers at each margin | those of the table in `SPIKE_VULKAN.md`, row for row |
| Time on llvmpipe against the Vulkan shader | 7 to 10% more |

Equal states do not mean equal arithmetic. Two compilers may round a value differently without moving any ray
across a bound, and this comparison would not show it.

The comparison does find a difference when there is one: with one decision of the WGSL shader reversed, on
the `boxes` mesh, it reported 54,597 states unlike the Vulkan shader's and as many wrong answers.

## What WGSL changed

- **No infinities and no NaNs.** The WGSL specification lets an implementation assume neither occurs, and
  gives no meaning to a value that would have been one. Vulkan allows the same unless the shader declares that
  it needs them kept, which the Vulkan spike had not done. So it was leaning on behaviour that is usual and
  not promised, the same kind of dependency that spike found in the double-precision copy. Both shaders now use
  a large finite distance (1e30) for "no hit", and hand a ray to the CPU when a component of its direction is
  smaller than 1e-20 and not zero, which is where a division would overflow. The Vulkan shader's counts are
  unchanged by the rewrite.
- **A uniform buffer for the two parameters.** WGSL has no push constants.
- **The states are read back through a second buffer.** WebGPU maps a buffer for reading only if it is used
  for nothing else, so the states are copied once on the device before they are read.

The double-precision copy of the Vulkan spike cannot be written in WGSL at all: WGSL has no 64-bit floats and
no way to forbid a compiler from fusing or reordering operations. That agrees with the decision not to build
on it.

## Fit within WebGPU's limits

| | The seam placer's query | WebGPU's default limit |
|---|---:|---:|
| Storage buffers in the shader | 4 | 8 |
| Largest buffer (the rays) | 24 MB | 128 MiB |
| Work groups in one dispatch (64 rays each) | 11,719 | 65,535 |

The ray count is fixed by the seam placer at 750,000 per object. A mesh of 200,000 triangles takes 17 MB for
the tree and 10 MB for the triangles, and the seam placer decimates its mesh to far fewer. A mesh above about
two million triangles would pass the buffer limit, and would need a higher limit requested from the device or
the buffers split.

## What this means for the choice of API

Measured here: the design is correct through both, and wgpu costs little on top of Vulkan on this driver.

Not measured, and what the choice rests on:

- **wgpu's other backends.** On macOS wgpu translates the shader for Metal and on Windows for Direct3D 12,
  and Apple's and Microsoft's compilers then build it. Those compilers may reorder arithmetic in ways Mesa
  does not. The error bounds are meant to make that harmless, and only a run on those systems shows it.
  Both have been run since, on hosted runners: see `SPIKE_METAL.md` and `SPIKE_DIRECT3D.md`.
- **Speed.** On a real GPU, with the upload of the rays and the copy of the states. Measured since on one old
  Intel GPU, where wgpu and Vulkan took the same time: see `SPIKE_INTEL_GPU.md`.
- **The dependency.** wgpu-native is a Rust library under the MIT and Apache 2.0 licences, with prebuilt
  releases for Linux, macOS and Windows on x86-64 and arm64. Its Linux shared library is 9 MB, and linking it
  statically added 16 MB to the spike program. Its C header follows the WebGPU header, which still changes
  between releases, so an update can mean code changes. With Vulkan used directly the dependency is the
  Vulkan loader and headers, and macOS needs a Vulkan-to-Metal layer (MoltenVK), since Apple ships no Vulkan
  driver.

## Still open

- Everything `SPIKE_VULKAN.md` lists: a real GPU, other drivers, negative volumes, the derivation of the bounds.
- wgpu on Apple's own GPUs. Metal on an Intel Mac is in `SPIKE_METAL.md`, Direct3D 12 on Windows' software
  device in `SPIKE_DIRECT3D.md`, and arm64 CPU code in `SPIKE_ARM64.md`.
- A device may treat the smallest floats (denormals) as zero. The shader's test for a tiny direction component
  sits far above that range, but the port is safer sorting such rays out on the CPU before the upload.
