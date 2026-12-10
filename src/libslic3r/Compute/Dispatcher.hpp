#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "libslic3r/Compute/Backend.hpp"
#include "libslic3r/Compute/OccludedRays.hpp"

namespace Slic3r::Compute {

// Where the user wants the compute ops to run. It is a preference of the application and never a print setting,
// so it changes no config and no project file.
enum class Preference {
    // On the backend, for the queries the backend expects to answer faster than the CPU.
    Auto,
    CpuOnly,
    // On the backend, for every query the backend supports.
    GpuPreferred,
};

// Runs each compute op on the backend or on the CPU. The CPU code is the reference and takes over whenever the
// backend fails, so no op fails because of the backend.
class Dispatcher
{
public:
    // After this many failures the backend is left alone, until set_backend() is called again.
    static constexpr int max_backend_failures = 3;

    // The dispatcher the slicing pipeline uses. It has no backend until one is set.
    static Dispatcher &global();

    void       set_preference(Preference preference) { m_preference = preference; }
    Preference preference() const { return m_preference; }

    // Null for none. Forgets the failures of the backend before.
    void set_backend(std::shared_ptr<Backend> backend);
    // A backend that is only made when an op first asks for one, as making it can mean starting a GPU device.
    // The factory is called once, and may return null. Takes the place of a backend set before.
    // Under Preference::Auto, an op for which `worth_starting` returns false runs on the CPU without making the
    // backend, so a query too small to gain from a device starts none. Once made, the backend's fit() decides.
    void set_backend_factory(std::function<std::shared_ptr<Backend>()>  factory,
                             std::function<bool(const OccludedRaysQuery &)> worth_starting = {});
    // The backend the next op is offered to, or null: there is none, the preference is CpuOnly, or it has
    // failed too often.
    std::shared_ptr<Backend> usable_backend();

    std::vector<int> count_occluded_rays(const OccludedRaysQuery &query);

private:
    void backend_failed(const Backend &backend, const char *op, const std::string &reason);
    // False only for a backend not yet made whose factory's test says the query is not worth starting it for.
    bool backend_worth_starting(const OccludedRaysQuery &query);

    std::atomic<Preference>                   m_preference{Preference::Auto};
    std::mutex                                m_backend_mutex;
    std::shared_ptr<Backend>                  m_backend;
    std::function<std::shared_ptr<Backend>()> m_backend_factory;
    std::function<bool(const OccludedRaysQuery &)> m_worth_starting;
    std::atomic<int>                          m_backend_failures{0};
};

} // namespace Slic3r::Compute
