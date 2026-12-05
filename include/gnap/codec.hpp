// SPDX-License-Identifier: MIT
//
// JSON wire mapping between the engine's plain C++ types and the RFC 9635
// GNAP request/response documents. The engine itself never depends on JSON;
// the host HTTP layer can use these helpers (or its own serialization).
#pragma once

#include <string>

#include "gnap/errors.hpp"
#include "gnap/json.hpp"
#include "gnap/types.hpp"

namespace gnap::codec {

/// GNAP grant-request body fields (the `grant_endpoint` URL and the key-proof
/// signature are supplied by the HTTP layer / injected verifier, not the body).
struct GrantBody {
  ClientKey client_key;
  std::vector<TokenRequest> tokens;
  InteractionFinish interaction;
  std::string client_instance_id;
};

json::Value grantBodyToJson(const GrantBody& body);

/// Map the body-bearing fields of a GrantRequest to a GNAP JSON document.
json::Value grantRequestToWireJson(const GrantRequest& request);

/// Parse a GNAP grant request JSON body.
bool parseGrantBody(const std::string& text, GrantBody& out,
                    std::string& error);

/// Serialize a createGrant result as a GNAP grant response document
/// (`continue` and optionally `interact`).
json::Value grantCreatedToJson(const GrantCreated& created);

/// Serialize a continueGrant result: token array on approval, or a rotated
/// `continue` + `wait` on a pending poll.
json::Value continueResponseToJson(const ContinueResponse& response);

/// Serialize one issued token as a GNAP access-token object.
json::Value tokenViewToJson(const TokenView& token);

/// GNAP error response body: `{ "error": { "code", "description" } }`.
json::Value errorBodyToJson(ErrorCode code, const std::string& description);

/// Extract `interact_ref` from a continue request body.
std::string parseInteractRef(const std::string& body);

}  // namespace gnap::codec
