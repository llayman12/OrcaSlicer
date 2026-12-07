#pragma once

#include <string>
#include <vector>

#include "libslic3r/Compute/OccludedRays.hpp"

namespace Slic3r::Compute {

// A way of running the compute ops other than the CPU code that defines them, such as a GPU.
// The Dispatcher may call one backend from several threads at once.
class Backend
{
public:
    virtual ~Backend() = default;

    // For the log.
    virtual std::string name() const = 0;

    // Whether this backend expects to beat the CPU on the query. Asked under Preference::Auto only.
    virtual bool suits(const OccludedRaysQuery &query) const = 0;

    // Fills in what Compute::count_occluded_rays() returns for the query. Returning false or throwing says the
    // backend failed, and the CPU then runs the query.
    virtual bool count_occluded_rays(const OccludedRaysQuery &query, std::vector<int> &counts) = 0;
};

} // namespace Slic3r::Compute
