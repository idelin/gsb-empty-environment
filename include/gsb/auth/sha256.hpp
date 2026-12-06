#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "gsb/auth/bytes.hpp"

namespace gsb::auth {

// SHA-256 (FIPS 180-4), pure standard C++17.
class Sha256 {
public:
  Sha256();

  void update(const std::uint8_t* data, std::size_t length);
  void update(ByteSpan data) { update(data.data(), data.size()); }

  std::array<std::uint8_t, 32> finalize();
  void finalize(std::uint8_t out[32]);

  static std::array<std::uint8_t, 32> hash(ByteSpan data);
  static void hash(ByteSpan data, std::uint8_t out[32]);

private:
  void compress(const std::uint8_t block[64]);

  std::uint32_t state_[8];
  std::uint64_t bit_length_;
  std::uint8_t buffer_[64];
  std::size_t buffer_length_;
  bool finalized_;
};

// HMAC-SHA-256 (RFC 2104), truncated tags are produced by the caller.
std::array<std::uint8_t, 32> hmacSha256(ByteSpan key, ByteSpan message);

}  // namespace gsb::auth
