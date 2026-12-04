#pragma once

#include <string>

namespace acme {

// Stable, fine-grained adjudication codes. The gateway maps these to HTTP
// status codes and RFC 8555 style problem document types.
enum class Err {
  Ok = 0,

  // Parsing / encoding
  MalformedJson,
  MalformedJws,
  MalformedHeader,
  MalformedPayload,
  BadBase64,
  MissingField,
  InvalidJwk,
  UnsupportedIdentifier,

  // JWS protected header policy (RFC 8555 6.2 / 7.3)
  InvalidAlg,            // alg=none, symmetric HS*, or unknown algorithm
  KidJwkConflict,       // kid and jwk both present
  MissingKeyIdentifier,  // neither kid nor jwk
  KeyIdentifierForbidden,// jwk used on a route that requires kid
  UrlMismatch,           // protected url != actual request endpoint byte-for-byte
  PayloadConstraint,     // POST-as-GET empty-payload rule violated
  NonceMissing,
  NonceReplay,
  NonceExpired,
  NonceUnknown,

  // Authentication / accounts
  UnknownAccount,
  AccountDeactivated,
  SignatureInvalid,
  VerifierNotConfigured,
  ThumbprinterNotConfigured,

  // keyChange double nested JWS (RFC 8555 7.3.5)
  KeyChangeMalformed,
  KeyChangeInnerKeyMissing,
  InnerSignatureInvalid,
  KeyChangeClaimsInvalid,
  KeyChangeAccountMismatch,
  OldKeyFingerprintMismatch,
  KeyRotationFailed,

  // Orders / authorizations / challenges
  OrderNotFound,
  AuthzNotFound,
  ChallengeNotFound,
  AccountMismatch,
  InvalidTransition,
  OrderNotReady,
  OrderAlreadyProcessing,
  OrderInvalid,
  OrderExpired,
  ChallengeExpired,
  ChallengeBindingMismatch,
  ChallengeProofFailed,
  ProofCheckerNotConfigured,
  CsrMissing,
  IssuanceFailed,
  CertificateNotReady,

  // Transport / routing
  RouteNotFound,
  MethodNotAllowed,
  EmptyBody,
  InternalError
};

const char* toString(Err code);

// Suggested HTTP status for a rejection.
int httpStatusFor(Err code);

// ACME/RFC-style problem URN suffix (kebab case) used in problem documents.
std::string problemType(Err code);

struct Failure {
  Err code = Err::Ok;
  std::string detail;

  Failure() = default;
  Failure(Err c, std::string d = {}) : code(c), detail(std::move(d)) {}
};

inline Failure fail(Err code, std::string detail = {}) {
  return Failure{code, std::move(detail)};
}

}  // namespace acme
