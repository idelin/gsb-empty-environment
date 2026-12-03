#include "nas5g/policy.hpp"

#include <algorithm>

namespace nas5g {

SecurityPolicy SecurityPolicy::amfStrict() { return SecurityPolicy{}; }

bool SecurityPolicy::cipherAllowed(CipherAlgorithm algorithm) const {
  if (algorithm == CipherAlgorithm::Null) {
    return allowNullCipher;
  }
  return std::find(allowedCipherAlgorithms.begin(),
                   allowedCipherAlgorithms.end(),
                   algorithm) != allowedCipherAlgorithms.end();
}

bool SecurityPolicy::integrityAllowed(IntegrityAlgorithm algorithm) const {
  if (algorithm == IntegrityAlgorithm::Null) {
    return allowNullIntegrity;
  }
  return std::find(allowedIntegrityAlgorithms.begin(),
                   allowedIntegrityAlgorithms.end(),
                   algorithm) != allowedIntegrityAlgorithms.end();
}

bool SecurityPolicy::plaintextTypeAllowed(uint8_t messageType) const {
  return std::find(plaintextAllowedMessageTypes.begin(),
                   plaintextAllowedMessageTypes.end(),
                   messageType) != plaintextAllowedMessageTypes.end();
}

PolicyDecision checkAlgorithmSelection(const SecurityPolicy& policy,
                                       AlgorithmSelection selection) {
  if (selection.integrity == IntegrityAlgorithm::Null &&
      !policy.allowNullIntegrity) {
    return {false, NasError::NullIntegrityDenied,
            std::string("policy denies null integrity (NIA0)")};
  }
  if (selection.cipher == CipherAlgorithm::Null && !policy.allowNullCipher) {
    return {false, NasError::NullCipheringDenied,
            std::string("policy denies null ciphering (NEA0) downgrade")};
  }
  if (!policy.integrityAllowed(selection.integrity)) {
    return {false, NasError::AlgorithmNotAllowed,
            std::string("integrity algorithm ") +
                integrityAlgorithmName(selection.integrity) +
                " is not in the allowed list"};
  }
  if (!policy.cipherAllowed(selection.cipher)) {
    return {false, NasError::AlgorithmNotAllowed,
            std::string("ciphering algorithm ") +
                cipherAlgorithmName(selection.cipher) +
                " is not in the allowed list"};
  }
  return {true, NasError::Ok, "algorithm selection accepted by policy"};
}

bool isAlgorithmDowngrade(AlgorithmSelection established,
                          AlgorithmSelection proposed) {
  bool integrityDowngraded =
      established.integrity != IntegrityAlgorithm::Null &&
      proposed.integrity == IntegrityAlgorithm::Null;
  bool cipherDowngraded =
      established.cipher != CipherAlgorithm::Null &&
      proposed.cipher == CipherAlgorithm::Null;
  return integrityDowngraded || cipherDowngraded;
}

PolicyDecision checkSecurityModeAlgorithms(const SecurityPolicy& policy,
                                           uint8_t algorithmsOctet) {
  return checkAlgorithmSelection(policy,
                                 decodeNasSecurityAlgorithms(algorithmsOctet));
}

}  // namespace nas5g
