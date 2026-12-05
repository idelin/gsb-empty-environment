#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace iec62351_6::crypto {

std::array<uint8_t, 32> sha256(const uint8_t* data, size_t size);

std::array<uint8_t, 32> hmacSha256(const std::vector<uint8_t>& key,
                                   const uint8_t* data, size_t size);

std::array<uint8_t, 16> aes128EncryptBlock(const std::array<uint8_t, 16>& key,
                                           const std::array<uint8_t, 16>& block);

std::array<uint8_t, 16> aesGmac128(const std::array<uint8_t, 16>& key,
                                   const uint8_t* iv, size_t iv_size,
                                   const uint8_t* authenticated_data,
                                   size_t authenticated_data_size);

bool constantTimeEqual(const uint8_t* left, const uint8_t* right, size_t size);

}  // namespace iec62351_6::crypto
