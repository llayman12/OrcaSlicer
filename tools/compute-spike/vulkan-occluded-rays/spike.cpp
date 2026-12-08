// Spike: can a Vulkan compute shader give the answers of the seam placer's occlusion ray cast, ray for ray?
//
// For each mesh this builds the query the seam placer builds (its tree, its samples, its ray directions),
// runs the CPU code of libslic3r on it, runs compute shaders on the same rays and compares the answers.
// See README.md beside this file. Not part of OrcaSlicer's build.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <igl/Hit.h>
#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>
#include <vulkan/vulkan.h>

#include "libslic3r/AABBTreeIndirect.hpp"
#include "libslic3r/Compute/Backend.hpp"
#include "libslic3r/Compute/OccludedRays.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/TriangleSetSampling.hpp"

// Built with wgpu-native (WGPU_DIR of build.sh), the single-precision shader also runs through wgpu, and so
// does the backend of libslic3r that is built on it.
#ifdef SPIKE_WGPU
#include "../wgpu-occluded-rays/wgpu_runner.hpp"
#include "libslic3r/Compute/OccludedRaysWgsl.hpp"
#include "libslic3r/Compute/WgpuBackend.hpp"
#else
class WgpuRunner;
#endif

using namespace Slic3r;

namespace {

using Tree = AABBTreeIndirect::Tree<3, float>;

double seconds_since(std::chrono::steady_clock::time_point start)
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

// ---------------------------------------------------------------------------------------------------------
// Meshes

// A sphere of 30 mm with bumps and dents, so that parts of it hide other parts. Closed, normals outward.
indexed_triangle_set make_blob(size_t triangle_target)
{
    const int    rings    = std::max(3, int(std::lround(std::sqrt(double(triangle_target) / 4.))));
    const int    segments = 2 * rings;
    const double pi       = 3.14159265358979323846;
    auto vertex = [pi, rings, segments](int ring, int segment) {
        const double theta  = pi * ring / rings;
        const double phi    = 2. * pi * segment / segments;
        const double radius = 30. * (1. + 0.18 * std::sin(3. * theta) * std::sin(4. * phi)
                                     + 0.07 * std::sin(9. * phi + 2. * theta) * std::sin(theta));
        return stl_vertex(float(radius * std::sin(theta) * std::cos(phi)), float(radius * std::sin(theta) * std::sin(phi)),
                          float(radius * std::cos(theta) + 40.));
    };

    indexed_triangle_set mesh;
    mesh.vertices.push_back(vertex(0, 0));
    for (int ring = 1; ring < rings; ++ring)
        for (int segment = 0; segment < segments; ++segment)
            mesh.vertices.push_back(vertex(ring, segment));
    mesh.vertices.push_back(vertex(rings, 0));

    auto at = [segments](int ring, int segment) { return 1 + (ring - 1) * segments + segment % segments; };
    const int top = 0, bottom = int(mesh.vertices.size()) - 1;
    for (int segment = 0; segment < segments; ++segment) {
        mesh.indices.emplace_back(top, at(1, segment), at(1, segment + 1));
        mesh.indices.emplace_back(bottom, at(rings - 1, segment + 1), at(rings - 1, segment));
    }
    for (int ring = 1; ring + 1 < rings; ++ring)
        for (int segment = 0; segment < segments; ++segment) {
            mesh.indices.emplace_back(at(ring, segment), at(ring + 1, segment), at(ring + 1, segment + 1));
            mesh.indices.emplace_back(at(ring, segment), at(ring + 1, segment + 1), at(ring, segment + 1));
        }
    return mesh;
}

void add_box(indexed_triangle_set &mesh, const Vec3f &corner, const Vec3f &size)
{
    const int   first = int(mesh.vertices.size());
    const float x = size.x(), y = size.y(), z = size.z();
    // The vertices and faces of its_make_cube().
    for (const Vec3f &v : { Vec3f(x, y, 0), Vec3f(x, 0, 0), Vec3f(0, 0, 0), Vec3f(0, y, 0), Vec3f(x, y, z), Vec3f(0, y, z),
                            Vec3f(0, 0, z), Vec3f(x, 0, z) })
        mesh.vertices.emplace_back(v + corner);
    const int faces[12][3] = { { 0, 1, 2 }, { 0, 2, 3 }, { 4, 5, 6 }, { 4, 6, 7 }, { 0, 4, 7 }, { 0, 7, 1 },
                               { 1, 7, 6 }, { 1, 6, 2 }, { 2, 6, 5 }, { 2, 5, 3 }, { 4, 0, 3 }, { 4, 3, 5 } };
    for (const auto &face : faces)
        mesh.indices.emplace_back(first + face[0], first + face[1], first + face[2]);
}

// A cube under a plate that overhangs it: large triangles whose edges run along the axes.
indexed_triangle_set make_boxes()
{
    indexed_triangle_set mesh;
    add_box(mesh, Vec3f(0, 0, 0), Vec3f(20, 20, 20));
    add_box(mesh, Vec3f(10, -5, 30), Vec3f(40, 30, 5));
    return mesh;
}

indexed_triangle_set load_obj(const std::string &path)
{
    std::ifstream in(path);
    if (! in)
        throw std::runtime_error("cannot open " + path);
    indexed_triangle_set mesh;
    std::string          line;
    while (std::getline(in, line)) {
        std::istringstream fields(line);
        std::string        kind;
        fields >> kind;
        if (kind == "v") {
            float x, y, z;
            fields >> x >> y >> z;
            mesh.vertices.emplace_back(x, y, z);
        } else if (kind == "f") {
            std::vector<int> corners;
            std::string      corner;
            while (fields >> corner) {
                const int index = std::stoi(corner.substr(0, corner.find('/')));
                corners.push_back(index > 0 ? index - 1 : int(mesh.vertices.size()) + index);
            }
            for (size_t i = 2; i < corners.size(); ++i)
                mesh.indices.emplace_back(corners[0], corners[i - 1], corners[i]);
        }
    }
    if (mesh.indices.empty())
        throw std::runtime_error("no faces in " + path);
    return mesh;
}

indexed_triangle_set make_mesh(const std::string &spec)
{
    if (spec.rfind("blob:", 0) == 0)
        return make_blob(std::stoul(spec.substr(5)));
    if (spec == "boxes")
        return make_boxes();
    if (spec.rfind("obj:", 0) == 0)
        return load_obj(spec.substr(4));
    throw std::runtime_error("unknown mesh " + spec + " (blob:<triangles>, boxes, obj:<path>)");
}

// ---------------------------------------------------------------------------------------------------------
// Rays

// The directions SeamPlacerImpl::raycast_visibility() casts from every sample, relative to the sample's normal.
std::vector<Vec3f> seam_placer_directions()
{
    const size_t       sqr_rays_per_sample_point = 5; // SeamPlacer::sqr_rays_per_sample_point
    const float        step_size                 = 1.0f / sqr_rays_per_sample_point;
    std::vector<Vec3f> directions(sqr_rays_per_sample_point * sqr_rays_per_sample_point);
    for (size_t x_idx = 0; x_idx < sqr_rays_per_sample_point; ++x_idx) {
        const float sample_x = x_idx * step_size + step_size / 2.0;
        for (size_t y_idx = 0; y_idx < sqr_rays_per_sample_point; ++y_idx) {
            const float sample_y = y_idx * step_size + step_size / 2.0;
            const float term1    = 2.0f * float(PI) * sample_x;
            const float term2    = 2.0f * std::sqrt(sample_y - sample_y * sample_y);
            directions[x_idx * sqr_rays_per_sample_point + y_idx] = { std::cos(term1) * term2, std::sin(term1) * term2,
                                                                        std::abs(1.0f - 2.0f * sample_y) };
        }
    }
    return directions;
}

// The frame of Compute/OccludedRays.cpp, which turns a direction relative to a normal into a direction in space.
class Frame
{
public:
    void set_from_z(const Vec3f &z)
    {
        mZ         = z.normalized();
        Vec3f tmpZ = mZ;
        Vec3f tmpX = (std::abs(tmpZ.x()) > 0.99f) ? Vec3f(0, 1, 0) : Vec3f(1, 0, 0);
        mY         = (tmpZ.cross(tmpX)).normalized();
        mX         = mY.cross(tmpZ);
    }
    Vec3f to_world(const Vec3f &a) const { return a.x() * mX + a.y() * mY + a.z() * mZ; }

private:
    Vec3f mX, mY, mZ;
};

// Origin and direction per ray, as floats: the values the CPU code widens to double before it casts.
struct Rays
{
    std::vector<Vec3f> origins;
    std::vector<Vec3f> directions;
    size_t             size() const { return origins.size(); }
};

// The rays Compute::count_occluded_rays() casts for a mesh without negative volumes: for sample s and
// direction d, ray s * directions.size() + d.
Rays rays_of_samples(const TriangleSetSamples &samples, const std::vector<Vec3f> &directions)
{
    Rays rays;
    rays.origins.reserve(samples.positions.size() * directions.size());
    rays.directions.reserve(samples.positions.size() * directions.size());
    for (size_t s_idx = 0; s_idx < samples.positions.size(); ++s_idx) {
        const Vec3f &center = samples.positions[s_idx];
        const Vec3f &normal = samples.normals[s_idx];
        Frame        f;
        f.set_from_z(normal);
        for (const Vec3f &dir : directions) {
            rays.origins.emplace_back(center + normal * 0.01f);
            rays.directions.emplace_back(f.to_world(dir));
        }
    }
    return rays;
}

// Rays that pass through a vertex or the middle of an edge of the mesh, as nearly as floats allow. These are
// the rays whose answer depends on the last bit of the arithmetic: two or more triangles are hit at the same
// distance, or one is hit and its neighbour missed by a rounding error.
Rays rays_at_vertices_and_edges(const indexed_triangle_set &mesh, size_t count)
{
    std::mt19937                          engine{ 20261207 };
    std::uniform_real_distribution<float> unit(-1.f, 1.f);
    Rays                                  rays;
    while (rays.size() < count) {
        const stl_triangle_vertex_indices &face   = mesh.indices[engine() % mesh.indices.size()];
        const int                          corner = int(engine() % 3);
        const Vec3f                       &a      = mesh.vertices[face[corner]];
        const Vec3f                       &b      = mesh.vertices[face[(corner + 1) % 3]];
        const Vec3f                        target = engine() % 2 == 0 ? a : Vec3f(0.5f * (a + b));
        const Vec3f                        normal = its_face_normal(mesh, face);
        // From outside the surface, up to 60 degrees off the normal.
        // Drawn one statement at a time: compilers differ in the order they evaluate function arguments.
        const float z = unit(engine);
        const float y = unit(engine);
        const float x = unit(engine);
        const Vec3f offset = normal + 0.9f * Vec3f(x, y, z);
        if (offset.dot(normal) <= 0.1f)
            continue;
        const Vec3f origin = target + (1.f + 4.f * std::abs(unit(engine))) * offset;
        rays.origins.emplace_back(origin);
        rays.directions.emplace_back(target - origin);
    }
    return rays;
}

// ---------------------------------------------------------------------------------------------------------
// The CPU code

// The triangle each ray reaches first, -1 for none.
std::vector<int> cpu_first_hits(const indexed_triangle_set &mesh, const Tree &tree, const Rays &rays)
{
    std::vector<int> hits(rays.size());
    tbb::parallel_for(tbb::blocked_range<size_t>(0, rays.size()), [&](const tbb::blocked_range<size_t> &range) {
        for (size_t ray = range.begin(); ray < range.end(); ++ray) {
            igl::Hit<float> hit;
            const Vec3d     origin = rays.origins[ray].cast<double>();
            const Vec3d     dir    = rays.directions[ray].cast<double>();
            hits[ray] = AABBTreeIndirect::intersect_ray_first_hit(mesh.vertices, mesh.indices, tree, origin, dir, hit) ? hit.id : -1;
        }
    });
    return hits;
}

// The steps of first_hit_f64.comp in C++, one operation per statement as the shader has them. When this agrees
// with intersect_ray_first_hit() and the shader does not, the device computes something else than IEEE 754
// doubles, operation by operation; when this disagrees too, the shader's steps are not the CPU code's.
namespace port {

double dot3(const double a[3], const double b[3])
{
    const double xy = a[0] * b[0] + a[1] * b[1];
    return xy + a[2] * b[2];
}

void cross3(const double a[3], const double b[3], double r[3])
{
    r[0] = a[1] * b[2] - a[2] * b[1];
    r[1] = a[2] * b[0] - a[0] * b[2];
    r[2] = a[0] * b[1] - a[1] * b[0];
}

bool intersect_triangle(const double orig[3], const double dir[3], const double vert0[3], const double vert1[3],
                        const double vert2[3], double eps, double &t)
{
    double edge1[3], edge2[3], pvec[3], qvec[3], tvec[3];
    for (int i = 0; i < 3; ++i) {
        edge1[i] = vert1[i] - vert0[i];
        edge2[i] = vert2[i] - vert0[i];
    }
    cross3(dir, edge2, pvec);
    const double det = dot3(edge1, pvec);
    if (det > eps) {
        for (int i = 0; i < 3; ++i)
            tvec[i] = orig[i] - vert0[i];
        const double u = dot3(tvec, pvec);
        if (u < 0.0 || u > det)
            return false;
        cross3(tvec, edge1, qvec);
        const double v = dot3(dir, qvec);
        if (v < 0.0 || u + v > det)
            return false;
    } else if (det < - eps) {
        for (int i = 0; i < 3; ++i)
            tvec[i] = orig[i] - vert0[i];
        const double u = dot3(tvec, pvec);
        if (u > 0.0 || u < det)
            return false;
        cross3(tvec, edge1, qvec);
        const double v = dot3(dir, qvec);
        if (v > 0.0 || u + v < det)
            return false;
    } else
        return false;
    const double inv_det = 1.0 / det;
    t = dot3(edge2, qvec) * inv_det;
    return true;
}

int first_hit(const indexed_triangle_set &mesh, const Tree &tree, const Vec3f &origin_f, const Vec3f &dir_f)
{
    const double origin[3]  = { origin_f.x(), origin_f.y(), origin_f.z() };
    const double dir[3]     = { dir_f.x(), dir_f.y(), dir_f.z() };
    const Vec3d  inverse    = Vec3d(dir_f.cast<double>().cwiseInverse());
    const double inv_dir[3] = { inverse.x(), inverse.y(), inverse.z() };
    double       min_t      = std::numeric_limits<double>::infinity();
    int          found      = -1;
    size_t       stack[65];
    int          stack_size = 0;
    stack[stack_size ++] = 0;
    while (stack_size > 0) {
        const size_t node_idx = stack[-- stack_size];
        const auto  &node     = tree.nodes()[node_idx];
        double       t0[3], t1[3];
        for (int i = 0; i < 3; ++i) {
            const bool neg = inv_dir[i] < 0.0;
            t0[i] = (double(neg ? node.bbox.max()[i] : node.bbox.min()[i]) - origin[i]) * inv_dir[i];
            t1[i] = (double(neg ? node.bbox.min()[i] : node.bbox.max()[i]) - origin[i]) * inv_dir[i];
        }
        const double txy_min = t0[1] > t0[0] ? t0[1] : t0[0];
        const double txy_max = t1[1] < t1[0] ? t1[1] : t1[0];
        const double tmin    = t0[2] > txy_min ? t0[2] : txy_min;
        const double tmax    = t1[2] < txy_max ? t1[2] : txy_max;
        if (! (tmin <= tmax && tmin < min_t && tmax > 0.0))
            continue;
        if (node.is_leaf()) {
            double vert[3][3];
            for (int corner = 0; corner < 3; ++corner)
                for (int i = 0; i < 3; ++i)
                    vert[corner][i] = mesh.vertices[mesh.indices[node.idx][corner]][i];
            double t;
            if (intersect_triangle(origin, dir, vert[0], vert[1], vert[2], 0.000001, t) && t > 0.0) {
                const double t_kept = double(float(t));
                if (t_kept < min_t || node_idx == 0) {
                    found = int(node.idx);
                    min_t = t_kept;
                }
            }
        } else {
            stack[stack_size ++] = node_idx * 2 + 2;
            stack[stack_size ++] = node_idx * 2 + 1;
        }
    }
    return found;
}

} // namespace port

// Whether the mesh occludes a ray whose first hit is the given triangle: it does when that triangle faces the
// ray. The test of Compute::count_occluded_rays().
bool occluded(const indexed_triangle_set &mesh, int hit, const Vec3f &dir)
{
    return hit >= 0 && its_face_normal(mesh, hit).dot(dir) <= 0;
}

// ---------------------------------------------------------------------------------------------------------
// Vulkan

void check(VkResult result, const char *what)
{
    if (result != VK_SUCCESS)
        throw std::runtime_error(std::string(what) + " failed with VkResult " + std::to_string(int(result)));
}

struct Buffer
{
    VkBuffer       buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize   size   = 0;
    void          *mapped = nullptr;
};

struct Gpu
{
    VkInstance                       instance = VK_NULL_HANDLE;
    VkPhysicalDevice                 physical = VK_NULL_HANDLE;
    VkDevice                         device   = VK_NULL_HANDLE;
    uint32_t                         queue_family = 0;
    VkQueue                          queue    = VK_NULL_HANDLE;
    VkCommandPool                    pool     = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties       properties{};
    VkPhysicalDeviceFeatures         features{};
    VkPhysicalDeviceMemoryProperties memory{};
    std::vector<Buffer>              buffers;

    // Picks the first device whose name holds `wanted`, or the first device when `wanted` is empty.
    explicit Gpu(const std::string &wanted)
    {
        VkApplicationInfo app{ VK_STRUCTURE_TYPE_APPLICATION_INFO };
        app.pApplicationName = "occluded-rays-spike";
        app.apiVersion       = VK_API_VERSION_1_1;
        VkInstanceCreateInfo instance_info{ VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
        instance_info.pApplicationInfo = &app;
        // MoltenVK, Vulkan on top of Metal, is a "portability" driver: the loader lists it only on request.
        uint32_t extension_count = 0;
        check(vkEnumerateInstanceExtensionProperties(nullptr, &extension_count, nullptr), "vkEnumerateInstanceExtensionProperties");
        std::vector<VkExtensionProperties> extensions(extension_count);
        check(vkEnumerateInstanceExtensionProperties(nullptr, &extension_count, extensions.data()),
              "vkEnumerateInstanceExtensionProperties");
        std::vector<const char *> instance_extensions;
        for (const VkExtensionProperties &extension : extensions)
            if (std::strcmp(extension.extensionName, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME) == 0) {
                instance_extensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
                instance_info.flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
            }
        instance_info.enabledExtensionCount   = uint32_t(instance_extensions.size());
        instance_info.ppEnabledExtensionNames = instance_extensions.data();
        check(vkCreateInstance(&instance_info, nullptr, &instance), "vkCreateInstance");

        uint32_t count = 0;
        check(vkEnumeratePhysicalDevices(instance, &count, nullptr), "vkEnumeratePhysicalDevices");
        std::vector<VkPhysicalDevice> devices(count);
        check(vkEnumeratePhysicalDevices(instance, &count, devices.data()), "vkEnumeratePhysicalDevices");
        for (VkPhysicalDevice device : devices) {
            VkPhysicalDeviceProperties device_properties;
            VkPhysicalDeviceFeatures   device_features;
            vkGetPhysicalDeviceProperties(device, &device_properties);
            vkGetPhysicalDeviceFeatures(device, &device_features);
            std::printf("device: %s, Vulkan %u.%u.%u, 64-bit floats in shaders: %s\n", device_properties.deviceName,
                        VK_VERSION_MAJOR(device_properties.apiVersion), VK_VERSION_MINOR(device_properties.apiVersion),
                        VK_VERSION_PATCH(device_properties.apiVersion), device_features.shaderFloat64 ? "yes" : "no");
            if (physical == VK_NULL_HANDLE && std::string(device_properties.deviceName).find(wanted) != std::string::npos) {
                physical   = device;
                properties = device_properties;
                features   = device_features;
            }
        }
        if (physical == VK_NULL_HANDLE)
            throw std::runtime_error(wanted.empty() ? "no Vulkan device" : "no Vulkan device named like " + wanted);
        std::printf("using:  %s\n", properties.deviceName);
        vkGetPhysicalDeviceMemoryProperties(physical, &memory);

        uint32_t family_count = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &family_count, nullptr);
        std::vector<VkQueueFamilyProperties> families(family_count);
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &family_count, families.data());
        queue_family = family_count;
        for (uint32_t family = 0; family < family_count && queue_family == family_count; ++family)
            if (families[family].queueFlags & VK_QUEUE_COMPUTE_BIT)
                queue_family = family;
        if (queue_family == family_count)
            throw std::runtime_error("the device has no compute queue");

        const float             priority = 1.f;
        VkDeviceQueueCreateInfo queue_info{ VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
        queue_info.queueFamilyIndex = queue_family;
        queue_info.queueCount       = 1;
        queue_info.pQueuePriorities = &priority;
        VkPhysicalDeviceFeatures enabled{};
        enabled.shaderFloat64 = features.shaderFloat64;
        // A portability driver wants this extension enabled when it has it.
        check(vkEnumerateDeviceExtensionProperties(physical, nullptr, &extension_count, nullptr), "vkEnumerateDeviceExtensionProperties");
        extensions.resize(extension_count);
        check(vkEnumerateDeviceExtensionProperties(physical, nullptr, &extension_count, extensions.data()),
              "vkEnumerateDeviceExtensionProperties");
        std::vector<const char *> device_extensions;
        for (const VkExtensionProperties &extension : extensions)
            if (std::strcmp(extension.extensionName, "VK_KHR_portability_subset") == 0)
                device_extensions.push_back("VK_KHR_portability_subset");
        VkDeviceCreateInfo device_info{ VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
        device_info.queueCreateInfoCount    = 1;
        device_info.pQueueCreateInfos       = &queue_info;
        device_info.pEnabledFeatures        = &enabled;
        device_info.enabledExtensionCount   = uint32_t(device_extensions.size());
        device_info.ppEnabledExtensionNames = device_extensions.data();
        check(vkCreateDevice(physical, &device_info, nullptr, &device), "vkCreateDevice");
        vkGetDeviceQueue(device, queue_family, 0, &queue);

        VkCommandPoolCreateInfo pool_info{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
        pool_info.queueFamilyIndex = queue_family;
        check(vkCreateCommandPool(device, &pool_info, nullptr, &pool), "vkCreateCommandPool");
    }

    Gpu(const Gpu &)            = delete;
    Gpu &operator=(const Gpu &) = delete;

    ~Gpu()
    {
        if (device != VK_NULL_HANDLE) {
            release_buffers();
            vkDestroyCommandPool(device, pool, nullptr);
            vkDestroyDevice(device, nullptr);
        }
        if (instance != VK_NULL_HANDLE)
            vkDestroyInstance(instance, nullptr);
    }

    // A storage buffer the CPU can read and write, holding `bytes` of `data` (zeros when null). Lives until
    // release_buffers().
    Buffer make_buffer(const void *data, size_t bytes)
    {
        Buffer             result;
        VkBufferCreateInfo buffer_info{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        result.size             = std::max<VkDeviceSize>(bytes, 16);
        buffer_info.size        = result.size;
        buffer_info.usage       = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        buffer_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        check(vkCreateBuffer(device, &buffer_info, nullptr, &result.buffer), "vkCreateBuffer");

        VkMemoryRequirements requirements;
        vkGetBufferMemoryRequirements(device, result.buffer, &requirements);
        const VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        uint32_t                    type   = memory.memoryTypeCount;
        for (uint32_t i = 0; i < memory.memoryTypeCount && type == memory.memoryTypeCount; ++i)
            if ((requirements.memoryTypeBits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & wanted) == wanted)
                type = i;
        if (type == memory.memoryTypeCount)
            throw std::runtime_error("no memory the CPU can map");
        VkMemoryAllocateInfo allocation{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        allocation.allocationSize  = requirements.size;
        allocation.memoryTypeIndex = type;
        check(vkAllocateMemory(device, &allocation, nullptr, &result.memory), "vkAllocateMemory");
        check(vkBindBufferMemory(device, result.buffer, result.memory, 0), "vkBindBufferMemory");
        check(vkMapMemory(device, result.memory, 0, VK_WHOLE_SIZE, 0, &result.mapped), "vkMapMemory");
        std::memset(result.mapped, 0, size_t(result.size));
        if (data != nullptr)
            std::memcpy(result.mapped, data, bytes);
        buffers.push_back(result);
        return result;
    }

    template<typename T> Buffer make_buffer(const std::vector<T> &data) { return make_buffer(data.data(), data.size() * sizeof(T)); }

    void release_buffers()
    {
        for (const Buffer &buffer : buffers) {
            vkDestroyBuffer(device, buffer.buffer, nullptr);
            vkFreeMemory(device, buffer.memory, nullptr);
        }
        buffers.clear();
    }

    // Runs a compute shader of local size 64 over `invocations` items. The buffers are bound in order as
    // storage buffers 0, 1, ... of set 0. Returns the seconds from submitting the work to its end.
    double run(const std::vector<uint32_t> &spirv, const std::vector<Buffer> &bound, const void *push, uint32_t push_bytes,
               uint32_t invocations)
    {
        const uint32_t groups = (invocations + 63) / 64;
        if (groups > properties.limits.maxComputeWorkGroupCount[0])
            throw std::runtime_error("more work groups than the device takes in one dispatch");

        VkShaderModuleCreateInfo module_info{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
        module_info.codeSize = spirv.size() * sizeof(uint32_t);
        module_info.pCode    = spirv.data();
        VkShaderModule module;
        check(vkCreateShaderModule(device, &module_info, nullptr, &module), "vkCreateShaderModule");

        std::vector<VkDescriptorSetLayoutBinding> bindings(bound.size());
        for (uint32_t i = 0; i < bindings.size(); ++i) {
            bindings[i].binding         = i;
            bindings[i].descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            bindings[i].descriptorCount = 1;
            bindings[i].stageFlags      = VK_SHADER_STAGE_COMPUTE_BIT;
        }
        VkDescriptorSetLayoutCreateInfo set_layout_info{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        set_layout_info.bindingCount = uint32_t(bindings.size());
        set_layout_info.pBindings    = bindings.data();
        VkDescriptorSetLayout set_layout;
        check(vkCreateDescriptorSetLayout(device, &set_layout_info, nullptr, &set_layout), "vkCreateDescriptorSetLayout");

        VkPushConstantRange        push_range{ VK_SHADER_STAGE_COMPUTE_BIT, 0, push_bytes };
        VkPipelineLayoutCreateInfo layout_info{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        layout_info.setLayoutCount         = 1;
        layout_info.pSetLayouts            = &set_layout;
        layout_info.pushConstantRangeCount = 1;
        layout_info.pPushConstantRanges    = &push_range;
        VkPipelineLayout layout;
        check(vkCreatePipelineLayout(device, &layout_info, nullptr, &layout), "vkCreatePipelineLayout");

        VkComputePipelineCreateInfo pipeline_info{ VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
        pipeline_info.stage.sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        pipeline_info.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
        pipeline_info.stage.module = module;
        pipeline_info.stage.pName  = "main";
        pipeline_info.layout       = layout;
        VkPipeline pipeline;
        check(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline_info, nullptr, &pipeline), "vkCreateComputePipelines");

        VkDescriptorPoolSize       pool_size{ VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, uint32_t(bound.size()) };
        VkDescriptorPoolCreateInfo descriptor_pool_info{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
        descriptor_pool_info.maxSets       = 1;
        descriptor_pool_info.poolSizeCount = 1;
        descriptor_pool_info.pPoolSizes    = &pool_size;
        VkDescriptorPool descriptor_pool;
        check(vkCreateDescriptorPool(device, &descriptor_pool_info, nullptr, &descriptor_pool), "vkCreateDescriptorPool");
        VkDescriptorSetAllocateInfo set_info{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
        set_info.descriptorPool     = descriptor_pool;
        set_info.descriptorSetCount = 1;
        set_info.pSetLayouts        = &set_layout;
        VkDescriptorSet set;
        check(vkAllocateDescriptorSets(device, &set_info, &set), "vkAllocateDescriptorSets");

        std::vector<VkDescriptorBufferInfo> buffer_infos(bound.size());
        std::vector<VkWriteDescriptorSet>   writes(bound.size());
        for (uint32_t i = 0; i < bound.size(); ++i) {
            buffer_infos[i]           = { bound[i].buffer, 0, VK_WHOLE_SIZE };
            writes[i]                 = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
            writes[i].dstSet          = set;
            writes[i].dstBinding      = i;
            writes[i].descriptorCount = 1;
            writes[i].descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[i].pBufferInfo     = &buffer_infos[i];
        }
        vkUpdateDescriptorSets(device, uint32_t(writes.size()), writes.data(), 0, nullptr);

        VkCommandBufferAllocateInfo command_info{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        command_info.commandPool        = pool;
        command_info.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        command_info.commandBufferCount = 1;
        VkCommandBuffer commands;
        check(vkAllocateCommandBuffers(device, &command_info, &commands), "vkAllocateCommandBuffers");
        VkCommandBufferBeginInfo begin{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        check(vkBeginCommandBuffer(commands, &begin), "vkBeginCommandBuffer");
        vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(commands, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, push_bytes, push);
        vkCmdDispatch(commands, groups, 1, 1);
        check(vkEndCommandBuffer(commands), "vkEndCommandBuffer");

        const auto   start = std::chrono::steady_clock::now();
        VkSubmitInfo submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
        submit.commandBufferCount = 1;
        submit.pCommandBuffers    = &commands;
        check(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE), "vkQueueSubmit");
        check(vkQueueWaitIdle(queue), "vkQueueWaitIdle");
        const double seconds = seconds_since(start);

        vkFreeCommandBuffers(device, pool, 1, &commands);
        vkDestroyDescriptorPool(device, descriptor_pool, nullptr);
        vkDestroyPipeline(device, pipeline, nullptr);
        vkDestroyPipelineLayout(device, layout, nullptr);
        vkDestroyDescriptorSetLayout(device, set_layout, nullptr);
        vkDestroyShaderModule(device, module, nullptr);
        return seconds;
    }
};

std::vector<uint32_t> load_spirv(const std::string &path)
{
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (! in)
        throw std::runtime_error("cannot open " + path);
    std::vector<uint32_t> words(size_t(in.tellg()) / sizeof(uint32_t));
    in.seekg(0);
    in.read(reinterpret_cast<char *>(words.data()), std::streamsize(words.size() * sizeof(uint32_t)));
    return words;
}

// The layouts the shaders declare (std430).
struct GpuNode
{
    float   bmin[3];
    int32_t idx;
    float   bmax[3];
    int32_t unused;
};
struct GpuVec4
{
    float x, y, z, w;
};
struct GpuDVec4
{
    double x, y, z, w;
};

constexpr int32_t gpu_inner_node = -2;

std::vector<GpuNode> gpu_nodes(const Tree &tree)
{
    std::vector<GpuNode> nodes(tree.nodes().size());
    for (size_t i = 0; i < nodes.size(); ++i) {
        const auto &node = tree.nodes()[i];
        nodes[i] = { { node.bbox.min().x(), node.bbox.min().y(), node.bbox.min().z() },
                     node.is_inner() ? gpu_inner_node : node.is_valid() ? int32_t(node.idx) : -1,
                     { node.bbox.max().x(), node.bbox.max().y(), node.bbox.max().z() },
                     0 };
    }
    return nodes;
}

std::vector<GpuVec4> gpu_triangles(const indexed_triangle_set &mesh)
{
    std::vector<GpuVec4> vertices;
    vertices.reserve(mesh.indices.size() * 3);
    for (const stl_triangle_vertex_indices &face : mesh.indices)
        for (int corner = 0; corner < 3; ++corner) {
            const Vec3f &v = mesh.vertices[face[corner]];
            vertices.push_back({ v.x(), v.y(), v.z(), 0.f });
        }
    return vertices;
}

std::vector<GpuVec4> gpu_rays(const Rays &rays)
{
    std::vector<GpuVec4> packed;
    packed.reserve(rays.size() * 2);
    for (size_t ray = 0; ray < rays.size(); ++ray) {
        packed.push_back({ rays.origins[ray].x(), rays.origins[ray].y(), rays.origins[ray].z(), 0.f });
        packed.push_back({ rays.directions[ray].x(), rays.directions[ray].y(), rays.directions[ray].z(), 0.f });
    }
    return packed;
}

// 1 / direction as intersect_ray_first_hit() computes it.
std::vector<GpuDVec4> gpu_inverse_directions(const Rays &rays)
{
    std::vector<GpuDVec4> packed;
    packed.reserve(rays.size());
    for (const Vec3f &direction : rays.directions) {
        const Vec3d dir = direction.cast<double>();
        const Vec3d inv = Vec3d(dir.cwiseInverse());
        packed.push_back({ inv.x(), inv.y(), inv.z(), 0. });
    }
    return packed;
}

// ---------------------------------------------------------------------------------------------------------
// The comparison

struct Scene
{
    std::string          name;
    indexed_triangle_set mesh;
    Tree                 tree;
};

struct Report
{
    std::ostringstream json;
    bool               first    = true;
    bool               all_same = true;
    // Whether a first hit of the float64 mirror that is not the CPU's fails the run. It is expected where the
    // compiler fuses a multiplication and an addition of the CPU code into one operation, as it may on arm64.
    bool               mirror_has_to_agree = true;

    void add(const std::string &row)
    {
        json << (first ? "" : ",\n") << "  " << row;
        first = false;
    }
};

// FNV-1a.
uint64_t hash_bytes(const void *data, size_t bytes, uint64_t hash)
{
    const unsigned char *byte = static_cast<const unsigned char *>(data);
    for (size_t i = 0; i < bytes; ++i)
        hash = (hash ^ byte[i]) * 1099511628211ull;
    return hash;
}

// What the CPU code says of a set of rays, with a hash of the rays and one of its answers: equal hashes on two
// machines mean the same rays and the same answers there, bit for bit.
std::string cpu_row(const Scene &scene, const std::string &ray_set, const Rays &rays, const std::vector<int> &cpu_hits,
                    double cpu_seconds)
{
    uint64_t rays_hash = 14695981039346656037ull, answers_hash = rays_hash;
    size_t   occluded_rays = 0;
    for (size_t ray = 0; ray < rays.size(); ++ray) {
        rays_hash = hash_bytes(rays.origins[ray].data(), 3 * sizeof(float), rays_hash);
        rays_hash = hash_bytes(rays.directions[ray].data(), 3 * sizeof(float), rays_hash);
        const unsigned char answer = occluded(scene.mesh, cpu_hits[ray], rays.directions[ray]) ? 1 : 0;
        answers_hash   = hash_bytes(&answer, 1, answers_hash);
        occluded_rays += answer;
    }
    char hashes[96];
    std::snprintf(hashes, sizeof(hashes), "\"rays_hash\": \"%016llx\", \"answers_hash\": \"%016llx\"",
                  static_cast<unsigned long long>(rays_hash), static_cast<unsigned long long>(answers_hash));
    std::ostringstream row;
    row << "{\"mesh\": \"" << scene.name << "\", \"triangles\": " << scene.mesh.indices.size() << ", \"rays\": \"" << ray_set
        << "\", \"shader\": \"cpu\", \"ray_count\": " << rays.size() << ", \"occluded\": " << occluded_rays << ", " << hashes
        << ", \"cpu_seconds\": " << cpu_seconds << "}";
    return row.str();
}

std::string describe_ray(const Rays &rays, size_t ray)
{
    char text[256];
    std::snprintf(text, sizeof(text), "origin (%.9g, %.9g, %.9g) direction (%.9g, %.9g, %.9g)", rays.origins[ray].x(),
                  rays.origins[ray].y(), rays.origins[ray].z(), rays.directions[ray].x(), rays.directions[ray].y(),
                  rays.directions[ray].z());
    return text;
}

// The shader that mirrors the CPU code in double precision: the first hit of every ray has to be the same triangle.
void compare_first_hits(Gpu &gpu, const std::vector<uint32_t> &shader, const Scene &scene, const std::string &ray_set,
                        const Rays &rays, const std::vector<int> &cpu_hits, double cpu_seconds, Report &report)
{
    struct
    {
        double   eps;
        uint32_t ray_count;
        uint32_t zero;
    } params{ 0.000001 /* the default of intersect_ray_first_hit() */, uint32_t(rays.size()), 0 };

    const std::vector<Buffer> bound{ gpu.make_buffer(gpu_nodes(scene.tree)), gpu.make_buffer(gpu_triangles(scene.mesh)),
                                     gpu.make_buffer(gpu_rays(rays)), gpu.make_buffer(gpu_inverse_directions(rays)),
                                     gpu.make_buffer(nullptr, rays.size() * sizeof(int32_t)) };
    const double   gpu_seconds = gpu.run(shader, bound, &params, sizeof(params), uint32_t(rays.size()));
    const int32_t *gpu_hits    = static_cast<const int32_t *>(bound.back().mapped);

    size_t different = 0, hit = 0, port_different = 0, port_unlike_shader = 0;
    for (size_t ray = 0; ray < rays.size(); ++ray) {
        hit += cpu_hits[ray] >= 0;
        const int ported = port::first_hit(scene.mesh, scene.tree, rays.origins[ray], rays.directions[ray]);
        port_different     += ported != cpu_hits[ray];
        port_unlike_shader += ported != gpu_hits[ray];
        if (gpu_hits[ray] != cpu_hits[ray] && ++different <= 5)
            std::printf("    ray %zu: CPU triangle %d, shader triangle %d, port triangle %d, %s\n", ray, cpu_hits[ray], gpu_hits[ray],
                        ported, describe_ray(rays, ray).c_str());
    }
    std::printf("    the C++ port of the shader differs from the CPU code on %zu rays and from the shader on %zu\n",
                port_different, port_unlike_shader);
    gpu.release_buffers();

    std::printf("  %-22s float64 mirror: %zu rays, %zu hit a triangle, %zu differ from the CPU (CPU %.2f s, shader %.2f s)\n",
                ray_set.c_str(), rays.size(), hit, different, cpu_seconds, gpu_seconds);
    std::ostringstream row;
    row << "{\"mesh\": \"" << scene.name << "\", \"triangles\": " << scene.mesh.indices.size() << ", \"rays\": \"" << ray_set
        << "\", \"shader\": \"first_hit_f64\", \"ray_count\": " << rays.size() << ", \"rays_that_hit\": " << hit
        << ", \"different\": " << different << ", \"cpu_seconds\": " << cpu_seconds << ", \"shader_seconds\": " << gpu_seconds
        << "}";
    report.add(row.str());
    report.all_same = report.all_same && (different == 0 || ! report.mirror_has_to_agree);
}

// The states occluded_f32.comp gives a ray.
constexpr int32_t state_not_occluded = 0, state_occluded = 1, state_uncertain = 2;
// The margin the bounds of occluded_f32.comp are derived for, with a factor of two to spare. A wrong answer at
// this margin or above fails the run; smaller margins are run to show where the wrong answers start.
constexpr double  sound_margin = 16.;

struct Tally
{
    size_t uncertain = 0;
    size_t wrong     = 0;
};

// The rays a shader left to the CPU code, and the answers it gave that are not the CPU's.
Tally tally(const int32_t *states, const Scene &scene, const Rays &rays, const std::vector<int> &cpu_hits, bool print_wrong)
{
    Tally result;
    for (size_t ray = 0; ray < rays.size(); ++ray) {
        if (states[ray] == state_uncertain)
            ++result.uncertain;
        else if (states[ray] != (occluded(scene.mesh, cpu_hits[ray], rays.directions[ray]) ? state_occluded : state_not_occluded)
                 && ++result.wrong <= 3 && print_wrong)
            std::printf("    ray %zu: shader state %d, CPU triangle %d, %s\n", ray, states[ray], cpu_hits[ray],
                        describe_ray(rays, ray).c_str());
    }
    return result;
}

// The shader that answers in single precision where it is certain of the answer: how many rays does it leave to
// the CPU code, and is every answer it gives the CPU's? With `wgpu`, the same for its WGSL translation, and
// whether the two give every ray the same state. Either of `gpu` and `wgpu` may be null.
void compare_occlusion(Gpu *gpu, const std::vector<uint32_t> &shader, WgpuRunner *wgpu, const Scene &scene,
                       const std::string &ray_set, const Rays &rays, const std::vector<int> &cpu_hits,
                       const std::vector<double> &margins, Report &report)
{
    const std::vector<GpuNode> nodes     = gpu_nodes(scene.tree);
    const std::vector<GpuVec4> triangles = gpu_triangles(scene.mesh);
    const std::vector<GpuVec4> packed    = gpu_rays(rays);
    std::vector<Buffer>        bound;
    const int32_t             *states = nullptr;
    if (gpu != nullptr) {
        bound  = { gpu->make_buffer(nodes), gpu->make_buffer(triangles), gpu->make_buffer(packed),
                   gpu->make_buffer(nullptr, rays.size() * sizeof(int32_t)) };
        states = static_cast<const int32_t *>(bound.back().mapped);
    }
#ifdef SPIKE_WGPU
    std::vector<int32_t> wgsl_states;
    if (wgpu != nullptr) {
        const double upload_seconds = wgpu->set_scene(nodes.data(), nodes.size() * sizeof(GpuNode), triangles.data(),
                                                      triangles.size() * sizeof(GpuVec4), packed.data(),
                                                      packed.size() * sizeof(GpuVec4), uint32_t(rays.size()));
        std::printf("  %-22s through wgpu: tree, triangles and rays uploaded in %.3f s\n", ray_set.c_str(), upload_seconds);
        std::ostringstream row;
        row << "{\"mesh\": \"" << scene.name << "\", \"triangles\": " << scene.mesh.indices.size() << ", \"rays\": \"" << ray_set
            << "\", \"shader\": \"wgsl_upload\", \"ray_count\": " << rays.size() << ", \"upload_seconds\": " << upload_seconds
            << "}";
        report.add(row.str());
    }
#endif
    for (const double margin : margins) {
        struct
        {
            float    kappa;
            uint32_t ray_count;
        } params{ float(margin * 0x1p-24), uint32_t(rays.size()) };
        if (gpu != nullptr) {
            // No valid state, so that a ray the shader does not write shows.
            std::memset(bound.back().mapped, 0xFF, rays.size() * sizeof(int32_t));
            const double gpu_seconds = gpu->run(shader, bound, &params, sizeof(params), uint32_t(rays.size()));
            const Tally  glsl        = tally(states, scene, rays, cpu_hits, margin >= sound_margin);
            std::printf("  %-22s float32, margin %5g: %8.4f%% of the rays left to the CPU, %zu wrong answers (shader %.2f s)\n",
                        ray_set.c_str(), margin, 100. * double(glsl.uncertain) / double(rays.size()), glsl.wrong, gpu_seconds);
            std::ostringstream row;
            row << "{\"mesh\": \"" << scene.name << "\", \"triangles\": " << scene.mesh.indices.size() << ", \"rays\": \""
                << ray_set << "\", \"shader\": \"occluded_f32\", \"margin\": " << margin << ", \"ray_count\": " << rays.size()
                << ", \"uncertain\": " << glsl.uncertain << ", \"wrong\": " << glsl.wrong << ", \"shader_seconds\": "
                << gpu_seconds << "}";
            report.add(row.str());
            report.all_same = report.all_same && (glsl.wrong == 0 || margin < sound_margin);
        }

#ifdef SPIKE_WGPU
        if (wgpu == nullptr)
            continue;
        const double wgsl_seconds = wgpu->run(params.kappa, wgsl_states);
        const Tally  wgsl         = tally(wgsl_states.data(), scene, rays, cpu_hits, margin >= sound_margin);
        std::printf("  %-22s through wgpu,    %5g: %8.4f%% of the rays left to the CPU, %zu wrong answers", ray_set.c_str(), margin,
                    100. * double(wgsl.uncertain) / double(rays.size()), wgsl.wrong);
        std::ostringstream wgsl_row;
        wgsl_row << "{\"mesh\": \"" << scene.name << "\", \"triangles\": " << scene.mesh.indices.size() << ", \"rays\": \""
                 << ray_set << "\", \"shader\": \"occluded_f32_wgsl\", \"margin\": " << margin << ", \"ray_count\": " << rays.size()
                 << ", \"uncertain\": " << wgsl.uncertain << ", \"wrong\": " << wgsl.wrong;
        if (states != nullptr) {
            size_t unlike = 0;
            for (size_t ray = 0; ray < rays.size(); ++ray)
                unlike += wgsl_states[ray] != states[ray];
            std::printf(", %zu states unlike the Vulkan shader's", unlike);
            wgsl_row << ", \"unlike_vulkan\": " << unlike;
        }
        std::printf(" (shader %.3f s)\n", wgsl_seconds);
        wgsl_row << ", \"shader_seconds\": " << wgsl_seconds << "}";
        report.add(wgsl_row.str());
        report.all_same = report.all_same && (wgsl.wrong == 0 || margin < sound_margin);
#endif
    }
    if (gpu != nullptr)
        gpu->release_buffers();
}

#ifdef SPIKE_WGPU
// What the backend said of its last op.
Compute::WgpuOpStats last_backend_stats;

// The backend of libslic3r on the query of the op: every count has to be the op's. Twice, as the first op on a
// device pays for what the device sets up once.
void compare_backend(Compute::Backend &backend, const Compute::OccludedRaysQuery &query, const Scene &scene,
                     const std::vector<int> &op_counts, Report &report)
{
    const Compute::Fit fit = backend.fit(query);
    const char        *fit_name = fit == Compute::Fit::Faster ? "faster" : fit == Compute::Fit::Supported ? "supported" : "unsupported";
    for (int run = 0; run < 2; ++run) {
        std::vector<int> counts;
        last_backend_stats = {};
        const auto   start   = std::chrono::steady_clock::now();
        const bool   done    = backend.count_occluded_rays(query, counts);
        const double seconds = seconds_since(start);
        size_t       different = 0;
        if (done && counts.size() == op_counts.size())
            for (size_t sample = 0; sample < counts.size(); ++sample)
                different += counts[sample] != op_counts[sample];
        const bool same = done && counts.size() == op_counts.size() && different == 0;
        const Compute::WgpuOpStats &stats = last_backend_stats;
        std::printf("  the backend (%s): %s, %zu rays left to the CPU, %.3f s: rays and mesh laid out in %.3f, device %.3f, "
                    "counted in %.3f\n", fit_name, ! done ? "no result" : same ? "every count is the op's" : "COUNTS DIFFER",
                    stats.uncertain_rays, seconds, stats.pack_seconds, stats.device_seconds, stats.resolve_seconds);
        if (done && ! same)
            std::printf("    %zu of %zu counts differ\n", different, op_counts.size());
        std::ostringstream row;
        row << "{\"mesh\": \"" << scene.name << "\", \"triangles\": " << scene.mesh.indices.size()
            << ", \"rays\": \"seam placer\", \"shader\": \"backend\", \"run\": " << run << ", \"fit\": \"" << fit_name
            << "\", \"same\": " << (same ? "true" : "false") << ", \"different\": " << different << ", \"uncertain\": "
            << stats.uncertain_rays << ", \"seconds\": " << seconds << ", \"pack_seconds\": " << stats.pack_seconds
            << ", \"device_seconds\": " << stats.device_seconds << ", \"resolve_seconds\": " << stats.resolve_seconds << "}";
        report.add(row.str());
        report.all_same = report.all_same && same;
    }
}
#endif

// Any of `gpu`, `wgpu` and `backend` may be null: what needs it is skipped.
void run_scene(Gpu *gpu, WgpuRunner *wgpu, Compute::Backend *backend, const std::string &shader_dir, const Scene &scene,
               size_t sample_count, const std::vector<double> &margins, Report &report)
{
    std::printf("%s: %zu triangles\n", scene.name.c_str(), scene.mesh.indices.size());
    std::vector<uint32_t> first_hit_f64, occluded_f32;
    if (gpu != nullptr) {
        occluded_f32 = load_spirv(shader_dir + "/occluded_f32.spv");
        if (gpu->features.shaderFloat64)
            first_hit_f64 = load_spirv(shader_dir + "/first_hit_f64.spv");
        else
            std::printf("  the Vulkan device has no 64-bit floats in shaders: the float64 mirror is skipped\n");
    }

    // The query of the seam placer: SeamPlacer::raycasting_visibility_samples_count samples, 25 directions each.
    const TriangleSetSamples samples    = sample_its_uniform_parallel(sample_count, scene.mesh);
    const std::vector<Vec3f> directions = seam_placer_directions();
    const Rays               rays       = rays_of_samples(samples, directions);

    const Compute::OccludedRaysQuery query{ scene.mesh, scene.tree, scene.mesh.indices.size(), samples, directions };
    auto                             start      = std::chrono::steady_clock::now();
    const std::vector<int>           op_counts  = Compute::count_occluded_rays(query);
    const double                     op_seconds = seconds_since(start);

    start = std::chrono::steady_clock::now();
    const std::vector<int> cpu_hits    = cpu_first_hits(scene.mesh, scene.tree, rays);
    const double           cpu_seconds = seconds_since(start);

    // The rays above have to be the rays the op casts, or the comparison says nothing about the op.
    size_t occluded_rays = 0;
    for (size_t s_idx = 0; s_idx < samples.positions.size(); ++s_idx) {
        int count = 0;
        for (size_t d = 0; d < directions.size(); ++d) {
            const size_t ray = s_idx * directions.size() + d;
            count += occluded(scene.mesh, cpu_hits[ray], rays.directions[ray]);
        }
        if (count != op_counts[s_idx])
            throw std::runtime_error("the rays of the spike are not the rays of Compute::count_occluded_rays()");
        occluded_rays += size_t(count);
    }
    // A hash of what the op returns: two builds that print the same hash on one machine give the seam placer the
    // same counts for this mesh.
    const uint64_t counts_hash = hash_bytes(op_counts.data(), op_counts.size() * sizeof(int), 14695981039346656037ull);
    char           counts_hash_text[24];
    std::snprintf(counts_hash_text, sizeof(counts_hash_text), "%016llx", static_cast<unsigned long long>(counts_hash));
    std::printf("  the op: %zu samples, %zu rays, %zu occluded, counts %s, %.3f s on the CPU\n", samples.positions.size(),
                rays.size(), occluded_rays, counts_hash_text, op_seconds);
    {
        std::ostringstream row;
        row << "{\"mesh\": \"" << scene.name << "\", \"triangles\": " << scene.mesh.indices.size()
            << ", \"rays\": \"seam placer\", \"shader\": \"op\", \"samples\": " << op_counts.size() << ", \"counts_hash\": \""
            << counts_hash_text << "\", \"cpu_seconds\": " << op_seconds << "}";
        report.add(row.str());
    }
    // The seconds of the op, which derives the rays as well as casting them.
    report.add(cpu_row(scene, "seam placer", rays, cpu_hits, op_seconds));

#ifdef SPIKE_WGPU
    if (backend != nullptr)
        compare_backend(*backend, query, scene, op_counts, report);
#endif

    if (! first_hit_f64.empty())
        compare_first_hits(*gpu, first_hit_f64, scene, "seam placer", rays, cpu_hits, cpu_seconds, report);
    compare_occlusion(gpu, occluded_f32, wgpu, scene, "seam placer", rays, cpu_hits, margins, report);

    const Rays aimed = rays_at_vertices_and_edges(scene.mesh, rays.size() / 4);
    start = std::chrono::steady_clock::now();
    const std::vector<int> aimed_hits    = cpu_first_hits(scene.mesh, scene.tree, aimed);
    const double           aimed_seconds = seconds_since(start);
    report.add(cpu_row(scene, "at vertices and edges", aimed, aimed_hits, aimed_seconds));
    if (! first_hit_f64.empty())
        compare_first_hits(*gpu, first_hit_f64, scene, "at vertices and edges", aimed, aimed_hits, aimed_seconds, report);
    compare_occlusion(gpu, occluded_f32, wgpu, scene, "at vertices and edges", aimed, aimed_hits, margins, report);
}

} // namespace

int main(int argc, char **argv)
{
    // Line by line also into a pipe, so that a log shows how far the program got. Windows has no line buffering.
#ifdef _WIN32
    std::setvbuf(stdout, nullptr, _IONBF, 0);
#else
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
#endif
    std::string              shader_dir = ".", device, json_path;
    // "required", "optional" (go on without a Vulkan device) or "off".
    std::string              vulkan = "required";
    bool                     mirror_has_to_agree = true;
    // Whether libslic3r's backend runs as well, in a build with wgpu.
    bool                     with_backend = true;
    // The backend of wgpu that belongs to the system.
#if defined(__APPLE__)
    std::string wgpu_backend = "metal";
#elif defined(_WIN32)
    std::string wgpu_backend = "dx12";
#else
    std::string wgpu_backend = "vulkan";
#endif
    std::vector<std::string> meshes;
    size_t                   sample_count = 30000; // SeamPlacer::raycasting_visibility_samples_count
    std::vector<double>      margins{ 0., 1., 4., 16., 64., 256. };
    for (int i = 1; i < argc; ++i) {
        const std::string arg  = argv[i];
        auto              next = [&]() -> std::string {
            if (i + 1 >= argc)
                throw std::runtime_error(arg + " needs a value");
            return argv[++i];
        };
        try {
            if (arg == "--shaders")
                shader_dir = next();
            else if (arg == "--mesh")
                meshes.push_back(next());
            else if (arg == "--samples")
                sample_count = std::stoul(next());
            else if (arg == "--device")
                device = next();
            else if (arg == "--margins") {
                margins.clear();
                std::istringstream list(next());
                for (std::string margin; std::getline(list, margin, ',');)
                    margins.push_back(std::stod(margin));
            }
            else if (arg == "--json")
                json_path = next();
            else if (arg == "--vulkan") {
                vulkan = next();
                if (vulkan != "required" && vulkan != "optional" && vulkan != "off")
                    throw std::runtime_error("--vulkan takes required, optional or off");
            }
            else if (arg == "--wgpu-backend")
                wgpu_backend = next();
            else if (arg == "--backend") {
                const std::string backend = next();
                if (backend != "on" && backend != "off")
                    throw std::runtime_error("--backend takes on or off");
                with_backend = backend == "on";
            }
            else if (arg == "--mirror") {
                const std::string mirror = next();
                if (mirror != "required" && mirror != "report")
                    throw std::runtime_error("--mirror takes required or report");
                mirror_has_to_agree = mirror == "required";
            }
            else
                throw std::runtime_error("unknown argument " + arg);
        } catch (const std::exception &error) {
            std::fprintf(stderr, "error: %s\nusage: spike [--shaders DIR] [--mesh blob:<triangles>|boxes|obj:<path>]... "
                                 "[--samples N] [--margins M,M,...] [--device NAME] [--json FILE] [--vulkan required|optional|off] "
                                 "[--wgpu-backend vulkan|metal|dx12|dx12-dxc] [--backend on|off] [--mirror required|report]\n",
                         error.what());
            return 2;
        }
    }
    if (meshes.empty())
        meshes = { "blob:16000", "boxes" };

    try {
        std::unique_ptr<Gpu> gpu;
        try {
            if (vulkan != "off")
                gpu = std::make_unique<Gpu>(device);
        } catch (const std::exception &error) {
            if (vulkan == "required")
                throw;
            std::printf("Vulkan: %s. The Vulkan shaders are skipped.\n", error.what());
        }
        WgpuRunner                       *wgpu = nullptr;
        std::string                       wgpu_description, backend_description;
        std::shared_ptr<Compute::Backend> backend;
#ifdef SPIKE_WGPU
        // The shader of libslic3r's backend, so that what is compared here is what the backend runs.
        WgpuRunner wgpu_runner(wgpu_backend, device, Compute::occluded_rays_wgsl);
        wgpu             = &wgpu_runner;
        wgpu_description = wgpu_runner.description();
        if (with_backend) {
            // The backend itself, on the API it picks for this system. A software device is all a runner has.
            Compute::WgpuBackendOptions options;
            options.allow_software_device = true;
            options.device_name           = device;
            options.timeout_seconds       = 300.;
            options.log   = [](const std::string &line) { std::fprintf(stderr, "%s\n", line.c_str()); };
            options.stats = [](const Compute::WgpuOpStats &stats) { last_backend_stats = stats; };
            std::string why_not;
            const auto  start = std::chrono::steady_clock::now();
            backend = Compute::make_wgpu_backend(options, why_not);
            if (backend == nullptr)
                throw std::runtime_error("no backend: " + why_not);
            backend_description = backend->name();
            std::printf("backend:      %s, made in %.3f s\n", backend_description.c_str(), seconds_since(start));
        }
#endif
        if (gpu == nullptr && wgpu == nullptr)
            throw std::runtime_error("no Vulkan device and no wgpu: nothing to run");
        Report report;
        report.mirror_has_to_agree = mirror_has_to_agree;
        for (const std::string &spec : meshes) {
            Scene scene{ spec, make_mesh(spec), {} };
            scene.tree = AABBTreeIndirect::build_aabb_tree_over_indexed_triangle_set(scene.mesh.vertices, scene.mesh.indices);
            run_scene(gpu.get(), wgpu, backend.get(), shader_dir, scene, sample_count, margins, report);
        }
        if (! json_path.empty()) {
            std::ofstream out(json_path);
            out << "{\"device\": \"" << (gpu != nullptr ? gpu->properties.deviceName : "") << "\", \"wgpu\": \"" << wgpu_description
                << "\", \"backend\": \"" << backend_description << "\", \"results\": [\n" << report.json.str() << "\n]}\n";
        }
        std::printf("%s\n", report.all_same ? "Every answer the shaders have to get right equals the CPU's." :
                                                "Some shader answers differ from the CPU's.");
        return report.all_same ? 0 : 1;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "error: %s\n", error.what());
        return 2;
    }
}
