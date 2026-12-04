#include "acme/error.hpp"

namespace acme {

const char* toString(Err code) {
  switch (code) {
    case Err::Ok: return "ok";
    case Err::MalformedJson: return "malformed JSON";
    case Err::MalformedJws: return "malformed JWS";
    case Err::MalformedHeader: return "malformed JWS protected header";
    case Err::MalformedPayload: return "malformed JWS payload";
    case Err::BadBase64: return "invalid base64url encoding";
    case Err::MissingField: return "missing required field";
    case Err::InvalidJwk: return "invalid JWK";
    case Err::UnsupportedIdentifier: return "unsupported identifier type";
    case Err::InvalidAlg: return "alg is not an allowed asymmetric algorithm";
    case Err::KidJwkConflict: return "protected header must not contain both kid and jwk";
    case Err::MissingKeyIdentifier: return "protected header requires kid or jwk";
    case Err::KeyIdentifierForbidden: return "jwk key identifier is only valid for newAccount";
    case Err::UrlMismatch: return "protected header url does not match the request endpoint byte-for-byte";
    case Err::PayloadConstraint: return "POST-as-GET empty payload constraint violated";
    case Err::NonceMissing: return "JWS protected header lacks nonce";
    case Err::NonceReplay: return "Replay-Nonce has already been consumed";
    case Err::NonceExpired: return "Replay-Nonce is expired";
    case Err::NonceUnknown: return "unknown or forged Replay-Nonce";
    case Err::UnknownAccount: return "unknown account kid";
    case Err::AccountDeactivated: return "account is deactivated";
    case Err::SignatureInvalid: return "JWS signature verification failed";
    case Err::VerifierNotConfigured: return "JWS verifier callback is not configured";
    case Err::ThumbprinterNotConfigured: return "JWK thumbprint callback is not configured";
    case Err::KeyChangeMalformed: return "keyChange payload is not a nested JWS";
    case Err::KeyChangeInnerKeyMissing: return "inner keyChange JWS must carry jwk";
    case Err::InnerSignatureInvalid: return "inner keyChange JWS self-signature failed";
    case Err::KeyChangeClaimsInvalid: return "keyChange inner payload claims are invalid";
    case Err::KeyChangeAccountMismatch: return "keyChange account claim does not match current account";
    case Err::OldKeyFingerprintMismatch: return "keyChange oldKey thumbprint does not match current key";
    case Err::KeyRotationFailed: return "atomic key rotation failed";
    case Err::OrderNotFound: return "order not found";
    case Err::AuthzNotFound: return "authorization not found";
    case Err::ChallengeNotFound: return "challenge not found";
    case Err::AccountMismatch: return "resource belongs to a different account";
    case Err::InvalidTransition: return "illegal state transition";
    case Err::OrderNotReady: return "order is not ready for finalization";
    case Err::OrderAlreadyProcessing: return "order is already being processed";
    case Err::OrderInvalid: return "order is invalid";
    case Err::OrderExpired: return "order has expired";
    case Err::ChallengeExpired: return "challenge has expired";
    case Err::ChallengeBindingMismatch: return "keyAuthorization binding does not match token/account thumbprint";
    case Err::ChallengeProofFailed: return "challenge proof validation failed";
    case Err::ProofCheckerNotConfigured: return "challenge proof checker callback is not configured";
    case Err::CsrMissing: return "finalize request requires a CSR";
    case Err::IssuanceFailed: return "certificate issuance failed";
    case Err::CertificateNotReady: return "certificate is not available yet";
    case Err::RouteNotFound: return "no ACME route matches the request URL";
    case Err::MethodNotAllowed: return "HTTP method not allowed for this route";
    case Err::EmptyBody: return "request body is empty";
    case Err::InternalError: return "internal gateway error";
  }
  return "unknown error";
}

int httpStatusFor(Err code) {
  switch (code) {
    case Err::Ok: return 200;
    case Err::NonceReplay:
    case Err::NonceExpired:
    case Err::NonceUnknown:
    case Err::NonceMissing:
      return 400;
    case Err::InvalidAlg:
    case Err::MalformedJson:
    case Err::MalformedJws:
    case Err::MalformedHeader:
    case Err::MalformedPayload:
    case Err::BadBase64:
    case Err::MissingField:
    case Err::InvalidJwk:
    case Err::KidJwkConflict:
    case Err::MissingKeyIdentifier:
    case Err::KeyIdentifierForbidden:
    case Err::UrlMismatch:
    case Err::PayloadConstraint:
    case Err::KeyChangeMalformed:
    case Err::KeyChangeInnerKeyMissing:
    case Err::KeyChangeClaimsInvalid:
    case Err::CsrMissing:
    case Err::EmptyBody:
    case Err::UnsupportedIdentifier:
      return 400;
    case Err::UnknownAccount:
      return 401;
    case Err::SignatureInvalid:
    case Err::InnerSignatureInvalid:
    case Err::KeyChangeAccountMismatch:
    case Err::OldKeyFingerprintMismatch:
    case Err::AccountDeactivated:
    case Err::AccountMismatch:
    case Err::ChallengeBindingMismatch:
      return 403;
    case Err::RouteNotFound:
    case Err::OrderNotFound:
    case Err::AuthzNotFound:
    case Err::ChallengeNotFound:
      return 404;
    case Err::MethodNotAllowed:
      return 405;
    case Err::OrderNotReady:
    case Err::OrderAlreadyProcessing:
    case Err::OrderInvalid:
    case Err::OrderExpired:
    case Err::ChallengeExpired:
    case Err::InvalidTransition:
    case Err::ChallengeProofFailed:
    case Err::CertificateNotReady:
      return 409;
    case Err::VerifierNotConfigured:
    case Err::ThumbprinterNotConfigured:
    case Err::ProofCheckerNotConfigured:
    case Err::KeyRotationFailed:
    case Err::IssuanceFailed:
    case Err::InternalError:
      return 500;
  }
  return 500;
}

std::string problemType(Err code) {
  // Build a stable kebab-case URN suffix from the enum-ish semantics.
  switch (code) {
    case Err::NonceReplay:
    case Err::NonceExpired:
    case Err::NonceUnknown:
    case Err::NonceMissing: return "badNonce";
    case Err::InvalidAlg: return "badSignatureAlgorithm";
    case Err::UnknownAccount: return "accountDoesNotExist";
    case Err::AccountDeactivated: return "unauthorized";
    case Err::SignatureInvalid:
    case Err::InnerSignatureInvalid:
    case Err::KeyChangeAccountMismatch:
    case Err::OldKeyFingerprintMismatch:
    case Err::AccountMismatch:
    case Err::ChallengeBindingMismatch:
      return "unauthorized";
    case Err::OrderExpired:
    case Err::ChallengeExpired: return "orderExpired";
    case Err::OrderNotReady:
    case Err::OrderAlreadyProcessing:
    case Err::OrderInvalid:
    case Err::InvalidTransition:
    case Err::ChallengeProofFailed:
    case Err::CertificateNotReady:
      return "orderStateConflict";
    case Err::UnsupportedIdentifier: return "rejectedIdentifier";
    case Err::CsrMissing: return "badCSR";
    case Err::RouteNotFound:
    case Err::OrderNotFound:
    case Err::AuthzNotFound:
    case Err::ChallengeNotFound: return "malformed";
    case Err::MethodNotAllowed: return "malformed";
    case Err::IssuanceFailed:
    case Err::KeyRotationFailed:
    case Err::VerifierNotConfigured:
    case Err::ThumbprinterNotConfigured:
    case Err::ProofCheckerNotConfigured:
    case Err::InternalError: return "serverInternal";
    default: return "malformed";
  }
}

}  // namespace acme
