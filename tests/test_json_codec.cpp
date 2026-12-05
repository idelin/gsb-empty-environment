// SPDX-License-Identifier: MIT
// Wire codec round-trips and GNAP-shaped JSON documents.
#include <string>

#include "gnap/codec.hpp"
#include "gnap/json.hpp"
#include "mini_test.hpp"
#include "test_support.hpp"

using namespace gnap;

GNAP_TEST("json.parser", "parses nested documents and unicode escapes") {
  json::Value root;
  std::string error;
  CHECK(json::Value::parse(
      R"({"a":[1,2.5,true,null,"héllo\u00e9"],"b":{"c":"x"}})", root,
      error));
  CHECK(root.isObject());
  const json::Value* arr = root.find("a");
  CHECK(arr != nullptr && arr->isArray());
  CHECK_EQ(arr->at(0)->intValue(), 1);
  CHECK_EQ(arr->at(1)->numberValue(), 2.5);
  CHECK(arr->at(2)->boolValue());
  CHECK(arr->at(3)->isNull());
  CHECK_EQ(arr->at(4)->stringValue(), std::string("hélloé"));
  CHECK_EQ(root.find("b")->find("c")->stringValue(), std::string("x"));
}

GNAP_TEST("json.parser", "rejects malformed input") {
  json::Value root;
  std::string error;
  CHECK(!json::Value::parse("{\"a\":}", root, error));
  CHECK(!json::Value::parse("[1,2,]", root, error));
  CHECK(!json::Value::parse("not json", root, error));
}

GNAP_TEST("json.serializer", "escapes control characters and quotes") {
  json::Value value = json::Value::string("a\"b\\c\n\t");
  const std::string dumped = value.dump();
  CHECK(dumped.find("\\\"") != std::string::npos);
  CHECK(dumped.find("\\\\") != std::string::npos);
  CHECK(dumped.find("\\n") != std::string::npos);
  CHECK(dumped.find("\\t") != std::string::npos);
  json::Value reparsed;
  std::string error;
  CHECK(json::Value::parse(dumped, reparsed, error));
  CHECK_EQ(reparsed.stringValue(), std::string("a\"b\\c\n\t"));
}

GNAP_TEST("codec.grant_body", "parses a realistic RFC 9635 grant request") {
  const std::string body = R"JSON({
    "client": {
      "key": {
        "proof": "jws",
        "kid": "gnap-rsa-1",
        "jwk": {"kty":"RSA","kid":"gnap-rsa-1","n":"abc","e":"AQAB"}
      },
      "instance_id": "instance-42"
    },
    "access_token": [
      {"label":"payments","access":["payments:read","payments:write"],"expires_in":1200},
      {"label":"metrics","access":["metrics:read"],"flags":["bearer"]}
    ],
    "interact": {
      "start": ["redirect"],
      "finish": {
        "method": "redirect",
        "uri": "https://client.example.net/return/123455",
        "nonce": "LKLTI25DK82FX4T4QFZC",
        "hash_method": "sha-256"
      }
    }
  })JSON";
  codec::GrantBody parsed;
  std::string error;
  CHECK(codec::parseGrantBody(body, parsed, error));
  CHECK_EQ(parsed.client_key.proof_method, std::string("jws"));
  CHECK_EQ(parsed.client_key.key_id, std::string("gnap-rsa-1"));
  CHECK(parsed.client_key.jwk.find("\"kty\":\"RSA\"") != std::string::npos ||
        parsed.client_key.jwk.find("\"kty\": \"RSA\"") != std::string::npos);
  CHECK_EQ(parsed.client_instance_id, std::string("instance-42"));
  CHECK_EQ(parsed.tokens.size(), 2u);
  CHECK_EQ(parsed.tokens[0].label, std::string("payments"));
  CHECK_EQ(parsed.tokens[0].scope.size(), 2u);
  CHECK_EQ(parsed.tokens[0].expires_in, 1200u);
  CHECK(!parsed.tokens[0].bearer);
  CHECK_EQ(parsed.tokens[1].label, std::string("metrics"));
  CHECK(parsed.tokens[1].bearer);
  CHECK_EQ(parsed.interaction.uri,
           std::string("https://client.example.net/return/123455"));
  CHECK_EQ(parsed.interaction.client_nonce,
           std::string("LKLTI25DK82FX4T4QFZC"));
  CHECK_EQ(parsed.interaction.hash_method, std::string("sha-256"));
}

GNAP_TEST("codec.grant_body", "serialized body round-trips") {
  gnap_test_support::HmacKeyVerifier verifier;
  GrantRequest request = gnap_test_support::interactiveRequest(verifier);
  json::Value wire = codec::grantRequestToWireJson(request);
  const std::string text = wire.dump();
  codec::GrantBody parsed;
  std::string error;
  CHECK(codec::parseGrantBody(text, parsed, error));
  CHECK_EQ(parsed.client_key.key_id, request.client_key.key_id);
  CHECK_EQ(parsed.interaction.client_nonce, request.interaction.client_nonce);
  CHECK_EQ(parsed.tokens.size(), request.tokens.size());
  CHECK_EQ(parsed.tokens[2].bearer, true);
}

GNAP_TEST("codec.responses", "grant created and approved responses carry the GNAP fields") {
  gnap_test_support::HmacKeyVerifier verifier;
  gnap_test_support::DeterministicRng rng;
  gnap_test_support::FakeClock clock;
  ServerOptions options = gnap_test_support::testOptions(rng, clock);
  GnapAuthorizationServer server(verifier, options);
  gnap_test_support::HappyPath path = gnap_test_support::runInteractiveHappyPath(
      server, verifier, gnap_test_support::interactiveRequest(verifier));

  json::Value created_json = codec::grantCreatedToJson(path.created);
  CHECK(created_json.find("continue") != nullptr);
  const json::Value* cont = created_json.find("continue");
  CHECK(cont->find("uri") != nullptr);
  CHECK(cont->find("access_token") != nullptr);
  CHECK_EQ(cont->find("access_token")->stringValue(),
           path.created.continue_credential.token);
  const json::Value* interact = created_json.find("interact");
  CHECK(interact != nullptr);
  CHECK(interact->find("redirect") != nullptr);
  CHECK_EQ(interact->find("nonce")->stringValue(), path.created.server_nonce);

  json::Value approved_json = codec::continueResponseToJson(path.approved);
  const json::Value* tokens = approved_json.find("access_token");
  CHECK(tokens != nullptr && tokens->isArray());
  CHECK_EQ(tokens->arrayItems().size(), 3u);
  const json::Value* first = tokens->at(0);
  CHECK(first->find("value") != nullptr);
  CHECK(first->find("label") != nullptr);
  CHECK(first->find("access") != nullptr);
  CHECK(first->find("key") != nullptr);
  CHECK(first->find("manage") != nullptr);
  const json::Value* manage = first->find("manage");
  CHECK(manage->find("uri") != nullptr);
  CHECK(manage->find("access_token") != nullptr);
  // The bearer token carries the flag and no key object.
  const json::Value* bearer = tokens->at(2);
  CHECK(bearer->find("key") == nullptr);
  const json::Value* flags = bearer->find("flags");
  CHECK(flags != nullptr);
  CHECK_EQ(flags->at(0)->stringValue(), std::string("bearer"));
}

GNAP_TEST("codec.errors", "maps internal codes to GNAP error codes") {
  json::Value body = codec::errorBodyToJson(ErrorCode::KeyMismatch, "nope");
  const json::Value* error = body.find("error");
  CHECK(error != nullptr);
  CHECK_EQ(error->find("code")->stringValue(), std::string("invalid_key"));
  CHECK_EQ(codec::errorBodyToJson(ErrorCode::ContinueTokenReplayed, "")
               .find("error")->find("code")->stringValue(),
           std::string("invalid_continue"));
  CHECK_EQ(codec::errorBodyToJson(ErrorCode::InteractionHashMismatch, "")
               .find("error")->find("code")->stringValue(),
           std::string("invalid_interact"));
  CHECK_EQ(codec::errorBodyToJson(ErrorCode::TokenRevoked, "")
               .find("error")->find("code")->stringValue(),
           std::string("invalid_token"));
}

GNAP_TEST("codec.continue_body", "extracts interact_ref from continue JSON") {
  CHECK_EQ(codec::parseInteractRef(R"({"interact_ref":"abc"})"),
           std::string("abc"));
  CHECK(codec::parseInteractRef(R"({})").empty());
  CHECK(codec::parseInteractRef("not json").empty());
}
