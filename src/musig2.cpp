#include "musig2/musig2.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <string>
#include <utility>

#include "detail/scalar.h"

namespace musig2 {
namespace {

using detail::U256;

const PubKey kInfinity{};

constexpr std::string_view kTagKeyAggList = "KeyAgg list";
constexpr std::string_view kTagKeyAggCoefficient = "KeyAgg coefficient";
constexpr std::string_view kTagNonceCoefficient = "MuSig/noncecoef";
constexpr std::string_view kTagChallenge = "BIP0340/challenge";

PubKey InfinityPoint() { return kInfinity; }

void ValidatePubKey(const CryptoProvider& provider, const PubKey& pubkey,
                    ErrorCode code, std::optional<std::size_t> signer_index) {
  if (!IsCompressedPointEncoding(pubkey) ||
      !provider.IsValidPoint(pubkey)) {
    throw Musig2Error(code, "invalid compressed secp256k1 public key",
                      signer_index);
  }
}

void ValidatePubNonce(const CryptoProvider& provider, const PubNonce& nonce,
                      std::optional<std::size_t> signer_index) {
  PubKey r1{};
  PubKey r2{};
  std::memcpy(r1.data(), nonce.data(), kPubKeySize);
  std::memcpy(r2.data(), nonce.data() + kPubKeySize, kPubKeySize);
  ValidatePubKey(provider, r1, ErrorCode::InvalidPublicNonce, signer_index);
  ValidatePubKey(provider, r2, ErrorCode::InvalidPublicNonce, signer_index);
}

std::array<std::uint8_t, 32> TaggedHash(const CryptoProvider& provider,
                                        std::string_view tag,
                                        const std::vector<std::uint8_t>& data) {
  static const std::uint8_t kEmpty = 0;
  const std::vector<std::uint8_t> hash =
      provider.TaggedSha256(tag, data.empty() ? &kEmpty : data.data(),
                            data.size());
  if (hash.size() != 32) {
    throw Musig2Error(ErrorCode::HashFunctionFailure,
                      "tagged SHA-256 callback did not return 32 bytes");
  }
  std::array<std::uint8_t, 32> out{};
  std::memcpy(out.data(), hash.data(), out.size());
  return out;
}

U256 HashToScalar(const CryptoProvider& provider, std::string_view tag,
                  const std::vector<std::uint8_t>& data) {
  const auto hash = TaggedHash(provider, tag, data);
  return detail::ScalarFromBytesReduce(hash.data());
}

ScalarBytes ScalarOne() {
  ScalarBytes one{};
  one.back() = 1;
  return one;
}

bool IsCanonicalNonZeroScalar(const ScalarBytes& bytes, U256& out) {
  return detail::ScalarFromBytesStrict(bytes.data(), out) &&
         !detail::IsZero(out);
}

void Append(std::vector<std::uint8_t>& out, const std::uint8_t* data,
            std::size_t size) {
  if (size == 0) {
    return;
  }
  out.insert(out.end(), data, data + size);
}

void Append(std::vector<std::uint8_t>& out,
            const std::array<std::uint8_t, 32>& data) {
  Append(out, data.data(), data.size());
}

void Append(std::vector<std::uint8_t>& out, const PubKey& key) {
  Append(out, key.data(), key.size());
}

void Append(std::vector<std::uint8_t>& out, const PubNonce& nonce) {
  Append(out, nonce.data(), nonce.size());
}

struct SensitiveScalars {
  ScalarBytes secret{};
  ScalarBytes k1{};
  ScalarBytes k2{};

  SensitiveScalars(const ScalarBytes& secret_key, const ScalarBytes& nonce1,
                   const ScalarBytes& nonce2)
      : secret(secret_key), k1(nonce1), k2(nonce2) {}

  ~SensitiveScalars() {
    detail::Zeroize(secret);
    detail::Zeroize(k1);
    detail::Zeroize(k2);
  }

  SensitiveScalars(const SensitiveScalars&) = delete;
  SensitiveScalars& operator=(const SensitiveScalars&) = delete;
};

}  // namespace

bool IsInfinityPoint(const PubKey& point) noexcept {
  for (std::uint8_t byte : point) {
    if (byte != 0) {
      return false;
    }
  }
  return true;
}

bool IsCompressedPointEncoding(const PubKey& point) noexcept {
  if (IsInfinityPoint(point)) {
    return false;
  }
  return point[0] == 0x02 || point[0] == 0x03;
}

bool HasEvenY(const PubKey& point) noexcept {
  return IsCompressedPointEncoding(point) && point[0] == 0x02;
}

PubKey NegatePoint(const PubKey& point) noexcept {
  if (!IsCompressedPointEncoding(point)) {
    return point;
  }
  PubKey result = point;
  result[0] = point[0] == 0x02 ? 0x03 : 0x02;
  return result;
}

std::array<std::uint8_t, 32> XOnly(const PubKey& point) noexcept {
  std::array<std::uint8_t, 32> xonly{};
  if (!IsCompressedPointEncoding(point)) {
    return xonly;
  }
  std::memcpy(xonly.data(), point.data() + 1, xonly.size());
  return xonly;
}

const PubKey& KeyAggregate::key(std::size_t signer_index) const {
  if (signer_index >= input_keys.size()) {
    throw Musig2Error(ErrorCode::UnknownSigner,
                      "signer index is outside the key aggregate", signer_index);
  }
  return input_keys[signer_index];
}

const ScalarBytes& KeyAggregate::coefficient(
    std::size_t signer_index) const {
  if (signer_index >= coefficients.size()) {
    throw Musig2Error(ErrorCode::UnknownSigner,
                      "signer index is outside the key aggregate", signer_index);
  }
  return coefficients[signer_index];
}

std::vector<PubKey> KeySort(const CryptoProvider& provider,
                            const std::vector<PubKey>& pubkeys) {
  if (pubkeys.empty()) {
    throw Musig2Error(ErrorCode::EmptySignerSet,
                      "key aggregation requires at least one public key");
  }
  for (std::size_t i = 0; i < pubkeys.size(); ++i) {
    ValidatePubKey(provider, pubkeys[i], ErrorCode::InvalidPublicKey, i);
  }
  std::vector<PubKey> sorted = pubkeys;
  std::sort(sorted.begin(), sorted.end());
  return sorted;
}

KeyAggregate KeyAgg(const CryptoProvider& provider,
                    const std::vector<PubKey>& pubkeys) {
  if (pubkeys.empty()) {
    throw Musig2Error(ErrorCode::EmptySignerSet,
                      "key aggregation requires at least one public key");
  }

  KeyAggregate result;
  result.input_keys = pubkeys;
  result.sorted_keys = KeySort(provider, pubkeys);

  std::vector<std::uint8_t> list_data;
  list_data.reserve(result.sorted_keys.size() * kPubKeySize);
  for (const PubKey& key : result.sorted_keys) {
    Append(list_data, key);
  }
  const auto list_hash = TaggedHash(provider, kTagKeyAggList, list_data);

  PubKey second_pk = result.sorted_keys.front();
  for (std::size_t i = 1; i < result.sorted_keys.size(); ++i) {
    if (result.sorted_keys[i] != result.sorted_keys.front()) {
      second_pk = result.sorted_keys[i];
      break;
    }
  }

  const ScalarBytes one = ScalarOne();
  result.coefficients.reserve(pubkeys.size());
  for (const PubKey& key : pubkeys) {
    if (key == second_pk) {
      result.coefficients.push_back(one);
      continue;
    }
    std::vector<std::uint8_t> coefficient_data;
    coefficient_data.reserve(list_hash.size() + key.size());
    Append(coefficient_data, list_hash);
    Append(coefficient_data, key);
    const U256 coefficient =
        HashToScalar(provider, kTagKeyAggCoefficient, coefficient_data);
    result.coefficients.push_back(detail::ScalarToBytes(coefficient));
  }

  PubKey aggregate = InfinityPoint();
  for (std::size_t i = 0; i < pubkeys.size(); ++i) {
    const PubKey term = provider.PointMul(pubkeys[i], result.coefficients[i]);
    aggregate = provider.PointAdd(aggregate, term);
  }

  if (IsInfinityPoint(aggregate) || !IsCompressedPointEncoding(aggregate)) {
    throw Musig2Error(ErrorCode::InvalidAggregateKey,
                      "aggregate public key is infinity");
  }
  if (!provider.IsValidPoint(aggregate)) {
    throw Musig2Error(ErrorCode::InvalidAggregateKey,
                      "aggregate public key is not on secp256k1");
  }

  result.aggregate_key = aggregate;
  result.gacc_odd = !HasEvenY(aggregate);
  result.aggregate_xonly = XOnly(aggregate);
  return result;
}

NonceAggregator::NonceAggregator(const CryptoProvider& provider)
    : provider_(&provider) {}

void NonceAggregator::Submit(const std::string& session_id,
                             std::size_t signer_index,
                             const PubNonce& pubnonce) {
  ValidatePubNonce(*provider_, pubnonce, signer_index);

  std::lock_guard<std::mutex> lock(mutex_);

  const auto seen = seen_pubnonces_.find(pubnonce);
  if (seen != seen_pubnonces_.end()) {
    if (seen->second.session_id == session_id &&
        seen->second.signer_index == signer_index) {
      throw Musig2Error(ErrorCode::NonceAlreadySubmitted,
                        "signer already submitted a pubnonce in this session",
                        signer_index);
    }
    throw Musig2Error(ErrorCode::NonceReuseForbidden,
                      "pubnonce was already used by another submission",
                      signer_index);
  }

  auto& session = sessions_[session_id];
  if (session.find(signer_index) != session.end()) {
    throw Musig2Error(ErrorCode::NonceAlreadySubmitted,
                      "signer already submitted a pubnonce in this session",
                      signer_index);
  }

  session.emplace(signer_index, pubnonce);
  seen_pubnonces_.emplace(pubnonce, SeenNonce{session_id, signer_index});
}

NonceAggregate NonceAggregator::Aggregate(const std::string& session_id,
                                          std::size_t signer_count) const {
  if (signer_count == 0) {
    throw Musig2Error(ErrorCode::InvalidArgument,
                      "nonce aggregation requires at least one signer");
  }

  std::lock_guard<std::mutex> lock(mutex_);
  const auto session_it = sessions_.find(session_id);
  if (session_it == sessions_.end()) {
    throw Musig2Error(ErrorCode::MissingNonceSubmission,
                      "no nonce submissions for this session");
  }

  for (const auto& entry : session_it->second) {
    if (entry.first >= signer_count) {
      throw Musig2Error(
          ErrorCode::InvalidArgument,
          "session contains a submission for an undeclared signer",
          entry.first);
    }
  }

  NonceAggregate result;
  result.pubnonces.reserve(signer_count);
  PubKey r1 = InfinityPoint();
  PubKey r2 = InfinityPoint();

  for (std::size_t signer = 0; signer < signer_count; ++signer) {
    const auto submission = session_it->second.find(signer);
    if (submission == session_it->second.end()) {
      throw Musig2Error(ErrorCode::MissingNonceSubmission,
                        "missing pubnonce submission for signer", signer);
    }

    PubKey signer_r1{};
    PubKey signer_r2{};
    std::memcpy(signer_r1.data(), submission->second.data(), kPubKeySize);
    std::memcpy(signer_r2.data(), submission->second.data() + kPubKeySize,
                kPubKeySize);
    r1 = provider_->PointAdd(r1, signer_r1);
    r2 = provider_->PointAdd(r2, signer_r2);
    result.pubnonces.push_back(submission->second);
  }

  if (IsInfinityPoint(r1)) {
    r1 = provider_->Generator();
  }
  if (IsInfinityPoint(r2)) {
    r2 = provider_->Generator();
  }
  if (!IsCompressedPointEncoding(r1) || !provider_->IsValidPoint(r1)) {
    throw Musig2Error(ErrorCode::InvalidNonceAggregate,
                      "aggregate R1 is not a valid curve point");
  }
  if (!IsCompressedPointEncoding(r2) || !provider_->IsValidPoint(r2)) {
    throw Musig2Error(ErrorCode::InvalidNonceAggregate,
                      "aggregate R2 is not a valid curve point");
  }

  result.aggregate_r1 = r1;
  result.aggregate_r2 = r2;
  std::memcpy(result.aggregate.data(), r1.data(), kPubKeySize);
  std::memcpy(result.aggregate.data() + kPubKeySize, r2.data(), kPubKeySize);
  return result;
}

bool NonceAggregator::HasSubmission(const std::string& session_id,
                                    std::size_t signer_index) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto session = sessions_.find(session_id);
  return session != sessions_.end() &&
         session->second.find(signer_index) != session->second.end();
}

void NonceAggregator::AbortSession(const std::string& session_id) {
  std::lock_guard<std::mutex> lock(mutex_);
  sessions_.erase(session_id);
  // seen_pubnonces_ is intentionally retained so the aborted nonce cannot be
  // replayed into a later session.
}

SigningSession PrepareSigningSession(const CryptoProvider& provider,
                                     const KeyAggregate& key_aggregate,
                                     const NonceAggregate& nonce_aggregate,
                                     const Message& message) {
  if (key_aggregate.size() == 0) {
    throw Musig2Error(ErrorCode::EmptySignerSet,
                      "signing session has no signers");
  }
  if (nonce_aggregate.pubnonces.size() != key_aggregate.size()) {
    throw Musig2Error(
        ErrorCode::InvalidArgument,
        "number of public nonces does not match number of public keys");
  }
  if (key_aggregate.coefficients.size() != key_aggregate.size()) {
    throw Musig2Error(ErrorCode::InvalidArgument,
                      "key aggregate coefficient table is incomplete");
  }
  if (IsInfinityPoint(key_aggregate.aggregate_key) ||
      !provider.IsValidPoint(key_aggregate.aggregate_key)) {
    throw Musig2Error(ErrorCode::InvalidAggregateKey,
                      "key aggregate public key is invalid");
  }
  if (key_aggregate.aggregate_xonly != XOnly(key_aggregate.aggregate_key) ||
      key_aggregate.gacc_odd != !HasEvenY(key_aggregate.aggregate_key)) {
    throw Musig2Error(ErrorCode::InvalidAggregateKey,
                      "key aggregate parity or x-only key is inconsistent");
  }
  if (IsInfinityPoint(nonce_aggregate.aggregate_r1) ||
      IsInfinityPoint(nonce_aggregate.aggregate_r2) ||
      !IsCompressedPointEncoding(nonce_aggregate.aggregate_r1) ||
      !IsCompressedPointEncoding(nonce_aggregate.aggregate_r2) ||
      !provider.IsValidPoint(nonce_aggregate.aggregate_r1) ||
      !provider.IsValidPoint(nonce_aggregate.aggregate_r2)) {
    throw Musig2Error(ErrorCode::InvalidNonceAggregate,
                      "aggregate nonce component is invalid");
  }
  PubNonce canonical_aggregate{};
  std::memcpy(canonical_aggregate.data(),
              nonce_aggregate.aggregate_r1.data(), kPubKeySize);
  std::memcpy(canonical_aggregate.data() + kPubKeySize,
              nonce_aggregate.aggregate_r2.data(), kPubKeySize);
  if (canonical_aggregate != nonce_aggregate.aggregate) {
    throw Musig2Error(
        ErrorCode::InvalidNonceAggregate,
        "aggregate nonce bytes do not match R1 || R2");
  }
  for (std::size_t i = 0; i < nonce_aggregate.pubnonces.size(); ++i) {
    ValidatePubNonce(provider, nonce_aggregate.pubnonces[i], i);
  }

  SigningSession session;
  session.key_aggregate = key_aggregate;
  session.nonce_aggregate = nonce_aggregate;
  session.message = message;

  std::vector<std::uint8_t> nonce_coefficient_data;
  nonce_coefficient_data.reserve(kPubNonceSize + 32 + message.size());
  Append(nonce_coefficient_data, nonce_aggregate.aggregate);
  Append(nonce_coefficient_data, key_aggregate.aggregate_xonly);
  Append(nonce_coefficient_data, message.data(), message.size());
  const U256 nonce_coefficient =
      HashToScalar(provider, kTagNonceCoefficient, nonce_coefficient_data);
  session.nonce_coefficient =
      detail::ScalarToBytes(nonce_coefficient);

  const PubKey aggregate_nonce =
      provider.PointAdd(nonce_aggregate.aggregate_r1,
                        provider.PointMul(nonce_aggregate.aggregate_r2,
                                          session.nonce_coefficient));
  if (IsInfinityPoint(aggregate_nonce) ||
      !IsCompressedPointEncoding(aggregate_nonce)) {
    throw Musig2Error(ErrorCode::InvalidNonceAggregate,
                      "effective aggregate nonce is infinity");
  }

  session.nonce_negated = !HasEvenY(aggregate_nonce);
  session.effective_nonce =
      session.nonce_negated ? NegatePoint(aggregate_nonce) : aggregate_nonce;
  session.effective_nonce_xonly = XOnly(session.effective_nonce);

  std::vector<std::uint8_t> challenge_data;
  challenge_data.reserve(32 + 32 + message.size());
  Append(challenge_data, session.effective_nonce_xonly);
  Append(challenge_data, key_aggregate.aggregate_xonly);
  Append(challenge_data, message.data(), message.size());
  const U256 challenge =
      HashToScalar(provider, kTagChallenge, challenge_data);
  session.challenge = detail::ScalarToBytes(challenge);
  return session;
}

PartialSigner::PartialSigner(const CryptoProvider& provider,
                             const ScalarBytes& secret_key,
                             const ScalarBytes& secnonce_k1,
                             const ScalarBytes& secnonce_k2) {
  U256 secret{};
  U256 k1{};
  U256 k2{};
  if (!IsCanonicalNonZeroScalar(secret_key, secret)) {
    throw Musig2Error(ErrorCode::InvalidSecretKey,
                      "secret key must be a canonical non-zero scalar");
  }
  if (!IsCanonicalNonZeroScalar(secnonce_k1, k1)) {
    throw Musig2Error(ErrorCode::InvalidSecNonce,
                      "secnonce k1 must be a canonical non-zero scalar");
  }
  if (!IsCanonicalNonZeroScalar(secnonce_k2, k2)) {
    throw Musig2Error(ErrorCode::InvalidSecNonce,
                      "secnonce k2 must be a canonical non-zero scalar");
  }

  const PubKey generator = provider.Generator();
  if (!IsCompressedPointEncoding(generator) ||
      !provider.IsValidPoint(generator)) {
    throw Musig2Error(ErrorCode::InvalidArgument,
                      "provider returned an invalid generator");
  }

  public_key_ = provider.PointMul(generator, secret_key);
  if (!IsCompressedPointEncoding(public_key_) ||
      !provider.IsValidPoint(public_key_)) {
    throw Musig2Error(ErrorCode::InvalidSecretKey,
                      "secret key produced an invalid public key");
  }

  const PubKey r1 = provider.PointMul(generator, secnonce_k1);
  const PubKey r2 = provider.PointMul(generator, secnonce_k2);
  if (!IsCompressedPointEncoding(r1) || !provider.IsValidPoint(r1) ||
      !IsCompressedPointEncoding(r2) || !provider.IsValidPoint(r2)) {
    throw Musig2Error(ErrorCode::InvalidSecNonce,
                      "secnonce produced an invalid public nonce");
  }
  std::memcpy(public_nonce_.data(), r1.data(), kPubKeySize);
  std::memcpy(public_nonce_.data() + kPubKeySize, r2.data(), kPubKeySize);

  secret_key_ = secret_key;
  secnonce_k1_ = secnonce_k1;
  secnonce_k2_ = secnonce_k2;
}

PartialSigner::~PartialSigner() {
  detail::Zeroize(secret_key_);
  detail::Zeroize(secnonce_k1_);
  detail::Zeroize(secnonce_k2_);
}

PartialSignature PartialSigner::PartialSign(const SigningSession& session,
                                            std::size_t signer_index) {
  if (consumed_.exchange(true, std::memory_order_acq_rel)) {
    throw Musig2Error(ErrorCode::NonceReuseForbidden,
                      "secnonce has already been consumed", signer_index);
  }

  // Take a private copy and erase the stored secnonce before doing anything
  // else.  The destructor of SensitiveScalars also erases the copy on every
  // exit path, including exceptions.
  SensitiveScalars sensitive(secret_key_, secnonce_k1_, secnonce_k2_);
  detail::Zeroize(secret_key_);
  detail::Zeroize(secnonce_k1_);
  detail::Zeroize(secnonce_k2_);

  if (signer_index >= session.key_aggregate.size()) {
    throw Musig2Error(ErrorCode::UnknownSigner,
                      "signer index is outside the signing session",
                      signer_index);
  }
  if (session.key_aggregate.key(signer_index) != public_key_) {
    throw Musig2Error(ErrorCode::SignerKeyMismatch,
                      "signer public key does not match the key aggregate",
                      signer_index);
  }
  if (signer_index >= session.nonce_aggregate.pubnonces.size() ||
      session.nonce_aggregate.pubnonces[signer_index] != public_nonce_) {
    throw Musig2Error(ErrorCode::SignerNonceMismatch,
                      "signer public nonce does not match the nonce aggregate",
                      signer_index);
  }

  U256 k1{};
  U256 k2{};
  U256 secret{};
  if (!detail::ScalarFromBytesStrict(sensitive.k1.data(), k1) ||
      !detail::ScalarFromBytesStrict(sensitive.k2.data(), k2) ||
      !detail::ScalarFromBytesStrict(sensitive.secret.data(), secret)) {
    throw Musig2Error(ErrorCode::InvalidSecNonce,
                      "secnonce is no longer a canonical scalar",
                      signer_index);
  }

  const U256 nonce_coefficient = detail::ScalarFromBytesReduce(
      session.nonce_coefficient.data());
  const U256 challenge =
      detail::ScalarFromBytesReduce(session.challenge.data());

  U256 nonce = detail::ScalarAdd(
      k1, detail::ScalarMul(nonce_coefficient, k2));
  if (session.nonce_negated) {
    nonce = detail::ScalarNegate(nonce);
  }

  const U256 coefficient = detail::ScalarFromBytesReduce(
      session.key_aggregate.coefficient(signer_index).data());
  const U256 signature_term =
      detail::ScalarMul(challenge, detail::ScalarMul(coefficient, secret));
  const U256 signature_scalar =
      session.key_aggregate.gacc_odd
          ? detail::SubMod(nonce, signature_term, detail::ScalarOrder())
          : detail::ScalarAdd(nonce, signature_term);

  return detail::ScalarToBytes(signature_scalar);
}

bool VerifyPartialSignature(const CryptoProvider& provider,
                            const SigningSession& session,
                            std::size_t signer_index,
                            const PartialSignature& partial_signature) {
  if (signer_index >= session.key_aggregate.size() ||
      signer_index >= session.nonce_aggregate.pubnonces.size()) {
    throw Musig2Error(ErrorCode::UnknownSigner,
                      "signer index is outside the signing session",
                      signer_index);
  }

  U256 signature_scalar{};
  if (!detail::ScalarFromBytesStrict(partial_signature.data(),
                                     signature_scalar)) {
    return false;
  }

  const U256 nonce_coefficient = detail::ScalarFromBytesReduce(
      session.nonce_coefficient.data());
  const U256 challenge =
      detail::ScalarFromBytesReduce(session.challenge.data());

  const PubNonce& pubnonce =
      session.nonce_aggregate.pubnonces[signer_index];
  PubKey r1{};
  PubKey r2{};
  std::memcpy(r1.data(), pubnonce.data(), kPubKeySize);
  std::memcpy(r2.data(), pubnonce.data() + kPubKeySize, kPubKeySize);

  PubKey signer_nonce =
      provider.PointAdd(r1, provider.PointMul(
                                r2, detail::ScalarToBytes(nonce_coefficient)));
  if (session.nonce_negated) {
    signer_nonce = NegatePoint(signer_nonce);
  }

  const U256 coefficient = detail::ScalarFromBytesReduce(
      session.key_aggregate.coefficient(signer_index).data());
  const U256 point_scalar =
      detail::ScalarMul(challenge, coefficient);
  PubKey key_term =
      provider.PointMul(session.key_aggregate.key(signer_index),
                        detail::ScalarToBytes(point_scalar));
  if (session.key_aggregate.gacc_odd) {
    key_term = NegatePoint(key_term);
  }

  const PubKey expected =
      provider.PointAdd(signer_nonce, key_term);
  const PubKey actual =
      provider.PointMul(provider.Generator(),
                        detail::ScalarToBytes(signature_scalar));
  return actual == expected;
}

Signature AggregatePartialSignatures(
    const CryptoProvider& provider, const SigningSession& session,
    const std::vector<PartialSignature>& partial_signatures) {
  if (partial_signatures.size() != session.key_aggregate.size()) {
    throw Musig2Error(ErrorCode::InvalidArgument,
                      "partial signature count does not match signer count");
  }

  U256 signature_sum = detail::Zero256();
  for (std::size_t i = 0; i < partial_signatures.size(); ++i) {
    if (!VerifyPartialSignature(provider, session, i, partial_signatures[i])) {
      throw Musig2Error(ErrorCode::InvalidPartialSignature,
                        "partial signature verification failed", i);
    }
    U256 scalar{};
    detail::ScalarFromBytesStrict(partial_signatures[i].data(), scalar);
    signature_sum = detail::ScalarAdd(signature_sum, scalar);
  }

  Signature signature{};
  std::memcpy(signature.data(), session.effective_nonce_xonly.data(), 32);
  const ScalarBytes sum_bytes = detail::ScalarToBytes(signature_sum);
  std::memcpy(signature.data() + 32, sum_bytes.data(), 32);

  if (!VerifySchnorrSignature(provider, session.key_aggregate.aggregate_key,
                              session.message, signature)) {
    throw Musig2Error(ErrorCode::AggregationFailed,
                      "aggregated signature failed BIP-340 verification");
  }
  return signature;
}

bool VerifySchnorrSignature(const CryptoProvider& provider,
                            const PubKey& aggregate_key,
                            const Message& message,
                            const Signature& signature) {
  if (!IsCompressedPointEncoding(aggregate_key) ||
      !provider.IsValidPoint(aggregate_key)) {
    return false;
  }

  std::array<std::uint8_t, 32> r{};
  std::memcpy(r.data(), signature.data(), 32);
  U256 s{};
  if (!detail::ScalarFromBytesStrict(signature.data() + 32, s)) {
    return false;
  }

  // BIP-340 is an x-only scheme: an odd-Y compressed key denotes the same
  // x-only key as its even-Y negation.
  const PubKey even_key =
      HasEvenY(aggregate_key) ? aggregate_key : NegatePoint(aggregate_key);

  std::vector<std::uint8_t> challenge_data;
  challenge_data.reserve(32 + 32 + message.size());
  Append(challenge_data, r);
  Append(challenge_data, XOnly(even_key));
  Append(challenge_data, message.data(), message.size());
  const U256 challenge =
      HashToScalar(provider, kTagChallenge, challenge_data);

  const PubKey nonce =
      provider.PointAdd(provider.PointMul(provider.Generator(),
                                          detail::ScalarToBytes(s)),
                        provider.PointMul(even_key,
                                          detail::ScalarToBytes(
                                              detail::ScalarNegate(challenge))));
  if (IsInfinityPoint(nonce) || !HasEvenY(nonce)) {
    return false;
  }
  return XOnly(nonce) == r;
}

}  // namespace musig2
