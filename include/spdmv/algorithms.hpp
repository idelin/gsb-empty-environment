#pragma once

#include "spdmv/error.hpp"
#include "spdmv/messages.hpp"

namespace spdmv {

struct AlgorithmReport {
    bool valid = false;
    std::vector<std::string> violations;
    uint32_t selectedBaseAsym = 0;
    uint32_t selectedBaseHash = 0;
    uint32_t selectedDhe = 0;
    uint32_t selectedAead = 0;
    uint32_t selectedKeySchedule = 0;
};

// Validate the negotiated ALGORITHMS response against the requester offer:
//   * every mask has exactly one bit selected (zero and multi-bit rejected);
//   * the selected bit is a known SPDM v1.2 algorithm and is present in the
//     corresponding offer mask (the intersection);
//   * DHE / AEAD / KeySchedule table entries are present and well-formed.
Status validateAlgorithmSelection(const AlgorithmsMessage& response,
                                 const AlgorithmOffer& offer,
                                 AlgorithmReport* report = nullptr);

// Names of the single algorithm selected by each mask (for diagnostics).
const char* baseHashName(uint32_t bit);
const char* baseAsymName(uint32_t bit);
const char* dheName(uint32_t bit);
const char* aeadName(uint32_t bit);
const char* keyScheduleName(uint32_t bit);

}  // namespace spdmv
