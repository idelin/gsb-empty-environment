#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace s3bs {

using Sha256Digest = std::array<std::uint8_t, 32>;

// Streaming SHA-256 (FIPS 180-4), standard library only.
class Sha256 {
 public:
  Sha256() noexcept;

  void Update(const std::uint8_t* data, std::size_t size) noexcept;
  void Update(const std::vector<std::uint8_t>& data) noexcept;
  void Update(std::string_view data) noexcept;

  Sha256Digest Final() noexcept;

  static Sha256Digest Hash(const std::uint8_t* data, std::size_t size) noexcept;
  static Sha256Digest Hash(const std::vector<std::uint8_t>& data) noexcept;

  static std::string ToHex(const Sha256Digest& digest);

  // Parses 64 hex characters (case-insensitive, no separators).
  // Returns false on any malformed input.
  static bool FromHex(std::string_view hex, Sha256Digest& out) noexcept;

  // Constant-time comparison of two digests.
  static bool ConstantTimeEqual(const Sha256Digest& a,
                                const Sha256Digest& b) noexcept;

 private:
  void Compress(const std::uint8_t block[64]) noexcept;

  std::uint32_t state_[8]{};
  std::uint64_t bit_length_ = 0;
  std::uint8_t buffer_[64]{};
  std::size_t buffer_len_ = 0;
  bool finalized_ = false;
};

// Convenience wrappers used by the verification engine.
Sha256Digest ComputeSha256(const std::vector<std::uint8_t>& data) noexcept;
Sha256Digest ComputeSha256(const std::uint8_t* data, std::size_t size) noexcept;
std::string Sha256Hex(const std::vector<std::uint8_t>& data);

}  // namespace s3bs
