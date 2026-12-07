#include "dukpt_aes/bytes.hpp"

#include "dukpt_aes/error.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <utility>

namespace dukpt {

namespace {

int hex_nibble(char character) {
  const unsigned char value = static_cast<unsigned char>(character);
  if (value >= '0' && value <= '9') return value - '0';
  if (value >= 'a' && value <= 'f') return value - 'a' + 10;
  if (value >= 'A' && value <= 'F') return value - 'A' + 10;
  return -1;
}

}  // namespace

Bytes hex_decode(std::string_view hex) {
  if (hex.size() % 2 != 0) {
    throw DukptError(ErrorCode::InvalidHex, "hexadecimal input has odd length");
  }

  Bytes result;
  result.reserve(hex.size() / 2);
  for (std::size_t i = 0; i < hex.size(); i += 2) {
    const int high = hex_nibble(hex[i]);
    const int low = hex_nibble(hex[i + 1]);
    if (high < 0 || low < 0) {
      throw DukptError(ErrorCode::InvalidHex, "hexadecimal input contains a non-hex digit");
    }
    result.push_back(static_cast<Byte>((high << 4) | low));
  }
  return result;
}

std::string hex_encode(ByteView bytes, bool upper_case) {
  static constexpr char kLower[] = "0123456789abcdef";
  static constexpr char kUpper[] = "0123456789ABCDEF";
  const char* digits = upper_case ? kUpper : kLower;

  std::string result;
  result.resize(bytes.size() * 2);
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    result[i * 2] = digits[bytes[i] >> 4];
    result[i * 2 + 1] = digits[bytes[i] & 0x0F];
  }
  return result;
}

std::uint16_t load_be16(const Byte* pointer) {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(pointer[0]) << 8) |
                                    static_cast<std::uint16_t>(pointer[1]));
}

std::uint32_t load_be32(const Byte* pointer) {
  return (static_cast<std::uint32_t>(pointer[0]) << 24) |
         (static_cast<std::uint32_t>(pointer[1]) << 16) |
         (static_cast<std::uint32_t>(pointer[2]) << 8) |
         static_cast<std::uint32_t>(pointer[3]);
}

void store_be16(Byte* pointer, std::uint16_t value) {
  pointer[0] = static_cast<Byte>(value >> 8);
  pointer[1] = static_cast<Byte>(value & 0xFF);
}

void store_be32(Byte* pointer, std::uint32_t value) {
  pointer[0] = static_cast<Byte>(value >> 24);
  pointer[1] = static_cast<Byte>(value >> 16);
  pointer[2] = static_cast<Byte>(value >> 8);
  pointer[3] = static_cast<Byte>(value & 0xFF);
}

bool constant_time_equal(ByteView left, ByteView right) {
  if (left.size() != right.size()) return false;
  Byte difference = 0;
  for (std::size_t i = 0; i < left.size(); ++i) {
    difference |= static_cast<Byte>(left[i] ^ right[i]);
  }
  return difference == 0;
}

void zeroize(Bytes& bytes) noexcept {
  if (!bytes.empty()) {
    std::memset(bytes.data(), 0, bytes.size());
  }
}

}  // namespace dukpt
