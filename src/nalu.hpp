#pragma once

#include "hevc_guard/hevc_guard.hpp"
#include "parse_common.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace hevc_guard::detail {

struct StartCode {
    std::size_t offset = 0;
    std::size_t length = 0;  // 3 (00 00 01) or 4 (00 00 00 01)
};

/// Find every Annex-B start code prefix in `data`. Four-byte prefixes are
/// matched before three-byte ones so `00 00 00 01` is reported as a single
/// 4-byte prefix.
std::vector<StartCode> scanStartCodes(const std::uint8_t* data, std::size_t size);

/// Decode the 2-byte big-endian HEVC NAL unit header into `record`.
/// Returns false when fewer than 2 bytes are available.
bool decodeNaluHeader(const std::uint8_t* p,
                      std::size_t available,
                      NaluRecord& record);

/// Audit and remove emulation prevention bytes (00 00 03 xx).
///
/// Every `00 00 03` sequence must be followed by a byte in {0x00..0x03};
/// violations emit IllegalEmulationPrevention. The returned vector is the
/// unescaped RBSP. Malformed sequences are still unescaped best-effort so
/// later semantic checks can run.
std::vector<std::uint8_t> unescapeRbsp(const std::uint8_t* payload,
                                       std::size_t payloadSize,
                                       ParseContext& ctx);

/// Reject bare Annex-B start code markers inside the unescaped RBSP.
void auditBareStartCode(const std::vector<std::uint8_t>& rbsp, ParseContext& ctx);

}  // namespace hevc_guard::detail
