#pragma once

#include "acme/types.hpp"

#include <functional>

namespace acme {

// Injected JWS signature verification. The library never links a crypto
// provider: production gateways wire this to OpenSSL/Security/... and MUST
// honor the already-validated asymmetric `alg` (reject none/HS inside too).
using JwsVerifier = std::function<bool(const JwsVerifyInput& input)>;

// Injected RFC 7638 JWK thumbprint: base64url(SHA-256(canonical JWK JSON)).
using JwkThumbprinter = std::function<std::string(const Json& jwk)>;

// Type-specific challenge proof executor (http-01 fetch, dns-01 TXT lookup,
// tls-alpn-01 handshake). Receives the canonical keyAuthorization and reports
// what it observed so the library can re-run the binding adjudication.
using ChallengeProofChecker =
    std::function<ProofCheckResult(const Challenge& challenge,
                                   const std::string& expectedKeyAuthorization)>;

// Injected certificate issuer for finalize -> processing -> valid completion.
using CertIssuer =
    std::function<Result<std::string>(const Order& order, const std::string& csr)>;

}  // namespace acme
