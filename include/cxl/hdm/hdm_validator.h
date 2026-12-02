#pragma once

#include <cstdint>

#include "cxl/hdm/hdm_parser.h"
#include "cxl/hdm/hdm_types.h"

namespace cxl {
namespace hdm {

// Target type 2 (Global Shared Attribute / accelerator memory) is only defined
// for CXL 3.x. The revision argument selects which encodings are legal.

// Validate every decoder of one HDM capability block (alignment, wrap,
// IG/IW/target encodings, committed-state conflicts) and the per-level
// invariants: non-overlapping committed HPA ranges, and for endpoints the
// decoder commit order / contiguous DPA allocation rules.
//
// `is_endpoint` selects Type-3 endpoint DPA rules (commit order, one-way,
// DPA contiguity). `dpa_capacity` is the total DPA span of the endpoint;
// pass 0 for non-endpoint nodes.
ValidationReport validateDecoderSet(const HdmCapability& cap,
                                    bool is_endpoint = false,
                                    std::uint64_t dpa_capacity = 0);

// Validate a single decoder control block in isolation. DPA capacity is a
// set-level property and is checked by validateDecoderSet instead.
ValidationReport validateDecoder(const DecoderConfig& dec,
                                 bool is_endpoint = false);

}  // namespace hdm
}  // namespace cxl
