#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/catch_message.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <exception>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <admesh/stl.h>

#include "libslic3r/AABBTreeIndirect.hpp"
#include "libslic3r/Compute/Backend.hpp"
#include "libslic3r/Compute/Dispatcher.hpp"
#include "libslic3r/Compute/OccludedRays.hpp"
#ifdef ORCA_GPU_COMPUTE
#include "libslic3r/Compute/Setup.hpp"
#include "libslic3r/Compute/WgpuBackend.hpp"
#endif
#include "libslic3r/Point.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/TriangleSetSampling.hpp"

using namespace Slic3r;

namespace {

// A closed box with outward normals, 10 mm on each side, with its lowest corner at the given point.
indexed_triangle_set box_at(const Vec3f &corner)
{
    indexed_triangle_set box = its_make_cube(10., 10., 10.);
    for (stl_vertex &vertex : box.vertices)
        vertex += corner;
    return box;
}

// The box every test casts rays at. It spans 0 to 10 in X and Y and 10 to 20 in Z.
indexed_triangle_set raised_box() { return box_at(Vec3f(0.f, 0.f, 10.f)); }

void add_sample(TriangleSetSamples &samples, const Vec3f &position, const Vec3f &normal, size_t triangle_index = 0)
{
    samples.positions.push_back(position);
    samples.normals.push_back(normal);
    samples.triangle_indices.push_back(triangle_index);
}

// One ray per sample, along the sample's normal.
const std::vector<Vec3f> along_normal{ Vec3f(0.f, 0.f, 1.f) };
const Vec3f              up(0.f, 0.f, 1.f);

std::vector<int> count_on_cpu(const indexed_triangle_set &mesh, size_t negative_volumes_start_index,
                              const TriangleSetSamples &samples, const std::vector<Vec3f> &directions)
{
    const auto tree = AABBTreeIndirect::build_aabb_tree_over_indexed_triangle_set(mesh.vertices, mesh.indices);
    return Compute::count_occluded_rays({ mesh, tree, negative_volumes_start_index, samples, directions });
}

// The raised box and one sample under it, whose one ray the box occludes: the CPU counts 1.
struct SampleUnderBox
{
    indexed_triangle_set             mesh = raised_box();
    AABBTreeIndirect::Tree<3, float> tree = AABBTreeIndirect::build_aabb_tree_over_indexed_triangle_set(mesh.vertices, mesh.indices);
    TriangleSetSamples               samples;

    SampleUnderBox() { add_sample(samples, Vec3f(3.f, 6.f, 0.f), up); }

    std::vector<int> count(Compute::Dispatcher &dispatcher) const
    {
        return dispatcher.count_occluded_rays({ mesh, tree, mesh.indices.size(), samples, along_normal });
    }
};

// A backend that answers every sample with a count the CPU cannot give for one ray, or fails.
class FakeBackend : public Compute::Backend
{
public:
    enum class Mode { Answers, ReturnsFalse, Throws, AnswersTooManySamples };
    static constexpr int its_count = 7;

    Mode         mode  = Mode::Answers;
    Compute::Fit its_fit = Compute::Fit::Faster;
    int          calls = 0;

    std::string  name() const override { return "fake backend"; }
    Compute::Fit fit(const Compute::OccludedRaysQuery &) const override { return its_fit; }
    bool        count_occluded_rays(const Compute::OccludedRaysQuery &query, std::vector<int> &counts) override
    {
        ++calls;
        if (mode == Mode::ReturnsFalse)
            return false;
        if (mode == Mode::Throws)
            throw std::runtime_error("the device is lost");
        counts.assign(query.samples.positions.size() + (mode == Mode::AnswersTooManySamples ? 1 : 0), its_count);
        return true;
    }
};

} // namespace

TEST_CASE("A ray that reaches no triangle is not occluded", "[Compute]")
{
    TriangleSetSamples samples;
    add_sample(samples, Vec3f(3.f, 6.f, 25.f), up); // above the box

    CHECK(count_on_cpu(raised_box(), raised_box().indices.size(), samples, along_normal) == std::vector<int>{ 0 });
}

TEST_CASE("A ray is occluded by a triangle that faces it and not by one that faces away", "[Compute]")
{
    TriangleSetSamples samples;
    add_sample(samples, Vec3f(3.f, 6.f, 0.f), up);  // under the box: the ray reaches its bottom from outside
    add_sample(samples, Vec3f(3.f, 6.f, 15.f), up); // in the box: the ray reaches its top from inside

    CHECK(count_on_cpu(raised_box(), raised_box().indices.size(), samples, along_normal) == std::vector<int>{ 1, 0 });
}

TEST_CASE("Every sample casts each direction relative to its own normal", "[Compute]")
{
    // Along the normal, across it, and 37 degrees off it.
    const std::vector<Vec3f> directions{ Vec3f(0.f, 0.f, 1.f), Vec3f(1.f, 0.f, 0.f), Vec3f(0.6f, 0.f, 0.8f) };
    TriangleSetSamples       samples;
    // 10 mm under the box, 3 mm from its side: the tilted ray passes the box.
    add_sample(samples, Vec3f(3.f, 6.f, 0.f), up);
    // 5 mm beside the box, facing it: the tilted ray still reaches that side.
    add_sample(samples, Vec3f(-5.f, 3.f, 16.f), Vec3f(1.f, 0.f, 0.f));

    CHECK(count_on_cpu(raised_box(), raised_box().indices.size(), samples, directions) == std::vector<int>{ 1, 2 });
}

TEST_CASE("With negative volumes a ray through a closed volume is occluded and a ray leaving the volume it starts in is not", "[Compute]")
{
    indexed_triangle_set mesh                         = raised_box();
    const size_t         negative_volumes_start_index = mesh.indices.size();
    its_merge(mesh, box_at(Vec3f(100.f, 0.f, 10.f))); // the negative volume, away from the box

    TriangleSetSamples samples;
    add_sample(samples, Vec3f(3.f, 6.f, 0.f), up);    // under the box
    add_sample(samples, Vec3f(103.f, 6.f, 15.f), up); // in the negative volume

    CHECK(count_on_cpu(mesh, negative_volumes_start_index, samples, along_normal) == std::vector<int>{ 1, 0 });
}

TEST_CASE("A sample on a negative volume casts its rays against its normal", "[Compute]")
{
    indexed_triangle_set mesh                         = raised_box();
    const size_t         negative_volumes_start_index = mesh.indices.size();
    its_merge(mesh, box_at(Vec3f(100.f, 0.f, 10.f)));

    // Both samples are under the box and face it. The one on a triangle of the negative volume casts downwards,
    // where there is nothing.
    TriangleSetSamples samples;
    add_sample(samples, Vec3f(3.f, 6.f, 0.f), up, 0);
    add_sample(samples, Vec3f(3.f, 6.f, 0.f), up, negative_volumes_start_index);

    CHECK(count_on_cpu(mesh, negative_volumes_start_index, samples, along_normal) == std::vector<int>{ 1, 0 });
}

TEST_CASE("The dispatcher of the slicing pipeline starts without a backend", "[Compute]")
{
    CHECK(Compute::Dispatcher::global().usable_backend() == nullptr);
}

TEST_CASE("The dispatcher returns the counts of a backend that succeeds", "[Compute]")
{
    const SampleUnderBox scene;
    const auto           backend = std::make_shared<FakeBackend>();
    Compute::Dispatcher  dispatcher;
    dispatcher.set_backend(backend);

    CHECK(scene.count(dispatcher) == std::vector<int>{ FakeBackend::its_count });
    CHECK(backend->calls == 1);
}

TEST_CASE("The dispatcher runs an op on the CPU when the backend fails at it", "[Compute]")
{
    const FakeBackend::Mode failure = GENERATE(FakeBackend::Mode::ReturnsFalse, FakeBackend::Mode::Throws,
                                               FakeBackend::Mode::AnswersTooManySamples);
    INFO("failure mode " << int(failure));

    const SampleUnderBox scene;
    const auto           backend = std::make_shared<FakeBackend>();
    backend->mode = failure;
    Compute::Dispatcher dispatcher;
    dispatcher.set_backend(backend);

    CHECK(scene.count(dispatcher) == std::vector<int>{ 1 });
    CHECK(backend->calls == 1);
}

TEST_CASE("The dispatcher stops trying a backend that keeps failing, until it is set again", "[Compute]")
{
    const SampleUnderBox scene;
    const auto           backend = std::make_shared<FakeBackend>();
    backend->mode = FakeBackend::Mode::ReturnsFalse;
    Compute::Dispatcher dispatcher;
    dispatcher.set_backend(backend);

    for (int op = 0; op < Compute::Dispatcher::max_backend_failures + 2; ++op)
        scene.count(dispatcher);
    CHECK(backend->calls == Compute::Dispatcher::max_backend_failures);
    CHECK(dispatcher.usable_backend() == nullptr);

    backend->mode = FakeBackend::Mode::Answers;
    dispatcher.set_backend(backend);
    CHECK(scene.count(dispatcher) == std::vector<int>{ FakeBackend::its_count });
}

TEST_CASE("The dispatcher never runs the backend under CpuOnly", "[Compute]")
{
    const SampleUnderBox scene;
    const auto           backend = std::make_shared<FakeBackend>();
    Compute::Dispatcher  dispatcher;
    dispatcher.set_backend(backend);
    dispatcher.set_preference(Compute::Preference::CpuOnly);

    CHECK(scene.count(dispatcher) == std::vector<int>{ 1 });
    CHECK(backend->calls == 0);
}

TEST_CASE("The dispatcher leaves a query the backend is not faster at to the CPU under Auto, not under GpuPreferred", "[Compute]")
{
    const SampleUnderBox scene;
    const auto           backend = std::make_shared<FakeBackend>();
    backend->its_fit = Compute::Fit::Supported;
    Compute::Dispatcher dispatcher;
    dispatcher.set_backend(backend);

    CHECK(dispatcher.preference() == Compute::Preference::Auto);
    CHECK(scene.count(dispatcher) == std::vector<int>{ 1 });
    CHECK(backend->calls == 0);

    dispatcher.set_preference(Compute::Preference::GpuPreferred);
    CHECK(scene.count(dispatcher) == std::vector<int>{ FakeBackend::its_count });
    CHECK(backend->calls == 1);
}

TEST_CASE("The dispatcher leaves a query the backend does not support to the CPU, and counts no failure", "[Compute]")
{
    const Compute::Preference preference = GENERATE(Compute::Preference::Auto, Compute::Preference::GpuPreferred);
    INFO("preference " << int(preference));

    const SampleUnderBox scene;
    const auto           backend = std::make_shared<FakeBackend>();
    backend->its_fit = Compute::Fit::Unsupported;
    Compute::Dispatcher dispatcher;
    dispatcher.set_backend(backend);
    dispatcher.set_preference(preference);

    for (int op = 0; op < Compute::Dispatcher::max_backend_failures + 2; ++op)
        CHECK(scene.count(dispatcher) == std::vector<int>{ 1 });
    CHECK(backend->calls == 0);
    CHECK(dispatcher.usable_backend() == backend);
}

TEST_CASE("The dispatcher makes a backend from its factory at the first op, and once", "[Compute]")
{
    const SampleUnderBox scene;
    const auto           backend = std::make_shared<FakeBackend>();
    int                  made    = 0;
    Compute::Dispatcher  dispatcher;
    dispatcher.set_backend_factory([&backend, &made]() {
        ++made;
        return backend;
    });
    CHECK(made == 0);

    CHECK(scene.count(dispatcher) == std::vector<int>{ FakeBackend::its_count });
    CHECK(scene.count(dispatcher) == std::vector<int>{ FakeBackend::its_count });
    CHECK(made == 1);
    CHECK(backend->calls == 2);
}

TEST_CASE("The dispatcher runs the CPU when its factory makes no backend, and does not ask again", "[Compute]")
{
    const bool throws = GENERATE(false, true);
    INFO("the factory " << (throws ? "throws" : "returns null"));

    const SampleUnderBox scene;
    int                  made = 0;
    Compute::Dispatcher  dispatcher;
    dispatcher.set_backend_factory([&made, throws]() -> std::shared_ptr<Compute::Backend> {
        ++made;
        if (throws)
            throw std::runtime_error("no device");
        return nullptr;
    });

    CHECK(scene.count(dispatcher) == std::vector<int>{ 1 });
    CHECK(scene.count(dispatcher) == std::vector<int>{ 1 });
    CHECK(made == 1);
}

TEST_CASE("The dispatcher does not make a backend under CpuOnly", "[Compute]")
{
    const SampleUnderBox scene;
    int                  made = 0;
    Compute::Dispatcher  dispatcher;
    dispatcher.set_backend_factory([&made]() -> std::shared_ptr<Compute::Backend> {
        ++made;
        return nullptr;
    });
    dispatcher.set_preference(Compute::Preference::CpuOnly);

    CHECK(scene.count(dispatcher) == std::vector<int>{ 1 });
    CHECK(made == 0);
}

TEST_CASE("Under Auto the dispatcher starts the backend at the first query its factory calls worth it", "[Compute]")
{
    SampleUnderBox      scene;
    const auto          backend = std::make_shared<FakeBackend>();
    int                 made    = 0;
    Compute::Dispatcher dispatcher;
    // Worth a device from two samples on.
    dispatcher.set_backend_factory(
        [&backend, &made]() {
            ++made;
            return backend;
        },
        [](const Compute::OccludedRaysQuery &query) { return query.samples.positions.size() >= 2; });
    REQUIRE(dispatcher.preference() == Compute::Preference::Auto);

    CHECK(scene.count(dispatcher) == std::vector<int>{ 1 });
    CHECK(made == 0);

    add_sample(scene.samples, Vec3f(7.f, 6.f, 0.f), up);
    CHECK(scene.count(dispatcher) == std::vector<int>{ FakeBackend::its_count, FakeBackend::its_count });
    CHECK(made == 1);
}

TEST_CASE("Under GpuPreferred the dispatcher starts the backend for a query its factory calls not worth it", "[Compute]")
{
    const SampleUnderBox scene;
    const auto           backend = std::make_shared<FakeBackend>();
    int                  made    = 0;
    Compute::Dispatcher  dispatcher;
    dispatcher.set_backend_factory(
        [&backend, &made]() {
            ++made;
            return backend;
        },
        [](const Compute::OccludedRaysQuery &) { return false; });
    dispatcher.set_preference(Compute::Preference::GpuPreferred);

    CHECK(scene.count(dispatcher) == std::vector<int>{ FakeBackend::its_count });
    CHECK(made == 1);
}

#ifdef ORCA_GPU_COMPUTE

namespace {

// The wgpu backend on the device the machine has, which may be a software device. A machine without a device
// skips the test, unless ORCA_COMPUTE_TEST_REQUIRE_DEVICE is set: then it fails, for the runs that have to have one.
std::shared_ptr<Compute::Backend> wgpu_backend_or_skip(Compute::WgpuBackendOptions options = {})
{
    options.allow_software_device = true;
    std::string                       why_not;
    std::shared_ptr<Compute::Backend> backend = Compute::make_wgpu_backend(options, why_not);
    if (backend == nullptr) {
        if (std::getenv("ORCA_COMPUTE_TEST_REQUIRE_DEVICE") != nullptr)
            FAIL("no device: " << why_not);
        SKIP("no device: " << why_not);
    }
    return backend;
}

// Directions spread over the half of the sphere around +Z, where the seam placer casts its rays.
std::vector<Vec3f> hemisphere(size_t count)
{
    std::vector<Vec3f> directions;
    for (size_t i = 0; i < count; ++i) {
        const float z      = (float(i) + 0.5f) / float(count);
        const float radius = std::sqrt(1.f - z * z);
        const float angle  = 2.4f * float(i); // about the golden angle, so no two directions line up
        directions.emplace_back(radius * std::cos(angle), radius * std::sin(angle), z);
    }
    return directions;
}

// A hundred boxes of different heights, 4 mm apart, so that each occludes rays of its neighbours. The samples are
// spread over their surface as the seam placer spreads them, with 25 rays each.
struct BoxField
{
    indexed_triangle_set             mesh;
    AABBTreeIndirect::Tree<3, float> tree;
    TriangleSetSamples               samples;
    std::vector<Vec3f>               directions = hemisphere(25);

    explicit BoxField(size_t sample_count)
    {
        for (int x = 0; x < 10; ++x)
            for (int y = 0; y < 10; ++y) {
                indexed_triangle_set box = its_make_cube(8., 8., 4. + 3. * double((7 * x + 13 * y) % 11));
                for (stl_vertex &vertex : box.vertices)
                    vertex += Vec3f(12.f * float(x), 12.f * float(y), 0.f);
                its_merge(mesh, box);
            }
        tree    = AABBTreeIndirect::build_aabb_tree_over_indexed_triangle_set(mesh.vertices, mesh.indices);
        samples = sample_its_uniform_parallel(sample_count, mesh);
    }

    Compute::OccludedRaysQuery query() const { return { mesh, tree, mesh.indices.size(), samples, directions }; }
};

} // namespace

TEST_CASE("The wgpu backend counts what the CPU counts", "[Compute][Wgpu]")
{
    const std::shared_ptr<Compute::Backend> backend = wgpu_backend_or_skip();
    const BoxField                          field(4000);
    const std::vector<int>                  expected = Compute::count_occluded_rays(field.query());
    // The field occludes some rays of a sample and not all of them.
    REQUIRE(*std::max_element(expected.begin(), expected.end()) > 0);
    REQUIRE(*std::min_element(expected.begin(), expected.end()) < 25);

    std::vector<int> counts;
    REQUIRE(backend->count_occluded_rays(field.query(), counts));
    CHECK(counts == expected);
}

TEST_CASE("The wgpu backend counts the same when the rays take several runs of the shader", "[Compute][Wgpu]")
{
    Compute::WgpuBackendOptions options;
    options.max_rays_per_batch = 1000; // 40 samples
    const std::shared_ptr<Compute::Backend> backend = wgpu_backend_or_skip(options);
    const BoxField                          field(500);

    std::vector<int> counts;
    REQUIRE(backend->count_occluded_rays(field.query(), counts));
    CHECK(counts == Compute::count_occluded_rays(field.query()));
}

TEST_CASE("The wgpu backend counts a sample whose rays it cannot send to the device as the CPU does", "[Compute][Wgpu]")
{
    const std::shared_ptr<Compute::Backend> backend = wgpu_backend_or_skip();
    // A plate of 1.8 km, with the samples under its middle.
    indexed_triangle_set mesh = its_make_cube(1.8e6, 1.8e6, 10.);
    for (stl_vertex &vertex : mesh.vertices)
        vertex -= Vec3f(9e5f, 9e5f, 0.f);
    const auto tree = AABBTreeIndirect::build_aabb_tree_over_indexed_triangle_set(mesh.vertices, mesh.indices);
    const std::vector<Vec3f> directions = hemisphere(25);
    TriangleSetSamples       samples;
    add_sample(samples, Vec3f(3.f, 6.f, -5.f), up);    // close under the plate, which occludes all its rays
    add_sample(samples, Vec3f(3.f, 6.f, -1.5e6f), up); // too far away for the bounds of the shader; its steep rays reach the plate
    add_sample(samples, Vec3f(3.f, 6.f, -5.f), Vec3f::Zero());                           // without a normal
    add_sample(samples, Vec3f(std::numeric_limits<float>::quiet_NaN(), 6.f, -5.f), up); // without a position
    const Compute::OccludedRaysQuery query{ mesh, tree, mesh.indices.size(), samples, directions };
    const std::vector<int>           expected = Compute::count_occluded_rays(query);
    REQUIRE(expected[0] == 25);
    REQUIRE(expected[1] > 0);

    std::vector<int> counts;
    REQUIRE(backend->count_occluded_rays(query, counts));
    CHECK(counts == expected);
}

TEST_CASE("The wgpu backend answers ops from several threads at once", "[Compute][Wgpu]")
{
    const std::shared_ptr<Compute::Backend> backend = wgpu_backend_or_skip();
    const BoxField                          field(500);

    std::vector<std::vector<int>> counts(4);
    std::vector<std::string>      failures(counts.size(), "not run");
    std::vector<std::thread>      threads;
    for (size_t t = 0; t < counts.size(); ++t)
        threads.emplace_back([&backend, &field, &counts, &failures, t] {
            try {
                failures[t] = backend->count_occluded_rays(field.query(), counts[t]) ? "" : "no result";
            } catch (const std::exception &e) {
                failures[t] = e.what();
            }
        });
    for (std::thread &thread : threads)
        thread.join();

    const std::vector<int> expected = Compute::count_occluded_rays(field.query());
    for (size_t t = 0; t < counts.size(); ++t) {
        CHECK(failures[t] == "");
        CHECK(counts[t] == expected);
    }
}

TEST_CASE("The wgpu backend leaves a query with negative volumes to the CPU", "[Compute][Wgpu]")
{
    const std::shared_ptr<Compute::Backend> backend = wgpu_backend_or_skip();
    const BoxField                          field(100);
    // The last box bounds a negative volume.
    const Compute::OccludedRaysQuery query{ field.mesh, field.tree, field.mesh.indices.size() - 12, field.samples, field.directions };

    CHECK(backend->fit(query) == Compute::Fit::Unsupported);
    std::vector<int> counts;
    CHECK_FALSE(backend->count_occluded_rays(query, counts));
}

TEST_CASE("The wgpu backend leaves a mesh beyond the coordinates its shader can bound to the CPU", "[Compute][Wgpu]")
{
    const std::shared_ptr<Compute::Backend> backend = wgpu_backend_or_skip();
    const indexed_triangle_set              mesh    = box_at(Vec3f(2e6f, 0.f, 0.f));
    const auto         tree = AABBTreeIndirect::build_aabb_tree_over_indexed_triangle_set(mesh.vertices, mesh.indices);
    TriangleSetSamples samples;
    add_sample(samples, Vec3f(2e6f, 6.f, -5.f), up);

    CHECK(backend->fit({ mesh, tree, mesh.indices.size(), samples, along_normal }) == Compute::Fit::Unsupported);
}

TEST_CASE("A wgpu device that does not answer in time is given up on, and the CPU answers", "[Compute][Wgpu]")
{
    Compute::WgpuBackendOptions options;
    options.timeout_seconds = 0.; // no device answers in no time
    const std::shared_ptr<Compute::Backend> backend = wgpu_backend_or_skip(options);
    const BoxField                          field(200);
    Compute::Dispatcher                     dispatcher;
    dispatcher.set_preference(Compute::Preference::GpuPreferred);
    dispatcher.set_backend(backend);

    CHECK(dispatcher.count_occluded_rays(field.query()) == Compute::count_occluded_rays(field.query()));
    CHECK(backend->fit(field.query()) == Compute::Fit::Unsupported);
}

TEST_CASE("No wgpu backend is made of a device the machine does not have", "[Compute][Wgpu]")
{
    Compute::WgpuBackendOptions options;
    options.allow_software_device = true;
    options.device_name           = "a device no machine has";
    std::string why_not;

    CHECK(Compute::make_wgpu_backend(options, why_not) == nullptr);
    CHECK_FALSE(why_not.empty());
}

TEST_CASE("The wgpu backend expects to beat the CPU from a size of mesh and a number of rays on", "[Compute][Wgpu]")
{
    const BoxField field(400);
    const size_t   triangles = field.mesh.indices.size();
    const size_t   rays      = field.samples.positions.size() * field.directions.size();
    REQUIRE(triangles == 1200); // 100 boxes of 12 triangles

    Compute::WgpuBackendOptions options;
    options.faster_from_triangles = triangles;
    options.faster_from_rays      = rays;
    CHECK(Compute::large_enough_for_wgpu(field.query(), options));

    options.faster_from_triangles = triangles + 1;
    CHECK_FALSE(Compute::large_enough_for_wgpu(field.query(), options));

    options.faster_from_triangles = triangles;
    options.faster_from_rays      = rays + 1;
    CHECK_FALSE(Compute::large_enough_for_wgpu(field.query(), options));

    // The application's rule leaves a mesh of 12 triangles to the CPU, as no GPU beat the CPU on one.
    const SampleUnderBox box;
    CHECK_FALSE(Compute::large_enough_for_wgpu({ box.mesh, box.tree, box.mesh.indices.size(), box.samples, hemisphere(25) }));
}

TEST_CASE("The compute backend setting names where the ops run, and the environment takes its place", "[Compute][Wgpu]")
{
    using Compute::Preference;
    CHECK(Compute::preference_of_setting("cpu") == Preference::CpuOnly);
    CHECK(Compute::preference_of_setting("auto") == Preference::Auto);
    CHECK(Compute::preference_of_setting("gpu") == Preference::GpuPreferred);
    CHECK_FALSE(Compute::preference_of_setting("").has_value());
    CHECK_FALSE(Compute::preference_of_setting("GPU").has_value());

    // A setting that was never stored, or that this version does not know, is Auto.
    CHECK(Compute::compute_preference("", "") == Preference::Auto);
    CHECK(Compute::compute_preference("vulkan", "") == Preference::Auto);
    CHECK(Compute::compute_preference("cpu", "") == Preference::CpuOnly);
    // The environment wins where it names a preference, and is left aside where it names none.
    CHECK(Compute::compute_preference("auto", "cpu") == Preference::CpuOnly);
    CHECK(Compute::compute_preference("cpu", "gpu") == Preference::GpuPreferred);
    CHECK(Compute::compute_preference("auto", "fast") == Preference::Auto);
}

TEST_CASE("Dispatchers that follow the setting share one wgpu backend, and a setting of the CPU offers none", "[Compute][Wgpu]")
{
    if (std::getenv("ORCA_COMPUTE_BACKEND") != nullptr)
        SKIP("ORCA_COMPUTE_BACKEND takes the setting's place");

    Compute::Dispatcher first, second;
    Compute::apply_compute_backend_setting("gpu", first);
    Compute::apply_compute_backend_setting("auto", second);
    CHECK(first.preference() == Compute::Preference::GpuPreferred);
    CHECK(second.preference() == Compute::Preference::Auto);

    const std::shared_ptr<Compute::Backend> backend = first.usable_backend();
    if (backend == nullptr) {
        // The application takes a software device only where ORCA_COMPUTE_SOFTWARE_DEVICE says so.
        if (std::getenv("ORCA_COMPUTE_TEST_REQUIRE_DEVICE") != nullptr && std::getenv("ORCA_COMPUTE_SOFTWARE_DEVICE") != nullptr)
            FAIL("the setting gave no backend");
    } else {
        const BoxField field(4000);
        CHECK(first.count_occluded_rays(field.query()) == Compute::count_occluded_rays(field.query()));
    }
    CHECK(second.usable_backend() == backend);

    Compute::apply_compute_backend_setting("cpu", first);
    CHECK(first.preference() == Compute::Preference::CpuOnly);
    CHECK(first.usable_backend() == nullptr);
    // The other dispatcher keeps its own.
    CHECK(second.usable_backend() == backend);
}

#endif // ORCA_GPU_COMPUTE
