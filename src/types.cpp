#include "iec62351_6/types.hpp"

namespace iec62351_6 {

const char* parseErrorCodeName(ParseErrorCode code) {
  switch (code) {
    case ParseErrorCode::TruncatedHeader: return "truncated fixed header";
    case ParseErrorCode::TruncatedFrame: return "truncated frame";
    case ParseErrorCode::BerEncoding: return "invalid BER encoding";
    case ParseErrorCode::ExtendedLengthMismatch: return "ExtendedPDU length mismatch";
    case ParseErrorCode::OuterLengthMismatch: return "outer Length mismatch";
    case ParseErrorCode::UnknownAlgorithm: return "unknown security algorithm";
    case ParseErrorCode::InvalidKeyId: return "invalid KeyID";
    case ParseErrorCode::InvalidInitializationVector: return "invalid IV";
    case ParseErrorCode::UnknownPayloadTag: return "unknown application payload tag";
    case ParseErrorCode::MissingRequiredField: return "missing required field";
    case ParseErrorCode::InvalidFieldValue: return "invalid field value";
    case ParseErrorCode::MacTagLength: return "MAC tag length mismatch";
    case ParseErrorCode::TrailingBytes: return "trailing bytes after MAC tag";
  }
  return "unknown parse error";
}

const char* algorithmName(Algorithm algorithm) {
  switch (algorithm) {
    case Algorithm::None: return "NONE";
    case Algorithm::HmacSha256_80: return "HMAC-SHA256-80";
    case Algorithm::HmacSha256_128: return "HMAC-SHA256-128";
    case Algorithm::HmacSha256_256: return "HMAC-SHA256-256";
    case Algorithm::AesGmac_64: return "AES-GMAC-64";
    case Algorithm::AesGmac_128: return "AES-GMAC-128";
  }
  return "UNKNOWN";
}

size_t macTagLength(Algorithm algorithm) {
  switch (algorithm) {
    case Algorithm::None: return 0;
    case Algorithm::HmacSha256_80: return 10;
    case Algorithm::HmacSha256_128: return 16;
    case Algorithm::HmacSha256_256: return 32;
    case Algorithm::AesGmac_64: return 8;
    case Algorithm::AesGmac_128: return 16;
  }
  return 0;
}

bool isHmacAlgorithm(Algorithm algorithm) {
  return algorithm == Algorithm::HmacSha256_80 ||
         algorithm == Algorithm::HmacSha256_128 ||
         algorithm == Algorithm::HmacSha256_256;
}

bool isGmacAlgorithm(Algorithm algorithm) {
  return algorithm == Algorithm::AesGmac_64 ||
         algorithm == Algorithm::AesGmac_128;
}

const char* rejectReasonName(RejectReason reason) {
  switch (reason) {
    case RejectReason::None: return "accepted";
    case RejectReason::ParseError: return "frame parse failed";
    case RejectReason::AlgorithmDowngrade: return "security algorithm downgrade";
    case RejectReason::MacTagLength: return "MAC tag length mismatch";
    case RejectReason::UnknownKeyId: return "unknown KeyID";
    case RejectReason::InvalidKeyMaterial: return "invalid key material";
    case RejectReason::KeyNotYetValid: return "key is not yet valid";
    case RejectReason::KeyExpired: return "key expired after grace period";
    case RejectReason::AuthenticationFailed: return "MAC authentication failed";
    case RejectReason::StaleTtl: return "GOOSE frame exceeded timeAllowedToLive";
    case RejectReason::SimulationForbidden: return "unauthorized simulation frame";
    case RejectReason::GooseStateRollback: return "GOOSE stNum rolled back";
    case RejectReason::GooseSequenceRepeat: return "GOOSE sqNum repeat";
    case RejectReason::GooseSequenceResetRequired: return "GOOSE sqNum was not reset after stNum advance";
    case RejectReason::SvSequenceReplay: return "SV smpCnt replay or reorder";
    case RejectReason::SvCountOutOfRange: return "SV smpCnt outside cycle modulus";
    case RejectReason::ConfRevMismatch: return "configuration revision mismatch";
  }
  return "unknown rejection";
}

}  // namespace iec62351_6
