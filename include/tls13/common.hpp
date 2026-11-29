#ifndef TLS13_COMMON_HPP
#define TLS13_COMMON_HPP

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace tls13 {

// RFC 8446, Section 5.2 limits a TLSPlaintext.fragment to 2^14 bytes and a
// TLSCiphertext.fragment to 2^14 + 256 bytes.  This library applies that
// 2^14-byte budget to the complete TLSInnerPlaintext (content type and padding
// included) and treats violations as a fatal record_overflow alert.
inline constexpr std::size_t kMaxPlaintextLength = std::size_t{1} << 14;
inline constexpr std::size_t kMaxCiphertextLength =
    kMaxPlaintextLength + std::size_t{256};

// AEAD tag length for the mandatory TLS 1.3 cipher suites (AES-GCM and
// ChaCha20-Poly1305).  It is exposed for size accounting; this library does
// not implement the AEAD primitives themselves.
inline constexpr std::size_t kAeadTagLength = std::size_t{16};

// RFC 8446 alert descriptions used by this library.
enum class Alert : std::uint8_t {
  None = 0,
  UnexpectedMessage = 10,
  RecordOverflow = 22,
  InternalError = 80,
};

enum class ContentType : std::uint8_t {
  ChangeCipherSpec = 20,
  Alert = 21,
  Handshake = 22,
  ApplicationData = 23,
};

inline bool is_known_content_type(std::uint8_t value) noexcept {
  return value == static_cast<std::uint8_t>(ContentType::ChangeCipherSpec) ||
         value == static_cast<std::uint8_t>(ContentType::Alert) ||
         value == static_cast<std::uint8_t>(ContentType::Handshake) ||
         value == static_cast<std::uint8_t>(ContentType::ApplicationData);
}

struct Status {
  bool ok = true;
  Alert alert = Alert::None;

  static Status success() noexcept { return Status{true, Alert::None}; }

  static Status failure(Alert alert_value) noexcept {
    return Status{false, alert_value};
  }
};

template <typename T>
struct Result {
  bool ok = false;
  Alert alert = Alert::None;
  T value{};

  static Result success(T value_in) {
    return Result{true, Alert::None, std::move(value_in)};
  }

  static Result failure(Alert alert_value) {
    return Result{false, alert_value, T{}};
  }
};

// Non-owning byte view.  It deliberately avoids std::span so the library
// remains C++17-only and dependency-free.
struct ByteView {
  const std::uint8_t* data = nullptr;
  std::size_t size = 0;

  constexpr ByteView() noexcept = default;

  constexpr ByteView(const std::uint8_t* data_in,
                     std::size_t size_in) noexcept
      : data(data_in), size(size_in) {}

  ByteView(const std::vector<std::uint8_t>& bytes) noexcept
      : data(bytes.data()), size(bytes.size()) {}

  constexpr bool empty() const noexcept { return size == 0; }

  constexpr const std::uint8_t* begin() const noexcept { return data; }

  constexpr const std::uint8_t* end() const noexcept {
    return data == nullptr ? nullptr : data + size;
  }
};

using Bytes = std::vector<std::uint8_t>;

}  // namespace tls13

#endif  // TLS13_COMMON_HPP
