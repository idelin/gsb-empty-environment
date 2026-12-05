#pragma once

#include "wmbus/bytes.hpp"

#include <cstddef>
#include <cstdint>

namespace wmbus {

// AES-128-CMAC (RFC 4493 / NIST SP 800-38B). The key must be 16 bytes.
// Returns the full 16-byte MAC, or an empty vector on a bad key.
Bytes aesCmac(const Bytes& key, const Byte* message, std::size_t length);
Bytes aesCmac(const Bytes& key, ByteView message);
Bytes aesCmac(const Bytes& key, const Bytes& message);

// First `truncatedLength` bytes of the CMAC output (OMS mode 7 uses 8).
Bytes aesCmacTruncated(const Bytes& key, ByteView message,
                      std::size_t truncatedLength);

} // namespace wmbus
