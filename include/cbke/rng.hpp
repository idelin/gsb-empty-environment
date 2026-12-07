#pragma once

#include "cbke/common.hpp"

namespace cbke {

/// Fills `out` with cryptographically usable random bytes using the platform
/// CSPRNG (arc4random_buf / getrandom / /dev/urandom). The library itself
/// never links a third-party crypto or randomness dependency.
void random_bytes(std::uint8_t* out, std::size_t length);
Bytes random_bytes(std::size_t length);

} // namespace cbke
