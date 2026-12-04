#include "test_util.hpp"

using namespace acme;
using namespace acme_test;

static Json orderPayloadFor(const std::string& domain) {
  Json payload = Json::object();
  Json identifiers = Json::array();
  Json identifier = Json::object();
  identifier.set("type", Json("dns"));
  identifier.set("value", Json(domain));
  identifiers.push(identifier);
  payload.set("identifiers", identifiers);
  return payload;
}

ACME_TEST(jws_header_blocks_none_and_symmetric_alg) {
  Harness h;
  TestKey key = h.key("alg-key", 1);
  Account account = h.bootstrap(key.jwk);
  const std::string endpoint = h.url("/new-order");
  const Json payload = orderPayloadFor("alg.test");

  for (const std::string& badAlg :
       {"none", "NONE", "HS256", "HS384", "HS512", "RS000"}) {
    std::string nonce = h.mintNonce();
    Json header = makeProtectedHeader(badAlg, endpoint, nonce);
    header.set("kid", Json(account.url));
    std::string compact = jwsCompact(header, payload.dump(), key, h.crypto);
    HttpResponse response = h.gw->process(postRequest(endpoint, compact));
    CHECK_EQ(static_cast<int>(response.errorCode), static_cast<int>(Err::InvalidAlg));
    CHECK_EQ(response.status, 400);
  }

  // Whitelisted asymmetric algorithms pass the header policy and authenticate.
  for (const std::string& goodAlg : {"RS256", "ES256", "ES384", "PS256", "EdDSA"}) {
    std::string nonce = h.mintNonce();
    Json header = makeProtectedHeader(goodAlg, endpoint, nonce);
    header.set("kid", Json(account.url));
    std::string compact = jwsCompact(header, payload.dump(), key, h.crypto);
    HttpResponse response = h.gw->process(postRequest(endpoint, compact));
    CHECK(response.ok());
    if (!response.ok()) {
      std::printf("    good alg %s rejected: %s\n", goodAlg.c_str(),
                  response.errorDetail.c_str());
    }
  }
}

ACME_TEST(jws_header_url_must_match_endpoint_byte_for_byte) {
  Harness h;
  TestKey key = h.key("url-key", 2);
  Account account = h.bootstrap(key.jwk);
  const std::string endpoint = h.url("/new-order");
  const Json payload = orderPayloadFor("url.test");

  // Different host in the protected url.
  {
    Json header = makeProtectedHeader("ES256", "https://evil.example.com/new-order",
                                      h.mintNonce());
    header.set("kid", Json(account.url));
    std::string compact = jwsCompact(header, payload.dump(), key, h.crypto);
    HttpResponse response = h.gw->process(postRequest(endpoint, compact));
    CHECK_EQ(static_cast<int>(response.errorCode), static_cast<int>(Err::UrlMismatch));
  }

  // Query string is part of the byte-exact comparison.
  const std::string withQuery = endpoint + "?tenant=42";
  {
    Json header = makeProtectedHeader("ES256", endpoint, h.mintNonce());
    header.set("kid", Json(account.url));
    std::string compact = jwsCompact(header, payload.dump(), key, h.crypto);
    HttpResponse response = h.gw->process(postRequest(withQuery, compact));
    CHECK_EQ(static_cast<int>(response.errorCode), static_cast<int>(Err::UrlMismatch));
  }
  {
    Json header = makeProtectedHeader("ES256", withQuery, h.mintNonce());
    header.set("kid", Json(account.url));
    std::string compact = jwsCompact(header, payload.dump(), key, h.crypto);
    HttpResponse response = h.gw->process(postRequest(withQuery, compact));
    CHECK(response.ok());
    CHECK_EQ(response.status, 201);
  }
}

ACME_TEST(jws_header_kid_and_jwk_are_mutually_exclusive) {
  Harness h;
  TestKey key = h.key("kidjwk-key", 3);
  Account account = h.bootstrap(key.jwk);
  const std::string endpoint = h.url("/new-order");
  const Json payload = orderPayloadFor("mutex.test");

  {
    Json header = makeProtectedHeader("ES256", endpoint, h.mintNonce());
    header.set("kid", Json(account.url));
    header.set("jwk", key.jwk);  // both present
    std::string compact = jwsCompact(header, payload.dump(), key, h.crypto);
    HttpResponse response = h.gw->process(postRequest(endpoint, compact));
    CHECK_EQ(static_cast<int>(response.errorCode),
             static_cast<int>(Err::KidJwkConflict));
  }
  {
    Json header = Json::object();  // neither kid nor jwk
    header.set("alg", Json("ES256"));
    header.set("url", Json(endpoint));
    header.set("nonce", Json(h.mintNonce()));
    std::string compact = jwsCompact(header, payload.dump(), key, h.crypto);
    HttpResponse response = h.gw->process(postRequest(endpoint, compact));
    CHECK_EQ(static_cast<int>(response.errorCode),
             static_cast<int>(Err::MissingKeyIdentifier));
  }
}

ACME_TEST(jws_jwk_header_only_allowed_at_new_account) {
  Harness h;
  TestKey key = h.key("jwk-route-key", 4);
  const std::string endpoint = h.url("/new-order");
  Json header = makeProtectedHeader("ES256", endpoint, h.mintNonce());
  header.set("jwk", key.jwk);
  std::string compact = jwsCompact(header, orderPayloadFor("jwkroute.test").dump(),
                                  key, h.crypto);
  HttpResponse response = h.gw->process(postRequest(endpoint, compact));
  CHECK_EQ(static_cast<int>(response.errorCode),
           static_cast<int>(Err::KeyIdentifierForbidden));
}

ACME_TEST(jws_malformed_compact_and_empty_body) {
  Harness h;
  const std::string endpoint = h.url("/new-order");

  HttpResponse garbage = h.gw->process(postRequest(endpoint, "this-is-not-a-jws"));
  CHECK_EQ(static_cast<int>(garbage.errorCode), static_cast<int>(Err::MalformedJws));

  HttpResponse twoSegments =
      h.gw->process(postRequest(endpoint, "aaa.bbb"));
  CHECK_EQ(static_cast<int>(twoSegments.errorCode),
           static_cast<int>(Err::MalformedJws));

  HttpResponse badAlphabet =
      h.gw->process(postRequest(endpoint, "!!!.cGF5.sig"));
  CHECK_EQ(static_cast<int>(badAlphabet.errorCode),
           static_cast<int>(Err::MalformedJws));

  HttpRequest empty;
  empty.method = "POST";
  empty.url = endpoint;
  empty.body = "";
  HttpResponse emptyBody = h.gw->process(empty);
  CHECK_EQ(static_cast<int>(emptyBody.errorCode), static_cast<int>(Err::EmptyBody));

  // Every rejection still issues a fresh response nonce.
  CHECK(!garbage.replayNonce().empty());
  CHECK(!emptyBody.replayNonce().empty());
}

ACME_TEST(post_as_get_empty_payload_constraint) {
  Harness h;
  TestKey key = h.key("pag-key", 5);
  Account account = h.bootstrap(key.jwk);

  // Action endpoint with an empty payload is rejected.
  HttpResponse emptyAction =
      h.sendPostAsGet(h.url("/new-order"), account.url, key);
  CHECK_EQ(static_cast<int>(emptyAction.errorCode),
           static_cast<int>(Err::PayloadConstraint));

  Order order = h.gw->createOrder(account.url, {"pag.test"}).value();

  // Read endpoint with a non-empty payload is rejected.
  Json nonEmpty = Json::object();
  nonEmpty.set("unexpected", Json(1));
  HttpResponse nonEmptyRead = h.sendKid(order.id, account.url, nonEmpty, key);
  CHECK_EQ(static_cast<int>(nonEmptyRead.errorCode),
           static_cast<int>(Err::PayloadConstraint));

  // Genuine POST-as-GET (empty payload segment) reads the order.
  HttpResponse read = h.sendPostAsGet(order.id, account.url, key);
  CHECK(read.ok());
  CHECK_EQ(read.status, 200);
  auto body = Json::parse(read.body);
  CHECK_OK(body);
  const Json* status = body.value().find("status");
  CHECK(status != nullptr);
  if (status != nullptr) CHECK_STR_EQ(status->asString(), "pending");
}

ACME_TEST(jws_missing_nonce_claim_rejected) {
  Harness h;
  TestKey key = h.key("nonce-claim-key", 6);
  Account account = h.bootstrap(key.jwk);
  Json header = Json::object();
  header.set("alg", Json("ES256"));
  header.set("url", Json(account.url));
  header.set("kid", Json(account.url));
  std::string compact = jwsCompact(header, "", key, h.crypto);
  HttpResponse response = h.gw->process(postRequest(account.url, compact));
  CHECK_EQ(static_cast<int>(response.errorCode), static_cast<int>(Err::NonceMissing));
}

ACME_TEST(jws_bad_signature_and_unknown_kid_rejected) {
  Harness h;
  TestKey good = h.key("good-key", 7);
  Account account = h.bootstrap(good.jwk);
  TestKey attacker = h.key("attacker-key", 8);

  // Signed by a key that is not the account's current key.
  HttpResponse forgedSig = h.sendKid(h.url("/new-order"), account.url,
                                     orderPayloadFor("sig.test"), attacker);
  CHECK_EQ(static_cast<int>(forgedSig.errorCode),
           static_cast<int>(Err::SignatureInvalid));

  // Kid that no account owns.
  HttpResponse unknownKid =
      h.sendKid(h.url("/new-order"), h.url("/acct/999999"),
                orderPayloadFor("kid.test"), good);
  CHECK_EQ(static_cast<int>(unknownKid.errorCode),
           static_cast<int>(Err::UnknownAccount));
}
