#pragma once

#include "isis/security/bytes.hpp"

#include <cstddef>

namespace isis::security {

enum class HashAlgorithm : std::uint8_t {
    Sha1,
    Sha224,
    Sha256,
    Sha384,
    Sha512,
};

std::size_t digest_bytes(HashAlgorithm algorithm) noexcept;
std::size_t hmac_block_bytes(HashAlgorithm algorithm) noexcept;
const char* to_string(HashAlgorithm algorithm) noexcept;

Bytes digest(HashAlgorithm algorithm, const Bytes& message);
Bytes hmac(HashAlgorithm algorithm, const Bytes& key, const Bytes& message);

// Comparing MACs in this way avoids an early-exit comparison oracle.
bool constant_time_equal(const Bytes& lhs, const Bytes& rhs) noexcept;

} // namespace isis::security
