#pragma once

#include "nas5g/types.hpp"

#include <cstring>

namespace nas5g {

inline uint16_t readBe16(const uint8_t* pointer) {
  return static_cast<uint16_t>((static_cast<uint16_t>(pointer[0]) << 8) |
                               static_cast<uint16_t>(pointer[1]));
}

inline uint32_t readBe32(const uint8_t* pointer) {
  return (static_cast<uint32_t>(pointer[0]) << 24) |
         (static_cast<uint32_t>(pointer[1]) << 16) |
         (static_cast<uint32_t>(pointer[2]) << 8) |
         static_cast<uint32_t>(pointer[3]);
}

inline void writeBe16(uint8_t* pointer, uint16_t value) {
  pointer[0] = static_cast<uint8_t>((value >> 8) & 0xFFu);
  pointer[1] = static_cast<uint8_t>(value & 0xFFu);
}

inline void writeBe32(uint8_t* pointer, uint32_t value) {
  pointer[0] = static_cast<uint8_t>((value >> 24) & 0xFFu);
  pointer[1] = static_cast<uint8_t>((value >> 16) & 0xFFu);
  pointer[2] = static_cast<uint8_t>((value >> 8) & 0xFFu);
  pointer[3] = static_cast<uint8_t>(value & 0xFFu);
}

// Constant-time comparison for MAC / key material checks.
inline bool constantTimeEqual(const uint8_t* left, const uint8_t* right,
                              size_t length) {
  uint8_t difference = 0;
  for (size_t index = 0; index < length; ++index) {
    difference = static_cast<uint8_t>(difference | (left[index] ^ right[index]));
  }
  return difference == 0;
}

inline bool constantTimeEqual(const ByteVector& left,
                              const ByteVector& right) {
  if (left.size() != right.size()) {
    return false;
  }
  return constantTimeEqual(left.data(), right.data(), left.size());
}

inline std::string toHex(const uint8_t* data, size_t length) {
  static const char kDigits[] = "0123456789abcdef";
  std::string result;
  result.resize(length * 2);
  for (size_t i = 0; i < length; ++i) {
    result[i * 2] = kDigits[(data[i] >> 4) & 0x0F];
    result[i * 2 + 1] = kDigits[data[i] & 0x0F];
  }
  return result;
}

inline std::string toHex(ByteSpan span) { return toHex(span.data(), span.size()); }

}  // namespace nas5g
