#pragma once

#include "ldacs/common.hpp"
#include "ldacs/frame.hpp"

namespace ldacs {

using Nonce = std::array<uint8_t, NONCE_SIZE>;

// Build the unique 12-byte AES-GCM nonce directly from the frame identity and
// counters:
//   bytes 0..2  : 24-bit ICAO address
//   bytes 3..4  : 16-bit GS-ID
//   byte  5     : channel identifier
//   byte  6     : direction (bit 0) | key epoch (bit 1)
//   bytes 7..9  : 24-bit superframe counter
//   bytes 10..11: 16-bit multiframe counter
// Because every field is embedded losslessly, two frames under the same key
// never share a nonce as long as their identity/counter tuple differs; the
// anti-replay window additionally rejects repeated/rollback counters.
Nonce buildNonce(const FrameHeader& header);

// Canonical nonce context used by diagnostics and tests.
Bytes nonceContext(const FrameHeader& header);

} // namespace ldacs
