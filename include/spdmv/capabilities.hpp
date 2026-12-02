#pragma once

#include <string>
#include <vector>

#include "spdmv/error.hpp"
#include "spdmv/messages.hpp"

namespace spdmv {

struct CapabilityReport {
    bool valid = false;
    std::vector<std::string> violations;

    // Human-readable summary of the decoded flags.
    std::vector<std::string> enabledNames;
};

// Decode the set of named capability flags.
std::vector<std::string> capabilityNames(uint32_t flags);

// Validate the DSP0274 v1.2 capability dependency / mutual-exclusion matrix
// and the reserved-bit constraints.  Returns Ok when the mask is legal.
Status validateCapabilityMatrix(uint32_t flags, CapabilityReport* report = nullptr);

// Convenience overload for a parsed CAPABILITIES message.
Status validateCapabilityMatrix(const CapabilitiesResponse& response,
                               CapabilityReport* report = nullptr);

}  // namespace spdmv
