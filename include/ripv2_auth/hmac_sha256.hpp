#pragma once

#include "ripv2_auth/sha256.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace ripauth {

Sha256Digest hmac_sha256(const uint8_t* key,
                         size_t key_length,
                         const uint8_t* message,
                         size_t message_length);

Sha256Digest hmac_sha256(const std::vector<uint8_t>& key,
                         const std::vector<uint8_t>& message);

std::vector<uint8_t> rfc4822_apad_sha256();

}  // namespace ripauth
