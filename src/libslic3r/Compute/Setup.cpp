#include "Setup.hpp"

#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <string>

#include <boost/log/trivial.hpp>

#include "libslic3r/Compute/Backend.hpp"
#include "libslic3r/Compute/Dispatcher.hpp"
#include "libslic3r/Compute/WgpuBackend.hpp"

namespace Slic3r::Compute {

namespace {

std::string environment(const char *name)
{
    const char *value = std::getenv(name);
    return value == nullptr ? std::string() : std::string(value);
}

} // namespace

void setup_gpu_compute_from_environment()
{
    const std::string wanted = environment("ORCA_COMPUTE_BACKEND");
    if (wanted.empty() || wanted == "cpu")
        return;
    if (wanted != "auto" && wanted != "gpu") {
        BOOST_LOG_TRIVIAL(warning) << "Compute: ORCA_COMPUTE_BACKEND is \"" << wanted
                                   << "\", which is not cpu, auto or gpu; the CPU runs every op";
        return;
    }

    WgpuBackendOptions options;
    options.allow_software_device = environment("ORCA_COMPUTE_SOFTWARE_DEVICE") == "1";
    options.device_name           = environment("ORCA_COMPUTE_DEVICE");
    options.log   = [](const std::string &line) { BOOST_LOG_TRIVIAL(warning) << "Compute: " << line; };
    options.stats = [](const WgpuOpStats &stats) {
        BOOST_LOG_TRIVIAL(info) << "Compute: " << stats.op << " on the backend: " << stats.rays << " rays, "
                                << stats.uncertain_rays << " of them left to the CPU, laid out in " << stats.pack_seconds
                                << " s, on the device for " << stats.device_seconds << " s, counted in "
                                << stats.resolve_seconds << " s";
    };

    Dispatcher &dispatcher = Dispatcher::global();
    dispatcher.set_preference(wanted == "gpu" ? Preference::GpuPreferred : Preference::Auto);
    dispatcher.set_backend_factory([options]() {
        std::string                    why_not;
        const std::shared_ptr<Backend> backend = make_wgpu_backend(options, why_not);
        if (backend == nullptr)
            // The dispatcher logs it and leaves every op to the CPU.
            throw std::runtime_error(why_not);
        BOOST_LOG_TRIVIAL(info) << "Compute: the backend is " << backend->name();
        // Never released. The dispatcher lives to the end of the process, where a graphics driver may have
        // taken its own state down already, and the backend would release its device into that.
        new std::shared_ptr<Backend>(backend);
        return backend;
    });
}

} // namespace Slic3r::Compute
