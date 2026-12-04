#pragma once

#include <cstddef>
#include <cstdint>

#include "xz_audit/xz_audit.hpp"

namespace xz_audit::detail {

// Walks a self-delimiting LZMA2 stream (the Compressed Data of a Block whose
// last filter is LZMA2) and returns the number of bytes occupied by the whole
// stream including its terminating 0x00 control byte.
//
// This only parses chunk framing (control bytes and size headers); it never
// decompresses payloads. It is used to obtain the *actual* Compressed Data
// length for bidirectional cross-checks against Block Headers and Index
// records.
bool lzma2_stream_length(const std::uint8_t *data, std::size_t avail,
                         std::size_t &consumed, ErrorCode &error);

} // namespace xz_audit::detail
