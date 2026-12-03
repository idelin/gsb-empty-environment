#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "tcg_opal/types.hpp"

namespace tcg::opal {

using Sha256Digest = std::array<Byte, 32>;

// FIPS 180-4 SHA-256 over a single contiguous buffer.
Sha256Digest sha256(ByteView input);
Sha256Digest sha256(const std::vector<Byte>& input);
Sha256Digest sha256String(const std::string& input);

// Constant-time byte comparison. Returns true only when both lengths match
// and every byte is equal; no early exit on mismatch.
bool constantTimeEqual(ByteView left, ByteView right);
bool constantTimeEqual(const Sha256Digest& left, const Sha256Digest& right);

std::string toHex(const Sha256Digest& digest);

} // namespace tcg::opal
