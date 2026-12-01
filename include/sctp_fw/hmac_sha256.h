#ifndef SCTP_FW_HMAC_SHA256_H
#define SCTP_FW_HMAC_SHA256_H

#include <array>
#include <cstddef>
#include <cstdint>

namespace sctp_fw {

using Sha256Digest = std::array<std::uint8_t, 32>;

Sha256Digest sha256(const std::uint8_t* data, std::size_t length) noexcept;
Sha256Digest hmac_sha256(const std::uint8_t* key, std::size_t key_length,
                         const std::uint8_t* data, std::size_t data_length) noexcept;

bool constant_time_equal(const std::uint8_t* left, const std::uint8_t* right,
                         std::size_t length) noexcept;

}  // namespace sctp_fw

#endif
