#include "test_framework.hpp"
#include "test_util.hpp"

#include "nas5g/builder.hpp"
#include "nas5g/verifier.hpp"
#include "nas5g/nea2.hpp"

#include <algorithm>

using namespace nas5g;
using namespace nas5g_test;

namespace {

NasSecurityVerifier makeVerifier(NasSecurityContext* context,
                                 SecurityPolicy policy = SecurityPolicy::amfStrict()) {
  NasSecurityVerifier verifier(std::move(policy));
  verifier.attachContext(context);
  return verifier;
}

}  // namespace

NAS_TEST(valid_nia2_protected_message_passes_integrity_and_count) {
  NasSecurityContext context = makeContext(0x20);
  NasSecurityVerifier verifier = makeVerifier(&context);

  ByteVector inner = buildSecurityModeCompleteInner();
  ByteVector pdu =
      buildProtectedNasMessage(makeProtectedRequest(context, inner, 0));

  // Wire layout assertions per TS 24.501 clause 9.2.
  NAS_CHECK_EQ(pdu[0], kEpd5gmm);
  NAS_CHECK_EQ(pdu[1], static_cast<uint8_t>(SecurityHeaderType::IntegrityProtected));
  NAS_CHECK(pdu[2] != 0 || pdu[3] != 0 || pdu[4] != 0 || pdu[5] != 0);
  NAS_CHECK_EQ(pdu[6], 0x00);
  NAS_CHECK_EQ(pdu[9], 0x00);  // COUNT = 0 big-endian
  NAS_CHECK_EQ(pdu[10], kEpd5gmm);
  NAS_CHECK_EQ(pdu[12], kMsgSecurityModeComplete);

  VerificationResult result = verifier.verify(ByteSpan(pdu), Direction::Uplink);
  NAS_CHECK_MSG(result.accepted, result.detail);
  NAS_CHECK(result.macVerified);
  NAS_CHECK(result.countAccepted);
  NAS_CHECK(result.securityProtected);
  NAS_CHECK(result.messageTypeKnown);
  NAS_CHECK_EQ(result.messageType, kMsgSecurityModeComplete);
  NAS_CHECK_EQ(result.count, 0u);
  NAS_CHECK_EQ(context.uplinkCount.lastAccepted(), 0u);
}

NAS_TEST(sequence_of_protected_messages_each_with_fresh_count_accepted) {
  NasSecurityContext context = makeContext(0x22);
  NasSecurityVerifier verifier = makeVerifier(&context);

  const uint8_t messageTypes[] = {kMsgSecurityModeComplete,
                                  kMsgRegistrationComplete,
                                  kMsgServiceRequest};
  for (uint32_t count = 0; count < 3; ++count) {
    ByteVector inner = buildPlainNasMessage(messageTypes[count]);
    ByteVector pdu =
        buildProtectedNasMessage(makeProtectedRequest(context, inner, count));
    VerificationResult result = verifier.verify(ByteSpan(pdu));
    NAS_CHECK_MSG(result.accepted,
                  std::string("count ") + std::to_string(count) + ": " +
                      result.detail);
    NAS_CHECK_EQ(result.messageType, messageTypes[count]);
  }
  NAS_CHECK_EQ(context.uplinkCount.lastAccepted(), 2u);
}

NAS_TEST(replayed_protected_message_is_rejected_by_count_tracker) {
  NasSecurityContext context = makeContext(0x24);
  NasSecurityVerifier verifier = makeVerifier(&context);

  ByteVector inner = buildSecurityModeCompleteInner();
  ByteVector pdu =
      buildProtectedNasMessage(makeProtectedRequest(context, inner, 0));

  NAS_CHECK(verifier.verify(ByteSpan(pdu)).accepted);
  VerificationResult replay = verifier.verify(ByteSpan(pdu));
  NAS_CHECK(!replay.accepted);
  NAS_CHECK_EQ(replay.error, NasError::ReplayDetected);
}

NAS_TEST(tampered_inner_byte_fails_mac) {
  NasSecurityContext context = makeContext(0x26);
  NasSecurityVerifier verifier = makeVerifier(&context);

  ByteVector inner = buildSecurityModeCompleteInner();
  ByteVector pdu =
      buildProtectedNasMessage(makeProtectedRequest(context, inner, 0));

  pdu[12] ^= 0xFF;  // flip Security Mode Complete message type byte
  VerificationResult result = verifier.verify(ByteSpan(pdu));
  NAS_CHECK(!result.accepted);
  NAS_CHECK_EQ(result.error, NasError::MacMismatch);
  NAS_CHECK(!result.macVerified);
  // Failed integrity check must not consume the COUNT.
  NAS_CHECK(!context.uplinkCount.hasAccepted());
}

NAS_TEST(tampered_mac_field_fails_verification) {
  NasSecurityContext context = makeContext(0x28);
  NasSecurityVerifier verifier = makeVerifier(&context);

  ByteVector inner = buildSecurityModeCompleteInner();
  ByteVector pdu =
      buildProtectedNasMessage(makeProtectedRequest(context, inner, 0));
  pdu[3] ^= 0x01;

  VerificationResult result = verifier.verify(ByteSpan(pdu));
  NAS_CHECK(!result.accepted);
  NAS_CHECK_EQ(result.error, NasError::MacMismatch);
}

NAS_TEST(wrong_integrity_key_fails_mac) {
  NasSecurityContext context = makeContext(0x2A);
  NasSecurityVerifier verifier = makeVerifier(&context);

  ByteVector inner = buildSecurityModeCompleteInner();
  ByteVector pdu =
      buildProtectedNasMessage(makeProtectedRequest(context, inner, 0));

  NasSecurityContext wrongContext = makeContext(0x2C);
  NasSecurityVerifier wrongVerifier = makeVerifier(&wrongContext);
  VerificationResult result = wrongVerifier.verify(ByteSpan(pdu));
  NAS_CHECK(!result.accepted);
  NAS_CHECK_EQ(result.error, NasError::MacMismatch);
}

NAS_TEST(tampered_count_is_rejected_and_does_not_advance_tracker) {
  NasSecurityContext context = makeContext(0x2E);
  NasSecurityVerifier verifier = makeVerifier(&context);

  // Simulate two previously accepted uplink messages (COUNT 0 and 1).
  context.uplinkCount.commit(0);
  context.uplinkCount.commit(1);

  ByteVector inner = buildPlainNasMessage(kMsgServiceRequest);
  ByteVector validPdu =
      buildProtectedNasMessage(makeProtectedRequest(context, inner, 2));
  NAS_CHECK(verifier.verify(ByteSpan(validPdu)).accepted);
  NAS_CHECK_EQ(context.uplinkCount.lastAccepted(), 2u);

  // A fresh context state for the tamper scenario with high-water at 2.
  NasSecurityContext tamperContext = makeContext(0x30);
  tamperContext.uplinkCount.commit(0);
  tamperContext.uplinkCount.commit(1);
  NasSecurityVerifier tamperVerifier = makeVerifier(&tamperContext);

  ByteVector tampered =
      buildProtectedNasMessage(makeProtectedRequest(tamperContext, inner, 2));
  tampered[9] ^= 0x04;  // COUNT LSB: 2 -> 6 (within forward gap)
  VerificationResult result = tamperVerifier.verify(ByteSpan(tampered));
  NAS_CHECK(!result.accepted);
  NAS_CHECK(result.error == NasError::MacMismatch ||
           result.error == NasError::ReplayDetected);
  NAS_CHECK_EQ(tamperContext.uplinkCount.lastAccepted(), 1u);

  // The untampered COUNT=2 message still verifies after the failed attempt.
  ByteVector original =
      buildProtectedNasMessage(makeProtectedRequest(tamperContext, inner, 2));
  VerificationResult retry = tamperVerifier.verify(ByteSpan(original));
  NAS_CHECK_MSG(retry.accepted, retry.detail);
}

NAS_TEST(direction_bit_binds_mac_to_uplink_or_downlink) {
  NasSecurityContext context = makeContext(0x32);
  NasSecurityVerifier verifier = makeVerifier(&context);
  ByteVector inner = buildSecurityModeCompleteInner();

  ByteVector uplinkPdu = buildProtectedNasMessage(
      makeProtectedRequest(context, inner, 0, Direction::Uplink));
  NAS_CHECK(verifier.verify(ByteSpan(uplinkPdu), Direction::Uplink).accepted);

  // The same bytes presented as downlink must fail the direction-bound MAC.
  VerificationResult cross =
      verifier.verify(ByteSpan(uplinkPdu), Direction::Downlink);
  NAS_CHECK(!cross.accepted);
  NAS_CHECK_EQ(cross.error, NasError::MacMismatch);

  ByteVector downlinkInner =
      buildSecurityModeCommandInner(AlgorithmSelection{});
  ByteVector downlinkPdu = buildProtectedNasMessage((
      [&] {
        ProtectedMessageRequest request = makeProtectedRequest(
            context, downlinkInner, 0, Direction::Downlink,
            SecurityHeaderType::IntegrityProtectedWithNewContext);
        return request;
      }()));
  VerificationResult downResult =
      verifier.verify(ByteSpan(downlinkPdu), Direction::Downlink);
  NAS_CHECK_MSG(downResult.accepted, downResult.detail);
  NAS_CHECK(downResult.macVerified);
}

NAS_TEST(ciphered_nea2_message_integrity_covers_ciphertext) {
  NasSecurityContext context = makeContext(0x34);
  NasSecurityVerifier verifier = makeVerifier(&context);

  ByteVector inner = buildSecurityModeCompleteInner(hexBytes("deadbeef"));
  ProtectedMessageRequest request = makeProtectedRequest(
      context, inner, 0, Direction::Uplink,
      SecurityHeaderType::IntegrityProtectedAndCiphered);
  ByteVector pdu = buildProtectedNasMessage(request);

  // The encapsulated payload must be ciphertext, not the plain inner.
  ByteSpan encapsulated = ByteSpan(pdu).subspan(10);
  NAS_CHECK_EQ(encapsulated.size(), inner.size());
  NAS_CHECK(!std::equal(encapsulated.data(),
                        encapsulated.data() + encapsulated.size(),
                        inner.data()));

  VerificationResult result = verifier.verify(ByteSpan(pdu));
  NAS_CHECK_MSG(result.accepted, result.detail);
  NAS_CHECK(result.macVerified);
  NAS_CHECK(!result.messageTypeKnown);  // ciphered inner cannot be read yet

  ByteVector decrypted =
      decryptNasNea2(context.knasEnc, 0, Direction::Uplink, encapsulated);
  NAS_CHECK(decrypted == inner);
  NAS_CHECK_EQ(decrypted[2], kMsgSecurityModeComplete);

  // Tampering a ciphertext byte breaks the MAC over the wire ciphertext.
  // Use a fresh context so the COUNT=0 replay check does not precede MAC.
  NasSecurityContext cipherTamperContext = makeContext(0x35);
  NasSecurityVerifier cipherTamperVerifier(SecurityPolicy::amfStrict());
  cipherTamperVerifier.attachContext(&cipherTamperContext);
  ProtectedMessageRequest cipherTamperRequest = makeProtectedRequest(
      cipherTamperContext, inner, 0, Direction::Uplink,
      SecurityHeaderType::IntegrityProtectedAndCiphered);
  ByteVector cipherTamperPdu =
      buildProtectedNasMessage(cipherTamperRequest);
  cipherTamperPdu[11] ^= 0x01;
  VerificationResult tamperResult =
      cipherTamperVerifier.verify(ByteSpan(cipherTamperPdu));
  NAS_CHECK(!tamperResult.accepted);
  NAS_CHECK_EQ(tamperResult.error, NasError::MacMismatch);
}

NAS_TEST(null_integrity_context_is_denied_by_default_and_optional) {
  NasSecurityContext context = makeContext(
      0x36, AlgorithmSelection{IntegrityAlgorithm::Null,
                               CipherAlgorithm::NEA2_AesCtr});
  NasSecurityVerifier strict = makeVerifier(&context);

  // Hand-craft a protected-looking PDU with zero MAC for NIA0.
  ByteVector pdu = hexBytes("7e0100000000000000007e005e");
  VerificationResult strictResult = strict.verify(ByteSpan(pdu));
  NAS_CHECK(!strictResult.accepted);
  NAS_CHECK_EQ(strictResult.error, NasError::NullIntegrityDenied);

  SecurityPolicy permissive = SecurityPolicy::amfStrict();
  permissive.allowNullIntegrity = true;
  NasSecurityVerifier allowed = makeVerifier(&context, std::move(permissive));
  VerificationResult allowedResult = allowed.verify(ByteSpan(pdu));
  NAS_CHECK_MSG(allowedResult.accepted, allowedResult.detail);
  NAS_CHECK(allowedResult.macVerified);
}
