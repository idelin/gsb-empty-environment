#pragma once

#include "parse_common.hpp"
#include "syntax_model.hpp"

#include <cstddef>
#include <cstdint>

namespace hevc_guard::detail {

/// Parse a PPS RBSP (NAL unit type 34). Cross-references are resolved against
/// the SPS table collected so far.
bool parsePps(const std::uint8_t* rbsp, std::size_t size,
              ParseContext& ctx, const SpsTable& spsTable, PpsInfo& info);

}  // namespace hevc_guard::detail
