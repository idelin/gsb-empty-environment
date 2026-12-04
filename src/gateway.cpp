#include "acme/gateway.hpp"

#include "acme/codec.hpp"
#include "acme/state_machine.hpp"

#include <algorithm>
#include <cstdio>
#include <exception>

namespace acme {

namespace {

std::string urlPath(const std::string& url) {
  size_t scheme = url.find("://");
  size_t start = (scheme == std::string::npos) ? 0 : url.find('/', scheme + 3);
  std::string path = (start == std::string::npos) ? "/" : url.substr(start);
  size_t cut = path.find_first_of("#?");
  if (cut != std::string::npos) path.resize(cut);
  if (path.empty()) path = "/";
  return path;
}

std::vector<std::string> splitPathSegments(const std::string& path) {
  std::vector<std::string> segments;
  size_t i = 0;
  while (i < path.size()) {
    while (i < path.size() && path[i] == '/') ++i;
    size_t begin = i;
    while (i < path.size() && path[i] != '/') ++i;
    if (i > begin) segments.push_back(path.substr(begin, i - begin));
  }
  return segments;
}

std::string stripQueryFragment(const std::string& url) {
  size_t cut = url.find_first_of("#?");
  return cut == std::string::npos ? url : url.substr(0, cut);
}

bool iequals(const std::string& a, const std::string& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    char ca = a[i], cb = b[i];
    if (ca >= 'A' && ca <= 'Z') ca = static_cast<char>(ca + 32);
    if (cb >= 'A' && cb <= 'Z') cb = static_cast<char>(cb + 32);
    if (ca != cb) return false;
  }
  return true;
}

std::string replaceAll(std::string text, const std::string& from,
                       const std::string& to) {
  size_t pos = 0;
  while ((pos = text.find(from, pos)) != std::string::npos) {
    text.replace(pos, from.size(), to);
    pos += to.size();
  }
  return text;
}

}  // namespace

const std::string* HttpResponse::header(const std::string& name) const {
  for (const auto& kv : headers) {
    if (iequals(kv.first, name)) return &kv.second;
  }
  return nullptr;
}

std::string HttpResponse::headerOr(const std::string& name,
                                    const std::string& fallback) const {
  const std::string* value = header(name);
  return value ? *value : fallback;
}

Gateway::Gateway(GatewayConfig config)
    : config_(std::move(config)),
      clock_(config_.clock ? config_.clock : std::make_shared<SystemClock>()),
      rng_(config_.randomBytes ? config_.randomBytes : defaultRandomBytes()),
      nonces_(*clock_, rng_, config_.nonce),
      accounts_(config_.baseUrl, config_.thumbprint),
      orders_(rng_, config_.baseUrl, config_.orderTtl) {
  while (!config_.baseUrl.empty() && config_.baseUrl.back() == '/') {
    config_.baseUrl.pop_back();
  }
}

std::string Gateway::issueNonce() { return nonces_.issue(); }

Gateway::Route Gateway::routeRequest(const std::string& method,
                                     const std::string& url) const {
  (void)method;
  Route route;
  route.path = urlPath(url);
  route.resourceUrl = stripQueryFragment(url);
  std::vector<std::string> segments = splitPathSegments(route.path);
  if (segments.empty()) return route;

  const std::string& last = segments.back();
  if (last == "new-nonce") { route.kind = RouteKind::NewNonce; return route; }
  if (last == "new-account") { route.kind = RouteKind::NewAccount; return route; }
  if (last == "new-order") { route.kind = RouteKind::NewOrder; return route; }
  if (last == "key-change") { route.kind = RouteKind::KeyChange; return route; }
  if (last == "revoke-cert") { route.kind = RouteKind::RevokeCert; return route; }

  for (size_t i = 0; i < segments.size(); ++i) {
    const std::string& seg = segments[i];
    auto nextExists = (i + 1 < segments.size());
    if (seg == "acct" && nextExists) {
      route.kind = RouteKind::GetAccount;
      route.id = segments[i + 1];
      return route;
    }
    if (seg == "authz" && nextExists) {
      route.kind = RouteKind::GetAuthz;
      route.id = segments[i + 1];
      return route;
    }
    if (seg == "challenge" && nextExists) {
      route.kind = RouteKind::Challenge;
      route.id = segments[i + 1];
      return route;
    }
    if (seg == "cert" && nextExists) {
      route.kind = RouteKind::GetCert;
      route.id = segments[i + 1];
      return route;
    }
    if (seg == "order" && nextExists) {
      route.id = segments[i + 1];
      if (i + 2 < segments.size() && segments[i + 2] == "finalize") {
        route.kind = RouteKind::FinalizeOrder;
        const std::string suffix = "/finalize";
        if (route.resourceUrl.size() >= suffix.size() &&
            route.resourceUrl.compare(route.resourceUrl.size() - suffix.size(),
                                      suffix.size(), suffix) == 0) {
          route.resourceUrl.resize(route.resourceUrl.size() - suffix.size());
        }
      } else {
        route.kind = RouteKind::GetOrder;
      }
      return route;
    }
  }
  return route;
}

HttpResponse Gateway::errorResponse(Err code, const std::string& detail) {
  HttpResponse response;
  response.status = httpStatusFor(code);
  response.errorCode = code;
  response.errorDetail = detail;

  Json problem = Json::object();
  problem.set("type", Json("urn:ietf:params:acme:error:" + problemType(code)));
  problem.set("detail", Json(detail.empty() ? std::string(toString(code)) : detail));
  response.body = problem.dump();
  response.headers.emplace_back("Content-Type", "application/problem+json");
  response.headers.emplace_back("Replay-Nonce", responseNonce_);
  response.headers.emplace_back("Cache-Control", "no-store");
  return response;
}

HttpResponse Gateway::successJson(
    int status, const Json& body,
    std::vector<std::pair<std::string, std::string>> extra) {
  HttpResponse response;
  response.status = status;
  response.body = body.dump();
  response.headers.emplace_back("Content-Type", "application/json");
  response.headers.emplace_back("Replay-Nonce", responseNonce_);
  response.headers.emplace_back("Cache-Control", "no-store");
  for (auto& header : extra) response.headers.push_back(std::move(header));
  return response;
}

HttpResponse Gateway::process(const HttpRequest& request) {
  // Always mint the response-side nonce before adjudication so even rejected
  // requests carry a fresh Replay-Nonce the client can use.
  std::string responseNonce = nonces_.issue();
  try {
    std::lock_guard<std::mutex> lock(mutex_);
    return processLocked(request, responseNonce);
  } catch (const std::exception& ex) {
    HttpResponse response;
    response.status = 500;
    response.errorCode = Err::InternalError;
    response.errorDetail = ex.what();
    Json problem = Json::object();
    problem.set("type", Json("urn:ietf:params:acme:error:serverInternal"));
    problem.set("detail", Json(std::string("internal error: ") + ex.what()));
    response.body = problem.dump();
    response.headers.emplace_back("Content-Type", "application/problem+json");
    response.headers.emplace_back("Replay-Nonce", responseNonce);
    return response;
  }
}

HttpResponse Gateway::processLocked(const HttpRequest& request,
                                     const std::string& responseNonce) {
  responseNonce_ = responseNonce;
  const int64_t now = clock_->nowSeconds();

  Route route = routeRequest(request.method, request.url);

  if (route.kind == RouteKind::NewNonce) {
    if (request.method != "GET" && request.method != "HEAD") {
      return errorResponse(Err::MethodNotAllowed, "new-nonce accepts GET or HEAD");
    }
    HttpResponse response;
    response.status = 204;
    response.headers.emplace_back("Replay-Nonce", responseNonce_);
    response.headers.emplace_back("Cache-Control", "no-store");
    return response;
  }

  if (request.method != "POST") {
    return errorResponse(Err::MethodNotAllowed, "ACME JWS endpoints require POST");
  }
  if (request.body.empty()) {
    return errorResponse(Err::EmptyBody, "POST request body is empty");
  }

  auto jwsResult = parseCompactJws(request.body);
  if (!jwsResult.ok()) return errorResponse(jwsResult.code(), jwsResult.detail());
  const JwsMessage& jws = jwsResult.value();

  HeaderPolicy headerPolicy;
  headerPolicy.allowedAlgs = config_.allowedAlgs;
  headerPolicy.expectedUrl = request.url;  // byte-level endpoint binding
  auto headerResult = parseProtectedHeader(jws, headerPolicy);
  if (!headerResult.ok()) {
    return errorResponse(headerResult.code(), headerResult.detail());
  }
  ProtectedHeader header = headerResult.take();

  const bool emptyPayload = jws.payloadBytes.empty();

  // POST-as-GET empty-payload constraint per route class.
  switch (route.kind) {
    case RouteKind::GetAccount:
    case RouteKind::GetOrder:
    case RouteKind::GetAuthz:
    case RouteKind::GetCert:
      if (!emptyPayload) {
        return errorResponse(
            Err::PayloadConstraint,
            "POST-as-GET resource fetch requires an empty JWS payload");
      }
      break;
    case RouteKind::NewAccount:
    case RouteKind::NewOrder:
    case RouteKind::KeyChange:
    case RouteKind::FinalizeOrder:
    case RouteKind::RevokeCert:
      if (emptyPayload) {
        return errorResponse(
            Err::PayloadConstraint,
            "action endpoint requires a JSON payload; an empty payload is only "
            "valid for POST-as-GET reads");
      }
      break;
    case RouteKind::Challenge:
      // Empty => POST-as-GET fetch of the challenge; non-empty ("{}" or
      // object) => challenge response.
      break;
    default:
      return errorResponse(Err::RouteNotFound,
                           "no ACME route matches URL: " + request.url);
  }

  // One-time nonce consumption (replay/expiry/forgery adjudication).
  if (!header.hasNonce) {
    return errorResponse(Err::NonceMissing,
                         "protected header must carry a 'nonce' claim");
  }
  Status nonceStatus = nonces_.consume(header.nonce);
  if (!nonceStatus.ok()) {
    return errorResponse(nonceStatus.code(), nonceStatus.detail());
  }

  // Resolve the verification key: jwk only for newAccount; kid -> account key
  // for every other authenticated route.
  Account* account = nullptr;
  Json verificationJwk;
  if (header.hasJwk) {
    if (route.kind != RouteKind::NewAccount) {
      return errorResponse(
          Err::KeyIdentifierForbidden,
          "a jwk-protected JWS is accepted only at the new-account endpoint");
    }
    verificationJwk = header.jwk;
  } else {
    account = accounts_.find(header.kid);
    if (account == nullptr) {
      return errorResponse(Err::UnknownAccount,
                           "no registered account for kid: " + header.kid);
    }
    if (account->status != AccountStatus::Valid) {
      return errorResponse(Err::AccountDeactivated,
                           "account " + header.kid + " is not valid");
    }
    verificationJwk = account->jwk;
  }

  if (!config_.verifyJws) {
    return errorResponse(Err::VerifierNotConfigured,
                         "GatewayConfig.verifyJws callback is required");
  }
  JwsVerifyInput verifyInput;
  verifyInput.alg = header.alg;
  verifyInput.signingInput = jws.signingInput();
  verifyInput.signature = &jws.signatureBytes;
  verifyInput.jwk = &verificationJwk;

  bool signatureValid = false;
  try {
    signatureValid = config_.verifyJws(verifyInput);
  } catch (const std::exception& ex) {
    return errorResponse(Err::SignatureInvalid,
                         std::string("verifier callback threw: ") + ex.what());
  }
  if (!signatureValid) {
    return errorResponse(Err::SignatureInvalid,
                         "JWS signature verification failed for resolved key");
  }

  Json payload;
  if (!emptyPayload) {
    std::string payloadText(reinterpret_cast<const char*>(jws.payloadBytes.data()),
                            jws.payloadBytes.size());
    auto payloadResult = Json::parse(payloadText);
    if (!payloadResult.ok()) {
      return errorResponse(Err::MalformedPayload, payloadResult.detail());
    }
    payload = payloadResult.take();
    if (!payload.isObject()) {
      return errorResponse(Err::MalformedPayload,
                           "JWS payload must be a JSON object");
    }
  }

  switch (route.kind) {
    case RouteKind::NewAccount:
      return handleNewAccount(header, payload, now);
    case RouteKind::KeyChange:
      return handleKeyChange(request.url, *account, header, payload, now);
    case RouteKind::NewOrder:
      return handleNewOrder(*account, payload, now);
    case RouteKind::FinalizeOrder:
      return handleFinalize(*account, route.resourceUrl, payload, now);
    case RouteKind::Challenge:
      if (emptyPayload)
        return handleReadOnly(RouteKind::Challenge, *account, route.resourceUrl);
      return handleChallengePost(*account, route.resourceUrl, now);
    case RouteKind::GetAccount:
      return handleReadOnly(RouteKind::GetAccount, *account, header.kid);
    case RouteKind::GetOrder:
      return handleReadOnly(RouteKind::GetOrder, *account, route.resourceUrl);
    case RouteKind::GetAuthz:
      return handleReadOnly(RouteKind::GetAuthz, *account, route.resourceUrl);
    case RouteKind::GetCert:
      return handleReadOnly(RouteKind::GetCert, *account, route.resourceUrl);
    case RouteKind::RevokeCert:
      return handleRevoke(*account, payload);
    default:
      return errorResponse(Err::RouteNotFound,
                           "unhandled route for URL: " + request.url);
  }
}

HttpResponse Gateway::handleNewAccount(const ProtectedHeader& header,
                                        const Json& payload, int64_t now) {
  std::vector<std::string> contact;
  if (const Json* contactJson = payload.find("contact");
      contactJson != nullptr && contactJson->isArray()) {
    for (const Json& item : contactJson->asArray()) {
      if (item.isString()) contact.push_back(item.asString());
    }
  }
  auto accountResult = accounts_.create(header.jwk, contact, now);
  if (!accountResult.ok()) {
    return errorResponse(accountResult.code(), accountResult.detail());
  }
  const Account& account = accountResult.value();
  return successJson(201, accountToJson(account), {{"Location", account.url}});
}

HttpResponse Gateway::handleKeyChange(const std::string& requestUrl,
                                      const Account& account,
                                      const ProtectedHeader& outerHeader,
                                      const Json& outerPayload, int64_t now) {
  (void)outerHeader;  // outer signature already verified against account key

  // The outer payload is the inner JWS in flattened JSON serialization.
  auto innerResult = parseFlattenedJws(outerPayload);
  if (!innerResult.ok()) {
    return errorResponse(innerResult.code(), innerResult.detail());
  }
  const JwsMessage& inner = innerResult.value();

  HeaderPolicy innerPolicy;
  innerPolicy.allowedAlgs = config_.allowedAlgs;
  innerPolicy.expectedUrl = requestUrl;  // inner url must match the same endpoint
  auto innerHeaderResult = parseProtectedHeader(inner, innerPolicy);
  if (!innerHeaderResult.ok()) {
    return errorResponse(innerHeaderResult.code(), innerHeaderResult.detail());
  }
  ProtectedHeader innerHeader = innerHeaderResult.take();

  if (!innerHeader.hasJwk || innerHeader.hasKid) {
    return errorResponse(
        Err::KeyChangeInnerKeyMissing,
        "inner keyChange JWS must be self-signed with the new public key (jwk)");
  }
  if (!config_.verifyJws) {
    return errorResponse(Err::VerifierNotConfigured,
                         "GatewayConfig.verifyJws callback is required");
  }

  JwsVerifyInput innerVerify;
  innerVerify.alg = innerHeader.alg;
  innerVerify.signingInput = inner.signingInput();
  innerVerify.signature = &inner.signatureBytes;
  innerVerify.jwk = &innerHeader.jwk;
  bool innerValid = false;
  try {
    innerValid = config_.verifyJws(innerVerify);
  } catch (const std::exception& ex) {
    return errorResponse(Err::InnerSignatureInvalid,
                         std::string("inner verifier threw: ") + ex.what());
  }
  if (!innerValid) {
    return errorResponse(Err::InnerSignatureInvalid,
                         "inner keyChange JWS self-signature does not verify");
  }

  std::string claimsText(
      reinterpret_cast<const char*>(inner.payloadBytes.data()),
      inner.payloadBytes.size());
  auto claimsResult = Json::parse(claimsText);
  if (!claimsResult.ok()) {
    return errorResponse(Err::KeyChangeClaimsInvalid,
                         std::string("inner claims are not JSON: ") + claimsResult.detail());
  }
  const Json& claims = claimsResult.value();
  if (!claims.isObject()) {
    return errorResponse(Err::KeyChangeClaimsInvalid, "inner payload must be an object");
  }
  const Json* accountClaim = claims.find("account");
  const Json* oldKeyClaim = claims.find("oldKey");
  if (accountClaim == nullptr || !accountClaim->isString() ||
      oldKeyClaim == nullptr || !oldKeyClaim->isObject()) {
    return errorResponse(Err::KeyChangeClaimsInvalid,
                         "inner claims require string 'account' and object 'oldKey'");
  }

  if (accountClaim->asString() != account.url) {
    return errorResponse(
        Err::KeyChangeAccountMismatch,
        "inner 'account' claim does not byte-match the authenticated current kid");
  }

  if (!config_.thumbprint) {
    return errorResponse(Err::ThumbprinterNotConfigured,
                         "GatewayConfig.thumbprint callback is required");
  }
  std::string oldKeyThumbprint;
  try {
    oldKeyThumbprint = config_.thumbprint(*oldKeyClaim);
  } catch (const std::exception& ex) {
    return errorResponse(Err::OldKeyFingerprintMismatch,
                         std::string("thumbprint callback threw: ") + ex.what());
  }
  if (!constantTimeEqual(oldKeyThumbprint, account.thumbprint)) {
    return errorResponse(
        Err::OldKeyFingerprintMismatch,
        "inner 'oldKey' thumbprint does not exactly match the current account key");
  }

  // All nested checks pass: single atomic commit. No old-key fallback exists,
  // so a replayed/forged rotation signed by the previous key is rejected.
  auto rotateResult = accounts_.rotateKey(account.url, innerHeader.jwk,
                                          account.thumbprint, now);
  if (!rotateResult.ok()) {
    return errorResponse(rotateResult.code(), rotateResult.detail());
  }
  return successJson(200, accountToJson(rotateResult.value()));
}

HttpResponse Gateway::handleNewOrder(const Account& account, const Json& payload,
                                     int64_t now) {
  const Json* identifiersJson = payload.find("identifiers");
  if (identifiersJson == nullptr || !identifiersJson->isArray() ||
      identifiersJson->asArray().empty()) {
    return errorResponse(Err::MissingField,
                         "newOrder payload requires non-empty 'identifiers' array");
  }
  std::vector<Identifier> identifiers;
  for (const Json& item : identifiersJson->asArray()) {
    if (!item.isObject()) {
      return errorResponse(Err::MalformedPayload, "identifier must be an object");
    }
    const Json* type = item.find("type");
    const Json* value = item.find("value");
    if (type == nullptr || !type->isString() || value == nullptr ||
        !value->isString()) {
      return errorResponse(Err::MissingField,
                           "identifier requires string 'type' and 'value'");
    }
    identifiers.push_back(Identifier{type->asString(), value->asString()});
  }
  auto orderResult = orders_.createOrder(account.url, identifiers, now);
  if (!orderResult.ok()) {
    return errorResponse(orderResult.code(), orderResult.detail());
  }
  const Order& order = orderResult.value();
  return successJson(201, orderToJson(order), {{"Location", order.id}});
}

HttpResponse Gateway::handleFinalize(const Account& account,
                                     const std::string& orderId,
                                     const Json& payload, int64_t now) {
  const Json* csrJson = payload.find("csr");
  if (csrJson == nullptr || !csrJson->isString() || csrJson->asString().empty()) {
    return errorResponse(Err::CsrMissing, "finalize payload requires string 'csr'");
  }
  const std::string csr = csrJson->asString();
  auto csrDecoded = decodeBase64Url(csr);
  if (!csrDecoded.ok()) {
    return errorResponse(Err::BadBase64, "csr must be base64url-encoded DER");
  }

  Order* order = orders_.findOrder(orderId);
  if (order == nullptr) {
    return errorResponse(Err::OrderNotFound, "order not found: " + orderId);
  }
  if (order->status == OrderStatus::Valid) {
    return successJson(200, orderToJson(*order));
  }

  Status begin = orders_.beginFinalize(*order, account.url, csr, now);
  if (!begin.ok()) return errorResponse(begin.code(), begin.detail());

  if (config_.issueCert) {
    Result<std::string> issued = config_.issueCert(*order, csr);
    if (!issued.ok()) {
      orders_.failIssuance(*order, issued.detail());
      return errorResponse(Err::IssuanceFailed, issued.detail());
    }
    Status done = orders_.completeIssuance(*order, issued.take(), now);
    if (!done.ok()) return errorResponse(done.code(), done.detail());
  }
  return successJson(200, orderToJson(*order));
}

HttpResponse Gateway::handleChallengePost(const Account& account,
                                          const std::string& challengeId,
                                          int64_t now) {
  const Authorization* authz = nullptr;
  const Order* order = nullptr;
  const Challenge* challenge =
      orders_.findChallenge(challengeId, &authz, &order);
  if (challenge == nullptr) {
    return errorResponse(Err::ChallengeNotFound, "challenge not found");
  }
  if (order == nullptr || order->accountUrl != account.url) {
    return errorResponse(Err::AccountMismatch,
                         "challenge does not belong to the authenticated account");
  }
  auto result = runChallengeValidationLocked(challengeId, now);
  if (!result.ok()) return errorResponse(result.code(), result.detail());
  return successJson(200, challengeToJson(result.value()));
}

HttpResponse Gateway::handleReadOnly(RouteKind kind, const Account& account,
                                    const std::string& id) {
  switch (kind) {
    case RouteKind::GetAccount:
      return successJson(200, accountToJson(account));

    case RouteKind::GetOrder: {
      Order* order = orders_.findOrder(id);
      if (order == nullptr) return errorResponse(Err::OrderNotFound, "order not found");
      if (order->accountUrl != account.url) {
        return errorResponse(Err::AccountMismatch, "order belongs to another account");
      }
      orders_.refreshExpiry(*order, clock_->nowSeconds());
      return successJson(200, orderToJson(*order));
    }

    case RouteKind::GetAuthz: {
      Authorization* authz = orders_.findAuthz(id);
      if (authz == nullptr) return errorResponse(Err::AuthzNotFound, "authorization not found");
      if (authz->accountUrl != account.url) {
        return errorResponse(Err::AccountMismatch,
                             "authorization belongs to another account");
      }
      return successJson(200, authorizationToJson(*authz));
    }

    case RouteKind::Challenge: {
      const Authorization* authz = nullptr;
      const Order* order = nullptr;
      const Challenge* challenge =
          orders_.findChallenge(id, &authz, &order);
      if (challenge == nullptr) {
        return errorResponse(Err::ChallengeNotFound, "challenge not found");
      }
      if (order == nullptr || order->accountUrl != account.url) {
        return errorResponse(Err::AccountMismatch,
                             "challenge belongs to another account");
      }
      return successJson(200, challengeToJson(*challenge));
    }

    case RouteKind::GetCert: {
      const std::string orderUrl = replaceAll(id, "/cert/", "/order/");
      Order* order = orders_.findOrder(orderUrl);
      if (order == nullptr) return errorResponse(Err::OrderNotFound, "order not found");
      if (order->accountUrl != account.url) {
        return errorResponse(Err::AccountMismatch, "order belongs to another account");
      }
      if (order->status != OrderStatus::Valid || order->certificate.empty()) {
        return errorResponse(Err::CertificateNotReady,
                             "certificate is only available after order is valid");
      }
      HttpResponse response;
      response.status = 200;
      response.body = order->certificate;
      response.headers.emplace_back("Content-Type", "application/pem-certificate-chain");
      response.headers.emplace_back("Replay-Nonce", responseNonce_);
      response.headers.emplace_back("Cache-Control", "no-store");
      return response;
    }

    default:
      return errorResponse(Err::RouteNotFound, "read route not supported");
  }
}

HttpResponse Gateway::handleRevoke(const Account& account, const Json& payload) {
  (void)account;
  const Json* certificate = payload.find("certificate");
  if (certificate == nullptr || !certificate->isString() ||
      certificate->asString().empty()) {
    return errorResponse(Err::MissingField,
                         "revoke payload requires string 'certificate'");
  }
  // Revocation adjudication is out of scope for the state-machine core; the
  // authenticated request is accepted and a problem-free ACME response is
  // returned. Embedders can hook a revocation registry here.
  Json body = Json::object();
  body.set("status", Json("revoked"));
  return successJson(200, body);
}

// ---- High-level operations ----

Result<Account> Gateway::registerAccount(const Json& jwk,
                                         const std::vector<std::string>& contact) {
  std::lock_guard<std::mutex> lock(mutex_);
  return accounts_.create(jwk, contact, clock_->nowSeconds());
}

Result<Account> Gateway::getAccount(const std::string& kid) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const Account* account = accounts_.find(kid);
  if (account == nullptr) {
    return Result<Account>::failure(fail(Err::UnknownAccount, "kid not found"));
  }
  return Result<Account>::success(*account);
}

size_t Gateway::accountCount() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return accounts_.size();
}

Result<Order> Gateway::createOrder(const std::string& accountUrl,
                                    const std::vector<std::string>& domains) {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<Identifier> identifiers;
  identifiers.reserve(domains.size());
  for (const std::string& domain : domains) {
    identifiers.push_back(Identifier{"dns", domain});
  }
  return orders_.createOrder(accountUrl, identifiers, clock_->nowSeconds());
}

Result<Order> Gateway::getOrder(const std::string& orderId) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const Order* order = orders_.findOrder(orderId);
  if (order == nullptr) {
    return Result<Order>::failure(fail(Err::OrderNotFound, "order not found"));
  }
  return Result<Order>::success(*order);
}

Result<Authorization> Gateway::getAuthz(const std::string& authzId) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const Authorization* authz = orders_.findAuthz(authzId);
  if (authz == nullptr) {
    return Result<Authorization>::failure(fail(Err::AuthzNotFound, "authz not found"));
  }
  return Result<Authorization>::success(*authz);
}

Result<Challenge> Gateway::getChallenge(const std::string& challengeId) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const Challenge* challenge = orders_.findChallenge(challengeId);
  if (challenge == nullptr) {
    return Result<Challenge>::failure(fail(Err::ChallengeNotFound, "challenge not found"));
  }
  return Result<Challenge>::success(*challenge);
}

Result<std::string> Gateway::verifyChallengeBinding(
    const std::string& challengeId,
    const std::string& presentedKeyAuthorization) const {
  std::lock_guard<std::mutex> lock(mutex_);
  return verifyChallengeBindingLocked(challengeId, presentedKeyAuthorization);
}

Result<std::string> Gateway::verifyChallengeBindingLocked(
    const std::string& challengeId,
    const std::string& presentedKeyAuthorization) const {
  const Authorization* authz = nullptr;
  const Order* order = nullptr;
  const Challenge* challenge =
      orders_.findChallenge(challengeId, &authz, &order);
  if (challenge == nullptr || order == nullptr) {
    return Result<std::string>::failure(
        fail(Err::ChallengeNotFound, "challenge not found"));
  }
  const Account* account = accounts_.find(order->accountUrl);
  if (account == nullptr) {
    return Result<std::string>::failure(
        fail(Err::UnknownAccount, "owning account missing"));
  }
  if (!config_.thumbprint) {
    return Result<std::string>::failure(
        fail(Err::ThumbprinterNotConfigured, "thumbprint callback missing"));
  }
  return verifyKeyAuthorization(*challenge, account->thumbprint,
                                presentedKeyAuthorization);
}

Result<Challenge> Gateway::submitChallengeProof(
    const std::string& challengeId,
    const std::string& presentedKeyAuthorization) {
  std::lock_guard<std::mutex> lock(mutex_);
  return submitChallengeProofLocked(challengeId, presentedKeyAuthorization,
                                    clock_->nowSeconds());
}

Result<Challenge> Gateway::submitChallengeProofLocked(
    const std::string& challengeId,
    const std::string& presentedKeyAuthorization, int64_t now) {
  auto binding = verifyChallengeBindingLocked(challengeId, presentedKeyAuthorization);
  if (!binding.ok()) {
    return Result<Challenge>::failure(binding.error());
  }

  Authorization* authz = nullptr;
  Order* order = nullptr;
  Challenge* challenge = orders_.findChallenge(challengeId, &authz, &order);
  if (challenge == nullptr || authz == nullptr || order == nullptr) {
    return Result<Challenge>::failure(fail(Err::ChallengeNotFound, "challenge not found"));
  }
  if (now >= challenge->expiresAt) {
    orders_.settleChallenge(challengeId, false, "challenge expired", now);
    return Result<Challenge>::failure(fail(Err::ChallengeExpired, "challenge expired"));
  }
  Status toProcessing = transitionChallenge(*challenge, ChallengeStatus::Processing);
  if (!toProcessing.ok()) {
    return Result<Challenge>::failure(toProcessing.error());
  }
  challenge->keyAuthorization = presentedKeyAuthorization;

  // The binding gate passed; the embeddable caller is asserting the external
  // proof (fetch/DNS/TLS-ALPN) observed exactly this binding.
  orders_.settleChallenge(challengeId, true,
                          "keyAuthorization binding verified", now);
  const Challenge* updated = orders_.findChallenge(challengeId);
  return Result<Challenge>::success(*updated);
}

Result<Challenge> Gateway::runChallengeValidation(const std::string& challengeId) {
  std::lock_guard<std::mutex> lock(mutex_);
  return runChallengeValidationLocked(challengeId, clock_->nowSeconds());
}

Result<Challenge> Gateway::runChallengeValidationLocked(
    const std::string& challengeId, int64_t now) {
  Authorization* authz = nullptr;
  Order* order = nullptr;
  Challenge* challenge = orders_.findChallenge(challengeId, &authz, &order);
  if (challenge == nullptr || authz == nullptr || order == nullptr) {
    return Result<Challenge>::failure(fail(Err::ChallengeNotFound, "challenge not found"));
  }
  const Account* account = accounts_.find(order->accountUrl);
  if (account == nullptr) {
    return Result<Challenge>::failure(fail(Err::UnknownAccount, "owning account missing"));
  }
  if (now >= challenge->expiresAt) {
    orders_.settleChallenge(challengeId, false, "challenge expired", now);
    return Result<Challenge>::failure(fail(Err::ChallengeExpired, "challenge expired"));
  }
  if (!config_.checkProof) {
    return Result<Challenge>::failure(
        fail(Err::ProofCheckerNotConfigured, "checkProof callback is required"));
  }
  Status toProcessing = transitionChallenge(*challenge, ChallengeStatus::Processing);
  if (!toProcessing.ok()) {
    return Result<Challenge>::failure(toProcessing.error());
  }

  const std::string expected =
      buildKeyAuthorization(challenge->token, account->thumbprint);
  ProofCheckResult proof;
  try {
    proof = config_.checkProof(*challenge, expected);
  } catch (const std::exception& ex) {
    orders_.settleChallenge(challengeId, false,
                             std::string("prover threw: ") + ex.what(), now);
    return Result<Challenge>::failure(
        fail(Err::ChallengeProofFailed, std::string("prover threw: ") + ex.what()));
  }

  bool bindingOk = false;
  if (proof.ok && !proof.observedKeyAuthorization.empty()) {
    bindingOk = verifyKeyAuthorization(*challenge, account->thumbprint,
                                       proof.observedKeyAuthorization)
                    .ok();
  }

  if (proof.ok && bindingOk) {
    challenge->keyAuthorization = proof.observedKeyAuthorization;
    orders_.settleChallenge(challengeId, true, proof.detail, now);
    return Result<Challenge>::success(*orders_.findChallenge(challengeId));
  }

  std::string detail;
  if (!proof.ok) {
    detail = "type-specific proof failed: " + proof.detail;
  } else {
    detail = "observed keyAuthorization failed binding adjudication";
  }
  orders_.settleChallenge(challengeId, false, detail, now);
  return Result<Challenge>::failure(fail(Err::ChallengeProofFailed, detail));
}

Result<Order> Gateway::finalizeOrder(const std::string& orderId,
                                     const std::string& accountUrl,
                                     const std::string& csr) {
  std::lock_guard<std::mutex> lock(mutex_);
  const int64_t now = clock_->nowSeconds();
  Order* order = orders_.findOrder(orderId);
  if (order == nullptr) {
    return Result<Order>::failure(fail(Err::OrderNotFound, "order not found"));
  }
  if (order->status == OrderStatus::Valid) {
    return Result<Order>::success(*order);
  }
  Status begin = orders_.beginFinalize(*order, accountUrl, csr, now);
  if (!begin.ok()) return Result<Order>::failure(begin.error());

  if (config_.issueCert) {
    Result<std::string> issued = config_.issueCert(*order, csr);
    if (!issued.ok()) {
      orders_.failIssuance(*order, issued.detail());
      return Result<Order>::failure(issued.error());
    }
    Status done = orders_.completeIssuance(*order, issued.take(), now);
    if (!done.ok()) return Result<Order>::failure(done.error());
  }
  return Result<Order>::success(*order);
}

Result<Order> Gateway::completeIssuance(const std::string& orderId,
                                        const std::string& certificatePem) {
  std::lock_guard<std::mutex> lock(mutex_);
  Order* order = orders_.findOrder(orderId);
  if (order == nullptr) {
    return Result<Order>::failure(fail(Err::OrderNotFound, "order not found"));
  }
  Status done = orders_.completeIssuance(*order, certificatePem,
                                         clock_->nowSeconds());
  if (!done.ok()) return Result<Order>::failure(done.error());
  return Result<Order>::success(*order);
}

Result<Order> Gateway::failIssuance(const std::string& orderId,
                                    const std::string& detail) {
  std::lock_guard<std::mutex> lock(mutex_);
  Order* order = orders_.findOrder(orderId);
  if (order == nullptr) {
    return Result<Order>::failure(fail(Err::OrderNotFound, "order not found"));
  }
  Status failed = orders_.failIssuance(*order, detail);
  if (!failed.ok()) return Result<Order>::failure(failed.error());
  return Result<Order>::success(*order);
}

Result<std::string> Gateway::certificate(const std::string& orderId,
                                         const std::string& accountUrl) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const Order* order = orders_.findOrder(orderId);
  if (order == nullptr) {
    return Result<std::string>::failure(fail(Err::OrderNotFound, "order not found"));
  }
  if (order->accountUrl != accountUrl) {
    return Result<std::string>::failure(fail(Err::AccountMismatch, "ownership mismatch"));
  }
  if (order->status != OrderStatus::Valid || order->certificate.empty()) {
    return Result<std::string>::failure(
        fail(Err::CertificateNotReady, "order is not valid / certificate missing"));
  }
  return Result<std::string>::success(order->certificate);
}

// ---- Serializers ----

Json accountToJson(const Account& account) {
  Json body = Json::object();
  body.set("status", Json(accountStatusName(account.status)));
  Json contacts = Json::array();
  for (const std::string& contact : account.contact) contacts.push(Json(contact));
  body.set("contact", std::move(contacts));
  return body;
}

Json identifierToJson(const Identifier& identifier) {
  Json body = Json::object();
  body.set("type", Json(identifier.type));
  body.set("value", Json(identifier.value));
  return body;
}

Json challengeToJson(const Challenge& challenge) {
  Json body = Json::object();
  body.set("type", Json(challenge.type));
  body.set("url", Json(challenge.id));
  body.set("status", Json(challengeStatusName(challenge.status)));
  body.set("token", Json(challenge.token));
  if (!challenge.detail.empty()) body.set("detail", Json(challenge.detail));
  return body;
}

Json authorizationToJson(const Authorization& authz) {
  Json body = Json::object();
  body.set("identifier", identifierToJson(authz.identifier));
  body.set("status", Json(authzStatusName(authz.status)));
  body.set("expires", Json(rfc3339(authz.expiresAt)));
  Json challenges = Json::array();
  for (const Challenge& challenge : authz.challenges) {
    challenges.push(challengeToJson(challenge));
  }
  body.set("challenges", std::move(challenges));
  return body;
}

Json orderToJson(const Order& order) {
  Json body = Json::object();
  body.set("status", Json(orderStatusName(order.status)));
  body.set("expires", Json(rfc3339(order.expiresAt)));

  Json identifiers = Json::array();
  Json authorizationUrls = Json::array();
  for (const Authorization& authz : order.authzs) {
    identifiers.push(identifierToJson(authz.identifier));
    authorizationUrls.push(Json(authz.id));
  }
  body.set("identifiers", std::move(identifiers));
  body.set("authorizations", std::move(authorizationUrls));
  body.set("finalize", Json(order.id + "/finalize"));
  if (order.status == OrderStatus::Valid && !order.certificate.empty()) {
    body.set("certificate",
             Json(replaceAll(order.id, "/order/", "/cert/")));
  }
  return body;
}

std::string rfc3339(int64_t unixSeconds) {
  int64_t days = unixSeconds / 86400;
  int64_t remainder = unixSeconds % 86400;
  if (remainder < 0) {
    remainder += 86400;
    --days;
  }
  int hour = static_cast<int>(remainder / 3600);
  int minute = static_cast<int>((remainder % 3600) / 60);
  int second = static_cast<int>(remainder % 60);

  int64_t z = days + 719468;
  int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  int64_t doe = z - era * 146097;
  int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  int64_t year = yoe + era * 400;
  int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  int64_t mp = (5 * doy + 2) / 153;
  int64_t day = doy - (153 * mp + 2) / 5 + 1;
  int64_t month = mp + (mp < 10 ? 3 : -9);
  if (month <= 2) ++year;

  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "%04lld-%02lld-%02lldT%02d:%02d:%02dZ",
                static_cast<long long>(year), static_cast<long long>(month),
                static_cast<long long>(day), hour, minute, second);
  return std::string(buffer);
}

}  // namespace acme
