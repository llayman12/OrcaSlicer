#include "Setup.hpp"

#include <chrono>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>

#include <boost/log/trivial.hpp>

#include "libslic3r/Compute/Backend.hpp"
#include "libslic3r/Compute/Dispatcher.hpp"
#include "libslic3r/Compute/OccludedRays.hpp"
#include "libslic3r/Compute/WgpuBackend.hpp"

namespace Slic3r::Compute {

namespace {

std::string environment(const char *name)
{
    const char *value = std::getenv(name);
    return value == nullptr ? std::string() : std::string(value);
}

// The one wgpu backend of the process, made by the first call. Throws why there is none, on every call: a
// device the machine lacks is not looked for twice.
std::shared_ptr<Backend> application_backend()
{
    static std::mutex  mutex;
    static bool        tried = false;
    static std::string why_not;
    // Never released. It lives to the end of the process, where a graphics driver may have taken its own state
    // down already, and the backend would release its device into that.
    static const std::shared_ptr<Backend> *backend = nullptr;

    std::lock_guard<std::mutex> lock(mutex);
    if (! tried) {
        tried = true;
        WgpuBackendOptions options;
        options.allow_software_device = environment("ORCA_COMPUTE_SOFTWARE_DEVICE") == "1";
        options.device_name           = environment("ORCA_COMPUTE_DEVICE");
        options.log   = [](const std::string &line) { BOOST_LOG_TRIVIAL(warning) << "Compute: " << line; };
        options.stats = [](const WgpuOpStats &stats) {
            BOOST_LOG_TRIVIAL(debug) << "Compute: " << stats.op << " in the backend: " << stats.uncertain_rays << " of " << stats.rays
                                     << " rays left to the CPU, laid out in " << stats.pack_seconds << " s, on the device for "
                                     << stats.device_seconds << " s, counted in " << stats.resolve_seconds << " s";
        };
        const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        if (const std::shared_ptr<Backend> made = make_wgpu_backend(options, why_not)) {
            // The first op of the session waits for this, and it is not in the time logged for that op.
            BOOST_LOG_TRIVIAL(info) << "Compute: the backend is " << made->name() << ", made in "
                                    << std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() << " s";
            backend = new std::shared_ptr<Backend>(made);
        }
    }
    if (backend == nullptr)
        // The dispatcher logs it and leaves every op to the CPU.
        throw std::runtime_error(why_not);
    return *backend;
}

} // namespace

std::optional<Preference> preference_of_setting(const std::string &text)
{
    if (text == "cpu")
        return Preference::CpuOnly;
    if (text == "auto")
        return Preference::Auto;
    if (text == "gpu")
        return Preference::GpuPreferred;
    return std::nullopt;
}

Preference compute_preference(const std::string &setting, const std::string &environment)
{
    if (const std::optional<Preference> forced = preference_of_setting(environment))
        return *forced;
    return preference_of_setting(setting).value_or(Preference::Auto);
}

void apply_compute_backend_setting(const std::string &setting, Dispatcher &dispatcher)
{
    const std::string forced = environment("ORCA_COMPUTE_BACKEND");
    if (! forced.empty() && ! preference_of_setting(forced))
        BOOST_LOG_TRIVIAL(warning) << "Compute: ORCA_COMPUTE_BACKEND is \"" << forced
                                   << "\", which is not cpu, auto or gpu, and is left aside";

    const Preference preference = compute_preference(setting, forced);
    if (preference != Preference::CpuOnly)
        dispatcher.set_backend_factory(application_backend, [](const OccludedRaysQuery &query) { return large_enough_for_wgpu(query); });
    dispatcher.set_preference(preference);
}

} // namespace Slic3r::Compute
