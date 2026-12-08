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

// The two steps of the CPU code for a mesh without negative volumes. A backend takes its rays from the first
// and gives the rays it cannot decide to the second, so it works on the rays of the CPU code and decides them
// as the CPU code does. Neither is inlined: a build then holds one copy of their arithmetic, which no compiler
// can round one way for the CPU code and another way for a backend.

// The rays of one sample: their common origin is returned, and the direction in space of the ray along
// directions[d] is written to world_directions[d].
Vec3f occluded_rays_of_sample(const Vec3f &position, const Vec3f &normal, const std::vector<Vec3f> &directions,
                              Vec3f *world_directions);

// Whether the mesh blocks the ray: the first triangle the ray reaches faces it.
bool mesh_occludes_ray(const indexed_triangle_set &mesh, const AABBTreeIndirect::Tree<3, float> &tree,
                       const Vec3f &origin, const Vec3f &direction);

} // namespace Slic3r::Compute
