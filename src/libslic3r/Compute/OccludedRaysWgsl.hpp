#pragma once

namespace Slic3r::Compute {

// The margin the error bounds of the shader below are run with: its kappa is this times 2^-24.
// A margin of 8 covers the operations of the shader, and 16 leaves a factor of two.
inline constexpr float occluded_rays_margin = 16.f;

// The states the shader gives a ray.
inline constexpr int occluded_rays_state_not_occluded = 0;
inline constexpr int occluded_rays_state_occluded     = 1;
// Left to Compute::mesh_occludes_ray().
inline constexpr int occluded_rays_state_uncertain    = 2;

// What the shader takes for the idx of a tree node that is not a leaf: an inner node, and a node of no use.
inline constexpr int occluded_rays_inner_node   = -2;
inline constexpr int occluded_rays_invalid_node = -1;

// Coordinates of the mesh and of the ray origins, and components of the directions, must not be larger than
// this, or the shader's FAR and TINY no longer keep its arithmetic finite.
inline constexpr float occluded_rays_coordinate_limit = 1e6f;

// The compute shader of the op count_occluded_rays, in WGSL.
inline constexpr char occluded_rays_wgsl[] = R"wgsl(
// Whether the mesh occludes each ray, in single precision, for the rays where single precision can tell.
//
// Every quantity the CPU code decides on is computed here with a bound on its rounding error. A ray is given
// an answer only when no decision is within its bound; every other ray is marked UNCERTAIN and left to the
// CPU code. The answer of a ray therefore never depends on how this device rounds.
//
// The bound of a sum of products is kappa times the same sum over the absolute values, with
// kappa = margin * 2^-24.
//
// No value here is an infinity or a NaN, because WGSL lets a device assume there are none. FAR stands in for
// "no hit" and TINY guards the one division by an input. Both are sized for meshes and ray origins within a
// million units of the origin.

struct Node {
    bmin: vec3<f32>,
    // The triangle of a leaf, INNER for an inner node, INVALID for a node the tree does not use.
    idx: i32,
    bmax: vec3<f32>,
    unused: i32,
}

struct Params {
    kappa: f32,
    ray_count: u32,
}

@group(0) @binding(0) var<storage, read> nodes: array<Node>;
// Three vertices per triangle.
@group(0) @binding(1) var<storage, read> vertices: array<vec4<f32>>;
// Origin and direction of each ray.
@group(0) @binding(2) var<storage, read> rays: array<vec4<f32>>;
@group(0) @binding(3) var<storage, read_write> states: array<i32>;
@group(0) @binding(4) var<uniform> params: Params;

const INNER: i32   = -2;
const INVALID: i32 = -1;

const NOT_OCCLUDED: i32 = 0;
const OCCLUDED: i32     = 1;
const UNCERTAIN: i32    = 2;

// The eps of AABBTreeIndirect's intersect_ray_first_hit(), 0.000001, from below and from above.
const EPS_BELOW: f32 = 0.999999e-6;
const EPS_ABOVE: f32 = 1.000001e-6;

// Farther than any hit.
const FAR: f32  = 1e30;
// A direction component smaller than this is zero or left to the CPU code.
const TINY: f32 = 1e-20;

// The cross product of two vectors of absolute values, with every term added: the size of what cross() rounds.
fn abs_cross(a: vec3<f32>, b: vec3<f32>) -> vec3<f32> {
    return vec3<f32>(a.y * b.z + a.z * b.y, a.z * b.x + a.x * b.z, a.x * b.y + a.y * b.x);
}

@compute @workgroup_size(64)
fn main(@builtin(global_invocation_id) invocation: vec3<u32>) {
    let ray = invocation.x;
    if ray >= params.ray_count {
        return;
    }

    let origin  = rays[2u * ray].xyz;
    let dir     = rays[2u * ray + 1u].xyz;
    let kappa   = params.kappa;
    let abs_dir = abs(dir);
    // A ray along an axis plane stays between two faces of a box or outside them, at every distance. Every
    // sample on a face that is square to an axis casts such rays: a fifth of its directions lie in its plane.
    let along   = dir == vec3<f32>(0.0);
    // No direction at all, or a component so small that the distances along it are too large for a float.
    if all(along) || any((abs_dir < vec3<f32>(TINY)) != along) {
        states[ray] = UNCERTAIN;
        return;
    }
    let inv_dir  = 1.0 / select(dir, vec3<f32>(1.0), along);
    let negative = dir < vec3<f32>(0.0);
    // The ray runs in the plane of a face of a box it meets. The CPU code multiplies 0 by infinity there and
    // enters the box or not by which axis it is, so the answer is its to give.
    var in_a_face = false;
    // The largest distance the nearest certain hit can have.
    var nearest_hit = FAR;
    // The smallest distance at which a triangle may be hit, by what a hit there would mean: the triangle faces
    // the ray (it occludes), faces away, or that cannot be told.
    var nearest_facing = FAR;
    var nearest_away = FAR;
    var nearest_unknown = FAR;

    // The tree is a binary heap, so its depth is the number of bits of its size, and the stack holds one node
    // per level and one more.
    var stack: array<u32, 65>;
    var stack_size = 0;
    stack[stack_size] = 0u;
    stack_size += 1;
    while stack_size > 0 {
        stack_size -= 1;
        let node_idx = stack[stack_size];
        let node     = nodes[node_idx];
        if node.idx == INVALID {
            continue;
        }

        // The distances at which the ray enters and leaves the box, pushed apart by their rounding errors.
        if any(along) {
            let below = origin < node.bmin;
            let above = origin > node.bmax;
            if (along.x && (below.x || above.x)) || (along.y && (below.y || above.y)) || (along.z && (below.z || above.z)) {
                continue;
            }
            let on_min = origin == node.bmin;
            let on_max = origin == node.bmax;
            if (along.x && (on_min.x || on_max.x)) || (along.y && (on_min.y || on_max.y)) || (along.z && (on_min.z || on_max.z)) {
                in_a_face = true;
            }
        }
        let t_in  = select((select(node.bmin, node.bmax, negative) - origin) * inv_dir, vec3<f32>(-FAR), along);
        let t_out = select((select(node.bmax, node.bmin, negative) - origin) * inv_dir, vec3<f32>(FAR), along);
        var enter = t_in.x;
        if t_in.y > enter { enter = t_in.y; }
        if t_in.z > enter { enter = t_in.z; }
        var leave = t_out.x;
        if t_out.y < leave { leave = t_out.y; }
        if t_out.z < leave { leave = t_out.z; }
        enter -= kappa * abs(enter);
        leave += kappa * abs(leave);
        // Beyond the nearest certain hit nothing changes the answer.
        if enter > leave || leave < 0.0 || enter > nearest_hit * (1.0 + kappa) {
            continue;
        }

        if node.idx == INNER {
            stack[stack_size] = node_idx * 2u + 2u;
            stack_size += 1;
            stack[stack_size] = node_idx * 2u + 1u;
            stack_size += 1;
            continue;
        }

        // detail::intersect_triangle() of AABBTreeIndirect.hpp, each value with its bound.
        let first  = 3u * u32(node.idx);
        let vert0  = vertices[first].xyz;
        let edge1  = vertices[first + 1u].xyz - vert0;
        let edge2  = vertices[first + 2u].xyz - vert0;
        let pvec   = cross(dir, edge2);
        let pvec_a = abs_cross(abs_dir, abs(edge2));
        let det    = dot(edge1, pvec);
        let det_e  = kappa * dot(abs(edge1), pvec_a);
        let det_a  = abs(det);
        // The ray is parallel to the triangle as the CPU code counts it: no hit.
        if det_a + det_e < EPS_BELOW {
            continue;
        }

        let side   = select(1.0f, -1.0f, det < 0.0);
        let tvec   = origin - vert0;
        let tvec_a = abs(tvec);
        let u      = side * dot(tvec, pvec);
        let u_e    = kappa * dot(tvec_a, pvec_a);
        let qvec   = cross(tvec, edge1);
        let qvec_a = abs_cross(tvec_a, abs(edge1));
        let v      = side * dot(dir, qvec);
        let v_e    = kappa * dot(abs_dir, qvec_a);
        let t      = side * dot(edge2, qvec);
        let t_e    = kappa * dot(abs(edge2), qvec_a);

        // Neither parallel for certain nor of a certain sign. The sign of det is also the side of the triangle
        // the ray comes from, and twice the bound covers the float arithmetic the CPU code decides that with.
        if det_a - det_e <= EPS_ABOVE || det_a <= 2.0 * det_e {
            // Whatever its sign, a hit needs u and v between 0 and det. A ray along the plane of the triangle
            // but off the triangle fails that by far: every sample casts such rays over its own triangle.
            if abs(u) - u_e <= det_a + det_e && abs(v) - v_e <= det_a + det_e {
                nearest_unknown = 0.0;
            }
            continue;
        }

        // Outside the triangle or behind the origin for certain.
        if u < -u_e || u - det_a > u_e + det_e || v < -v_e || u + v - det_a > u_e + v_e + det_e || t < -t_e {
            continue;
        }
        let certain  = u >= u_e && det_a - u >= u_e + det_e && v >= v_e && det_a - u - v >= u_e + v_e + det_e && t > t_e;
        let nearest  = max(t - t_e, 0.0) / (det_a + det_e) * (1.0 - kappa);
        let farthest = (t + t_e) / (det_a - det_e) * (1.0 + kappa);
        if certain && farthest < nearest_hit {
            nearest_hit = farthest;
        }
        if det > 0.0 {
            nearest_facing = min(nearest_facing, nearest);
        } else {
            nearest_away = min(nearest_away, nearest);
        }
    }

    var state: i32;
    if in_a_face {
        state = UNCERTAIN;
    } else if nearest_hit == FAR {
        // No certain hit: no hit at all when no triangle may be hit either.
        state = select(UNCERTAIN, NOT_OCCLUDED, nearest_facing == FAR && nearest_away == FAR && nearest_unknown == FAR);
    } else {
        // The CPU code may take any of the hits this close to the nearest for the first one.
        let limit   = nearest_hit * (1.0 + kappa);
        let facing  = nearest_facing <= limit;
        let away    = nearest_away <= limit;
        let unknown = nearest_unknown <= limit;
        if unknown || (facing && away) {
            state = UNCERTAIN;
        } else if facing {
            state = OCCLUDED;
        } else {
            state = NOT_OCCLUDED;
        }
    }
    states[ray] = state;
}
)wgsl";

} // namespace Slic3r::Compute
