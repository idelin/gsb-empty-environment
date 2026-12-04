#pragma once

#include "acme/codec.hpp"
#include "acme/json.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace acme {

// RFC 8555 order statuses.
enum class OrderStatus { Pending, Ready, Processing, Valid, Invalid };

// RFC 8555 authorization statuses.
enum class AuthzStatus { Pending, Valid, Invalid, Expired, Deactivated };

// Challenge lifecycle (section 7.1.5): pending -> processing -> valid/invalid.
enum class ChallengeStatus { Pending, Processing, Valid, Invalid };

enum class AccountStatus { Valid, Deactivated, Revoked };

const char* orderStatusName(OrderStatus s);
const char* authzStatusName(AuthzStatus s);
const char* challengeStatusName(ChallengeStatus s);
const char* accountStatusName(AccountStatus s);

// Challenge type identifiers mandated by RFC 8555 section 8.
constexpr const char* kChallengeHttp01 = "http-01";
constexpr const char* kChallengeDns01 = "dns-01";
constexpr const char* kChallengeTlsAlpn01 = "tls-alpn-01";

bool isKnownChallengeType(const std::string& type);

struct Identifier {
  std::string type = "dns";
  std::string value;
};

struct Challenge {
  std::string id;            // resource URL
  std::string authzId;       // parent authorization URL
  std::string orderId;       // parent order URL (denormalized for routing)
  std::string type;          // http-01 | dns-01 | tls-alpn-01
  std::string token;         // base64url token, no '.' characters
  ChallengeStatus status = ChallengeStatus::Pending;
  int64_t createdAt = 0;
  int64_t expiresAt = 0;
  int64_t validatedAt = 0;
  std::string keyAuthorization;  // last presented binding, if any
  std::string detail;
};

struct Authorization {
  std::string id;  // resource URL
  std::string orderId;
  std::string accountUrl;  // kid of the owning account
  Identifier identifier;
  AuthzStatus status = AuthzStatus::Pending;
  int64_t createdAt = 0;
  int64_t expiresAt = 0;
  std::vector<Challenge> challenges;
};

struct Order {
  std::string id;  // resource URL
  std::string accountUrl;
  OrderStatus status = OrderStatus::Pending;
  int64_t createdAt = 0;
  int64_t expiresAt = 0;
  std::vector<Authorization> authzs;
  std::string csr;             // submitted CSR (base64url DER in ACME)
  std::string certificate;     // issued certificate material (injected issuer)
  int64_t finalizedAt = 0;
  int64_t completedAt = 0;
  std::string failureDetail;
};

struct Account {
  std::string url;  // ACME kid / account resource URL
  Json jwk;         // current public key JWK (rotated atomically)
  std::string thumbprint;  // RFC 7638 thumbprint via injected callback
  AccountStatus status = AccountStatus::Valid;
  std::vector<std::string> contact;
  uint64_t keyVersion = 1;
  int64_t createdAt = 0;
  int64_t rotatedAt = 0;
};

// Result of an injected type-specific proof checker (HTTP fetch / DNS TXT /
// TLS-ALPN handshake). `observedKeyAuthorization` is the binding string the
// prover actually observed; the gateway independently re-checks it against
// token + current account thumbprint.
struct ProofCheckResult {
  bool ok = false;
  std::string observedKeyAuthorization;
  std::string detail;
};

struct JwsVerifyInput {
  std::string alg;
  std::string signingInput;  // exact ASCII: b64(protected) + "." + b64(payload)
  const Bytes* signature = nullptr;
  const Json* jwk = nullptr;  // resolved verification key (header jwk or account key)
};

}  // namespace acme
