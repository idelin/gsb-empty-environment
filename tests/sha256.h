#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace avb_audit_test {

// Minimal, dependency-free SHA-256 used only by the unit-test mock
// signature scheme. The audit library itself never hashes or signs.
class Sha256 {
 public:
  Sha256();

  void Update(const uint8_t* data, size_t length);
  void Update(const std::vector<uint8_t>& data);

  std::array<uint8_t, 32> Final();

  static std::array<uint8_t, 32> Hash(const uint8_t* data, size_t length);
  static std::array<uint8_t, 32> Hash(const std::vector<uint8_t>& data);

 private:
  void Transform(const uint8_t* block);

  uint32_t state_[8];
  uint64_t bit_length_ = 0;
  size_t buffer_length_ = 0;
  uint8_t buffer_[64];
};

std::vector<uint8_t> DigestVector(const std::array<uint8_t, 32>& digest);
std::string ToHex(const std::array<uint8_t, 32>& digest);

}  // namespace avb_audit_test
