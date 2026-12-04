#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace whart {

/// Non-owning view over a byte sequence.  The library never allocates for
/// inputs and never retains references past the duration of a call.
struct ByteView {
  const std::uint8_t* data = nullptr;
  std::size_t size = 0;

  constexpr ByteView() = default;
  constexpr ByteView(const std::uint8_t* bytes, std::size_t length)
      : data(bytes), size(length) {}

  const std::uint8_t* begin() const { return data; }
  const std::uint8_t* end() const { return data + size; }
  bool empty() const { return size == 0; }
};

inline ByteView view(const std::vector<std::uint8_t>& bytes) {
  return ByteView(bytes.data(), bytes.size());
}

using Key = std::array<std::uint8_t, 16>;
using Nonce = std::array<std::uint8_t, 13>;
using Mic = std::array<std::uint8_t, 4>;

constexpr std::uint64_t kAsnMask = 0xFFFFFFFFFFULL;  // 40 bit absolute slot

/// AES-128 block-encryption callback supplied by the embedding host.
/// The callback receives the selected 128-bit key on every invocation so a
/// single function can serve Join, Network and Session key domains.
using Aes128Block =
    std::function<void(const Key& key,
                       const std::array<std::uint8_t, 16>& input,
                       std::array<std::uint8_t, 16>& output)>;

enum class DlpduType : std::uint8_t {
  Advertise = 0,
  KeepAlive = 1,
  Disconnect = 2,
  Data = 3,
  Ack = 4,
};

enum class KeyType : std::uint8_t {
  Join = 0,
  Network = 1,
  Session = 2,
  Reserved = 3,
};

enum class SecurityDomain : std::uint8_t {
  Broadcast = 0,
  Join = 1,
  Session = 2,
};

struct Address {
  bool long_form = false;     ///< true: 8-byte EUI-64, false: 2-byte nickname
  std::uint64_t eui = 0;      ///< valid when long_form
  std::uint16_t nickname = 0; ///< valid when !long_form

  static Address from_eui64(std::uint64_t value);
  static Address from_nickname(std::uint16_t value);
  static Address broadcast_eui64();
  static Address broadcast_nickname();

  std::size_t wire_size() const { return long_form ? 8U : 2U; }
  bool is_broadcast() const;
};

bool operator==(const Address& lhs, const Address& rhs);
bool operator!=(const Address& lhs, const Address& rhs);

enum class Status {
  Ok = 0,
  MalformedDlpdu,
  MalformedNpdu,
  UnsupportedDlpduType,
  UnsupportedKeyType,
  NetworkIdRejected,
  UnknownNode,
  MissingKey,
  InsecureDlpdu,
  InsecureNpdu,
  Replay,
  AsnOutOfWindow,
  AsnLsbMismatch,
  JoinKeyDowngrade,
  JoinRequired,
  TtlExpired,
  RoutingLoop,
  LinkMicFailure,
  NetworkMicFailure,
};

const char* status_name(Status status);

inline std::uint64_t read_be16(const std::uint8_t* p) {
  return (static_cast<std::uint64_t>(p[0]) << 8) |
         static_cast<std::uint64_t>(p[1]);
}

inline std::uint64_t read_be24(const std::uint8_t* p) {
  return (static_cast<std::uint64_t>(p[0]) << 16) |
         (static_cast<std::uint64_t>(p[1]) << 8) |
         static_cast<std::uint64_t>(p[2]);
}

inline std::uint64_t read_be32(const std::uint8_t* p) {
  return (static_cast<std::uint64_t>(p[0]) << 24) |
         (static_cast<std::uint64_t>(p[1]) << 16) |
         (static_cast<std::uint64_t>(p[2]) << 8) |
         static_cast<std::uint64_t>(p[3]);
}

inline std::uint64_t read_be40(const std::uint8_t* p) {
  std::uint64_t value = 0;
  for (std::size_t i = 0; i < 5; ++i) {
    value = (value << 8) | p[i];
  }
  return value;
}

inline std::uint64_t read_be64(const std::uint8_t* p) {
  std::uint64_t value = 0;
  for (std::size_t i = 0; i < 8; ++i) {
    value = (value << 8) | p[i];
  }
  return value;
}

}  // namespace whart
