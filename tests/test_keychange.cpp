#include "test_util.hpp"

using namespace acme;
using namespace acme_test;

namespace {

enum class KcTamper {
  None,
  OuterSig,
  InnerSig,
  InnerAccount,
  OldKeyMutated,
  InnerUrl
};

void flipFirstSegmentChar(std::string& segment) {
  if (segment.empty()) return;
  segment[0] = (segment[0] == 'A') ? 'B' : 'A';
}

// Builds the RFC 8555 7.3.5 nested keyChange request body. The outer JWS is
// signed by `oldKey` (the current account key); the inner flattened JWS is
// self-signed by `newKey` and carries {account, oldKey}. Tamper modes mutate
// one layer while re-signing everything the test keys legitimately control,
// isolating each security check.
std::string buildKeyChangeBody(
    TestCrypto& crypto, const std::string& url, const std::string& accountUrl,
    const TestKey& oldKey, const TestKey& newKey, const std::string& outerNonce,
    KcTamper tamper, const TestKey* outerSignerOverride = nullptr,
    const TestKey* oldKeyClaimOverride = nullptr) {
  std::string innerUrl =
      (tamper == KcTamper::InnerUrl) ? (url + "-evil") : url;

  Json innerProtected = Json::object();
  innerProtected.set("alg", Json("ES256"));
  innerProtected.set("jwk", newKey.jwk);
  innerProtected.set("url", Json(innerUrl));

  Json claims = Json::object();
  claims.set("account",
             Json(tamper == KcTamper::InnerAccount ? accountUrl + "/tampered"
                                                   : accountUrl));
  Json oldKeyJwk = oldKey.jwk;
  if (tamper == KcTamper::OldKeyMutated) {
    oldKeyJwk = oldKey.jwk;
    oldKeyJwk.set("x", Json("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"));
  } else if (oldKeyClaimOverride != nullptr) {
    oldKeyJwk = oldKeyClaimOverride->jwk;
  }
  claims.set("oldKey", oldKeyJwk);

  std::string innerProtectedSegment = b64(innerProtected.dump());
  std::string innerPayloadSegment = b64(claims.dump());
  std::string innerSigningInput = innerProtectedSegment + "." + innerPayloadSegment;
  std::string innerSignatureSegment =
      acme::encodeBase64Url(crypto.signMac(newKey, innerSigningInput));
  if (tamper == KcTamper::InnerSig) flipFirstSegmentChar(innerSignatureSegment);

  Json innerFlattened = Json::object();
  innerFlattened.set("protected", Json(innerProtectedSegment));
  innerFlattened.set("payload", Json(innerPayloadSegment));
  innerFlattened.set("signature", Json(innerSignatureSegment));

  Json outerProtected = Json::object();
  outerProtected.set("alg", Json("ES256"));
  outerProtected.set("kid", Json(accountUrl));
  outerProtected.set("nonce", Json(outerNonce));
  outerProtected.set("url", Json(url));

  std::string outerProtectedSegment = b64(outerProtected.dump());
  std::string outerPayloadSegment = b64(innerFlattened.dump());
  std::string outerSigningInput = outerProtectedSegment + "." + outerPayloadSegment;
  const TestKey& outerSigner =
      outerSignerOverride != nullptr ? *outerSignerOverride : oldKey;
  std::string outerSignatureSegment =
      acme::encodeBase64Url(crypto.signMac(outerSigner, outerSigningInput));
  if (tamper == KcTamper::OuterSig) flipFirstSegmentChar(outerSignatureSegment);

  return outerProtectedSegment + "." + outerPayloadSegment + "." +
         outerSignatureSegment;
}

HttpResponse sendKeyChange(Harness& h, const Account& account,
                           const TestKey& oldKey, const TestKey& newKey,
                           KcTamper tamper = KcTamper::None,
                           const std::string& explicitNonce = {},
                           const TestKey* outerSignerOverride = nullptr,
                           const TestKey* oldKeyClaimOverride = nullptr) {
  const std::string url = h.url("/key-change");
  std::string nonce = explicitNonce.empty() ? h.mintNonce() : explicitNonce;
  std::string body =
      buildKeyChangeBody(h.crypto, url, account.url, oldKey, newKey, nonce,
                         tamper, outerSignerOverride, oldKeyClaimOverride);
  return h.gw->process(postRequest(url, body));
}

Json orderPayload(const std::string& domain) {
  Json payload = Json::object();
  Json ids = Json::array();
  Json id = Json::object();
  id.set("type", Json("dns"));
  id.set("value", Json(domain));
  ids.push(id);
  payload.set("identifiers", ids);
  return payload;
}

void assertOldKeyStillAuthorizes(Harness& h, const Account& account,
                                 const TestKey& oldKey) {
  HttpResponse response =
      h.sendKid(h.url("/new-order"), account.url, orderPayload("oldkey-still.test"),
                oldKey);
  CHECK(response.ok());
  if (!response.ok()) {
    std::printf("    old key unexpectedly rejected: %s\n",
                response.errorDetail.c_str());
  }
}

}  // namespace

ACME_TEST(keychange_happy_path_commits_new_key_atomically) {
  Harness h;
  TestKey oldKey = h.key("old-account-key", 11);
  TestKey newKey = h.key("new-account-key", 12);
  Account account = h.bootstrap(oldKey.jwk);
  const std::string oldThumb = account.thumbprint;

  HttpResponse response = sendKeyChange(h, account, oldKey, newKey);
  CHECK(response.ok());
  CHECK_EQ(response.status, 200);
  if (!response.ok()) {
    std::printf("    keyChange failed code=%d detail=%s\n",
                static_cast<int>(response.errorCode), response.errorDetail.c_str());
  }
  CHECK(!response.replayNonce().empty());

  Account rotated = h.gw->getAccount(account.url).value();
  CHECK_EQ(rotated.keyVersion, 2u);
  CHECK_STR_EQ(rotated.thumbprint, rfc7638Thumb(newKey.jwk));
  CHECK(rotated.thumbprint != oldThumb);

  // The new key now authorizes requests; the old key does not.
  HttpResponse withNew =
      h.sendKid(h.url("/new-order"), account.url, orderPayload("newkey.test"), newKey);
  CHECK(withNew.ok());
  HttpResponse withOld =
      h.sendKid(h.url("/new-order"), account.url, orderPayload("oldkey.test"), oldKey);
  CHECK_EQ(static_cast<int>(withOld.errorCode), static_cast<int>(Err::SignatureInvalid));
}

ACME_TEST(keychange_outer_signature_tamper_leaves_account_untouched) {
  Harness h;
  TestKey oldKey = h.key("old-outer-tamper", 21);
  TestKey newKey = h.key("new-outer-tamper", 22);
  Account account = h.bootstrap(oldKey.jwk);

  HttpResponse response =
      sendKeyChange(h, account, oldKey, newKey, KcTamper::OuterSig);
  CHECK_EQ(static_cast<int>(response.errorCode),
           static_cast<int>(Err::SignatureInvalid));

  Account current = h.gw->getAccount(account.url).value();
  CHECK_EQ(current.keyVersion, 1u);
  CHECK_STR_EQ(current.thumbprint, account.thumbprint);
  assertOldKeyStillAuthorizes(h, current, oldKey);
}

ACME_TEST(keychange_inner_signature_tamper_rejected) {
  Harness h;
  TestKey oldKey = h.key("old-inner-sig", 31);
  TestKey newKey = h.key("new-inner-sig", 32);
  Account account = h.bootstrap(oldKey.jwk);

  HttpResponse response =
      sendKeyChange(h, account, oldKey, newKey, KcTamper::InnerSig);
  CHECK_EQ(static_cast<int>(response.errorCode),
           static_cast<int>(Err::InnerSignatureInvalid));

  Account current = h.gw->getAccount(account.url).value();
  CHECK_EQ(current.keyVersion, 1u);
  CHECK_STR_EQ(current.thumbprint, account.thumbprint);
  assertOldKeyStillAuthorizes(h, current, oldKey);
}

ACME_TEST(keychange_account_claim_tamper_rejected) {
  Harness h;
  TestKey oldKey = h.key("old-acct-claim", 41);
  TestKey newKey = h.key("new-acct-claim", 42);
  Account account = h.bootstrap(oldKey.jwk);

  HttpResponse response =
      sendKeyChange(h, account, oldKey, newKey, KcTamper::InnerAccount);
  CHECK_EQ(static_cast<int>(response.errorCode),
           static_cast<int>(Err::KeyChangeAccountMismatch));

  Account current = h.gw->getAccount(account.url).value();
  CHECK_EQ(current.keyVersion, 1u);
  CHECK_STR_EQ(current.thumbprint, account.thumbprint);
  assertOldKeyStillAuthorizes(h, current, oldKey);
}

ACME_TEST(keychange_oldkey_fingerprint_mismatch_rejected) {
  Harness h;
  TestKey oldKey = h.key("old-fp", 51);
  TestKey newKey = h.key("new-fp", 52);
  TestKey stranger = h.key("stranger-fp", 53);
  Account account = h.bootstrap(oldKey.jwk);

  // oldKey JWK with a mutated field (re-signed inner by the new key).
  HttpResponse mutated =
      sendKeyChange(h, account, oldKey, newKey, KcTamper::OldKeyMutated);
  CHECK_EQ(static_cast<int>(mutated.errorCode),
           static_cast<int>(Err::OldKeyFingerprintMismatch));

  // A completely different key presented as oldKey.
  HttpResponse strangerOld =
      sendKeyChange(h, account, oldKey, newKey, KcTamper::None, {},
                    nullptr, &stranger);
  CHECK_EQ(static_cast<int>(strangerOld.errorCode),
           static_cast<int>(Err::OldKeyFingerprintMismatch));

  Account current = h.gw->getAccount(account.url).value();
  CHECK_EQ(current.keyVersion, 1u);
  CHECK_STR_EQ(current.thumbprint, account.thumbprint);
}

ACME_TEST(keychange_inner_url_mismatch_rejected) {
  Harness h;
  TestKey oldKey = h.key("old-inner-url", 61);
  TestKey newKey = h.key("new-inner-url", 62);
  Account account = h.bootstrap(oldKey.jwk);

  HttpResponse response =
      sendKeyChange(h, account, oldKey, newKey, KcTamper::InnerUrl);
  CHECK_EQ(static_cast<int>(response.errorCode), static_cast<int>(Err::UrlMismatch));

  Account current = h.gw->getAccount(account.url).value();
  CHECK_EQ(current.keyVersion, 1u);
  CHECK_STR_EQ(current.thumbprint, account.thumbprint);
}

ACME_TEST(keychange_outer_signed_by_wrong_key_rejected) {
  Harness h;
  TestKey oldKey = h.key("old-wrong-outer", 71);
  TestKey newKey = h.key("new-wrong-outer", 72);
  TestKey attacker = h.key("attacker-outer", 73);
  Account account = h.bootstrap(oldKey.jwk);

  HttpResponse response =
      sendKeyChange(h, account, oldKey, newKey, KcTamper::None, {}, &attacker);
  CHECK_EQ(static_cast<int>(response.errorCode),
           static_cast<int>(Err::SignatureInvalid));

  Account current = h.gw->getAccount(account.url).value();
  CHECK_EQ(current.keyVersion, 1u);
  CHECK_STR_EQ(current.thumbprint, account.thumbprint);
}

ACME_TEST(keychange_replay_of_same_request_blocked_by_nonce) {
  Harness h;
  TestKey oldKey = h.key("old-replay", 81);
  TestKey newKey = h.key("new-replay", 82);
  Account account = h.bootstrap(oldKey.jwk);
  const std::string url = h.url("/key-change");
  const std::string nonce = h.mintNonce();
  std::string body = buildKeyChangeBody(h.crypto, url, account.url, oldKey,
                                        newKey, nonce, KcTamper::None);

  HttpResponse first = h.gw->process(postRequest(url, body));
  CHECK(first.ok());
  HttpResponse second = h.gw->process(postRequest(url, body));
  CHECK_EQ(static_cast<int>(second.errorCode), static_cast<int>(Err::NonceReplay));

  Account current = h.gw->getAccount(account.url).value();
  CHECK_EQ(current.keyVersion, 2u);  // exactly one commit
  CHECK_STR_EQ(current.thumbprint, rfc7638Thumb(newKey.jwk));
}

ACME_TEST(keychange_after_rotation_old_key_cannot_roll_back) {
  Harness h;
  TestKey oldKey = h.key("old-rollback", 91);
  TestKey newKey = h.key("new-rollback", 92);
  TestKey successor = h.key("successor-rollback", 93);
  Account account = h.bootstrap(oldKey.jwk);

  HttpResponse rotated = sendKeyChange(h, account, oldKey, newKey);
  CHECK(rotated.ok());
  Account after = h.gw->getAccount(account.url).value();
  CHECK_EQ(after.keyVersion, 2u);

  // A new keyChange whose OUTER layer is still signed by the rolled-back old
  // key must fail outer verification against the current (new) key.
  HttpResponse rollbackAttempt =
      sendKeyChange(h, after, oldKey, successor);
  CHECK_EQ(static_cast<int>(rollbackAttempt.errorCode),
           static_cast<int>(Err::SignatureInvalid));

  // Plain authenticated requests with the old key are rejected too.
  HttpResponse oldRequest =
      h.sendKid(h.url("/new-order"), after.url, orderPayload("rollback.test"), oldKey);
  CHECK_EQ(static_cast<int>(oldRequest.errorCode),
           static_cast<int>(Err::SignatureInvalid));

  // The committed new key remains the sole active key (no split-brain).
  Account finalAccount = h.gw->getAccount(after.url).value();
  CHECK_EQ(finalAccount.keyVersion, 2u);
  CHECK_STR_EQ(finalAccount.thumbprint, rfc7638Thumb(newKey.jwk));

  HttpResponse newRequest =
      h.sendKid(h.url("/new-order"), after.url, orderPayload("current.test"), newKey);
  CHECK(newRequest.ok());
}
