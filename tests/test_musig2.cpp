#include "musig2/musig2.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "detail/scalar.h"
#include "test_backend.h"

namespace {

using musig2::ErrorCode;
using musig2::Message;
using musig2::Musig2Error;
using musig2::PartialSignature;
using musig2::PartialSigner;
using musig2::PubKey;
using musig2::PubNonce;
using musig2::ScalarBytes;
using musig2::Signature;

void Fail(const std::string& message) { throw std::runtime_error(message); }

void Require(bool condition, const char* expression, const char* file,
             int line) {
  if (!condition) {
    Fail(std::string(file) + ":" + std::to_string(line) +
         ": requirement failed: " + expression);
  }
}

#define REQUIRE(expression) \
  Require((expression), #expression, __FILE__, __LINE__)

template <typename Function>
void ExpectError(ErrorCode expected, Function&& function, const char* file,
                 int line,
                 std::optional<std::size_t> signer = std::nullopt) {
  try {
    function();
  } catch (const Musig2Error& error) {
    if (error.code() != expected) {
      Fail(std::string(file) + ":" + std::to_string(line) +
           ": unexpected error code " +
           std::to_string(static_cast<int>(error.code())) + ", expected " +
           std::to_string(static_cast<int>(expected)));
    }
    if (signer.has_value() && error.signer_index() != signer) {
      Fail(std::string(file) + ":" + std::to_string(line) +
           ": unexpected signer index localization");
    }
    return;
  }
  Fail(std::string(file) + ":" + std::to_string(line) +
       ": expected Musig2Error was not thrown");
}

#define EXPECT_ERROR(code, expression)                                       \
  ExpectError((code), [&]() { expression; }, __FILE__, __LINE__)

#define EXPECT_ERROR_SIGNER(code, expression, signer_index)                  \
  ExpectError((code), [&]() { expression; }, __FILE__, __LINE__,             \
              std::optional<std::size_t>(signer_index))

ScalarBytes ScalarFromU64(std::uint64_t value) {
  ScalarBytes bytes{};
  for (int i = 0; i < 8; ++i) {
    bytes[31 - static_cast<std::size_t>(i)] =
        static_cast<std::uint8_t>(value >> (8 * i));
  }
  return bytes;
}

ScalarBytes NegatedScalar(const ScalarBytes& value) {
  musig2::detail::U256 scalar{};
  REQUIRE(musig2::detail::ScalarFromBytesStrict(value.data(), scalar));
  const auto negated = musig2::detail::ScalarNegate(scalar);
  return musig2::detail::ScalarToBytes(negated);
}

ScalarBytes ScalarOrderBytes() {
  return musig2::detail::ScalarToBytes(musig2::detail::ScalarOrder());
}

struct SignerMaterial {
  ScalarBytes secret;
  ScalarBytes k1;
  ScalarBytes k2;
};

class AlwaysInfinityProvider final : public musig2::CryptoProvider {
 public:
  bool IsValidPoint(const PubKey& point) const override {
    return point[0] == 0x02 || point[0] == 0x03;
  }
  PubKey PointAdd(const PubKey&, const PubKey&) const override {
    return PubKey{};
  }
  PubKey PointMul(const PubKey& point, const ScalarBytes&) const override {
    return point;
  }
  PubKey Generator() const override {
    PubKey generator{};
    generator[0] = 0x02;
    generator[1] = 0x01;
    return generator;
  }
  std::vector<std::uint8_t> TaggedSha256(
      std::string_view, const std::uint8_t*, std::size_t) const override {
    return std::vector<std::uint8_t>(32, 0);
  }
};

struct SigningRun {
  musig2::KeyAggregate key_aggregate;
  musig2::SigningSession session;
  std::vector<PartialSignature> partial_signatures;
  Signature signature{};
};

std::vector<PubKey> PublicKeys(
    musig2::CryptoProvider& provider,
    const std::vector<SignerMaterial>& material) {
  std::vector<PubKey> keys;
  keys.reserve(material.size());
  for (const SignerMaterial& signer : material) {
    keys.push_back(
        provider.PointMul(provider.Generator(), signer.secret));
  }
  return keys;
}

SigningRun RunSigning(musig2::CryptoProvider& provider,
                      const std::vector<SignerMaterial>& material,
                      const Message& message,
                      const std::string& session_id) {
  std::vector<PubKey> keys = PublicKeys(provider, material);
  const musig2::KeyAggregate key_aggregate = musig2::KeyAgg(provider, keys);

  std::vector<std::unique_ptr<PartialSigner>> signers;
  signers.reserve(material.size());
  musig2::NonceAggregator nonce_aggregator(provider);
  for (std::size_t i = 0; i < material.size(); ++i) {
    auto signer = std::make_unique<PartialSigner>(
        provider, material[i].secret, material[i].k1, material[i].k2);
    REQUIRE(signer->PublicKey() == keys[i]);
    nonce_aggregator.Submit(session_id, i, signer->PublicNonce());
    signers.push_back(std::move(signer));
  }

  const musig2::NonceAggregate nonce_aggregate =
      nonce_aggregator.Aggregate(session_id, material.size());
  musig2::SigningSession session = musig2::PrepareSigningSession(
      provider, key_aggregate, nonce_aggregate, message);

  SigningRun run;
  run.key_aggregate = key_aggregate;
  run.session = session;
  run.partial_signatures.reserve(signers.size());
  for (std::size_t i = 0; i < signers.size(); ++i) {
    run.partial_signatures.push_back(signers[i]->PartialSign(session, i));
  }
  run.signature = musig2::AggregatePartialSignatures(
      provider, session, run.partial_signatures);
  return run;
}

std::array<std::uint8_t, 32> ChallengeHash(
    musig2::CryptoProvider& provider,
    const std::array<std::uint8_t, 32>& nonce_xonly,
    const std::array<std::uint8_t, 32>& public_xonly, const Message& message) {
  std::vector<std::uint8_t> input;
  input.reserve(64 + message.size());
  input.insert(input.end(), nonce_xonly.begin(), nonce_xonly.end());
  input.insert(input.end(), public_xonly.begin(), public_xonly.end());
  input.insert(input.end(), message.begin(), message.end());
  const auto digest =
      provider.TaggedSha256("BIP0340/challenge", input.data(), input.size());
  REQUIRE(digest.size() == 32);
  std::array<std::uint8_t, 32> result{};
  std::memcpy(result.data(), digest.data(), result.size());
  return result;
}

Signature SignBip340(musig2::CryptoProvider& provider,
                     const ScalarBytes& secret, const PubKey& public_key,
                     const ScalarBytes& nonce, const Message& message) {
  ScalarBytes effective_nonce = nonce;
  PubKey nonce_point =
      provider.PointMul(provider.Generator(), effective_nonce);
  if (!musig2::HasEvenY(nonce_point)) {
    effective_nonce = NegatedScalar(effective_nonce);
    nonce_point = provider.PointMul(provider.Generator(), effective_nonce);
  }

  musig2::detail::U256 secret_scalar{};
  REQUIRE(musig2::detail::ScalarFromBytesStrict(secret.data(),
                                                secret_scalar));
  if (!musig2::HasEvenY(public_key)) {
    secret_scalar = musig2::detail::ScalarNegate(secret_scalar);
  }

  const auto challenge = ChallengeHash(
      provider, musig2::XOnly(nonce_point), musig2::XOnly(public_key),
      message);
  const musig2::detail::U256 e =
      musig2::detail::ScalarFromBytesReduce(challenge.data());
  const musig2::detail::U256 k =
      musig2::detail::ScalarFromBytesReduce(effective_nonce.data());
  const musig2::detail::U256 s = musig2::detail::ScalarAdd(
      k, musig2::detail::ScalarMul(e, secret_scalar));

  Signature signature{};
  std::memcpy(signature.data(), musig2::XOnly(nonce_point).data(), 32);
  const auto s_bytes = musig2::detail::ScalarToBytes(s);
  std::memcpy(signature.data() + 32, s_bytes.data(), 32);
  return signature;
}

void TestSha256Vector() {
  const std::uint8_t input[] = {'a', 'b', 'c'};
  const auto digest = musig2_test::Sha256(input, sizeof(input));
  const std::array<std::uint8_t, 32> expected = {
      0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea,
      0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
      0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c,
      0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad,
  };
  REQUIRE(digest == expected);
}

void TestBackendSanity() {
  musig2_test::Secp256k1Backend provider;
  const PubKey generator = provider.Generator();
  REQUIRE(musig2::IsCompressedPointEncoding(generator));
  REQUIRE(provider.IsValidPoint(generator));

  REQUIRE(musig2::IsInfinityPoint(
      provider.PointAdd(generator, musig2::NegatePoint(generator))));
  REQUIRE(provider.PointAdd(generator, generator) ==
          provider.PointMul(generator, ScalarFromU64(2)));

  const ScalarBytes minus_one = NegatedScalar(ScalarFromU64(1));
  REQUIRE(provider.PointMul(generator, minus_one) ==
          musig2::NegatePoint(generator));
}

void TestKeySortAndSecondPk() {
  musig2_test::Secp256k1Backend provider;
  const std::vector<SignerMaterial> material = {
      {ScalarFromU64(0x11), ScalarFromU64(0x101), ScalarFromU64(0x201)},
      {ScalarFromU64(0x22), ScalarFromU64(0x102), ScalarFromU64(0x202)},
      {ScalarFromU64(0x33), ScalarFromU64(0x103), ScalarFromU64(0x203)},
  };
  const std::vector<PubKey> keys = PublicKeys(provider, material);

  std::vector<PubKey> expected = keys;
  std::sort(expected.begin(), expected.end());
  const std::vector<PubKey> sorted = musig2::KeySort(provider, keys);
  REQUIRE(sorted == expected);

  const musig2::KeyAggregate aggregate = musig2::KeyAgg(provider, keys);
  REQUIRE(aggregate.sorted_keys == expected);

  PubKey second = expected.front();
  for (std::size_t i = 1; i < expected.size(); ++i) {
    if (expected[i] != expected.front()) {
      second = expected[i];
      break;
    }
  }
  const ScalarBytes one = ScalarFromU64(1);
  for (std::size_t i = 0; i < keys.size(); ++i) {
    if (keys[i] == second) {
      REQUIRE(aggregate.coefficients[i] == one);
    } else {
      REQUIRE(aggregate.coefficients[i] != one);
    }
  }

  const std::vector<PubKey> identical = {keys[0], keys[0], keys[0]};
  const musig2::KeyAggregate identical_aggregate =
      musig2::KeyAgg(provider, identical);
  for (const ScalarBytes& coefficient : identical_aggregate.coefficients) {
    REQUIRE(coefficient == one);
  }

  const std::vector<PubKey> duplicate_second = {keys[0], expected.back(),
                                                expected.back()};
  const musig2::KeyAggregate duplicate_aggregate =
      musig2::KeyAgg(provider, duplicate_second);
  for (std::size_t i = 0; i < duplicate_second.size(); ++i) {
    if (duplicate_second[i] == expected.back()) {
      REQUIRE(duplicate_aggregate.coefficients[i] == one);
    }
  }

  EXPECT_ERROR(ErrorCode::EmptySignerSet,
               (void)musig2::KeySort(provider, {}));
}

void TestRogueKeyInterception() {
  musig2_test::Secp256k1Backend provider;
  const ScalarBytes honest_secret = ScalarFromU64(0x1111);
  const ScalarBytes target_secret = ScalarFromU64(0x3333);
  const PubKey honest =
      provider.PointMul(provider.Generator(), honest_secret);
  const PubKey target =
      provider.PointMul(provider.Generator(), target_secret);

  // Classic rogue-key choice: P2 = T - P1, so the naive sum is exactly the
  // attacker's target key.
  const PubKey rogue = provider.PointAdd(target, musig2::NegatePoint(honest));
  REQUIRE(provider.IsValidPoint(rogue));
  REQUIRE(provider.PointAdd(honest, rogue) == target);

  const musig2::KeyAggregate aggregate =
      musig2::KeyAgg(provider, {honest, rogue});
  REQUIRE(aggregate.aggregate_key != target);

  const Message message = {0x52, 0x4f, 0x47, 0x55, 0x45};
  const Signature rogue_signature =
      SignBip340(provider, target_secret, target, ScalarFromU64(0x4444),
                 message);
  REQUIRE(musig2::VerifySchnorrSignature(provider, target, message,
                                         rogue_signature));
  REQUIRE(!musig2::VerifySchnorrSignature(
      provider, aggregate.aggregate_key, message, rogue_signature));
}

void TestInvalidKeyInputs() {
  musig2_test::Secp256k1Backend provider;
  PubKey infinity{};
  EXPECT_ERROR_SIGNER(ErrorCode::InvalidPublicKey,
                      (void)musig2::KeyAgg(provider, {infinity}), 0);

  PubKey uncompressed{};
  uncompressed[0] = 0x04;
  const PubKey generator = provider.Generator();
  std::memcpy(uncompressed.data() + 1, generator.data() + 1, 32);
  EXPECT_ERROR_SIGNER(ErrorCode::InvalidPublicKey,
                      (void)musig2::KeyAgg(provider, {uncompressed}), 0);
}

void TestAggregateInfinityRejected() {
  AlwaysInfinityProvider provider;
  PubKey key{};
  key[0] = 0x02;
  key[1] = 0x01;
  EXPECT_ERROR(ErrorCode::InvalidAggregateKey,
               (void)musig2::KeyAgg(provider, {key}));
}

void TestMultiPartySigning() {
  musig2_test::Secp256k1Backend provider;
  const std::vector<SignerMaterial> material = {
      {ScalarFromU64(0x1001), ScalarFromU64(0x2001),
       ScalarFromU64(0x3001)},
      {ScalarFromU64(0x1002), ScalarFromU64(0x2002),
       ScalarFromU64(0x3002)},
      {ScalarFromU64(0x1003), ScalarFromU64(0x2003),
       ScalarFromU64(0x3003)},
      {ScalarFromU64(0x1004), ScalarFromU64(0x2004),
       ScalarFromU64(0x3004)},
  };
  const Message message = {0x00, 0x01, 0x02, 0x03, 0xde, 0xad, 0xbe, 0xef,
                           0x42, 0x42};
  const SigningRun run =
      RunSigning(provider, material, message, "multi-party-session");

  REQUIRE(run.partial_signatures.size() == material.size());
  REQUIRE(musig2::VerifySchnorrSignature(
      provider, run.key_aggregate.aggregate_key, message, run.signature));

  Message tampered = message;
  tampered[0] ^= 0x01;
  REQUIRE(!musig2::VerifySchnorrSignature(
      provider, run.key_aggregate.aggregate_key, tampered, run.signature));
}

void TestParityPaths() {
  musig2_test::Secp256k1Backend provider;
  const Message message = {0x70, 0x61, 0x72, 0x69, 0x74, 0x79};
  std::size_t odd_key_count = 0;
  std::size_t negated_nonce_count = 0;

  for (std::uint64_t i = 0; i < 8; ++i) {
    const std::vector<SignerMaterial> material = {
        {ScalarFromU64(0x10000 + i * 2),
         ScalarFromU64(0x20000 + i * 4),
         ScalarFromU64(0x30000 + i * 4)},
        {ScalarFromU64(0x10001 + i * 2),
         ScalarFromU64(0x20001 + i * 4),
         ScalarFromU64(0x30001 + i * 4)},
    };
    const SigningRun run = RunSigning(
        provider, material, message, "parity-" + std::to_string(i));
    REQUIRE(musig2::VerifySchnorrSignature(
        provider, run.key_aggregate.aggregate_key, message, run.signature));
    odd_key_count += run.key_aggregate.gacc_odd ? 1 : 0;
    negated_nonce_count += run.session.nonce_negated ? 1 : 0;
  }

  REQUIRE(odd_key_count > 0);
  REQUIRE(negated_nonce_count > 0);
}

void TestSecNonceReuse() {
  musig2_test::Secp256k1Backend provider;
  const std::vector<SignerMaterial> material = {
      {ScalarFromU64(0x2001), ScalarFromU64(0x4001),
       ScalarFromU64(0x5001)},
      {ScalarFromU64(0x2002), ScalarFromU64(0x4002),
       ScalarFromU64(0x5002)},
  };
  const std::vector<PubKey> keys = PublicKeys(provider, material);
  const musig2::KeyAggregate key_aggregate =
      musig2::KeyAgg(provider, keys);

  std::vector<std::unique_ptr<PartialSigner>> signers;
  musig2::NonceAggregator nonce_aggregator(provider);
  for (std::size_t i = 0; i < material.size(); ++i) {
    auto signer = std::make_unique<PartialSigner>(
        provider, material[i].secret, material[i].k1, material[i].k2);
    nonce_aggregator.Submit("reuse-session", i, signer->PublicNonce());
    signers.push_back(std::move(signer));
  }
  const musig2::NonceAggregate nonce_aggregate =
      nonce_aggregator.Aggregate("reuse-session", material.size());
  const Message message = {0xaa, 0xbb};
  const musig2::SigningSession session = musig2::PrepareSigningSession(
      provider, key_aggregate, nonce_aggregate, message);

  const PartialSignature first = signers[0]->PartialSign(session, 0);
  REQUIRE(signers[0]->Consumed());
  EXPECT_ERROR_SIGNER(ErrorCode::NonceReuseForbidden,
                      (void)signers[0]->PartialSign(session, 0), 0);

  std::vector<PartialSignature> partials;
  partials.push_back(first);
  partials.push_back(signers[1]->PartialSign(session, 1));
  const Signature signature = musig2::AggregatePartialSignatures(
      provider, session, partials);
  REQUIRE(musig2::VerifySchnorrSignature(
      provider, key_aggregate.aggregate_key, message, signature));
}

void TestNonceReplayAndOverwrite() {
  musig2_test::Secp256k1Backend provider;
  const PartialSigner signer(provider, ScalarFromU64(0x77),
                             ScalarFromU64(0x88),
                             ScalarFromU64(0x99));

  musig2::NonceAggregator aggregator(provider);
  aggregator.Submit("session-a", 0, signer.PublicNonce());
  EXPECT_ERROR_SIGNER(ErrorCode::NonceReuseForbidden,
                      aggregator.Submit("session-b", 0, signer.PublicNonce()),
                      0);

  const PartialSigner replacement(provider, ScalarFromU64(0x7a),
                                  ScalarFromU64(0x8b),
                                  ScalarFromU64(0x9c));
  EXPECT_ERROR_SIGNER(
      ErrorCode::NonceAlreadySubmitted,
      aggregator.Submit("session-a", 0, replacement.PublicNonce()), 0);

  musig2::NonceAggregator malformed_aggregator(provider);
  PubNonce zero_nonce{};
  EXPECT_ERROR_SIGNER(ErrorCode::InvalidPublicNonce,
                      malformed_aggregator.Submit("bad-nonce", 0, zero_nonce),
                      0);

  PubNonce uncompressed = signer.PublicNonce();
  uncompressed[0] = 0x04;
  EXPECT_ERROR_SIGNER(
      ErrorCode::InvalidPublicNonce,
      malformed_aggregator.Submit("bad-prefix", 0, uncompressed), 0);
}

void TestInfinityNonceReplacement() {
  musig2_test::Secp256k1Backend provider;
  const PartialSigner signer_a(provider, ScalarFromU64(0x31),
                               ScalarFromU64(1), ScalarFromU64(0x41));
  const PartialSigner signer_b(provider, ScalarFromU64(0x32),
                               NegatedScalar(ScalarFromU64(1)),
                               ScalarFromU64(0x42));

  musig2::NonceAggregator aggregator(provider);
  aggregator.Submit("infinity-r1", 0, signer_a.PublicNonce());
  aggregator.Submit("infinity-r1", 1, signer_b.PublicNonce());
  const musig2::NonceAggregate result =
      aggregator.Aggregate("infinity-r1", 2);
  REQUIRE(result.aggregate_r1 == provider.Generator());
  REQUIRE(provider.IsValidPoint(result.aggregate_r2));

  const PartialSigner signer_c(provider, ScalarFromU64(0x33),
                               ScalarFromU64(1), ScalarFromU64(1));
  const PartialSigner signer_d(provider, ScalarFromU64(0x34),
                               NegatedScalar(ScalarFromU64(1)),
                               NegatedScalar(ScalarFromU64(1)));
  musig2::NonceAggregator both_aggregator(provider);
  both_aggregator.Submit("infinity-both", 0, signer_c.PublicNonce());
  both_aggregator.Submit("infinity-both", 1, signer_d.PublicNonce());
  const musig2::NonceAggregate both =
      both_aggregator.Aggregate("infinity-both", 2);
  REQUIRE(both.aggregate_r1 == provider.Generator());
  REQUIRE(both.aggregate_r2 == provider.Generator());
}

void TestMaliciousPartialSignatureLocalization() {
  musig2_test::Secp256k1Backend provider;
  const std::vector<SignerMaterial> material = {
      {ScalarFromU64(0x901), ScalarFromU64(0xa01), ScalarFromU64(0xb01)},
      {ScalarFromU64(0x902), ScalarFromU64(0xa02), ScalarFromU64(0xb02)},
      {ScalarFromU64(0x903), ScalarFromU64(0xa03), ScalarFromU64(0xb03)},
  };
  const Message message = {0x51, 0x52};
  SigningRun run =
      RunSigning(provider, material, message, "malicious-partial");
  REQUIRE(musig2::VerifySchnorrSignature(
      provider, run.key_aggregate.aggregate_key, message, run.signature));

  PartialSignature corrupted = run.partial_signatures[1];
  corrupted[31] ^= 0x01;
  std::vector<PartialSignature> corrupted_partials = run.partial_signatures;
  corrupted_partials[1] = corrupted;
  EXPECT_ERROR_SIGNER(
      ErrorCode::InvalidPartialSignature,
      (void)musig2::AggregatePartialSignatures(provider, run.session,
                                               corrupted_partials),
      1);

  PartialSignature out_of_range = run.partial_signatures[0];
  const ScalarBytes order = ScalarOrderBytes();
  std::memcpy(out_of_range.data(), order.data(), out_of_range.size());
  REQUIRE(!musig2::VerifyPartialSignature(provider, run.session, 0,
                                          out_of_range));
}

void TestMissingNonceSubmission() {
  musig2_test::Secp256k1Backend provider;
  const PartialSigner signer(provider, ScalarFromU64(0xc1),
                             ScalarFromU64(0xd1),
                             ScalarFromU64(0xe1));
  musig2::NonceAggregator aggregator(provider);
  aggregator.Submit("missing", 0, signer.PublicNonce());
  EXPECT_ERROR_SIGNER(ErrorCode::MissingNonceSubmission,
                      (void)aggregator.Aggregate("missing", 2), 1);
}

struct TestCase {
  const char* name;
  void (*function)();
};

}  // namespace

int main() {
  const std::vector<TestCase> tests = {
      {"sha256-vector", TestSha256Vector},
      {"backend-sanity", TestBackendSanity},
      {"key-sort-and-second-pk", TestKeySortAndSecondPk},
      {"rogue-key-interception", TestRogueKeyInterception},
      {"invalid-key-inputs", TestInvalidKeyInputs},
      {"aggregate-infinity-rejected", TestAggregateInfinityRejected},
      {"multi-party-signing", TestMultiPartySigning},
      {"parity-paths", TestParityPaths},
      {"secnonce-reuse", TestSecNonceReuse},
      {"nonce-replay-and-overwrite", TestNonceReplayAndOverwrite},
      {"infinity-nonce-replacement", TestInfinityNonceReplacement},
      {"malicious-partial-localization",
       TestMaliciousPartialSignatureLocalization},
      {"missing-nonce-submission", TestMissingNonceSubmission},
  };

  int failures = 0;
  for (const TestCase& test : tests) {
    try {
      test.function();
      std::cout << "[PASS] " << test.name << "\n";
    } catch (const std::exception& error) {
      ++failures;
      std::cout << "[FAIL] " << test.name << ": " << error.what() << "\n";
    }
  }
  std::cout << tests.size() - static_cast<std::size_t>(failures) << "/"
            << tests.size() << " tests passed\n";
  return failures == 0 ? 0 : 1;
}
