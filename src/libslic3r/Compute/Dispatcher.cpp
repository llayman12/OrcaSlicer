#include "Dispatcher.hpp"

#include <exception>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <boost/log/trivial.hpp>

#include "libslic3r/Compute/Backend.hpp"
#include "libslic3r/Compute/OccludedRays.hpp"

namespace Slic3r::Compute {

Dispatcher &Dispatcher::global()
{
    static Dispatcher dispatcher;
    return dispatcher;
}

void Dispatcher::set_backend(std::shared_ptr<Backend> backend)
{
    std::lock_guard<std::mutex> lock(m_backend_mutex);
    m_backend          = std::move(backend);
    m_backend_failures = 0;
}

std::shared_ptr<Backend> Dispatcher::usable_backend() const
{
    if (m_preference == Preference::CpuOnly || m_backend_failures >= max_backend_failures)
        return nullptr;
    std::lock_guard<std::mutex> lock(m_backend_mutex);
    return m_backend;
}

void Dispatcher::backend_failed(const Backend &backend, const char *op, const std::string &reason)
{
    const bool was_last_try = ++m_backend_failures >= max_backend_failures;
    BOOST_LOG_TRIVIAL(warning) << "Compute: " << backend.name() << " failed at " << op << " (" << reason
                               << "); the CPU runs it" << (was_last_try ? ", and every op from now on" : "");
}

std::vector<int> Dispatcher::count_occluded_rays(const OccludedRaysQuery &query)
{
    if (const std::shared_ptr<Backend> backend = this->usable_backend()) {
        try {
            if (m_preference == Preference::GpuPreferred || backend->suits(query)) {
                std::vector<int> counts;
                if (backend->count_occluded_rays(query, counts) && counts.size() == query.samples.positions.size())
                    return counts;
                this->backend_failed(*backend, "count_occluded_rays", "no usable result");
            }
        } catch (const std::exception &e) {
            this->backend_failed(*backend, "count_occluded_rays", e.what());
        }
    }
    return Compute::count_occluded_rays(query);
}

} // namespace Slic3r::Compute
