#ifndef DNSSEC_BASE32HEX_HPP
#define DNSSEC_BASE32HEX_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "dnssec/common.hpp"

namespace dnssec {

// Base32 Encoding with Extended Hex Alphabet (RFC 4648 section 7).  NSEC3
// owner names use the lower-case form without "=" padding.
Result<std::string> base32_hex_encode(const std::uint8_t* data,
                                      std::size_t length);
Result<std::string> base32_hex_encode(const std::vector<std::uint8_t>& data);

// Decoder accepts upper- or lower-case input and tolerates padding.
Result<std::vector<std::uint8_t>> base32_hex_decode(const std::string& encoded);

}  // namespace dnssec

#endif  // DNSSEC_BASE32HEX_HPP
