#pragma once

#include <string>
#include <vector>

#include "libslic3r/Compute/OccludedRays.hpp"

namespace Slic3r::Compute {

// What a backend makes of a query.
enum class Fit {
    // The backend cannot answer the query. The CPU runs it, and that is no failure of the backend.
    Unsupported,
    // The backend can answer it, and does not expect to beat the CPU.
    Supported,
    // The backend expects to beat the CPU.
    Faster,
};

// A way of running the compute ops other than the CPU code that defines them, such as a GPU.
// The Dispatcher may call one backend from several threads at once.
class Backend
{
public:
    virtual ~Backend() = default;

    // For the log.
    virtual std::string name() const = 0;

    // The backend knows what a query costs it, so it is asked before every query. Under Preference::Auto it
    // gets the queries it calls Faster, and under Preference::GpuPreferred every query it supports.
    virtual Fit fit(const OccludedRaysQuery &query) const = 0;

    // Fills in what Compute::count_occluded_rays() returns for the query. Returning false or throwing says the
    // backend failed, and the CPU then runs the query.
    virtual bool count_occluded_rays(const OccludedRaysQuery &query, std::vector<int> &counts) = 0;
};

} // namespace Slic3r::Compute
