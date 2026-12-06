#include "cmc_verify/common.hpp"

#include <algorithm>
#include <sstream>

namespace cmc_verify {

const char* errorCodeName(CmcError code) {
  switch (code) {
    case CmcError::Ok: return "OK";
    case CmcError::Truncated: return "TRUNCATED";
    case CmcError::BadTag: return "BAD_TAG";
    case CmcError::IndefiniteLength: return "INDEFINITE_LENGTH";
    case CmcError::NonMinimalLength: return "NON_MINIMAL_LENGTH";
    case CmcError::LengthOutOfBounds: return "LENGTH_OUT_OF_BOUNDS";
    case CmcError::TrailingBytes: return "TRAILING_BYTES";
    case CmcError::NonCanonicalInteger: return "NON_CANONICAL_INTEGER";
    case CmcError::BadOid: return "BAD_OID";
    case CmcError::MalformedAttribute: return "MALFORMED_ATTRIBUTE";
    case CmcError::DuplicateControl: return "DUPLICATE_CONTROL";
    case CmcError::MissingControl: return "MISSING_CONTROL";
    case CmcError::BadControlValue: return "BAD_CONTROL_VALUE";
    case CmcError::UnsupportedAlgorithm: return "UNSUPPORTED_ALGORITHM";
    case CmcError::IdentityProofMismatch: return "IDENTITY_PROOF_MISMATCH";
    case CmcError::PopLinkWitnessMismatch: return "POP_LINK_WITNESS_MISMATCH";
    case CmcError::PublicKeyNotFound: return "PUBLIC_KEY_NOT_FOUND";
    case CmcError::ReplayDetected: return "REPLAY_DETECTED";
    case CmcError::TransactionIdMismatch: return "TRANSACTION_ID_MISMATCH";
    case CmcError::RecipientNonceMismatch: return "RECIPIENT_NONCE_MISMATCH";
    case CmcError::InvalidArgument: return "INVALID_ARGUMENT";
    case CmcError::IoError: return "IO_ERROR";
  }
  return "UNKNOWN";
}

std::string errorCodeDescription(CmcError code) {
  switch (code) {
    case CmcError::Ok: return "no error";
    case CmcError::Truncated: return "DER input is truncated";
    case CmcError::BadTag: return "unexpected DER tag";
    case CmcError::IndefiniteLength:
      return "BER indefinite length encoding is not permitted in DER";
    case CmcError::NonMinimalLength:
      return "DER length is not encoded in the minimal number of octets";
    case CmcError::LengthOutOfBounds:
      return "DER declared length extends beyond the end of the buffer";
    case CmcError::TrailingBytes: return "unexpected trailing bytes after DER value";
    case CmcError::NonCanonicalInteger: return "INTEGER is not in minimal DER form";
    case CmcError::BadOid: return "malformed OBJECT IDENTIFIER";
    case CmcError::MalformedAttribute: return "malformed CMC control attribute";
    case CmcError::DuplicateControl: return "duplicate CMC control OID";
    case CmcError::MissingControl: return "required CMC control is missing";
    case CmcError::BadControlValue: return "CMC control value has invalid encoding or size";
    case CmcError::UnsupportedAlgorithm:
      return "algorithm is not in the pinned SHA-256/HMAC-SHA-256 suite";
    case CmcError::IdentityProofMismatch:
      return "identityProofV2 HMAC verification failed";
    case CmcError::PopLinkWitnessMismatch:
      return "popLinkWitnessV2 witness verification failed";
    case CmcError::PublicKeyNotFound:
      return "no SubjectPublicKeyInfo found in the certification request";
    case CmcError::ReplayDetected:
      return "(transactionId, senderNonce) has already been consumed";
    case CmcError::TransactionIdMismatch:
      return "response transactionId does not match the request";
    case CmcError::RecipientNonceMismatch:
      return "response recipientNonce does not echo the request senderNonce";
    case CmcError::InvalidArgument: return "invalid verifier configuration";
    case CmcError::IoError: return "file input/output failure";
  }
  return "unknown error";
}

std::string Error::message() const {
  std::ostringstream out;
  out << errorCodeName(code);
  if (!detail.empty()) out << ": " << detail;
  return out.str();
}

bool constantTimeEqual(ByteSpan left, ByteSpan right) {
  if (left.size() != right.size()) return false;
  Byte diff = 0;
  for (size_t i = 0; i < left.size(); ++i) diff = static_cast<Byte>(diff ^ (left[i] ^ right[i]));
  return diff == 0;
}

std::string hexEncode(ByteSpan data) {
  static const char* digits = "0123456789abcdef";
  std::string out(data.size() * 2, '\0');
  for (size_t i = 0; i < data.size(); ++i) {
    out[i * 2] = digits[data[i] >> 4];
    out[i * 2 + 1] = digits[data[i] & 0x0F];
  }
  return out;
}

Bytes hexDecode(const std::string& text) {
  auto nibble = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  Bytes out;
  out.reserve(text.size() / 2);
  int hi = -1;
  for (char c : text) {
    if (c == ' ' || c == ':' || c == '\n' || c == '\r' || c == '\t') continue;
    int v = nibble(c);
    if (v < 0) return {};
    if (hi < 0) {
      hi = v;
    } else {
      out.push_back(static_cast<Byte>((hi << 4) | v));
      hi = -1;
    }
  }
  if (hi >= 0) return {};
  return out;
}

Bytes utf8Bytes(const std::string& text) {
  return Bytes(text.begin(), text.end());
}

}  // namespace cmc_verify
