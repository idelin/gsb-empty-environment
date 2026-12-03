#include "nas5g/types.hpp"

namespace nas5g {

bool isDefinedSecurityHeaderType(uint8_t nibble) { return nibble <= 0x04; }

const char* securityHeaderTypeName(SecurityHeaderType type) {
  switch (type) {
    case SecurityHeaderType::Plain:
      return "Plain NAS message";
    case SecurityHeaderType::IntegrityProtected:
      return "Integrity protected";
    case SecurityHeaderType::IntegrityProtectedAndCiphered:
      return "Integrity protected and ciphered";
    case SecurityHeaderType::IntegrityProtectedWithNewContext:
      return "Integrity protected with new 5GS security context";
    case SecurityHeaderType::IntegrityProtectedAndCipheredWithNewContext:
      return "Integrity protected and ciphered with new 5GS security context";
  }
  return "Unknown";
}

uint8_t directionBit(Direction direction) {
  return static_cast<uint8_t>(direction);
}

const char* directionName(Direction direction) {
  return direction == Direction::Uplink ? "uplink" : "downlink";
}

const char* integrityAlgorithmName(IntegrityAlgorithm algorithm) {
  switch (algorithm) {
    case IntegrityAlgorithm::Null:
      return "128-NIA0 (null integrity)";
    case IntegrityAlgorithm::EIA1_Snow3G:
      return "128-NIA1 (SNOW 3G)";
    case IntegrityAlgorithm::EIA2_AesCmac:
      return "128-NIA2 (AES-CMAC)";
    case IntegrityAlgorithm::EIA3_Zuc:
      return "128-NIA3 (ZUC)";
  }
  return "Unknown integrity algorithm";
}

const char* cipherAlgorithmName(CipherAlgorithm algorithm) {
  switch (algorithm) {
    case CipherAlgorithm::Null:
      return "128-NEA0 (null ciphering)";
    case CipherAlgorithm::NEA1_Snow3G:
      return "128-NEA1 (SNOW 3G)";
    case CipherAlgorithm::NEA2_AesCtr:
      return "128-NEA2 (AES-CTR)";
    case CipherAlgorithm::NEA3_Zuc:
      return "128-NEA3 (ZUC)";
  }
  return "Unknown ciphering algorithm";
}

uint8_t encodeNasSecurityAlgorithms(IntegrityAlgorithm integrity,
                                    CipherAlgorithm cipher) {
  return static_cast<uint8_t>((static_cast<uint8_t>(integrity) << 4) |
                              (static_cast<uint8_t>(cipher) & 0x0F));
}

AlgorithmSelection decodeNasSecurityAlgorithms(uint8_t octet) {
  return AlgorithmSelection{
      static_cast<IntegrityAlgorithm>((octet >> 4) & 0x0F),
      static_cast<CipherAlgorithm>(octet & 0x0F)};
}

const char* nasErrorName(NasError error) {
  switch (error) {
    case NasError::Ok:
      return "Ok";
    case NasError::EmptyMessage:
      return "EmptyMessage";
    case NasError::TruncatedMessage:
      return "TruncatedMessage";
    case NasError::BadExtendedProtocolDiscriminator:
      return "BadExtendedProtocolDiscriminator";
    case NasError::ReservedSecurityHeaderType:
      return "ReservedSecurityHeaderType";
    case NasError::NonZeroSpareBits:
      return "NonZeroSpareBits";
    case NasError::TruncatedSecurityHeader:
      return "TruncatedSecurityHeader";
    case NasError::MalformedInnerMessage:
      return "MalformedInnerMessage";
    case NasError::NoSecurityContext:
      return "NoSecurityContext";
    case NasError::PlaintextAfterContext:
      return "PlaintextAfterContext";
    case NasError::PlaintextMessageTypeNotAllowed:
      return "PlaintextMessageTypeNotAllowed";
    case NasError::NullCipheringDenied:
      return "NullCipheringDenied";
    case NasError::NullIntegrityDenied:
      return "NullIntegrityDenied";
    case NasError::AlgorithmNotAllowed:
      return "AlgorithmNotAllowed";
    case NasError::UnsupportedIntegrityAlgorithm:
      return "UnsupportedIntegrityAlgorithm";
    case NasError::MacMismatch:
      return "MacMismatch";
    case NasError::ReplayDetected:
      return "ReplayDetected";
    case NasError::CountInitialMismatch:
      return "CountInitialMismatch";
    case NasError::CountOverflowWrap:
      return "CountOverflowWrap";
    case NasError::SecurityModeDowngrade:
      return "SecurityModeDowngrade";
    case NasError::UnsupportedCipherAlgorithm:
      return "UnsupportedCipherAlgorithm";
    case NasError::InternalError:
      return "InternalError";
  }
  return "UnknownError";
}

std::string nasErrorDescription(NasError error) {
  switch (error) {
    case NasError::Ok:
      return "verification succeeded";
    case NasError::EmptyMessage:
      return "NAS PDU is empty";
    case NasError::TruncatedMessage:
      return "NAS PDU is shorter than the mandatory header";
    case NasError::BadExtendedProtocolDiscriminator:
      return "extended protocol discriminator is not 0x7E (5GMM)";
    case NasError::ReservedSecurityHeaderType:
      return "security header type value is reserved or undefined";
    case NasError::NonZeroSpareBits:
      return "spare half octet of the security header is not zero";
    case NasError::TruncatedSecurityHeader:
      return "security protected NAS message is shorter than 10 octets";
    case NasError::MalformedInnerMessage:
      return "integrity protected inner NAS message is malformed";
    case NasError::NoSecurityContext:
      return "no established 5G NAS security context for protected message";
    case NasError::PlaintextAfterContext:
      return "plain NAS message received after security context established";
    case NasError::PlaintextMessageTypeNotAllowed:
      return "plain NAS message type is not in the policy allow-list";
    case NasError::NullCipheringDenied:
      return "null ciphering algorithm (NEA0) is denied by security policy";
    case NasError::NullIntegrityDenied:
      return "null integrity algorithm (NIA0) is denied by security policy";
    case NasError::AlgorithmNotAllowed:
      return "NAS security algorithm is not allowed by policy";
    case NasError::UnsupportedIntegrityAlgorithm:
      return "integrity algorithm is not implemented in this build";
    case NasError::MacMismatch:
      return "NAS message authentication code verification failed";
    case NasError::ReplayDetected:
      return "NAS COUNT indicates a replayed or stale message";
    case NasError::CountInitialMismatch:
      return "initial NAS COUNT does not match the context baseline";
    case NasError::CountOverflowWrap:
      return "32-bit NAS COUNT wrapped/overflowed; new security context required";
    case NasError::SecurityModeDowngrade:
      return "security mode selection downgrades negotiated protection";
    case NasError::UnsupportedCipherAlgorithm:
      return "ciphering algorithm is not implemented in this build";
    case NasError::InternalError:
      return "internal library error";
  }
  return "unknown NAS verification error";
}

}  // namespace nas5g
