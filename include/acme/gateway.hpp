#pragma once

#include "acme/account_store.hpp"
#include "acme/callbacks.hpp"
#include "acme/jws.hpp"
#include "acme/nonce_pool.hpp"
#include "acme/order_manager.hpp"

#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace acme {

struct HttpRequest {
  std::string method = "POST";
  std::string url;                // actual endpoint URL, compared byte-exact
  std::string replayNonceHeader;  // optional request Replay-Nonce header
  std::string body;               // raw compact JWS body for POST
};

struct HttpResponse {
  int status = 200;
  std::vector<std::pair<std::string, std::string>> headers;
  std::string body;
  Err errorCode = Err::Ok;
  std::string errorDetail;

  const std::string* header(const std::string& name) const;
  std::string headerOr(const std::string& name,
                       const std::string& fallback = {}) const;
  std::string replayNonce() const { return headerOr("Replay-Nonce"); }

  bool ok() const { return errorCode == Err::Ok && status < 400; }
};

struct GatewayConfig {
  std::string baseUrl = "https://acme.example.com";
  NonceConfig nonce;
  OrderTtlConfig orderTtl;

  // Empty => default asymmetric whitelist (RS/PS/ES/EdDSA).
  std::vector<std::string> allowedAlgs;

  std::shared_ptr<Clock> clock;  // empty => SystemClock
  RandomBytes randomBytes;       // empty => seeded system fallback

  JwsVerifier verifyJws;          // required for JWS requests
  JwkThumbprinter thumbprint;     // required for accounts/keyChange/binding
  ChallengeProofChecker checkProof;  // optional, used by challenge HTTP path
  CertIssuer issueCert;           // optional, drives processing -> valid
};

// Embeddable ACME authentication gateway / adjudication state machine.
//
// Typical embedding:
//   GatewayConfig cfg;
//   cfg.verifyJws = [](const JwsVerifyInput& in){ /* OpenSSL verify */ };
//   cfg.thumbprint = [](const Json& jwk){ return rfc7638Thumb(jwk); };
//   Gateway gw(cfg);
//   HttpResponse out = gw.process(httpRequest);  // set headers/body on wire
class Gateway {
public:
  explicit Gateway(GatewayConfig config);

  // Main entry point: nonce consumption -> JWS header policy -> signature
  // callback -> route dispatch -> state machine -> response with fresh nonce.
  HttpResponse process(const HttpRequest& request);

  // Direct nonce pool access (also used by tests and the new-nonce endpoint).
  std::string issueNonce();
  NoncePool& noncePool() { return nonces_; }
  const NoncePool& noncePool() const { return nonces_; }

  // ---- High-level embeddable operations (also used internally) ----

  // Bootstrap an account from an already-verified JWK (e.g. newAccount flow
  // or test setup). Returns the stored account (url == kid).
  Result<Account> registerAccount(const Json& jwk,
                                 const std::vector<std::string>& contact = {});
  Result<Account> getAccount(const std::string& kid) const;
  size_t accountCount() const;

  Result<Order> createOrder(const std::string& accountUrl,
                            const std::vector<std::string>& domains);
  Result<Order> getOrder(const std::string& orderId) const;
  Result<Authorization> getAuthz(const std::string& authzId) const;
  Result<Challenge> getChallenge(const std::string& challengeId) const;

  // Pure binding adjudication for the three challenge types.
  Result<std::string> verifyChallengeBinding(
      const std::string& challengeId,
      const std::string& presentedKeyAuthorization) const;

  // Accept an observed keyAuthorization: binding check then
  // pending -> processing -> valid propagation (or rejection, state untouched
  // when the binding itself is wrong).
  Result<Challenge> submitChallengeProof(
      const std::string& challengeId,
      const std::string& presentedKeyAuthorization);

  // Run the injected type-specific proof checker and independently re-check
  // the observed keyAuthorization binding; settles the challenge verdict.
  Result<Challenge> runChallengeValidation(const std::string& challengeId);

  // Finalize gate; with an issuer callback the order is driven to valid.
  Result<Order> finalizeOrder(const std::string& orderId,
                               const std::string& accountUrl,
                               const std::string& csr);
  Result<Order> completeIssuance(const std::string& orderId,
                                 const std::string& certificatePem);
  Result<Order> failIssuance(const std::string& orderId,
                             const std::string& detail);
  Result<std::string> certificate(const std::string& orderId,
                                 const std::string& accountUrl) const;

  const GatewayConfig& config() const { return config_; }

private:
  enum class RouteKind {
    Unknown,
    NewNonce,
    NewAccount,
    NewOrder,
    KeyChange,
    RevokeCert,
    GetAccount,
    GetOrder,
    FinalizeOrder,
    GetAuthz,
    Challenge,
    GetCert
  };

  struct Route {
    RouteKind kind = RouteKind::Unknown;
    std::string id;
    std::string path;
    std::string resourceUrl;  // full URL (minus query) used as the store key
  };

  Route routeRequest(const std::string& method, const std::string& url) const;

  HttpResponse processLocked(const HttpRequest& request,
                             const std::string& responseNonce);

  HttpResponse handleNewAccount(const ProtectedHeader& header,
                                const Json& payload, int64_t now);
  HttpResponse handleKeyChange(const std::string& requestUrl,
                               const Account& account,
                               const ProtectedHeader& outerHeader,
                               const Json& outerPayload, int64_t now);
  HttpResponse handleNewOrder(const Account& account, const Json& payload,
                              int64_t now);
  HttpResponse handleFinalize(const Account& account, const std::string& orderId,
                              const Json& payload, int64_t now);
  HttpResponse handleChallengePost(const Account& account,
                                    const std::string& challengeId, int64_t now);
  HttpResponse handleReadOnly(RouteKind kind, const Account& account,
                             const std::string& id);
  HttpResponse handleRevoke(const Account& account, const Json& payload);

  HttpResponse successJson(int status, const Json& body,
                           std::vector<std::pair<std::string, std::string>> extra = {});
  HttpResponse errorResponse(Err code, const std::string& detail);

  Result<std::string> verifyChallengeBindingLocked(
      const std::string& challengeId,
      const std::string& presentedKeyAuthorization) const;
  Result<Challenge> submitChallengeProofLocked(
      const std::string& challengeId,
      const std::string& presentedKeyAuthorization, int64_t now);
  Result<Challenge> runChallengeValidationLocked(const std::string& challengeId,
                                                 int64_t now);

  mutable std::mutex mutex_;
  GatewayConfig config_;
  std::shared_ptr<Clock> clock_;
  RandomBytes rng_;
  std::string responseNonce_;
  NoncePool nonces_;
  AccountStore accounts_;
  OrderManager orders_;
};

// JSON serializers for ACME resources (exposed for embedders/tests).
Json accountToJson(const Account& account);
Json identifierToJson(const Identifier& id);
Json challengeToJson(const Challenge& challenge);
Json authorizationToJson(const Authorization& authz);
Json orderToJson(const Order& order);
std::string rfc3339(int64_t unixSeconds);

}  // namespace acme
