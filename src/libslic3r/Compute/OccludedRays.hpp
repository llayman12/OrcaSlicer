#pragma once

#include <cstddef>
#include <vector>

#include <admesh/stl.h>

#include "libslic3r/AABBTreeIndirect.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/TriangleSetSampling.hpp"

namespace Slic3r::Compute {

// Rays cast from sample points on a mesh, to find how much of the space over each sample the mesh covers.
// Every sample casts one ray per direction, and a direction is relative to the sample's normal as +Z.
struct OccludedRaysQuery
{
    const indexed_triangle_set             &mesh;
    // Over the mesh.
    const AABBTreeIndirect::Tree<3, float> &tree;
    // The triangles from this index on bound negative volumes. mesh.indices.size() when there are none.
    size_t                                  negative_volumes_start_index;
    const TriangleSetSamples               &samples;
    const std::vector<Vec3f>               &directions;
};

// For every sample, the number of its rays that the mesh blocks.
//
// This is the CPU code. It runs when there is no other backend, and it is the reference: any other backend has
// to give the same number for every sample.
std::vector<int> count_occluded_rays(const OccludedRaysQuery &query);

} // namespace Slic3r::Compute
