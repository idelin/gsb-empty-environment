#pragma once

#include "tcp_ao/byte_span.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace tcp_ao {

enum class MacAlgorithm : uint8_t {
    HmacSha1_96 = 0,
    Aes128Cmac_96 = 1,
};

const char* mac_algorithm_name(MacAlgorithm algorithm);
std::size_t traffic_key_length(MacAlgorithm algorithm);
std::size_t mac_length(MacAlgorithm algorithm);

std::array<uint8_t, 20> hmac_sha1(ByteView key, ByteView message);

std::array<uint8_t, 16> aes128_cmac(ByteView key, ByteView message);

// RFC 4615 AES-CMAC-PRF-128. A non-16-byte master key is first CMACed with
// the all-zero AES key.
std::array<uint8_t, 16> aes_cmac_prf_128(ByteView master_key, ByteView input);

std::array<uint8_t, 12> compute_mac_96(MacAlgorithm algorithm, ByteView traffic_key,
                                      ByteView message);

// RFC 5926 counter-mode KDF input is i || Label || Context || Output_Length,
// where i starts at one and Output_Length is a big-endian 16-bit bit count.
std::vector<uint8_t> derive_rfc5926_traffic_key(MacAlgorithm algorithm,
                                                ByteView master_key,
                                                ByteView connection_context);

} // namespace tcp_ao
