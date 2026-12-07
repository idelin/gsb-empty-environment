#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace tetra {

// Incremental SHA-256 (FIPS 180-4), standard library only.
class Sha256 {
public:
  Sha256();
  void update(const std::uint8_t* data, std::size_t len);
  void update(const std::vector<std::uint8_t>& data) {
    update(data.data(), data.size());
  }
  std::array<std::uint8_t, 32> final();

private:
  void processBlock(const std::uint8_t* block);

  std::uint32_t h_[8];
  std::uint64_t total_len_ = 0;
  std::array<std::uint8_t, 64> buffer_{};
  std::size_t buffer_len_ = 0;
};

std::array<std::uint8_t, 32> sha256(const std::uint8_t* data, std::size_t len);
std::array<std::uint8_t, 32> sha256(const std::vector<std::uint8_t>& data);

// HMAC-SHA-256 (RFC 2104).
std::array<std::uint8_t, 32> hmacSha256(const std::uint8_t* key,
                                        std::size_t key_len,
                                        const std::uint8_t* data,
                                        std::size_t data_len);
std::array<std::uint8_t, 32> hmacSha256(const std::vector<std::uint8_t>& key,
                                        const std::vector<std::uint8_t>& data);

} // namespace tetra
