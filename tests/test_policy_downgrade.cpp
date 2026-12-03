#include "test_framework.hpp"
#include "test_util.hpp"

#include "nas5g/builder.hpp"
#include "nas5g/policy.hpp"
#include "nas5g/verifier.hpp"

using namespace nas5g;
using namespace nas5g_test;

NAS_TEST(default_policy_rejects_null_cipher_and_null_integrity_selections) {
  SecurityPolicy policy = SecurityPolicy::amfStrict();

  // Octet 0x20: integrity 128-NIA2 (high nibble 2), ciphering NEA0 (low 0).
  PolicyDecision nullCipher = checkSecurityModeAlgorithms(policy, 0x20);
  NAS_CHECK(!nullCipher.allowed);
  NAS_CHECK_EQ(nullCipher.error, NasError::NullCipheringDenied);

  // Octet 0x00: both null algorithms.
  PolicyDecision bothNull = checkSecurityModeAlgorithms(policy, 0x00);
  NAS_CHECK(!bothNull.allowed);
  NAS_CHECK_EQ(bothNull.error, NasError::NullIntegrityDenied);

  // Strong, standard selections are accepted.
  NAS_CHECK(checkSecurityModeAlgorithms(policy, 0x22).allowed);  // NIA2/NEA2
  NAS_CHECK(checkSecurityModeAlgorithms(policy, 0x11).allowed);  // NIA1/NEA1
  NAS_CHECK(checkSecurityModeAlgorithms(policy, 0x33).allowed);  // NIA3/NEA3
  NAS_CHECK(checkSecurityModeAlgorithms(policy, 0x21).allowed);  // NIA2/NEA1
}

NAS_TEST(policy_can_explicitly_permit_null_cipher_for_lab_interop) {
  SecurityPolicy policy = SecurityPolicy::amfStrict();
  policy.allowNullCipher = true;

  PolicyDecision decision = checkSecurityModeAlgorithms(policy, 0x20);
  NAS_CHECK_MSG(decision.allowed, decision.detail);
  NAS_CHECK_EQ(decodeNasSecurityAlgorithms(0x20).cipher,
               CipherAlgorithm::Null);
}

NAS_TEST(downgrade_comparator_detects_null_introduction) {
  AlgorithmSelection established{IntegrityAlgorithm::EIA2_AesCmac,
                                 CipherAlgorithm::NEA2_AesCtr};

  NAS_CHECK(isAlgorithmDowngrade(established,
                                 AlgorithmSelection{IntegrityAlgorithm::EIA2_AesCmac,
                                                    CipherAlgorithm::Null}));
  NAS_CHECK(isAlgorithmDowngrade(established,
                                 AlgorithmSelection{IntegrityAlgorithm::Null,
                                                    CipherAlgorithm::NEA2_AesCtr}));
  NAS_CHECK(!isAlgorithmDowngrade(established,
                                  AlgorithmSelection{IntegrityAlgorithm::EIA2_AesCmac,
                                                     CipherAlgorithm::NEA3_Zuc}));
  NAS_CHECK(!isAlgorithmDowngrade(established, established));

  // A context that already runs null protection cannot be "downgraded"
  // further to another null selection in this comparator.
  AlgorithmSelection nullContext{IntegrityAlgorithm::Null,
                                 CipherAlgorithm::Null};
  NAS_CHECK(!isAlgorithmDowngrade(nullContext, nullContext));
}

NAS_TEST(plaintext_after_established_context_is_rejected) {
  NasSecurityContext context = makeContext(0x40);
  NasSecurityVerifier verifier(SecurityPolicy::amfStrict());
  verifier.attachContext(&context);

  ByteVector plainRegistration =
      buildPlainNasMessage(kMsgRegistrationRequest, hexBytes("010203"));
  VerificationResult result = verifier.verify(ByteSpan(plainRegistration));
  NAS_CHECK(!result.accepted);
  NAS_CHECK_EQ(result.error, NasError::PlaintextAfterContext);

  ByteVector plainService = buildPlainNasMessage(kMsgServiceRequest);
  NAS_CHECK_EQ(verifier.verify(ByteSpan(plainService)).error,
               NasError::PlaintextAfterContext);

  // A plain Security Mode Command carrying a null-cipher proposal is blocked
  // by the plaintext rule while the context is established.
  ByteVector plainSmcDowngrade =
      buildSecurityModeCommandInner(AlgorithmSelection{
          IntegrityAlgorithm::EIA2_AesCmac, CipherAlgorithm::Null});
  VerificationResult smcResult =
      verifier.verify(ByteSpan(plainSmcDowngrade));
  NAS_CHECK(!smcResult.accepted);
  NAS_CHECK_EQ(smcResult.error, NasError::PlaintextAfterContext);
}

NAS_TEST(plaintext_allow_list_controls_exceptions_after_context) {
  SecurityPolicy policy = SecurityPolicy::amfStrict();
  policy.plaintextAllowedMessageTypes.push_back(kMsgRegistrationRequest);

  NasSecurityContext context = makeContext(0x42);
  NasSecurityVerifier verifier(policy);
  verifier.attachContext(&context);

  ByteVector allowedPlain =
      buildPlainNasMessage(kMsgRegistrationRequest);
  VerificationResult allowed = verifier.verify(ByteSpan(allowedPlain));
  NAS_CHECK_MSG(allowed.accepted, allowed.detail);

  ByteVector deniedPlain = buildPlainNasMessage(kMsgServiceRequest);
  VerificationResult denied = verifier.verify(ByteSpan(deniedPlain));
  NAS_CHECK(!denied.accepted);
  NAS_CHECK_EQ(denied.error, NasError::PlaintextAfterContext);
}

NAS_TEST(initial_plain_security_mode_with_null_cipher_is_blocked_without_context) {
  NasSecurityVerifier verifier(SecurityPolicy::amfStrict());
  // No context attached: initial plain procedure path, but the SMC algorithms
  // gate still enforces the no-null-cipher policy.

  ByteVector downgradeSmc = buildSecurityModeCommandInner(
      AlgorithmSelection{IntegrityAlgorithm::EIA2_AesCmac,
                          CipherAlgorithm::Null});
  VerificationResult result = verifier.verify(ByteSpan(downgradeSmc));
  NAS_CHECK(!result.accepted);
  NAS_CHECK_EQ(result.error, NasError::NullCipheringDenied);

  ByteVector strongSmc = buildSecurityModeCommandInner(AlgorithmSelection{});
  VerificationResult ok = verifier.verify(ByteSpan(strongSmc));
  NAS_CHECK_MSG(ok.accepted, ok.detail);
  NAS_CHECK_EQ(ok.messageType, kMsgSecurityModeCommand);
}

NAS_TEST(protected_message_under_null_cipher_context_is_rejected) {
  // Simulates a security context whose negotiated ciphering was downgraded
  // to NEA0: the verifier policy must refuse to process protected PDUs.
  NasSecurityContext downgradedContext = makeContext(
      0x44, AlgorithmSelection{IntegrityAlgorithm::EIA2_AesCmac,
                                CipherAlgorithm::Null});
  NasSecurityVerifier verifier(SecurityPolicy::amfStrict());
  verifier.attachContext(&downgradedContext);

  ByteVector inner = buildSecurityModeCompleteInner();
  ByteVector pdu = buildProtectedNasMessage(
      makeProtectedRequest(downgradedContext, inner, 0));

  VerificationResult result = verifier.verify(ByteSpan(pdu));
  NAS_CHECK(!result.accepted);
  NAS_CHECK_EQ(result.error, NasError::NullCipheringDenied);
  NAS_CHECK(!result.macVerified);
  NAS_CHECK(!downgradedContext.uplinkCount.hasAccepted());
}

NAS_TEST(security_mode_downgrade_decision_api_matches_policy) {
  SecurityPolicy policy = SecurityPolicy::amfStrict();
  NasSecurityVerifier verifier(policy);

  PolicyDecision decision =
      verifier.checkSelection(AlgorithmSelection{IntegrityAlgorithm::EIA2_AesCmac,
                                                  CipherAlgorithm::Null});
  NAS_CHECK(!decision.allowed);
  NAS_CHECK_EQ(decision.error, NasError::NullCipheringDenied);

  PolicyDecision octetDecision = verifier.checkSecurityModeOctet(0x20);
  NAS_CHECK(!octetDecision.allowed);

  PolicyDecision strong = verifier.checkSelection(AlgorithmSelection{});
  NAS_CHECK(strong.allowed);
}
