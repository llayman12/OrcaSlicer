#!/usr/bin/env bash
# Builds the spike into a directory: build.sh <build dir>
#
# Needs a C++17 compiler, glslang, the Vulkan headers and loader, TBB, the Boost headers, cereal, and Eigen
# in the version deps/Eigen/Eigen.cmake pins (EIGEN_DIR, the folder that holds Eigen/). Set CXX and GLSLANG to
# choose the tools, SPIKE_CXXFLAGS for more include paths, and SPIKE_LIBS to replace "-ltbb -lvulkan".
#
# With WGPU_DIR set to an unpacked wgpu-native release (the folder that holds include/ and lib/), the spike also
# runs the WGSL shader of src/libslic3r/Compute/OccludedRaysWgsl.hpp through wgpu, and libslic3r's wgpu backend.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
out=${1:?usage: build.sh <build dir>}
mkdir -p "$out"

# libslic3r.h includes the header CMake generates from libslic3r_version.h.in.
cat > "$out/libslic3r_version.h" <<'EOF'
#pragma once
#define SLIC3R_APP_NAME "OrcaSlicer"
#define SLIC3R_APP_KEY "OrcaSlicer"
#define SLIC3R_VERSION "0"
#define SoftFever_VERSION "0"
#define SLIC3R_BUILD_ID "compute-spike"
#define BBL_INTERNAL_TESTING 0
#define ORCA_CHECK_GCODE_PLACEHOLDERS 0
EOF

for shader in "$here"/*.comp; do
    "${GLSLANG:-glslang}" -V --target-env vulkan1.1 --quiet -o "$out/$(basename "$shader" .comp).spv" "$shader"
done

wgpu_sources=()
wgpu_libs=()
if [ -n "${WGPU_DIR:-}" ]; then
    wgpu_sources=(-DSPIKE_WGPU -isystem "$WGPU_DIR/include" "$here/../wgpu-occluded-rays/wgpu_runner.cpp"
                  "$root/src/libslic3r/Compute/WgpuBackend.cpp")
    # What the static library needs from the system: the libraries its shared build is linked to.
    case "$(uname -s)" in
    Darwin)
        wgpu_libs=("$WGPU_DIR/lib/libwgpu_native.a" -framework Metal -framework QuartzCore -framework Foundation
                   -framework CoreFoundation -lobjc -liconv) ;;
    MINGW* | MSYS*)
        # On Windows the shared library, which has to be beside the program.
        wgpu_libs=("$WGPU_DIR/lib/libwgpu_native.dll.a")
        cp "$WGPU_DIR/lib/wgpu_native.dll" "$out/" ;;
    *)
        wgpu_libs=("$WGPU_DIR/lib/libwgpu_native.a" -ldl -lm) ;;
    esac
fi

# No -ffast-math and no -march: the arithmetic has to be the arithmetic of the shipped build.
# shellcheck disable=SC2086
"${CXX:-g++}" -std=c++17 -O2 \
    -I"$out" -I"$root/src" -I"$root/src/libslic3r" -I"$root/deps_src" -I"$root/deps_src/libigl" \
    ${EIGEN_DIR:+-isystem "$EIGEN_DIR"} ${SPIKE_CXXFLAGS:-} \
    "$here/spike.cpp" "$root/src/libslic3r/Compute/OccludedRays.cpp" "$root/src/libslic3r/TriangleSetSampling.cpp" \
    ${wgpu_sources[@]+"${wgpu_sources[@]}"} \
    -o "$out/spike" ${SPIKE_LIBS:--ltbb -lvulkan} ${wgpu_libs[@]+"${wgpu_libs[@]}"} -lpthread
echo "built $out/spike"
