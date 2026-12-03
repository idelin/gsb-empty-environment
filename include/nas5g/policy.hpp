#pragma once

#include "nas5g/types.hpp"

#include <cstdint>
#include <vector>

namespace nas5g {

// Deployment policy for the AMF NAS verification engine.
//
// Secure defaults follow the task requirement and TS 33.501 guidance:
//  * EPD must be 0x7E and header spare bits must be zero;
//  * once a 5G NAS security context exists, plain NAS PDUs are rejected unless
//    their message type is explicitly listed in `plaintextAllowedMessageTypes`;
//  * null ciphering (128-NEA0) and null integrity (128-NIA0) are denied, so a
//    downgrade attempt to null protection is rejected;
//  * only non-null 3GPP algorithm identifiers are admitted by default.
struct SecurityPolicy {
  bool requireEpd5gmm = true;
  bool strictHeaderEncoding = true;

  bool enforceCountReplay = true;
  bool allowCountWrap = false;
  // Modular forward distance accepted as a new COUNT; default accepts any
  // advance inside the upper half of the 32-bit space.
  uint32_t countForwardDistanceLimit = 0x7FFFFFFFu;

  bool rejectPlaintextAfterContext = true;
  // Message types that may still arrive as plain NAS after a context is
  // established. Default empty = strict rejection of all plaintext.
  std::vector<uint8_t> plaintextAllowedMessageTypes;

  bool allowNullCipher = false;
  bool allowNullIntegrity = false;
  std::vector<CipherAlgorithm> allowedCipherAlgorithms = {
      CipherAlgorithm::NEA1_Snow3G,
      CipherAlgorithm::NEA2_AesCtr,
      CipherAlgorithm::NEA3_Zuc};
  std::vector<IntegrityAlgorithm> allowedIntegrityAlgorithms = {
      IntegrityAlgorithm::EIA1_Snow3G,
      IntegrityAlgorithm::EIA2_AesCmac,
      IntegrityAlgorithm::EIA3_Zuc};

  // Strict AMF policy used by NasSecurityVerifier::default construction.
  static SecurityPolicy amfStrict();

  bool cipherAllowed(CipherAlgorithm algorithm) const;
  bool integrityAllowed(IntegrityAlgorithm algorithm) const;
  bool plaintextTypeAllowed(uint8_t messageType) const;
};

struct PolicyDecision {
  bool allowed = false;
  NasError error = NasError::Ok;
  std::string detail;
};

// Validates a negotiated/proposed algorithm selection against the policy.
PolicyDecision checkAlgorithmSelection(const SecurityPolicy& policy,
                                       AlgorithmSelection selection);

// True when `proposed` introduces null protection relative to `established`
// (the canonical downgrade shape: real algorithm -> NIA0/NEA0).
bool isAlgorithmDowngrade(AlgorithmSelection established,
                          AlgorithmSelection proposed);

// Validates the "Selected NAS security algorithms" octet carried by a
// Security Mode Command against the policy.
PolicyDecision checkSecurityModeAlgorithms(const SecurityPolicy& policy,
                                           uint8_t algorithmsOctet);

}  // namespace nas5g
