#include "OccludedRays.hpp"

#include <cmath>
#include <cstddef>
#include <vector>

#include <boost/config.hpp>
#include <igl/Hit.h>
#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>

#include "libslic3r/AABBTreeIndirect.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/TriangleSetSampling.hpp"

namespace Slic3r::Compute {

namespace {

template<typename T> int sgn(T val) {
  return int(T(0) < val) - int(val < T(0));
}

/// Coordinate frame
class Frame {
public:
  Frame() {
    mX = Vec3f(1, 0, 0);
    mY = Vec3f(0, 1, 0);
    mZ = Vec3f(0, 0, 1);
  }

  Frame(const Vec3f &x, const Vec3f &y, const Vec3f &z) :
                                                          mX(x), mY(y), mZ(z) {
  }

  void set_from_z(const Vec3f &z) {
    mZ = z.normalized();
    Vec3f tmpZ = mZ;
    Vec3f tmpX = (std::abs(tmpZ.x()) > 0.99f) ? Vec3f(0, 1, 0) : Vec3f(1, 0, 0);
    mY = (tmpZ.cross(tmpX)).normalized();
    mX = mY.cross(tmpZ);
  }

  Vec3f to_world(const Vec3f &a) const {
    return a.x() * mX + a.y() * mY + a.z() * mZ;
  }

  Vec3f to_local(const Vec3f &a) const {
    return Vec3f(mX.dot(a), mY.dot(a), mZ.dot(a));
  }

  const Vec3f& binormal() const {
    return mX;
  }

  const Vec3f& tangent() const {
    return mY;
  }

  const Vec3f& normal() const {
    return mZ;
  }

private:
  Vec3f mX, mY, mZ;
};

} // namespace

BOOST_NOINLINE Vec3f occluded_rays_of_sample(const Vec3f &position, const Vec3f &normal,
                                             const std::vector<Vec3f> &directions, Vec3f *world_directions) {
  // apply the local direction via Frame struct - the local_dir is with respect to +Z being forward
  Frame f;
  f.set_from_z(normal);
  for (size_t d = 0; d < directions.size(); ++d)
    world_directions[d] = (f.to_world(directions[d]));
  return position + normal * 0.01f; // start above surface.
}

BOOST_NOINLINE bool mesh_occludes_ray(const indexed_triangle_set &mesh, const AABBTreeIndirect::Tree<3, float> &tree,
                                      const Vec3f &origin, const Vec3f &direction) {
  igl::Hit<float> hitpoint;
  // FIXME: This AABBTTreeIndirect query will not compile for float ray origin and
  // direction.
  Vec3d final_ray_dir_d = direction.cast<double>();
  Vec3d ray_origin_d = origin.cast<double>();
  bool hit = AABBTreeIndirect::intersect_ray_first_hit(mesh.vertices,
                                                       mesh.indices, tree, ray_origin_d, final_ray_dir_d, hitpoint);
  return hit && its_face_normal(mesh, hitpoint.id).dot(direction) <= 0;
}

std::vector<int> count_occluded_rays(const OccludedRaysQuery &query) {
  const AABBTreeIndirect::Tree<3, float> &raycasting_tree = query.tree;
  const indexed_triangle_set &triangles = query.mesh;
  const TriangleSetSamples &samples = query.samples;
  const size_t negative_volumes_start_index = query.negative_volumes_start_index;
  const std::vector<Vec3f> &directions = query.directions;

  bool model_contains_negative_parts = negative_volumes_start_index < triangles.indices.size();

  std::vector<int> result(samples.positions.size(), 0);
  tbb::parallel_for(tbb::blocked_range<size_t>(0, result.size()),
                    [&triangles, &directions, model_contains_negative_parts, negative_volumes_start_index,
                     &raycasting_tree, &result, &samples](tbb::blocked_range<size_t> r) {
                      // Maintaining hits memory outside of the loop, so it does not have to be reallocated for each query.
                      std::vector<igl::Hit<float>> hits;
                      std::vector<Vec3f> world_directions(directions.size());
                      for (size_t s_idx = r.begin(); s_idx < r.end(); ++s_idx) {
                        const Vec3f &center = samples.positions[s_idx];
                        const Vec3f &normal = samples.normals[s_idx];

                        if (!model_contains_negative_parts) {
                          const Vec3f origin = occluded_rays_of_sample(center, normal, directions, world_directions.data());
                          for (const Vec3f &final_ray_dir : world_directions) {
                            if (mesh_occludes_ray(triangles, raycasting_tree, origin, final_ray_dir)) {
                              ++result[s_idx];
                            }
                          }
                          continue;
                        }

                        // apply the local direction via Frame struct - the local_dir is with respect to +Z being forward
                        Frame f;
                        f.set_from_z(normal);

                        for (const auto &dir : directions) {
                          Vec3f final_ray_dir = (f.to_world(dir));
                          {
                            //TODO improve logic for order based boolean operations - consider order of volumes
                            bool casting_from_negative_volume = samples.triangle_indices[s_idx]
                                                                >= negative_volumes_start_index;

                            Vec3d ray_origin_d = (center + normal * 0.01f).cast<double>(); // start above surface.
                            if (casting_from_negative_volume) { // if casting from negative volume face, invert direction, change start pos
                              final_ray_dir = -1.0 * final_ray_dir;
                              ray_origin_d = (center - normal * 0.01f).cast<double>();
                            }
                            Vec3d final_ray_dir_d = final_ray_dir.cast<double>();
                            bool some_hit = AABBTreeIndirect::intersect_ray_all_hits(triangles.vertices,
                                                                                     triangles.indices, raycasting_tree,
                                                                                     ray_origin_d, final_ray_dir_d, hits);
                            if (some_hit) {
                              int counter = 0;
                              // NOTE: iterating in reverse, from the last hit for one simple reason: We know the state of the ray at that point;
                              //  It cannot be inside model, and it cannot be inside negative volume
                              for (int hit_index = int(hits.size()) - 1; hit_index >= 0; --hit_index) {
                                Vec3f face_normal = its_face_normal(triangles, hits[hit_index].id);
                                if (hits[hit_index].id >= int(negative_volumes_start_index)) { //negative volume hit
                                  counter -= sgn(face_normal.dot(final_ray_dir)); // if volume face aligns with ray dir, we are leaving negative space
                                                                                               // which in reverse hit analysis means, that we are entering negative space :) and vice versa
                                } else {
                                  counter += sgn(face_normal.dot(final_ray_dir));
                                }
                              }
                              if (counter == 0) {
                                ++result[s_idx];
                              }
                            }
                          }
                        }
                      }
                    });

  return result;
}

} // namespace Slic3r::Compute
