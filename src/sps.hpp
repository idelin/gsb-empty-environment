#pragma once

#include "parse_common.hpp"
#include "syntax_model.hpp"

#include <cstddef>
#include <cstdint>

namespace hevc_guard::detail {

/// Parse an SPS RBSP (NAL unit type 33) and fill `info`.
/// Semantic range violations are reported as findings but parsing continues
/// where safe; bitstream-level failures / hard cap violations return false.
bool parseSps(const std::uint8_t* rbsp, std::size_t size,
              ParseContext& ctx, SpsInfo& info);

}  // namespace hevc_guard::detail
