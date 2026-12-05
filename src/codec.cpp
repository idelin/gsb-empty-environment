#include "gnap/codec.hpp"

namespace gnap::codec {

namespace {

json::Value scopeToJson(const std::vector<std::string>& scope) {
  json::Value arr = json::Value::array();
  for (const std::string& item : scope) arr.push(json::Value::string(item));
  return arr;
}

std::vector<std::string> scopeFromJson(const json::Value* access) {
  std::vector<std::string> scope;
  if (access == nullptr || !access->isArray()) return scope;
  for (const json::Value& item : access->arrayItems()) {
    if (item.isString()) {
      scope.push_back(item.stringValue());
    } else if (item.isObject()) {
      const json::Value* type = item.find("type");
      std::string rendered = type != nullptr ? type->asString() : "";
      const json::Value* actions = item.find("actions");
      if (actions != nullptr && actions->isArray()) {
        for (const json::Value& action : actions->arrayItems()) {
          rendered += rendered.empty() ? action.asString()
                                       : (":" + action.asString());
        }
      }
      if (!rendered.empty()) scope.push_back(rendered);
    }
  }
  return scope;
}

std::int64_t ttlSeconds(const ContinueCredential& credential) {
  if (credential.expires_at <= credential.issued_at) return 0;
  return credential.expires_at - credential.issued_at;
}

}  // namespace

json::Value grantBodyToJson(const GrantBody& body) {
  json::Value root = json::Value::object();

  json::Value client = json::Value::object();
  json::Value key = json::Value::object();
  key.set("proof", json::Value::string(body.client_key.proof_method));
  if (!body.client_key.key_id.empty()) {
    key.set("kid", json::Value::string(body.client_key.key_id));
  }
  if (!body.client_key.jwk.empty()) {
    std::string parse_error;
    json::Value jwk = json::parseOrNull(body.client_key.jwk, &parse_error);
    if (!jwk.isNull() || body.client_key.jwk == "null") {
      key.set("jwk", std::move(jwk));
    } else {
      key.set("jwk", json::Value::string(body.client_key.jwk));
    }
  }
  client.set("key", std::move(key));
  if (!body.client_instance_id.empty()) {
    client.set("instance_id",
               json::Value::string(body.client_instance_id));
  }
  root.set("client", std::move(client));

  if (!body.tokens.empty()) {
    json::Value token_array = json::Value::array();
    for (const TokenRequest& token : body.tokens) {
      json::Value item = json::Value::object();
      item.set("label", json::Value::string(token.label));
      item.set("access", scopeToJson(token.scope));
      if (token.bearer) {
        item.set("flags", json::Value::array());
        item.find("flags")->push(json::Value::string("bearer"));
      }
      token_array.push(std::move(item));
    }
    root.set("access_token", std::move(token_array));
  }

  if (!body.interaction.uri.empty()) {
    json::Value interact = json::Value::object();
    json::Value start = json::Value::array();
    start.push(json::Value::string("redirect"));
    interact.set("start", std::move(start));
    json::Value finish = json::Value::object();
    finish.set("method",
               json::Value::string(body.interaction.method.empty()
                                       ? "redirect"
                                       : body.interaction.method));
    finish.set("uri", json::Value::string(body.interaction.uri));
    finish.set("nonce", json::Value::string(body.interaction.client_nonce));
    finish.set("hash_method",
               json::Value::string(body.interaction.hash_method.empty()
                                       ? "sha-256"
                                       : body.interaction.hash_method));
    interact.set("finish", std::move(finish));
    root.set("interact", std::move(interact));
  }
  return root;
}

json::Value grantRequestToWireJson(const GrantRequest& request) {
  GrantBody body;
  body.client_key = request.client_key;
  body.tokens = request.tokens;
  body.interaction = request.interaction;
  body.client_instance_id = request.client_instance_id;
  return grantBodyToJson(body);
}

bool parseGrantBody(const std::string& text, GrantBody& out,
                    std::string& error) {
  json::Value root;
  if (!json::Value::parse(text, root, error)) return false;
  if (!root.isObject()) {
    error = "grant body must be a JSON object";
    return false;
  }
  const json::Value* client = root.find("client");
  if (client != nullptr && client->isObject()) {
    const json::Value* key = client->find("key");
    if (key != nullptr && key->isObject()) {
      const json::Value* proof = key->find("proof");
      if (proof != nullptr) out.client_key.proof_method = proof->asString();
      const json::Value* kid = key->find("kid");
      if (kid != nullptr) out.client_key.key_id = kid->asString();
      const json::Value* jwk = key->find("jwk");
      if (jwk != nullptr) {
        if (jwk->isString()) {
          out.client_key.jwk = jwk->stringValue();
        } else {
          out.client_key.jwk = jwk->dump();
        }
      }
    }
    const json::Value* instance = client->find("instance_id");
    if (instance != nullptr) out.client_instance_id = instance->asString();
  }
  const json::Value* access_token = root.find("access_token");
  if (access_token != nullptr) {
    const json::Value* items = nullptr;
    if (access_token->isArray()) {
      items = access_token;
    } else if (access_token->isObject()) {
      items = access_token;  // Single token object form.
    }
    if (items != nullptr) {
      if (items->isArray()) {
        for (const json::Value& item : items->arrayItems()) {
          if (!item.isObject()) continue;
          TokenRequest token;
          const json::Value* label = item.find("label");
          if (label != nullptr) token.label = label->asString();
          token.scope = scopeFromJson(item.find("access"));
          const json::Value* flags = item.find("flags");
          if (flags != nullptr && flags->isArray()) {
            for (const json::Value& flag : flags->arrayItems()) {
              if (flag.asString() == "bearer") token.bearer = true;
            }
          }
          const json::Value* expires = item.find("expires_in");
          if (expires != nullptr) {
            token.expires_in =
                static_cast<std::uint64_t>(expires->intValue(3600));
          }
          out.tokens.push_back(std::move(token));
        }
      } else if (items->isObject()) {
        TokenRequest token;
        const json::Value* label = items->find("label");
        if (label != nullptr) token.label = label->asString();
        token.scope = scopeFromJson(items->find("access"));
        out.tokens.push_back(std::move(token));
      }
    }
  }
  const json::Value* interact = root.find("interact");
  if (interact != nullptr && interact->isObject()) {
    const json::Value* finish = interact->find("finish");
    if (finish != nullptr && finish->isObject()) {
      const json::Value* method = finish->find("method");
      if (method != nullptr) out.interaction.method = method->asString();
      const json::Value* uri = finish->find("uri");
      if (uri != nullptr) out.interaction.uri = uri->asString();
      const json::Value* nonce = finish->find("nonce");
      if (nonce != nullptr) out.interaction.client_nonce = nonce->asString();
      const json::Value* hash_method = finish->find("hash_method");
      if (hash_method != nullptr) {
        out.interaction.hash_method = hash_method->asString();
      }
    }
  }
  return true;
}

json::Value tokenViewToJson(const TokenView& token) {
  json::Value obj = json::Value::object();
  obj.set("value", json::Value::string(token.value));
  if (!token.label.empty()) {
    obj.set("label", json::Value::string(token.label));
  }
  obj.set("access", scopeToJson(token.scope));
  if (!token.flags.empty()) {
    json::Value flags = json::Value::array();
    for (const std::string& flag : token.flags) {
      flags.push(json::Value::string(flag));
    }
    obj.set("flags", std::move(flags));
  }
  if (token.kind == TokenKind::KeyBound && !token.bound_key_id.empty()) {
    json::Value key = json::Value::object();
    key.set("proof", json::Value::string(
                         token.proof_method.empty() ? "jws"
                                                     : token.proof_method));
    key.set("kid", json::Value::string(token.bound_key_id));
    obj.set("key", std::move(key));
  }
  if (!token.manage_uri.empty()) {
    json::Value manage = json::Value::object();
    manage.set("uri", json::Value::string(token.manage_uri));
    manage.set("access_token", json::Value::string(token.manage_handle));
    obj.set("manage", std::move(manage));
  }
  if (token.expires_in > 0) {
    obj.set("expires_in", json::Value::integer(
                              static_cast<std::int64_t>(token.expires_in)));
  }
  return obj;
}

json::Value grantCreatedToJson(const GrantCreated& created) {
  json::Value root = json::Value::object();
  json::Value continue_obj = json::Value::object();
  continue_obj.set("uri",
                   json::Value::string(created.continue_credential.uri));
  continue_obj.set("access_token",
                   json::Value::string(created.continue_credential.token));
  const std::int64_t ttl = ttlSeconds(created.continue_credential);
  if (ttl > 0) continue_obj.set("expires_in", json::Value::integer(ttl));
  root.set("continue", std::move(continue_obj));

  if (created.interaction_enabled) {
    json::Value interact = json::Value::object();
    interact.set("redirect",
                 json::Value::string(created.interact_redirect_uri));
    interact.set("nonce", json::Value::string(created.server_nonce));
    if (created.interaction_expires_in > 0) {
      interact.set("expires_in", json::Value::integer(
                                     static_cast<std::int64_t>(
                                         created.interaction_expires_in)));
    }
    root.set("interact", std::move(interact));
  }
  return root;
}

json::Value continueResponseToJson(const ContinueResponse& response) {
  json::Value root = json::Value::object();
  if (response.state == GrantState::Approved && !response.tokens.empty()) {
    json::Value token_array = json::Value::array();
    for (const TokenView& token : response.tokens) {
      token_array.push(tokenViewToJson(token));
    }
    root.set("access_token", std::move(token_array));
    return root;
  }
  if (response.has_next_continue) {
    json::Value continue_obj = json::Value::object();
    continue_obj.set("uri",
                     json::Value::string(response.next_continue.uri));
    continue_obj.set("access_token",
                     json::Value::string(response.next_continue.token));
    root.set("continue", std::move(continue_obj));
    if (response.wait_seconds > 0) {
      root.set("wait", json::Value::integer(response.wait_seconds));
    }
  }
  return root;
}

json::Value errorBodyToJson(ErrorCode code, const std::string& description) {
  json::Value root = json::Value::object();
  json::Value error = json::Value::object();
  error.set("code", json::Value::string(gnapErrorCode(code)));
  if (!description.empty()) {
    error.set("description", json::Value::string(description));
  }
  root.set("error", std::move(error));
  return root;
}

std::string parseInteractRef(const std::string& body) {
  json::Value root;
  std::string error;
  if (!json::Value::parse(body, root, error) || !root.isObject()) return "";
  const json::Value* ref = root.find("interact_ref");
  return ref != nullptr ? ref->asString() : "";
}

}  // namespace gnap::codec
