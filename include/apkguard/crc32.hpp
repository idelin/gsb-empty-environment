#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace apkguard {

namespace detail {

inline const std::array<uint32_t, 256>& crc32Table() {
  static const std::array<uint32_t, 256> table = [] {
    std::array<uint32_t, 256> generated{};
    for (uint32_t i = 0; i < 256; ++i) {
      uint32_t crc = i;
      for (int bit = 0; bit < 8; ++bit) {
        if ((crc & 1u) != 0) {
          crc = 0xedb88320u ^ (crc >> 1);
        } else {
          crc >>= 1;
        }
      }
      generated[i] = crc;
    }
    return generated;
  }();
  return table;
}

}  // namespace detail

// ZIP/PNG style CRC-32 (polynomial 0xEDB88320 reflected), matching the
// CRC-32 fields stored in ZIP local and central directory headers.
class Crc32 {
 public:
  Crc32() : crc_(0xffffffffu) {}

  void update(const uint8_t* data, size_t length) {
    const std::array<uint32_t, 256>& table = detail::crc32Table();
    uint32_t crc = crc_;
    for (size_t i = 0; i < length; ++i) {
      uint8_t index = static_cast<uint8_t>((crc ^ static_cast<uint32_t>(data[i])) & 0xffu);
      crc = (crc >> 8) ^ table[index];
    }
    crc_ = crc;
  }

  void update(const std::vector<uint8_t>& bytes) {
    update(bytes.data(), bytes.size());
  }

  uint32_t finalize() const { return crc_ ^ 0xffffffffu; }

  static uint32_t compute(const uint8_t* data, size_t length) {
    Crc32 crc;
    crc.update(data, length);
    return crc.finalize();
  }

  static uint32_t compute(const std::vector<uint8_t>& bytes) {
    return compute(bytes.data(), bytes.size());
  }

 private:
  uint32_t crc_;
};

}  // namespace apkguard
