// SPDX-License-Identifier: MIT
//
// scepauth - zero-third-party-dependency C++17 SCEP (RFC 8894) registration
// authentication library for an RA host.
//
// This header contains the small shared primitives: byte buffers, hex
// codec, constant-time comparison, error codes and the injected crypto
// callback contracts.  The library never performs asymmetric crypto or
// hashing itself: digest and signature verification are supplied by the
// hosting RA (typically backed by OpenSSL / a HSM / a PKCS#11 module).

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace scep {

using Bytes = std::vector<std::uint8_t>;

// Non-owning view over a byte buffer.  C++17 has no std::span, so this
// minimal view keeps the ABI simple and avoids copies on parse hot paths.
class ByteView {
public:
  ByteView() = default;
  ByteView(const std::uint8_t* data, std::size_t size) : ptr_(data), size_(size) {}
  ByteView(const Bytes& bytes)
      : ptr_(bytes.empty() ? nullptr : bytes.data()), size_(bytes.size()) {}
  ByteView(const std::string& text)
      : ptr_(reinterpret_cast<const std::uint8_t*>(text.data())),
        size_(text.size()) {}

  const std::uint8_t* data() const { return ptr_; }
  std::size_t size() const { return size_; }
  bool empty() const { return size_ == 0; }
  std::uint8_t operator[](std::size_t index) const { return ptr_[index]; }
  const std::uint8_t* begin() const { return ptr_; }
  const std::uint8_t* end() const { return ptr_ + size_; }

  ByteView slice(std::size_t offset) const {
    if (offset >= size_) return ByteView();
    return ByteView(ptr_ + offset, size_ - offset);
  }
  ByteView slice(std::size_t offset, std::size_t length) const {
    if (offset >= size_) return ByteView();
    std::size_t available = size_ - offset;
    return ByteView(ptr_ + offset, length < available ? length : available);
  }

private:
  const std::uint8_t* ptr_ = nullptr;
  std::size_t size_ = 0;
};

Bytes operator+(const Bytes& lhs, const Bytes& rhs);
Bytes concatBytes(std::initializer_list<ByteView> parts);

// Lower-case hex encoding.
std::string toHex(ByteView data, bool lower = true);

// Strict hex decode; returns an empty vector when the input is not an even
// length of hex digits.
Bytes fromHex(const std::string& hex);

// Case-insensitive hex comparison against an ASCII hex attribute value.
bool hexEqualsIgnoreCase(const std::string& asciiHex, ByteView expectedDigest);

// Constant-time byte comparison (length mismatch is still observable).
bool constantTimeEqual(ByteView a, ByteView b);

// ASCII string helpers used for decoded DER string values.
bool isPrintableAscii(ByteView data);
std::string bytesToUtf8ForComparison(std::uint8_t stringTag, ByteView content);

// Deterministic civil-date -> unix-seconds conversion (UTC), used for
// X.509 validity checks and by tests to pin the clock.
std::int64_t civilToSeconds(int year, int month, int day, int hour = 0,
                            int minute = 0, int second = 0);

// Stable error codes for every rejection the RA policy can raise.  The
// numeric values are part of the library API and must not be renumbered.
enum class ErrorCode {
  Ok = 0,
  MalformedDer,
  UnsupportedMessageType,
  MissingAttribute,
  MissingPayload,
  DuplicateAttribute,
  AttributeTagMismatch,
  InvalidNonceLength,
  RecipientNoncePresent,
  NonceReplay,
  NonceEchoMismatch,
  WeakAlgorithm,
  CryptoCallbackMissing,
  CsrParseError,
  CsrSignatureInvalid,
  TransactionIdMismatch,
  CmsDigestMismatch,
  MessageSignatureInvalid,
  UnknownSigner,
  ChallengeMissing,
  ChallengeMismatch,
  ChallengeConsumed,
  UnknownTransaction,
  TransactionExpired,
  TransactionKeyMismatch,
  TransactionNotPending,
  CertChainInvalid,
  CertNotYetValid,
  CertExpired,
  CertRevoked,
  RenewalWindowClosed,
  IdentityMismatch,
  InternalError
};

const char* errorCodeName(ErrorCode code);

// Exception thrown by the low-level DER/ASN.1 parsers.  High-level service
// entry points catch it and translate it into a Decision.
class ScepError : public std::runtime_error {
public:
  ScepError(ErrorCode code, const std::string& message)
      : std::runtime_error(message), code_(code) {}
  ErrorCode code() const { return code_; }

private:
  ErrorCode code_;
};

// Caller-injected cryptographic boundary.
//
// digest:    compute the digest of `data` using the algorithm identified by
//            its dotted OID (e.g. 2.16.840.1.101.3.4.2.1 = SHA-256).
//            Return false (or leave out empty) for unsupported algorithms.
// verify:    verify a signature over `signedData` (the exact DER bytes that
//            were signed: CSR CertificationRequestInfo, X.509 tbsCertificate
//            or CMS SignedAttributes re-tagged as SET) using the public key
//            carried in `spkiDer` (a full SubjectPublicKeyInfo DER TLV)
//            and the signature algorithm OID `sigAlgOid`.
// rng:       optional deterministic/os random source for RA-generated
//            nonces; when unset the service uses std::random_device.
using DigestFn =
    std::function<bool(const std::string& algorithmOid, ByteView data,
                        Bytes& digestOut)>;
using VerifyFn = std::function<bool(const std::string& sigAlgOid,
                                    ByteView signedData, ByteView signature,
                                    ByteView spkiDer)>;
using RngFn = std::function<bool(std::size_t byteCount, Bytes& randomOut)>;
using ClockFn = std::function<std::int64_t()>;

struct CryptoCallbacks {
  DigestFn digest;
  VerifyFn verify;
  RngFn rng;
};

}  // namespace scep
