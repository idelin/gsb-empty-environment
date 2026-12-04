#pragma once

#include "parse_common.hpp"
#include "syntax_model.hpp"

#include <cstddef>
#include <cstdint>

namespace hevc_guard::detail {

/// Parse a slice segment header RBSP (NAL unit types 0..21). Resolves the
/// referenced PPS/SPS tables and audits slice_segment_address against the
/// picture CTB total and short-term RPS indices.
bool parseSliceHeader(const std::uint8_t* rbsp, std::size_t size,
                      ParseContext& ctx, std::uint8_t nalUnitType,
                      const SpsTable& spsTable, const PpsTable& ppsTable,
                      SliceInfo& info);

}  // namespace hevc_guard::detail
