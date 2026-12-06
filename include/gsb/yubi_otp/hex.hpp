#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace gsb::yubi {

// 返回十六进制 nibble 的数值 0..15；非法字符返回 -1。同时接受大小写。
inline constexpr int hex_nibble_value(char c) noexcept {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// 严格十六进制解码：要求偶数长度且全部为十六进制字符，成功返回 true。
inline bool hex_decode(std::string_view text, std::vector<uint8_t>& out) {
  out.clear();
  if ((text.size() & 1U) != 0) return false;
  out.reserve(text.size() / 2);
  for (std::size_t i = 0; i < text.size(); i += 2) {
    const int high = hex_nibble_value(text[i]);
    const int low = hex_nibble_value(text[i + 1]);
    if (high < 0 || low < 0) return false;
    out.push_back(static_cast<uint8_t>((high << 4) | low));
  }
  return true;
}

// 严格解码到固定长度数组；长度不符或含非法字符返回 false。
template <std::size_t N>
inline bool hex_decode_fixed(std::string_view text, std::array<uint8_t, N>& out) {
  if (text.size() != N * 2) return false;
  for (std::size_t i = 0; i < N; ++i) {
    const int high = hex_nibble_value(text[2 * i]);
    const int low = hex_nibble_value(text[2 * i + 1]);
    if (high < 0 || low < 0) return false;
    out[i] = static_cast<uint8_t>((high << 4) | low);
  }
  return true;
}

inline std::string hex_encode(const uint8_t* data, std::size_t length) {
  static constexpr char kDigits[] = "0123456789abcdef";
  std::string result;
  result.resize(length * 2);
  for (std::size_t i = 0; i < length; ++i) {
    result[2 * i] = kDigits[data[i] >> 4];
    result[2 * i + 1] = kDigits[data[i] & 0x0F];
  }
  return result;
}

template <std::size_t N>
inline std::string hex_encode(const std::array<uint8_t, N>& bytes) {
  return hex_encode(bytes.data(), bytes.size());
}

}  // namespace gsb::yubi
