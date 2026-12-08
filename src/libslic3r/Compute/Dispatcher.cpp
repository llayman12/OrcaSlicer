#include "Dispatcher.hpp"

#include <exception>
#include <functional>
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
    m_backend_factory  = nullptr;
    m_backend_failures = 0;
}

void Dispatcher::set_backend_factory(std::function<std::shared_ptr<Backend>()> factory)
{
    std::lock_guard<std::mutex> lock(m_backend_mutex);
    m_backend          = nullptr;
    m_backend_factory  = std::move(factory);
    m_backend_failures = 0;
}

std::shared_ptr<Backend> Dispatcher::usable_backend()
{
    if (m_preference == Preference::CpuOnly || m_backend_failures >= max_backend_failures)
        return nullptr;
    std::lock_guard<std::mutex> lock(m_backend_mutex);
    if (m_backend_factory) {
        // Under the lock: the ops that arrive while the backend is being made wait for it.
        const std::function<std::shared_ptr<Backend>()> factory = std::move(m_backend_factory);
        m_backend_factory = nullptr;
        try {
            m_backend = factory();
        } catch (const std::exception &e) {
            BOOST_LOG_TRIVIAL(warning) << "Compute: no backend (" << e.what() << "); the CPU runs every op";
        }
    }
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
            const Fit fit = backend->fit(query);
            if (fit == Fit::Faster || (fit == Fit::Supported && m_preference == Preference::GpuPreferred)) {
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
