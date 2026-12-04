#include "test_util.hpp"

using namespace acme;
using namespace acme_test;

namespace {

Json e2eOrderPayload(const std::string& domain) {
  Json payload = Json::object();
  Json identifiers = Json::array();
  Json identifier = Json::object();
  identifier.set("type", Json("dns"));
  identifier.set("value", Json(domain));
  identifiers.push(identifier);
  payload.set("identifiers", identifiers);
  return payload;
}

}  // namespace

ACME_TEST(gateway_end_to_end_newaccount_order_challenge_finalize_cert) {
  Harness h;
  TestKey key = h.key("e2e-client", 901);

  Json accountPayload = Json::object();
  Json contact = Json::array();
  contact.push(Json("mailto:ops@example.test"));
  accountPayload.set("contact", contact);
  accountPayload.set("termsOfServiceAgreed", Json(true));

  HttpResponse accountResponse =
      h.sendJwk(h.url("/new-account"), accountPayload, key);
  CHECK(accountResponse.ok());
  CHECK_EQ(accountResponse.status, 201);
  const std::string* location = accountResponse.header("Location");
  CHECK(location != nullptr);
  const std::string kid = location != nullptr ? *location : std::string();
  CHECK(!kid.empty());
  CHECK(!accountResponse.replayNonce().empty());

  Account account = h.gw->getAccount(kid).value();
  CHECK_STR_EQ(account.thumbprint, rfc7638Thumb(key.jwk));

  HttpResponse orderResponse =
      h.sendKid(h.url("/new-order"), kid, e2eOrderPayload("e2e.example.com"), key);
  CHECK(orderResponse.ok());
  CHECK_EQ(orderResponse.status, 201);
  const std::string orderUrl = orderResponse.headerOr("Location");
  CHECK(!orderUrl.empty());
  Json orderJson = Json::parse(orderResponse.body).value();
  const Json* authzArray = orderJson.find("authorizations");
  CHECK(authzArray != nullptr && authzArray->isArray() &&
        !authzArray->asArray().empty());
  const std::string authzUrl = authzArray->asArray()[0].asString();

  Authorization authz = h.gw->getAuthz(authzUrl).value();
  std::string challengeUrl;
  for (const Challenge& challenge : authz.challenges) {
    if (challenge.type == kChallengeHttp01) challengeUrl = challenge.id;
  }
  CHECK(!challengeUrl.empty());

  // ACME challenge response carries an empty JSON object {}.
  HttpResponse challengeResponse =
      h.sendKid(challengeUrl, kid, Json::object(), key);
  CHECK(challengeResponse.ok());
  Json challengeJson = Json::parse(challengeResponse.body).value();
  CHECK_STR_EQ(challengeJson.find("status")->asString(), "valid");

  // POST-as-GET order fetch shows ready.
  HttpResponse orderGet = h.sendPostAsGet(orderUrl, kid, key);
  CHECK(orderGet.ok());
  Json readyJson = Json::parse(orderGet.body).value();
  CHECK_STR_EQ(readyJson.find("status")->asString(), "ready");

  // Finalize with a base64url CSR.
  Json finalizePayload = Json::object();
  finalizePayload.set("csr", Json(b64("e2e-complete-csr-der")));
  const std::string finalizeUrl = orderUrl + "/finalize";
  HttpResponse finalizeResponse =
      h.sendKid(finalizeUrl, kid, finalizePayload, key);
  CHECK(finalizeResponse.ok());
  Json finalizedJson = Json::parse(finalizeResponse.body).value();
  CHECK_STR_EQ(finalizedJson.find("status")->asString(), "valid");
  const Json* certUrlJson = finalizedJson.find("certificate");
  CHECK(certUrlJson != nullptr);
  const std::string certUrl = certUrlJson->asString();

  // Fetch the certificate via POST-as-GET.
  HttpResponse certResponse = h.sendPostAsGet(certUrl, kid, key);
  CHECK(certResponse.ok());
  CHECK_EQ(certResponse.status, 200);
  CHECK(certResponse.body.find("BEGIN CERTIFICATE") != std::string::npos);
  CHECK_STR_EQ(certResponse.headerOr("Content-Type"),
               "application/pem-certificate-chain");

  // Every hop returned a fresh Replay-Nonce.
  for (const HttpResponse* response :
       {&accountResponse, &orderResponse, &challengeResponse, &orderGet,
        &finalizeResponse, &certResponse}) {
    CHECK(!response->replayNonce().empty());
  }
}

ACME_TEST(gateway_nonce_replay_forgery_and_new_nonce_endpoint) {
  Harness h;
  TestKey key = h.key("nonce-e2e", 911);
  Account account = h.bootstrap(key.jwk);

  // One signed POST-as-GET request with an explicit nonce, replayed byte-for-byte.
  const std::string nonce = h.mintNonce();
  Json header = makeProtectedHeader("ES256", account.url, nonce);
  header.set("kid", Json(account.url));
  std::string compact = jwsCompact(header, "", key, h.crypto);
  HttpRequest request = postRequest(account.url, compact);

  HttpResponse first = h.gw->process(request);
  CHECK(first.ok());
  CHECK_EQ(first.status, 200);
  const std::string firstResponseNonce = first.replayNonce();
  CHECK(!firstResponseNonce.empty());

  // The response-side nonce is a real pooled, consumable token.
  CHECK(h.gw->noncePool().consume(firstResponseNonce).ok());

  HttpResponse replay = h.gw->process(request);
  CHECK_EQ(static_cast<int>(replay.errorCode),
           static_cast<int>(Err::NonceReplay));
  CHECK(!replay.replayNonce().empty());
  CHECK(replay.replayNonce() != firstResponseNonce);

  // Forged/unknown nonce is rejected even with a valid signature.
  Json forgedHeader =
      makeProtectedHeader("ES256", account.url, "forged-nonce-token");
  forgedHeader.set("kid", Json(account.url));
  std::string forgedCompact = jwsCompact(forgedHeader, "", key, h.crypto);
  HttpResponse forged = h.gw->process(postRequest(account.url, forgedCompact));
  CHECK_EQ(static_cast<int>(forged.errorCode),
           static_cast<int>(Err::NonceUnknown));

  // The new-nonce endpoint issues a pool nonce on GET/HEAD.
  HttpRequest newNonceGet;
  newNonceGet.method = "GET";
  newNonceGet.url = h.url("/new-nonce");
  HttpResponse newNonce = h.gw->process(newNonceGet);
  CHECK_EQ(newNonce.status, 204);
  CHECK(!newNonce.replayNonce().empty());
  CHECK(h.gw->noncePool().consume(newNonce.replayNonce()).ok());

  // POST to new-nonce is method-not-allowed.
  HttpRequest newNoncePost = postRequest(h.url("/new-nonce"), "{}");
  HttpResponse methodError = h.gw->process(newNoncePost);
  CHECK_EQ(static_cast<int>(methodError.errorCode),
           static_cast<int>(Err::MethodNotAllowed));
}

ACME_TEST(gateway_unknown_route_and_method_handling) {
  Harness h;
  TestKey key = h.key("route-key", 921);
  Account account = h.bootstrap(key.jwk);

  HttpResponse unknown =
      h.sendKid(h.url("/no-such-endpoint"), account.url, Json::object(), key);
  CHECK_EQ(static_cast<int>(unknown.errorCode), static_cast<int>(Err::RouteNotFound));
  CHECK_EQ(unknown.status, 404);

  // A valid JWS to a resource of another account is rejected at the state layer.
  TestKey otherKey = h.key("route-other", 922);
  Account other = h.bootstrap(otherKey.jwk);
  Order order = h.gw->createOrder(account.url, {"route-owner.test"}).value();
  HttpResponse crossAccount = h.sendPostAsGet(order.id, other.url, otherKey);
  CHECK_EQ(static_cast<int>(crossAccount.errorCode),
           static_cast<int>(Err::AccountMismatch));
}

ACME_TEST(gateway_response_problem_document_is_rfc_style_json) {
  Harness h;
  HttpResponse response =
      h.gw->process(postRequest(h.url("/new-order"), "not-jws"));
  CHECK_EQ(response.status, 400);
  Json problem = Json::parse(response.body).value();
  const Json* type = problem.find("type");
  CHECK(type != nullptr);
  CHECK(type->asString().find("urn:ietf:params:acme:error:") == 0);
  CHECK(problem.find("detail") != nullptr);
  CHECK_STR_EQ(response.headerOr("Content-Type"), "application/problem+json");
}
