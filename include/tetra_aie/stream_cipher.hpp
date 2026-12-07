#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace tetra {

// Symmetric stream-cipher primitive: a SHA-256 counter-mode keystream
// keyed by a 256-bit session key and the 128-bit slot IV. The same
// function encrypts and decrypts. Keystream block i is
//   SHA-256(key || iv || counter_i_be32).
std::vector<std::uint8_t>
applyStreamCipher(const std::array<std::uint8_t, 32>& key,
                  const std::array<std::uint8_t, 16>& iv,
                  const std::vector<std::uint8_t>& input);

} // namespace tetra
