// Whether the mesh occludes each ray, in single precision, for the rays where single precision can tell.
//
// This is ../vulkan-occluded-rays/occluded_f32.comp in WGSL, statement for statement; the comments there say
// what each step is for. What WGSL changes:
//  - the parameters are a uniform buffer, as WGSL has no push constants;
//  - the states are a read_write buffer, as WGSL has no write-only one;
//  - select(a, b, condition) stands for mix(a, b, condition) and for condition ? b : a.

struct Node {
    bmin: vec3<f32>,
    // The triangle of a leaf, INNER for an inner node.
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

const INNER: i32 = -2;

const NOT_OCCLUDED: i32 = 0;
const OCCLUDED: i32     = 1;
const UNCERTAIN: i32    = 2;

const EPS_BELOW: f32 = 0.999999e-6;
const EPS_ABOVE: f32 = 1.000001e-6;

const FAR: f32  = 1e30;
const TINY: f32 = 1e-20;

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
    let along   = dir == vec3<f32>(0.0);
    if all(along) || any((abs_dir < vec3<f32>(TINY)) != along) {
        states[ray] = UNCERTAIN;
        return;
    }
    let inv_dir  = 1.0 / select(dir, vec3<f32>(1.0), along);
    let negative = dir < vec3<f32>(0.0);
    var in_a_face = false;
    var nearest_hit = FAR;
    var nearest_facing = FAR;
    var nearest_away = FAR;
    var nearest_unknown = FAR;

    var stack: array<u32, 65>;
    var stack_size = 0;
    stack[stack_size] = 0u;
    stack_size += 1;
    while stack_size > 0 {
        stack_size -= 1;
        let node_idx = stack[stack_size];
        let node     = nodes[node_idx];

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

        let first  = 3u * u32(node.idx);
        let vert0  = vertices[first].xyz;
        let edge1  = vertices[first + 1u].xyz - vert0;
        let edge2  = vertices[first + 2u].xyz - vert0;
        let pvec   = cross(dir, edge2);
        let pvec_a = abs_cross(abs_dir, abs(edge2));
        let det    = dot(edge1, pvec);
        let det_e  = kappa * dot(abs(edge1), pvec_a);
        let det_a  = abs(det);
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

        if det_a - det_e <= EPS_ABOVE || det_a <= 2.0 * det_e {
            if abs(u) - u_e <= det_a + det_e && abs(v) - v_e <= det_a + det_e {
                nearest_unknown = 0.0;
            }
            continue;
        }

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
        state = select(UNCERTAIN, NOT_OCCLUDED, nearest_facing == FAR && nearest_away == FAR && nearest_unknown == FAR);
    } else {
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
