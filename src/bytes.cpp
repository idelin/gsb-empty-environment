#include "gsb/auth/bytes.hpp"

#include <cctype>

namespace gsb::auth {

bool constantTimeEqual(ByteSpan a, ByteSpan b) {
  if (a.size() != b.size()) {
    return false;
  }
  std::uint8_t diff = 0;
  for (std::size_t i = 0; i < a.size(); ++i) {
    diff = static_cast<std::uint8_t>(diff ^ static_cast<std::uint8_t>(a[i] ^ b[i]));
  }
  return diff == 0;
}

bool isValidUtf8(ByteSpan bytes) {
  std::size_t i = 0;
  while (i < bytes.size()) {
    const std::uint8_t first = bytes[i];
    std::size_t expected = 0;
    std::uint32_t codepoint = 0;

    if (first <= 0x7F) {
      expected = 1;
      codepoint = first;
    } else if ((first & 0xE0) == 0xC0) {
      expected = 2;
      codepoint = first & 0x1F;
    } else if ((first & 0xF0) == 0xE0) {
      expected = 3;
      codepoint = first & 0x0F;
    } else if ((first & 0xF8) == 0xF0) {
      expected = 4;
      codepoint = first & 0x07;
    } else {
      return false;
    }

    if (i + expected > bytes.size()) {
      return false;
    }
    for (std::size_t j = 1; j < expected; ++j) {
      const std::uint8_t cont = bytes[i + j];
      if ((cont & 0xC0) != 0x80) {
        return false;
      }
      codepoint = (codepoint << 6) | (cont & 0x3F);
    }

    if ((expected == 2 && codepoint < 0x80) ||
        (expected == 3 && codepoint < 0x800) ||
        (expected == 4 && codepoint < 0x10000) ||
        codepoint > 0x10FFFF ||
        (codepoint >= 0xD800 && codepoint <= 0xDFFF)) {
      return false;
    }
    i += expected;
  }
  return true;
}

std::string toHex(ByteSpan bytes) {
  static const char kDigits[] = "0123456789abcdef";
  std::string out;
  out.resize(bytes.size() * 2);
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    out[i * 2] = kDigits[(bytes[i] >> 4) & 0x0F];
    out[i * 2 + 1] = kDigits[bytes[i] & 0x0F];
  }
  return out;
}

Bytes hexToBytes(const std::string& hex) {
  Bytes out;
  if (hex.size() % 2 != 0) {
    return out;
  }
  out.resize(hex.size() / 2);
  for (std::size_t i = 0; i < out.size(); ++i) {
    for (std::size_t nibble = 0; nibble < 2; ++nibble) {
      char c = hex[i * 2 + nibble];
      int value;
      if (c >= '0' && c <= '9') {
        value = c - '0';
      } else if (c >= 'a' && c <= 'f') {
        value = c - 'a' + 10;
      } else if (c >= 'A' && c <= 'F') {
        value = c - 'A' + 10;
      } else {
        return Bytes();
      }
      out[i] = static_cast<std::uint8_t>(out[i] | (value << (nibble == 0 ? 4 : 0)));
    }
  }
  return out;
}

}  // namespace gsb::auth
