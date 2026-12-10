#include "Dispatcher.hpp"

#include <chrono>
#include <cstddef>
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

namespace {

using Clock = std::chrono::steady_clock;

// One line per op, to tell from a log where the ops ran and what they took.
void log_op(const char *op, const std::string &where, size_t items, const char *unit, Clock::time_point start)
{
    BOOST_LOG_TRIVIAL(info) << "Compute: " << op << " on " << where << ": " << items << " " << unit << " in "
                            << std::chrono::duration<double>(Clock::now() - start).count() << " s";
}

} // namespace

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
    m_worth_starting   = nullptr;
    m_backend_failures = 0;
}

void Dispatcher::set_backend_factory(std::function<std::shared_ptr<Backend>()>  factory,
                                     std::function<bool(const OccludedRaysQuery &)> worth_starting)
{
    std::lock_guard<std::mutex> lock(m_backend_mutex);
    m_backend          = nullptr;
    m_backend_factory  = std::move(factory);
    m_worth_starting   = std::move(worth_starting);
    m_backend_failures = 0;
}

bool Dispatcher::backend_worth_starting(const OccludedRaysQuery &query)
{
    std::lock_guard<std::mutex> lock(m_backend_mutex);
    return ! m_backend_factory || ! m_worth_starting || m_worth_starting(query);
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
    const size_t rays = query.samples.positions.size() * query.directions.size();
    // Under Auto a query too small to gain from a device does not start one.
    const bool may_start = m_preference != Preference::Auto || this->backend_worth_starting(query);
    if (const std::shared_ptr<Backend> backend = may_start ? this->usable_backend() : nullptr) {
        try {
            const Fit fit = backend->fit(query);
            if (fit == Fit::Faster || (fit == Fit::Supported && m_preference == Preference::GpuPreferred)) {
                const Clock::time_point start = Clock::now();
                std::vector<int>        counts;
                if (backend->count_occluded_rays(query, counts) && counts.size() == query.samples.positions.size()) {
                    log_op("count_occluded_rays", backend->name(), rays, "rays", start);
                    return counts;
                }
                this->backend_failed(*backend, "count_occluded_rays", "no usable result");
            }
        } catch (const std::exception &e) {
            this->backend_failed(*backend, "count_occluded_rays", e.what());
        }
    }
    const Clock::time_point start  = Clock::now();
    std::vector<int>        counts = Compute::count_occluded_rays(query);
    log_op("count_occluded_rays", "the CPU", rays, "rays", start);
    return counts;
}

} // namespace Slic3r::Compute
