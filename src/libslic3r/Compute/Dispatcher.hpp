#pragma once

#include <atomic>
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
    // On the backend, for the queries the backend says suit it.
    Auto,
    CpuOnly,
    // On the backend, for every query.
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
    // The backend the next op is offered to, or null: there is none, the preference is CpuOnly, or it has
    // failed too often.
    std::shared_ptr<Backend> usable_backend() const;

    std::vector<int> count_occluded_rays(const OccludedRaysQuery &query);

private:
    void backend_failed(const Backend &backend, const char *op, const std::string &reason);

    std::atomic<Preference>  m_preference{Preference::Auto};
    mutable std::mutex       m_backend_mutex;
    std::shared_ptr<Backend> m_backend;
    std::atomic<int>         m_backend_failures{0};
};

} // namespace Slic3r::Compute
