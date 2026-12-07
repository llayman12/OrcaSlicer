#!/usr/bin/env bash
# Builds the spike into a directory: build.sh <build dir>
#
# Needs a C++17 compiler, glslang, the Vulkan headers and loader, TBB, the Boost headers, cereal, and Eigen
# in the version deps/Eigen/Eigen.cmake pins (EIGEN_DIR, the folder that holds Eigen/). Set CXX and GLSLANG to
# choose the tools, SPIKE_CXXFLAGS for more include paths, and SPIKE_LIBS to replace "-ltbb -lvulkan".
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

# No -ffast-math and no -march: the arithmetic has to be the arithmetic of the shipped build.
# shellcheck disable=SC2086
"${CXX:-g++}" -std=c++17 -O2 \
    -I"$out" -I"$root/src" -I"$root/src/libslic3r" -I"$root/deps_src" -I"$root/deps_src/libigl" \
    ${EIGEN_DIR:+-isystem "$EIGEN_DIR"} ${SPIKE_CXXFLAGS:-} \
    "$here/spike.cpp" "$root/src/libslic3r/Compute/OccludedRays.cpp" "$root/src/libslic3r/TriangleSetSampling.cpp" \
    -o "$out/spike" ${SPIKE_LIBS:--ltbb -lvulkan} -lpthread
echo "built $out/spike"
