#pragma once

#include "cmc_verify/common.hpp"

#include <array>
#include <cstdint>

namespace cmc_verify {

constexpr size_t kSha256DigestSize = 32;
constexpr size_t kSha256BlockSize = 64;

// Streaming SHA-256 (FIPS 180-4), implemented from scratch with no external
// dependency.
class Sha256 {
 public:
  Sha256();

  void update(ByteSpan data);
  void update(const Bytes& data) { update(ByteSpan(data.data(), data.size())); }

  // Finalizes and returns the 32-byte digest. The object is reset so it can
  // be reused.
  Bytes finalize();

  static Bytes hash(ByteSpan data);
  static Bytes hash(const Bytes& data) { return hash(ByteSpan(data.data(), data.size())); }

 private:
  std::array<std::uint32_t, 8> state_{};
  std::array<Byte, kSha256BlockSize> buffer_{};
  size_t bufferLen_ = 0;
  std::uint64_t totalBits_ = 0;
};

Bytes sha256(ByteSpan data);

}  // namespace cmc_verify
