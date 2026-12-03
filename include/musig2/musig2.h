// MuSig2 key aggregation and two-round signing core.
//
// The library deliberately contains no cryptographic implementation.  The
// caller injects secp256k1 group operations and a tagged SHA-256 function via
// CryptoProvider.  All encoding and protocol checks stay in this library.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace musig2 {

inline constexpr std::size_t kPubKeySize = 33;
inline constexpr std::size_t kPubNonceSize = 66;
inline constexpr std::size_t kPartialSignatureSize = 32;
inline constexpr std::size_t kSignatureSize = 64;
inline constexpr std::size_t kScalarSize = 32;

using PubKey = std::array<std::uint8_t, kPubKeySize>;
using PubNonce = std::array<std::uint8_t, kPubNonceSize>;
using PartialSignature = std::array<std::uint8_t, kPartialSignatureSize>;
using Signature = std::array<std::uint8_t, kSignatureSize>;
using ScalarBytes = std::array<std::uint8_t, kScalarSize>;
using Message = std::vector<std::uint8_t>;

enum class ErrorCode {
  InvalidPublicKey,
  InvalidPublicNonce,
  InvalidSecretKey,
  InvalidSecNonce,
  InvalidAggregateKey,
  InvalidNonceAggregate,
  InvalidPartialSignature,
  InvalidSignature,
  NonceAlreadySubmitted,
  NonceReuseForbidden,
  MissingNonceSubmission,
  UnknownSigner,
  SignerKeyMismatch,
  SignerNonceMismatch,
  InvalidArgument,
  EmptySignerSet,
  HashFunctionFailure,
  AggregationFailed,
};

class Musig2Error : public std::runtime_error {
 public:
  Musig2Error(ErrorCode code, std::string message,
              std::optional<std::size_t> signer_index = std::nullopt)
      : std::runtime_error(std::move(message)),
        code_(code),
        signer_index_(signer_index) {}

  ErrorCode code() const noexcept { return code_; }
  std::optional<std::size_t> signer_index() const noexcept {
    return signer_index_;
  }

 private:
  ErrorCode code_;
  std::optional<std::size_t> signer_index_;
};

// Caller supplied cryptographic primitives.
//
// Point encoding is SEC1 compressed (33 bytes, prefix 0x02/0x03).  The all-
// zero 33-byte value is the canonical infinity sentinel used by PointAdd and
// PointMul.  IsValidPoint must check that the point is on secp256k1 and must
// reject the infinity sentinel.  PointAdd must accept infinity operands.
// PointMul receives a canonical scalar in [0, n).  TaggedSha256 must return
// exactly 32 bytes and implement SHA256(SHA256(tag) || SHA256(tag) || data).
class CryptoProvider {
 public:
  virtual ~CryptoProvider() = default;

  virtual bool IsValidPoint(const PubKey& point) const = 0;
  virtual PubKey PointAdd(const PubKey& lhs, const PubKey& rhs) const = 0;
  virtual PubKey PointMul(const PubKey& point, const ScalarBytes& scalar) const = 0;
  virtual PubKey Generator() const = 0;
  virtual std::vector<std::uint8_t> TaggedSha256(
      std::string_view tag, const std::uint8_t* data,
      std::size_t size) const = 0;
};

bool IsInfinityPoint(const PubKey& point) noexcept;
bool IsCompressedPointEncoding(const PubKey& point) noexcept;
bool HasEvenY(const PubKey& point) noexcept;
PubKey NegatePoint(const PubKey& point) noexcept;
std::array<std::uint8_t, 32> XOnly(const PubKey& point) noexcept;

struct KeyAggregate {
  std::vector<PubKey> input_keys;
  std::vector<PubKey> sorted_keys;
  std::vector<ScalarBytes> coefficients;
  PubKey aggregate_key{};
  bool gacc_odd = false;
  std::array<std::uint8_t, 32> aggregate_xonly{};

  std::size_t size() const noexcept { return input_keys.size(); }
  const PubKey& key(std::size_t signer_index) const;
  const ScalarBytes& coefficient(std::size_t signer_index) const;
};

std::vector<PubKey> KeySort(const CryptoProvider& provider,
                            const std::vector<PubKey>& pubkeys);

// Sorts keys, computes BIP-327 style coefficients and Q = sum(a_i * P_i).
// Throws InvalidAggregateKey if Q is infinity.
KeyAggregate KeyAgg(const CryptoProvider& provider,
                    const std::vector<PubKey>& pubkeys);

struct NonceAggregate {
  std::vector<PubNonce> pubnonces;
  PubNonce aggregate{};
  PubKey aggregate_r1{};
  PubKey aggregate_r2{};
};

class NonceAggregator {
 public:
  explicit NonceAggregator(const CryptoProvider& provider);

  // Rejects malformed / off-curve points, per-signer overwrites in a session
  // and any reuse of the same 66-byte pubnonce (including across sessions).
  void Submit(const std::string& session_id, std::size_t signer_index,
              const PubNonce& pubnonce);

  // Requires submissions for signer indices [0, signer_count).  Infinity
  // components of the aggregate nonce are replaced by G.
  NonceAggregate Aggregate(const std::string& session_id,
                           std::size_t signer_count) const;

  bool HasSubmission(const std::string& session_id,
                     std::size_t signer_index) const;

  // Removes per-session submissions.  Replay fingerprints are retained.
  void AbortSession(const std::string& session_id);

 private:
  struct SeenNonce {
    std::string session_id;
    std::size_t signer_index;
  };

  const CryptoProvider* provider_;
  mutable std::mutex mutex_;
  std::map<std::string, std::map<std::size_t, PubNonce>> sessions_;
  std::map<PubNonce, SeenNonce> seen_pubnonces_;
};

struct SigningSession {
  KeyAggregate key_aggregate;
  NonceAggregate nonce_aggregate;
  Message message;
  ScalarBytes nonce_coefficient{};
  ScalarBytes challenge{};
  PubKey effective_nonce{};
  std::array<std::uint8_t, 32> effective_nonce_xonly{};
  bool nonce_negated = false;
};

SigningSession PrepareSigningSession(const CryptoProvider& provider,
                                     const KeyAggregate& key_aggregate,
                                     const NonceAggregate& nonce_aggregate,
                                     const Message& message);

class PartialSigner {
 public:
  PartialSigner(const CryptoProvider& provider, const ScalarBytes& secret_key,
                const ScalarBytes& secnonce_k1,
                const ScalarBytes& secnonce_k2);
  ~PartialSigner();

  PartialSigner(const PartialSigner&) = delete;
  PartialSigner& operator=(const PartialSigner&) = delete;
  PartialSigner(PartialSigner&&) = delete;
  PartialSigner& operator=(PartialSigner&&) = delete;

  const PubKey& PublicKey() const noexcept { return public_key_; }
  const PubNonce& PublicNonce() const noexcept { return public_nonce_; }
  bool Consumed() const noexcept {
    return consumed_.load(std::memory_order_acquire);
  }

  // The secnonce is consumed (and zeroized) before any validation or
  // computation.  Any later call throws NonceReuseForbidden.
  PartialSignature PartialSign(const SigningSession& session,
                               std::size_t signer_index);

 private:
  PubKey public_key_{};
  PubNonce public_nonce_{};
  ScalarBytes secret_key_{};
  ScalarBytes secnonce_k1_{};
  ScalarBytes secnonce_k2_{};
  std::atomic<bool> consumed_{false};
};

bool VerifyPartialSignature(const CryptoProvider& provider,
                            const SigningSession& session,
                            std::size_t signer_index,
                            const PartialSignature& partial_signature);

// Verifies every partial signature in signer order.  A failed share is
// reported through Musig2Error::signer_index(), which lets the coordinator
// locate the malicious participant.  The returned signature is additionally
// checked with BIP-340 verification before it is returned.
Signature AggregatePartialSignatures(
    const CryptoProvider& provider, const SigningSession& session,
    const std::vector<PartialSignature>& partial_signatures);

bool VerifySchnorrSignature(const CryptoProvider& provider,
                            const PubKey& aggregate_key, const Message& message,
                            const Signature& signature);

}  // namespace musig2
