#pragma once

#include <cstdint>

#include "cxl/hdm/hdm_parser.h"
#include "cxl/hdm/hdm_types.h"

namespace cxl {
namespace hdm {

struct RoutingResult {
    int decoder_index = -1;       // index of the decoder that owns the HPA
    unsigned target_port = 0;     // target port index (0-based)
    std::uint64_t dpa_offset = 0; // offset from the decoder HPA base
};

// Number of interleave ways from an IW code (0 for reserved codes).
unsigned waysFromCode(std::uint8_t iw_code);

// Compute the target port index for `offset` (relative to the decoder HPA
// base) using the CXL 2.0/3.0 XOR-map / modulo-map interleave rules.
unsigned interleaveTargetIndex(std::uint64_t offset,
                               std::uint64_t granularity,
                               std::uint8_t iw_code);

// Translate an HPA through one committed HDM decoder. Fails if the HPA is
// outside the decoder range or the computed target is not enabled in the
// target list.
HdmResult<RoutingResult> routeHpa(const DecoderConfig& dec,
                                  std::uint64_t hpa);

// Translate an HPA across a whole decoder set, selecting the committed
// decoder that contains it.
HdmResult<RoutingResult> routeHpa(const HdmCapability& cap,
                                  std::uint64_t hpa);

}  // namespace hdm
}  // namespace cxl
