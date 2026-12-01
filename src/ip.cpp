#include "ikev2_guard/ikev2_guard.hpp"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace ikev2guard {

namespace {

std::vector<std::string> splitOn(const std::string& text, char delimiter) {
  std::vector<std::string> parts;
  std::size_t start = 0;
  while (true) {
    std::size_t found = text.find(delimiter, start);
    if (found == std::string::npos) {
      parts.push_back(text.substr(start));
      break;
    }
    parts.push_back(text.substr(start, found - start));
    start = found + 1;
  }
  return parts;
}

bool parseDecimalOctet(const std::string& part, std::uint8_t& value) {
  if (part.empty() || part.size() > 3U) {
    return false;
  }
  unsigned int accumulated = 0;
  for (char ch : part) {
    if (ch < '0' || ch > '9') {
      return false;
    }
    accumulated = accumulated * 10U + static_cast<unsigned int>(ch - '0');
    if (accumulated > 255U) {
      return false;
    }
  }
  value = static_cast<std::uint8_t>(accumulated);
  return true;
}

bool parseHexGroup(const std::string& part, std::uint16_t& value) {
  if (part.empty() || part.size() > 4U) {
    return false;
  }
  unsigned int accumulated = 0;
  for (char ch : part) {
    unsigned int digit = 0;
    if (ch >= '0' && ch <= '9') {
      digit = static_cast<unsigned int>(ch - '0');
    } else if (ch >= 'a' && ch <= 'f') {
      digit = static_cast<unsigned int>(ch - 'a' + 10);
    } else if (ch >= 'A' && ch <= 'F') {
      digit = static_cast<unsigned int>(ch - 'A' + 10);
    } else {
      return false;
    }
    accumulated = (accumulated << 4) | digit;
    if (accumulated > 0xffffU) {
      return false;
    }
  }
  value = static_cast<std::uint16_t>(accumulated);
  return true;
}

} // namespace

IpAddress IpAddress::ipv4(std::uint8_t a, std::uint8_t b, std::uint8_t c,
                          std::uint8_t d) {
  IpAddress address;
  address.family = 4;
  address.bytes[0] = a;
  address.bytes[1] = b;
  address.bytes[2] = c;
  address.bytes[3] = d;
  return address;
}

IpAddress IpAddress::ipv4(const std::array<std::uint8_t, 4>& raw) {
  return ipv4(raw[0], raw[1], raw[2], raw[3]);
}

IpAddress IpAddress::ipv6(const std::array<std::uint8_t, 16>& raw) {
  IpAddress address;
  address.family = 6;
  address.bytes = raw;
  return address;
}

IpAddress IpAddress::parse(const std::string& text) {
  IpAddress invalid;
  if (text.empty()) {
    return invalid;
  }

  if (text.find(':') == std::string::npos) {
    const std::vector<std::string> octets = splitOn(text, '.');
    if (octets.size() != 4U) {
      return invalid;
    }
    std::array<std::uint8_t, 4> raw{};
    for (unsigned int i = 0; i < 4U; ++i) {
      if (!parseDecimalOctet(octets[i], raw[i])) {
        return invalid;
      }
    }
    return ipv4(raw);
  }

  std::string normalized = text;
  const std::size_t dot = normalized.find('.');
  if (dot != std::string::npos) {
    const std::size_t last_colon = normalized.rfind(':', dot);
    if (last_colon == std::string::npos) {
      return invalid;
    }
    const std::string v4_text = normalized.substr(last_colon + 1);
    const IpAddress v4 = parse(v4_text);
    if (v4.family != 4) {
      return invalid;
    }
    char replacement[16];
    std::snprintf(replacement, sizeof(replacement), "%02x%02x:%02x%02x",
                 static_cast<unsigned>(v4.bytes[0]),
                 static_cast<unsigned>(v4.bytes[1]),
                 static_cast<unsigned>(v4.bytes[2]),
                 static_cast<unsigned>(v4.bytes[3]));
    normalized = normalized.substr(0, last_colon + 1U) + replacement;
  }

  std::vector<std::string> groups;
  const std::size_t double_colon = normalized.find("::");
  if (double_colon != std::string::npos) {
    const std::string left = normalized.substr(0, double_colon);
    const std::string right = normalized.substr(double_colon + 2U);
    std::vector<std::string> left_groups;
    std::vector<std::string> right_groups;
    if (!left.empty()) {
      left_groups = splitOn(left, ':');
    }
    if (!right.empty()) {
      right_groups = splitOn(right, ':');
    }
    if (left_groups.size() + right_groups.size() > 7U) {
      return invalid;
    }
    groups = left_groups;
    groups.insert(groups.end(), 8U - left_groups.size() - right_groups.size(),
                   std::string("0"));
    groups.insert(groups.end(), right_groups.begin(), right_groups.end());
  } else {
    groups = splitOn(normalized, ':');
  }

  if (groups.size() != 8U) {
    return invalid;
  }

  std::array<std::uint8_t, 16> raw{};
  for (unsigned int i = 0; i < 8U; ++i) {
    std::uint16_t group = 0;
    if (!parseHexGroup(groups[i], group)) {
      return invalid;
    }
    raw[i * 2U] = static_cast<std::uint8_t>((group >> 8) & 0xffU);
    raw[i * 2U + 1U] = static_cast<std::uint8_t>(group & 0xffU);
  }
  return ipv6(raw);
}

int IpAddress::compareTo(const IpAddress& other) const {
  if (family != other.family) {
    return family < other.family ? -1 : 1;
  }
  const std::size_t byte_count = (family == 4) ? 4U : 16U;
  for (std::size_t i = 0; i < byte_count; ++i) {
    if (bytes[i] != other.bytes[i]) {
      return bytes[i] < other.bytes[i] ? -1 : 1;
    }
  }
  return 0;
}

bool IpAddress::operator==(const IpAddress& other) const {
  return compareTo(other) == 0;
}

std::string IpAddress::toString() const {
  char buffer[64];
  if (family == 4) {
    std::snprintf(buffer, sizeof(buffer), "%u.%u.%u.%u",
                  static_cast<unsigned>(bytes[0]),
                  static_cast<unsigned>(bytes[1]),
                  static_cast<unsigned>(bytes[2]),
                  static_cast<unsigned>(bytes[3]));
    return std::string(buffer);
  }
  if (family == 6) {
    std::snprintf(buffer, sizeof(buffer), "%02x%02x:%02x%02x:%02x%02x:"
                                         "%02x%02x:%02x%02x:%02x%02x:"
                                         "%02x%02x:%02x%02x",
                  static_cast<unsigned>(bytes[0]),
                  static_cast<unsigned>(bytes[1]),
                  static_cast<unsigned>(bytes[2]),
                  static_cast<unsigned>(bytes[3]),
                  static_cast<unsigned>(bytes[4]),
                  static_cast<unsigned>(bytes[5]),
                  static_cast<unsigned>(bytes[6]),
                  static_cast<unsigned>(bytes[7]),
                  static_cast<unsigned>(bytes[8]),
                  static_cast<unsigned>(bytes[9]),
                  static_cast<unsigned>(bytes[10]),
                  static_cast<unsigned>(bytes[11]),
                  static_cast<unsigned>(bytes[12]),
                  static_cast<unsigned>(bytes[13]),
                  static_cast<unsigned>(bytes[14]),
                  static_cast<unsigned>(bytes[15]));
    return std::string(buffer);
  }
  return "<unset-ip>";
}

bool Cidr::parse(const std::string& text, Cidr& out) {
  const std::size_t slash = text.find('/');
  if (slash == std::string::npos || slash == 0U) {
    return false;
  }
  const IpAddress network = IpAddress::parse(text.substr(0, slash));
  if (network.family == 0) {
    return false;
  }
  const std::string prefix_text = text.substr(slash + 1U);
  if (prefix_text.empty() || prefix_text.size() > 3U) {
    return false;
  }
  unsigned int prefix = 0;
  for (char ch : prefix_text) {
    if (ch < '0' || ch > '9') {
      return false;
    }
    prefix = prefix * 10U + static_cast<unsigned int>(ch - '0');
  }
  const unsigned int max_prefix = (network.family == 4) ? 32U : 128U;
  if (prefix > max_prefix) {
    return false;
  }
  out.network = network;
  out.prefix = static_cast<std::uint8_t>(prefix);
  return true;
}

bool Cidr::contains(const IpAddress& address) const {
  if (address.family != network.family) {
    return false;
  }
  const unsigned int total_bits = (network.family == 4) ? 32U : 128U;
  if (static_cast<unsigned int>(prefix) > total_bits) {
    return false;
  }
  const unsigned int full_bytes = static_cast<unsigned int>(prefix) / 8U;
  const unsigned int remaining_bits =
      static_cast<unsigned int>(prefix) % 8U;
  for (unsigned int i = 0; i < full_bytes; ++i) {
    if (network.bytes[i] != address.bytes[i]) {
      return false;
    }
  }
  if (remaining_bits != 0U) {
    const std::uint8_t mask =
        static_cast<std::uint8_t>(0xffU << (8U - remaining_bits));
    if ((network.bytes[full_bytes] & mask) !=
        (address.bytes[full_bytes] & mask)) {
      return false;
    }
  }
  return true;
}

} // namespace ikev2guard
