#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <type_traits>
#include <vector>

namespace cmc_verify {

using Byte = std::uint8_t;
using Bytes = std::vector<Byte>;

// Minimal non-owning contiguous view (C++17 compatible; the toolchain's
// libc++ only exposes std::span in C++20 mode).
template <typename T>
class Span {
 public:
  using value_type = T;
  using pointer = T*;
  using const_pointer = const T*;
  using iterator = T*;
  using const_iterator = const T*;
  using size_type = std::size_t;

  constexpr Span() noexcept : data_(nullptr), size_(0) {}
  constexpr Span(T* data, std::size_t size) noexcept : data_(data), size_(size) {}

  template <typename U, typename = std::enable_if_t<
                          std::is_same<std::remove_cv_t<T>, std::remove_cv_t<U>>::value>>
  Span(std::vector<U>& vec) noexcept : data_(vec.data()), size_(vec.size()) {}

  template <typename U, typename = std::enable_if_t<
                          std::is_same<std::remove_cv_t<T>, std::remove_cv_t<U>>::value>>
  Span(const std::vector<U>& vec) noexcept : data_(vec.data()), size_(vec.size()) {}

  constexpr T* data() const noexcept { return data_; }
  constexpr std::size_t size() const noexcept { return size_; }
  constexpr bool empty() const noexcept { return size_ == 0; }

  constexpr T& operator[](std::size_t index) const noexcept { return data_[index]; }

  constexpr T* begin() const noexcept { return data_; }
  constexpr T* end() const noexcept { return data_ + size_; }

  Span<T> subspan(std::size_t offset,
                  std::size_t count = static_cast<std::size_t>(-1)) const noexcept {
    const std::size_t off = offset < size_ ? offset : size_;
    const std::size_t available = size_ - off;
    const std::size_t take = count == static_cast<std::size_t>(-1) || count > available
                                 ? available
                                 : count;
    return Span<T>(data_ + off, take);
  }

 private:
  T* data_;
  std::size_t size_;
};

using ByteSpan = Span<const Byte>;

// Stable, machine-readable failure reasons used by the parser and verifier.
enum class CmcError {
  Ok = 0,
  Truncated,              // Input ended before a declared TLV/field
  BadTag,                 // Unexpected DER tag
  IndefiniteLength,       // BER indefinite length, forbidden by DER
  NonMinimalLength,       // Length octets are not the shortest DER encoding
  LengthOutOfBounds,      // Declared length runs past the available buffer
  TrailingBytes,          // Bytes remain after a complete top-level value
  NonCanonicalInteger,    // INTEGER encoding is not minimal DER
  BadOid,                 // Malformed OBJECT IDENTIFIER content
  MalformedAttribute,     // CMS Attribute / control encoding invalid
  DuplicateControl,       // Same control OID appears more than once
  MissingControl,         // A required CMC control is absent
  BadControlValue,        // Control value has the wrong tag/size/content
  UnsupportedAlgorithm,   // Algorithm OID/parameters not in the pinned suite
  IdentityProofMismatch,  // identityProofV2 MAC does not verify
  PopLinkWitnessMismatch, // popLinkWitnessV2 witness does not verify
  PublicKeyNotFound,      // No certificate-request SubjectPublicKeyInfo found
  ReplayDetected,         // (transactionId, senderNonce) already consumed
  TransactionIdMismatch,  // Response transactionId differs from request
  RecipientNonceMismatch, // Response recipientNonce != request senderNonce
  InvalidArgument,        // Caller supplied invalid configuration/input
  IoError                 // Filesystem/IO failure in the CLI
};

const char* errorCodeName(CmcError code);
std::string errorCodeDescription(CmcError code);

struct Error {
  CmcError code = CmcError::Ok;
  std::string detail;

  bool ok() const { return code == CmcError::Ok; }
  explicit operator bool() const { return !ok(); }
  std::string message() const;
};

// Result wrapper for parse/build entry points that report errors instead of
// throwing across the public API.
template <typename T>
struct Result {
  T value{};
  Error error{};

  bool ok() const { return error.ok(); }
  const T& operator*() const { return value; }
  T& operator*() { return value; }
  const T* operator->() const { return &value; }
  T* operator->() { return &value; }
};

// Constant-time byte comparison (length is not secret, contents are).
bool constantTimeEqual(ByteSpan left, ByteSpan right);

std::string hexEncode(ByteSpan data);
Bytes hexDecode(const std::string& text);

// RFC 5272 identity proof derives the MAC key from the shared secret encoded
// as a UTF-8 string. The RA configuration key is therefore treated as UTF-8.
Bytes utf8Bytes(const std::string& text);

}  // namespace cmc_verify
