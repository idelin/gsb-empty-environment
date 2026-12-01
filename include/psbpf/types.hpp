#pragma once

#include <array>
#include <cstdio>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace psbpf {

enum class IpFamily : uint8_t {
  V4 = 4,
  V6 = 16,
};

// Fixed 16-byte address storage in network (big-endian) byte order.
// IPv4 addresses occupy the first four bytes.
struct IpAddr {
  std::array<uint8_t, 16> bytes{};
  IpFamily family = IpFamily::V4;

  bool is_v4() const noexcept { return family == IpFamily::V4; }
  bool is_v6() const noexcept { return family == IpFamily::V6; }

  // Returns bit `bit_index` (0 = most significant bit of byte 0).
  uint8_t bit_at(std::size_t bit_index) const noexcept {
    const std::size_t byte_index = bit_index >> 3;
    const unsigned shift = 7u - static_cast<unsigned>(bit_index & 7u);
    return static_cast<uint8_t>((bytes[byte_index] >> shift) & 1u);
  }

  // IPv4 only: returns the address in host byte order.
  uint32_t ipv4_host_u32() const noexcept {
    return (static_cast<uint32_t>(bytes[0]) << 24) |
           (static_cast<uint32_t>(bytes[1]) << 16) |
           (static_cast<uint32_t>(bytes[2]) << 8) |
           static_cast<uint32_t>(bytes[3]);
  }

  std::string to_string() const;
};

std::optional<IpAddr> parse_ipv4(const std::string& text);
std::optional<IpAddr> parse_ipv6(const std::string& text);
std::optional<IpAddr> parse_ip(const std::string& text);
std::optional<uint32_t> parse_ipv4_u32(const std::string& text);

struct Cidr {
  IpAddr network;
  uint8_t prefix_len = 0;

  static std::optional<Cidr> parse(const std::string& text);

  bool contains(const IpAddr& address) const noexcept;
  std::string to_string() const;
};

enum class PolicyAction : uint32_t {
  Allow = 0,
  Deny = 1,
  RateLimit = 2,
};

const char* policy_action_name(PolicyAction action) noexcept;

// Immutable policy value stored inside a published generation bank.
struct PolicyDecision {
  uint64_t rule_id = 0;
  uint32_t priority = 0;
  PolicyAction action = PolicyAction::Allow;

  static PolicyDecision allow(uint64_t rule_id, uint32_t priority = 0) noexcept {
    return PolicyDecision{rule_id, priority, PolicyAction::Allow};
  }
  static PolicyDecision deny(uint64_t rule_id, uint32_t priority = 0) noexcept {
    return PolicyDecision{rule_id, priority, PolicyAction::Deny};
  }
  static PolicyDecision rate_limit(uint64_t rule_id, uint32_t priority = 0) noexcept {
    return PolicyDecision{rule_id, priority, PolicyAction::RateLimit};
  }

  bool operator==(const PolicyDecision& other) const noexcept {
    return rule_id == other.rule_id && priority == other.priority &&
           action == other.action;
  }
  bool operator!=(const PolicyDecision& other) const noexcept {
    return !(*this == other);
  }
};

// Compact IPv4 five-tuple used as an exact-match Hash/PerCpuHash key.
// Addresses and ports are stored in host byte order.
struct FlowKey {
  uint32_t src_ip = 0;
  uint32_t dst_ip = 0;
  uint16_t src_port = 0;
  uint16_t dst_port = 0;
  uint8_t proto = 0;  // 6 = TCP, 17 = UDP, 1 = ICMP

  bool operator==(const FlowKey& other) const noexcept {
    return src_ip == other.src_ip && dst_ip == other.dst_ip &&
           src_port == other.src_port && dst_port == other.dst_port &&
           proto == other.proto;
  }
  bool operator!=(const FlowKey& other) const noexcept {
    return !(*this == other);
  }

  static FlowKey v4(uint32_t src_ip, uint32_t dst_ip, uint16_t src_port,
                    uint16_t dst_port, uint8_t proto) noexcept {
    FlowKey key;
    key.src_ip = src_ip;
    key.dst_ip = dst_ip;
    key.src_port = src_port;
    key.dst_port = dst_port;
    key.proto = proto;
    return key;
  }

  static FlowKey tcp_v4(const std::string& src, uint16_t src_port,
                       const std::string& dst, uint16_t dst_port) {
    return FlowKey::v4(parse_ipv4_u32(src).value_or(0),
                       parse_ipv4_u32(dst).value_or(0), src_port, dst_port, 6);
  }

  static FlowKey udp_v4(const std::string& src, uint16_t src_port,
                        const std::string& dst, uint16_t dst_port) {
    return FlowKey::v4(parse_ipv4_u32(src).value_or(0),
                       parse_ipv4_u32(dst).value_or(0), src_port, dst_port, 17);
  }

  std::string to_string() const;
};

// FNV-1a over the explicit FlowKey fields (padding bytes are ignored).
struct FlowKeyHash {
  std::size_t operator()(const FlowKey& key) const noexcept;
};

// FNV-1a 64-bit helper used by the generic flat hash table.
uint64_t fnv1a64_bytes(const void* data, std::size_t length) noexcept;

template <typename T>
struct DefaultHash {
  std::size_t operator()(const T& value) const noexcept {
    static_assert(std::is_trivially_copyable<T>::value,
                  "DefaultHash only supports trivially copyable keys");
    return static_cast<std::size_t>(fnv1a64_bytes(&value, sizeof(T)));
  }
};

// FlowKey contains padding bytes that are not part of the key identity;
// route the default hash through the explicit field-wise hasher so keys
// constructed at different call sites always compare equal.
template <>
struct DefaultHash<FlowKey> {
  std::size_t operator()(const FlowKey& key) const noexcept {
    return FlowKeyHash{}(key);
  }
};

namespace detail {

inline int hex_digit_value(char c) noexcept {
  if (c >= '0' && c <= '9') return static_cast<int>(c - '0');
  if (c >= 'a' && c <= 'f') return static_cast<int>(c - 'a' + 10);
  if (c >= 'A' && c <= 'F') return static_cast<int>(c - 'A' + 10);
  return -1;
}

inline std::vector<std::string> split_string(const std::string& text,
                                            char separator) {
  std::vector<std::string> parts;
  std::size_t start = 0;
  while (true) {
    const std::size_t pos = text.find(separator, start);
    if (pos == std::string::npos) {
      parts.push_back(text.substr(start));
      break;
    }
    parts.push_back(text.substr(start, pos - start));
    start = pos + 1;
  }
  return parts;
}

inline bool parse_decimal_u8(const std::string& text, uint8_t& value_out) {
  if (text.empty() || text.size() > 3U) return false;
  unsigned value = 0;
  for (char c : text) {
    if (c < '0' || c > '9') return false;
    value = value * 10U + static_cast<unsigned>(c - '0');
    if (value > 255U) return false;
  }
  value_out = static_cast<uint8_t>(value);
  return true;
}

inline bool parse_hex_group(const std::string& text, uint16_t& group_out) {
  if (text.empty() || text.size() > 4U) return false;
  uint32_t value = 0;
  for (char c : text) {
    const int digit = hex_digit_value(c);
    if (digit < 0) return false;
    value = (value << 4) | static_cast<uint32_t>(digit);
  }
  if (value > 0xFFFFU) return false;
  group_out = static_cast<uint16_t>(value);
  return true;
}

inline bool parse_ipv6_side(const std::string& side,
                            std::vector<uint16_t>& groups) {
  if (side.empty()) return true;
  const std::vector<std::string> tokens = split_string(side, ':');
  for (const std::string& token : tokens) {
    if (token.find('.') != std::string::npos) {
      const std::optional<IpAddr> v4 = parse_ipv4(token);
      if (!v4.has_value()) return false;
      groups.push_back(static_cast<uint16_t>(
          (static_cast<uint16_t>(v4->bytes[0]) << 8) |
          static_cast<uint16_t>(v4->bytes[1])));
      groups.push_back(static_cast<uint16_t>(
          (static_cast<uint16_t>(v4->bytes[2]) << 8) |
          static_cast<uint16_t>(v4->bytes[3])));
    } else {
      uint16_t group = 0;
      if (!parse_hex_group(token, group)) return false;
      groups.push_back(group);
    }
  }
  return true;
}

inline std::string format_ipv4_u32(uint32_t address) {
  char buffer[16];
  std::snprintf(buffer, sizeof(buffer), "%u.%u.%u.%u",
                static_cast<unsigned>((address >> 24) & 0xFFU),
                static_cast<unsigned>((address >> 16) & 0xFFU),
                static_cast<unsigned>((address >> 8) & 0xFFU),
                static_cast<unsigned>(address & 0xFFU));
  return std::string(buffer);
}

}  // namespace detail

inline uint64_t fnv1a64_bytes(const void* data, std::size_t length) noexcept {
  const auto* bytes = static_cast<const unsigned char*>(data);
  uint64_t hash = 1469598103934665603ULL;
  for (std::size_t i = 0; i < length; ++i) {
    hash ^= static_cast<uint64_t>(bytes[i]);
    hash *= 1099511628211ULL;
  }
  return hash;
}

inline std::optional<IpAddr> parse_ipv4(const std::string& text) {
  const std::vector<std::string> parts = detail::split_string(text, '.');
  if (parts.size() != 4U) return std::nullopt;
  IpAddr address;
  address.family = IpFamily::V4;
  for (std::size_t i = 0; i < 4U; ++i) {
    uint8_t octet = 0;
    if (!detail::parse_decimal_u8(parts[i], octet)) return std::nullopt;
    address.bytes[i] = octet;
  }
  return address;
}

inline std::optional<uint32_t> parse_ipv4_u32(const std::string& text) {
  const std::optional<IpAddr> address = parse_ipv4(text);
  if (!address.has_value()) return std::nullopt;
  return address->ipv4_host_u32();
}

inline std::optional<IpAddr> parse_ipv6(const std::string& text) {
  if (text.empty()) return std::nullopt;

  std::vector<uint16_t> groups;
  const std::size_t compression = text.find("::");
  if (compression == std::string::npos) {
    if (!detail::parse_ipv6_side(text, groups)) return std::nullopt;
    if (groups.size() != 8U) return std::nullopt;
  } else {
    if (text.find("::", compression + 2U) != std::string::npos) {
      return std::nullopt;
    }
    const std::string head = text.substr(0, compression);
    const std::string tail = text.substr(compression + 2U);
    std::vector<uint16_t> head_groups;
    std::vector<uint16_t> tail_groups;
    if (!detail::parse_ipv6_side(head, head_groups)) return std::nullopt;
    if (!detail::parse_ipv6_side(tail, tail_groups)) return std::nullopt;

    const std::size_t explicit_groups = head_groups.size() + tail_groups.size();
    if (explicit_groups > 7U) return std::nullopt;
    const std::size_t zero_fill = 8U - explicit_groups;
    groups.reserve(8U);
    groups.insert(groups.end(), head_groups.begin(), head_groups.end());
    groups.insert(groups.end(), zero_fill, 0U);
    groups.insert(groups.end(), tail_groups.begin(), tail_groups.end());
    if (groups.size() != 8U) return std::nullopt;
  }

  IpAddr address;
  address.family = IpFamily::V6;
  for (std::size_t i = 0; i < 8U; ++i) {
    address.bytes[i * 2U] = static_cast<uint8_t>(groups[i] >> 8);
    address.bytes[i * 2U + 1U] = static_cast<uint8_t>(groups[i] & 0x00FFU);
  }
  return address;
}

inline std::optional<IpAddr> parse_ip(const std::string& text) {
  if (text.find(':') != std::string::npos) return parse_ipv6(text);
  if (text.find('.') != std::string::npos) return parse_ipv4(text);
  return std::nullopt;
}

inline std::optional<Cidr> Cidr::parse(const std::string& text) {
  const std::size_t slash = text.find('/');
  if (slash == std::string::npos || slash == 0U || slash + 1U >= text.size()) {
    return std::nullopt;
  }
  const std::string address_text = text.substr(0, slash);
  const std::string prefix_text = text.substr(slash + 1U);
  const std::optional<IpAddr> address = parse_ip(address_text);
  if (!address.has_value()) return std::nullopt;

  unsigned prefix = 0;
  for (char c : prefix_text) {
    if (c < '0' || c > '9') return std::nullopt;
    prefix = prefix * 10U + static_cast<unsigned>(c - '0');
    if (prefix > 128U) return std::nullopt;
  }
  const unsigned max_prefix = address->is_v4() ? 32U : 128U;
  if (prefix > max_prefix) return std::nullopt;

  Cidr cidr;
  cidr.network = *address;
  cidr.prefix_len = static_cast<uint8_t>(prefix);
  return cidr;
}

inline bool Cidr::contains(const IpAddr& address) const noexcept {
  if (address.family != network.family) return false;
  for (uint8_t bit = 0; bit < prefix_len; ++bit) {
    if (address.bit_at(static_cast<std::size_t>(bit)) !=
        network.bit_at(static_cast<std::size_t>(bit))) {
      return false;
    }
  }
  return true;
}

inline std::string Cidr::to_string() const {
  return network.to_string() + "/" + std::to_string(static_cast<unsigned>(prefix_len));
}

inline const char* policy_action_name(PolicyAction action) noexcept {
  switch (action) {
    case PolicyAction::Allow:
      return "allow";
    case PolicyAction::Deny:
      return "deny";
    case PolicyAction::RateLimit:
      return "rate_limit";
  }
  return "unknown";
}

inline std::string IpAddr::to_string() const {
  if (is_v4()) {
    return detail::format_ipv4_u32(ipv4_host_u32());
  }

  uint16_t groups[8];
  for (std::size_t i = 0; i < 8U; ++i) {
    groups[i] = static_cast<uint16_t>(
        (static_cast<uint16_t>(bytes[i * 2U]) << 8) |
        static_cast<uint16_t>(bytes[i * 2U + 1U]));
  }

  int best_start = -1;
  int best_length = 0;
  int current_start = -1;
  int current_length = 0;
  for (int i = 0; i < 8; ++i) {
    if (groups[static_cast<std::size_t>(i)] == 0) {
      if (current_length == 0) current_start = i;
      ++current_length;
      if (current_length > best_length) {
        best_length = current_length;
        best_start = current_start;
      }
    } else {
      current_length = 0;
      current_start = -1;
    }
  }

  std::string result;
  auto append_group = [&result](uint16_t group) {
    char buffer[8];
    std::snprintf(buffer, sizeof(buffer), "%x", static_cast<unsigned>(group));
    result += buffer;
  };

  if (best_length >= 2) {
    for (int i = 0; i < best_start; ++i) {
      if (i > 0) result.push_back(':');
      append_group(groups[static_cast<std::size_t>(i)]);
    }
    result += "::";
    for (int i = best_start + best_length; i < 8; ++i) {
      append_group(groups[static_cast<std::size_t>(i)]);
      if (i < 7) result.push_back(':');
    }
  } else {
    for (int i = 0; i < 8; ++i) {
      append_group(groups[static_cast<std::size_t>(i)]);
      if (i < 7) result.push_back(':');
    }
  }
  return result;
}

inline std::string FlowKey::to_string() const {
  return detail::format_ipv4_u32(src_ip) + ":" +
         std::to_string(static_cast<unsigned>(src_port)) + " -> " +
         detail::format_ipv4_u32(dst_ip) + ":" +
         std::to_string(static_cast<unsigned>(dst_port)) + "/proto" +
         std::to_string(static_cast<unsigned>(proto));
}

inline std::size_t FlowKeyHash::operator()(const FlowKey& key) const noexcept {
  uint64_t hash = 1469598103934665603ULL;
  auto feed = [&hash](const void* data, std::size_t length) {
    const auto* bytes = static_cast<const unsigned char*>(data);
    for (std::size_t i = 0; i < length; ++i) {
      hash ^= static_cast<uint64_t>(bytes[i]);
      hash *= 1099511628211ULL;
    }
  };
  feed(&key.src_ip, sizeof(key.src_ip));
  feed(&key.dst_ip, sizeof(key.dst_ip));
  feed(&key.src_port, sizeof(key.src_port));
  feed(&key.dst_port, sizeof(key.dst_port));
  feed(&key.proto, sizeof(key.proto));
  return static_cast<std::size_t>(hash);
}

}  // namespace psbpf
