#include "trillsec/types.hpp"

#include <cstdio>
#include <string>

namespace trillsec {

bool MacAddress::isBroadcast() const {
  for (uint8_t octet : octets) {
    if (octet != 0xFFU) {
      return false;
    }
  }
  return true;
}

bool MacAddress::isMulticast() const {
  return (static_cast<unsigned>(octets[0]) & 0x01U) != 0U;
}

std::string MacAddress::toString() const {
  char buffer[18];
  std::snprintf(buffer, sizeof(buffer), "%02X:%02X:%02X:%02X:%02X:%02X",
                static_cast<unsigned>(octets[0]),
                static_cast<unsigned>(octets[1]),
                static_cast<unsigned>(octets[2]),
                static_cast<unsigned>(octets[3]),
                static_cast<unsigned>(octets[4]),
                static_cast<unsigned>(octets[5]));
  return std::string(buffer);
}

namespace {

bool isHexDigit(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
         (c >= 'A' && c <= 'F');
}

int hexValue(char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  return c - 'A' + 10;
}

} // namespace

bool MacAddress::tryParse(const std::string& text, MacAddress& out) {
  MacAddress parsed;
  size_t cursor = 0;

  for (size_t index = 0; index < 6U; ++index) {
    if (cursor >= text.size()) {
      return false;
    }
    int digits = 0;
    int value = 0;
    while (digits < 2 && cursor < text.size() && isHexDigit(text[cursor])) {
      value = value * 16 + hexValue(text[cursor]);
      ++cursor;
      ++digits;
    }
    if (digits == 0) {
      return false;
    }
    parsed.octets[index] = static_cast<uint8_t>(value & 0xFF);
    if (index < 5U) {
      if (cursor >= text.size() ||
          (text[cursor] != ':' && text[cursor] != '-')) {
        return false;
      }
      ++cursor;
    }
  }

  if (cursor != text.size()) {
    return false;
  }
  out = parsed;
  return true;
}

} // namespace trillsec
