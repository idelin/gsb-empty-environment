#include "test_framework.hpp"
#include "test_util.hpp"

#include "nas5g/builder.hpp"
#include "nas5g/verifier.hpp"

using namespace nas5g;
using namespace nas5g_test;

// End-to-end AMF ingress scenario covering the full protection lifecycle:
// initial plain signaling -> context establishment -> protected exchange ->
// replay / plaintext / tamper rejection -> COUNT wrap -> context reset.
NAS_TEST(amf_ingress_full_security_lifecycle) {
  SecurityPolicy policy = SecurityPolicy::amfStrict();
  NasSecurityVerifier verifier(policy);

  // Phase 1: no security context yet. The initial Registration Request is
  // plain NAS and must be accepted for the registration procedure.
  ByteVector registrationRequest =
      buildPlainNasMessage(kMsgRegistrationRequest,
                           hexBytes("02080102030405060708"));
  VerificationResult initial = verifier.verify(ByteSpan(registrationRequest));
  NAS_CHECK_MSG(initial.accepted, initial.detail);
  NAS_CHECK(!initial.securityProtected);
  NAS_CHECK_EQ(initial.messageType, kMsgRegistrationRequest);

  // Phase 2: the AMF has run 5G-AKA and installed the derived NAS context
  // (K_NASint/K_NASenc, 128-NIA2/128-NEA2) before sending SMC.
  NasSecurityContext context = makeContext(0x60);
  verifier.attachContext(&context);

  // Phase 3: UE Security Mode Complete, integrity protected with COUNT 0.
  ByteVector smcComplete = buildSecurityModeCompleteInner();
  ByteVector smcPdu = buildProtectedNasMessage(
      makeProtectedRequest(context, smcComplete, 0));
  VerificationResult smcResult = verifier.verify(ByteSpan(smcPdu));
  NAS_CHECK_MSG(smcResult.accepted, smcResult.detail);
  NAS_CHECK(smcResult.macVerified);
  NAS_CHECK_EQ(smcResult.messageType, kMsgSecurityModeComplete);

  // Phase 4: subsequent protected mobility signaling with increasing COUNT.
  ByteVector registrationComplete =
      buildPlainNasMessage(kMsgRegistrationComplete);
  ByteVector regCompletePdu = buildProtectedNasMessage(
      makeProtectedRequest(context, registrationComplete, 1));
  NAS_CHECK(verifier.verify(ByteSpan(regCompletePdu)).accepted);

  ByteVector serviceRequest = buildPlainNasMessage(kMsgServiceRequest,
                                                   hexBytes("112233"));
  ByteVector servicePdu = buildProtectedNasMessage(
      makeProtectedRequest(context, serviceRequest, 2));
  VerificationResult serviceResult = verifier.verify(ByteSpan(servicePdu));
  NAS_CHECK_MSG(serviceResult.accepted, serviceResult.detail);
  NAS_CHECK_EQ(serviceResult.messageType, kMsgServiceRequest);

  // Phase 5a: replay of the captured SMC Complete bytes.
  VerificationResult replay = verifier.verify(ByteSpan(smcPdu));
  NAS_CHECK(!replay.accepted);
  NAS_CHECK_EQ(replay.error, NasError::ReplayDetected);

  // Phase 5b: an attacker injects plaintext signaling after context setup.
  ByteVector injectedPlain = buildPlainNasMessage(kMsgRegistrationRequest);
  VerificationResult plainAttack = verifier.verify(ByteSpan(injectedPlain));
  NAS_CHECK(!plainAttack.accepted);
  NAS_CHECK_EQ(plainAttack.error, NasError::PlaintextAfterContext);

  // Phase 5c: a tampered protected PDU carrying a fresh COUNT fails the
  // integrity check (the already-accepted COUNT=2 PDU would be replay-checked
  // first, so use a new COUNT=3 message for the MAC tamper scenario).
  ByteVector tamperInner =
      buildPlainNasMessage(kMsgServiceRequest, hexBytes("99"));
  ByteVector tamperPdu = buildProtectedNasMessage(
      makeProtectedRequest(context, tamperInner, 3));
  ByteVector tampered = tamperPdu;
  tampered[tampered.size() - 1] ^= 0x01;
  VerificationResult tamperResult = verifier.verify(ByteSpan(tampered));
  NAS_CHECK(!tamperResult.accepted);
  NAS_CHECK_EQ(tamperResult.error, NasError::MacMismatch);

  // The legitimate COUNT=2 message was already accepted; the failed tamper
  // must not have advanced the tracker beyond 2.
  NAS_CHECK_EQ(context.uplinkCount.lastAccepted(), 2u);

  // Phase 6: COUNT exhaustion / wrap requires a new security context.
  context.uplinkCount.commit(0xFFFFFFFFu);
  ByteVector wrapPdu = buildProtectedNasMessage(
      makeProtectedRequest(context, registrationComplete, 0));
  VerificationResult wrapResult = verifier.verify(ByteSpan(wrapPdu));
  NAS_CHECK(!wrapResult.accepted);
  NAS_CHECK_EQ(wrapResult.error, NasError::CountOverflowWrap);

  // Phase 7: a fresh Security Mode procedure installs a new context with
  // COUNT reset to 0; protected signaling resumes.
  context.establish(makeKey(0x80), makeKey(0x81), AlgorithmSelection{});
  ByteVector newSmcComplete = buildSecurityModeCompleteInner();
  ByteVector newSmcPdu = buildProtectedNasMessage(
      makeProtectedRequest(context, newSmcComplete, 0));
  VerificationResult recovery = verifier.verify(ByteSpan(newSmcPdu));
  NAS_CHECK_MSG(recovery.accepted, recovery.detail);
  NAS_CHECK_EQ(context.generation, 2u);
  NAS_CHECK_EQ(context.uplinkCount.lastAccepted(), 0u);
}

// Verifies the library can be embedded as a standalone gate object without
// any global state: two verifiers with separate contexts coexist.
NAS_TEST(multiple_independent_verifiers_and_contexts) {
  NasSecurityContext amfContextA = makeContext(0x90);
  NasSecurityContext amfContextB = makeContext(0xA0);
  NasSecurityVerifier verifierA(SecurityPolicy::amfStrict());
  NasSecurityVerifier verifierB(SecurityPolicy::amfStrict());
  verifierA.attachContext(&amfContextA);
  verifierB.attachContext(&amfContextB);

  ByteVector innerA = buildPlainNasMessage(kMsgServiceRequest);
  ByteVector pduA = buildProtectedNasMessage(
      makeProtectedRequest(amfContextA, innerA, 0));
  ByteVector innerB = buildPlainNasMessage(kMsgRegistrationComplete);
  ByteVector pduB = buildProtectedNasMessage(
      makeProtectedRequest(amfContextB, innerB, 0));

  // Cross-context verification (before either COUNT is consumed) fails the
  // MAC because the integrity keys differ.
  NAS_CHECK_EQ(verifierA.verify(ByteSpan(pduB)).error,
               NasError::MacMismatch);
  NAS_CHECK_EQ(verifierB.verify(ByteSpan(pduA)).error,
               NasError::MacMismatch);

  // Local verification then succeeds for each context.
  NAS_CHECK(verifierA.verify(ByteSpan(pduA)).accepted);
  NAS_CHECK(verifierB.verify(ByteSpan(pduB)).accepted);

  // Each tracker advanced independently.
  NAS_CHECK_EQ(amfContextA.uplinkCount.lastAccepted(), 0u);
  NAS_CHECK_EQ(amfContextB.uplinkCount.lastAccepted(), 0u);
}

// Documents the policy-driven downgrade decision on a wire-level SMC
// algorithms octet inside a protected new-context Security Mode Command flow.
NAS_TEST(security_mode_selection_downgrade_is_blocked_at_gate) {
  SecurityPolicy policy = SecurityPolicy::amfStrict();
  NasSecurityVerifier verifier(policy);

  AlgorithmSelection secure{IntegrityAlgorithm::EIA2_AesCmac,
                            CipherAlgorithm::NEA2_AesCtr};
  AlgorithmSelection downgraded{IntegrityAlgorithm::EIA2_AesCmac,
                                CipherAlgorithm::Null};
  NAS_CHECK(isAlgorithmDowngrade(secure, downgraded));

  uint8_t downgradeOctet =
      encodeNasSecurityAlgorithms(downgraded.integrity, downgraded.cipher);
  NAS_CHECK_EQ(downgradeOctet, 0x20u);
  PolicyDecision decision = verifier.checkSecurityModeOctet(downgradeOctet);
  NAS_CHECK(!decision.allowed);
  NAS_CHECK_EQ(decision.error, NasError::NullCipheringDenied);

  uint8_t secureOctet =
      encodeNasSecurityAlgorithms(secure.integrity, secure.cipher);
  NAS_CHECK_EQ(secureOctet, 0x22u);
  NAS_CHECK(verifier.checkSecurityModeOctet(secureOctet).allowed);
}
