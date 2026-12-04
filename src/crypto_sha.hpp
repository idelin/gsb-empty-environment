#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace nvme_dhchap {

using Bytes = std::vector<std::uint8_t>;

Bytes sha256_digest(const std::uint8_t* data, std::size_t length);
Bytes sha384_digest(const std::uint8_t* data, std::size_t length);
Bytes sha512_digest(const std::uint8_t* data, std::size_t length);

// HMAC with the SHA-2 family selected by @alg (1=SHA-256, 2=SHA-384,
// 3=SHA-512, matching nvme_dhchap::HashId values).
Bytes hmac_sha(std::uint8_t alg, const std::uint8_t* key,
               std::size_t key_length, const std::uint8_t* message,
               std::size_t message_length);

} // namespace nvme_dhchap
