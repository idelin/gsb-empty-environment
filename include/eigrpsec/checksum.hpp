// eigrpsec/checksum.hpp - RFC 1071 one's-complement Internet checksum.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace eigrpsec {

// Returns the 16-bit one's-complement checksum value for the buffer
// (the value that should be stored in the checksum field). Odd-length
// buffers are padded with a zero trailing octet per RFC 1071.
uint16_t ipOnesComplementChecksum(const uint8_t* data, std::size_t length);
uint16_t ipOnesComplementChecksum(const std::vector<uint8_t>& data);

// Zeroes the EIGRP checksum field (header offset 2, two octets) and writes
// the recomputed checksum back into the packet.
void patchEigrpChecksum(std::vector<uint8_t>& packet);

// Computes the checksum of an EIGRP packet while treating the checksum
// field at offset 2 as zero (used for verification and HMAC input).
uint16_t eigrpChecksumWithFieldZeroed(const uint8_t* packet, std::size_t length);

} // namespace eigrpsec
