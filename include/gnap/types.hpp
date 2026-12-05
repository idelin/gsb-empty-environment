// SPDX-License-Identifier: MIT
//
// Core GNAP domain types for the RFC 9635 protocol core. These are plain
// C++17 value types: the engine is driven by them (not by JSON), while
// gnap/codec.hpp provides the wire mapping.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "gnap/errors.hpp"

namespace gnap {

/// Lifecycle state of an authorization grant. The four states are the strict
/// state machine enforced by GnapAuthorizationServer:
///
///   Processing -> Pending   (redirect interaction opened)
///   Processing -> Approved  (no interaction, request approved immediately)
///   Pending    -> Approved   (interaction callback validated + continue)
///   Any active -> Finalized (grant closed / revoked; terminal)
///
/// Finalized is terminal: every continuation, token exchange and management
/// call against the grant is rejected.
enum class GrantState : std::uint8_t {
  Processing = 0,
  Pending = 1,
  Approved = 2,
  Finalized = 3
};

const char* toString(GrantState state);

/// Strict legal-transition table for grant states.
bool canTransition(GrantState from, GrantState to);

/// How a named access token is constrained.
enum class TokenKind : std::uint8_t {
  KeyBound = 0,  // Sender-constrained: bound to the client's verified key proof
  Bearer = 1     // Carries the `bearer` flag; possession of the value suffices
};

const char* toString(TokenKind kind);

/// Per-token lifecycle. `Rotated` records that a specific token *value* was
/// superseded; the named token record stays Active with an increased
/// generation. `Revoked` is the precise per-token terminal state.
enum class TokenLifecycle : std::uint8_t { Active = 0, Rotated = 1, Revoked = 2 };

const char* toString(TokenLifecycle lifecycle);

/// Client public-key declaration carried in the initial grant request
/// (`client.key` in RFC 9635). The key material itself is opaque to the core:
/// the embedder's verifier callback understands `jwk`/certificates.
struct ClientKey {
  std::string key_id;           // `kid`
  std::string proof_method;    // e.g. "jws", "httpsig", "mtls", "custom"
  std::string jwk;             // Optional serialized JWK / public material
};

/// Key-proof signature material presented with a request. The canonical
/// `signed_message` is the exact byte string the client signed; `signature`
/// is the signature value in the encoding understood by the injected verifier
/// (e.g. base64url JWS signature bytes).
struct KeyProof {
  std::string key_id;
  std::string proof_method;
  std::string signed_message;
  std::string signature;
  bool present() const {
    return !key_id.empty() && !signature.empty() && !signed_message.empty();
  }
};

/// Context handed to the injected signature-verification callback.
struct KeyProofRequest {
  std::string key_id;
  std::string proof_method;
  std::string message;
  std::string signature;
  std::string jwk;  // Stored public key material for the grant's client key
  std::string context;  // "grant-create" | "continue" | "token-manage" | "token-use"
  std::string grant_id;
};

/// Verdict returned by the embedder-supplied verifier. On success
/// @p key_fingerprint is the canonical binding identity (e.g. SHA-256 of the
/// JWK); if empty the engine derives one from key id/proof/JWK.
struct KeyProofVerdict {
  bool valid = false;
  std::string key_fingerprint;
  std::string detail;
};

/// Signature verification callback injection point. The AS core never links a
/// crypto library for asymmetric signatures: the host wires JWS / RFC 9421 /
/// mTLS verification here.
using KeyProofVerifier =
    std::function<KeyProofVerdict(const KeyProofRequest&)>;

/// Redirect interaction finish descriptor (`interact.finish`).
struct InteractionFinish {
  std::string method = "redirect";
  std::string uri;             // Client callback/finish URI
  std::string client_nonce;    // Client random nonce (hash component #1)
  std::string hash_method = "sha-256";  // Only "sha-256" is implemented
};

/// One named access-token request inside a grant. A grant may carry several.
struct TokenRequest {
  std::string label;                   // Unique name within the grant
  std::vector<std::string> scope;      // Requested access rights
  bool bearer = false;                 // true -> `bearer` flag, no key binding
  std::uint64_t expires_in = 3600;
};

/// Initial grant request consumed by GnapAuthorizationServer::createGrant.
/// @p grant_endpoint is the exact grant endpoint URL the client POSTed to
/// (hash component #4 and the audience for proof messages).
struct GrantRequest {
  std::string grant_endpoint;
  ClientKey client_key;
  KeyProof key_proof;
  std::vector<TokenRequest> tokens;
  InteractionFinish interaction;  // Empty `uri` means no redirect interaction
  std::string client_instance_id;
};

/// A single-use rotation credential (`continue.access_token` + `continue.uri`).
struct ContinueCredential {
  std::string token;
  std::string uri;
  std::uint64_t generation = 1;
  std::int64_t issued_at = 0;
  std::int64_t expires_at = 0;
  bool consumed = false;
};

/// Independent per-token management handle (`access_token` inside `manage`).
struct ManageCredential {
  std::string uri;     // Stable per-token management endpoint
  std::string handle;  // Independent secret capability for rotate/revoke
  std::uint64_t generation = 1;
  bool revoked = false;
};

/// Issued named access token with its binding, flags and manage handle.
struct IssuedToken {
  std::string label;
  std::vector<std::string> scope;
  TokenKind kind = TokenKind::KeyBound;
  std::vector<std::string> flags;  // e.g. ["bearer"]

  std::string value;                 // Current access token secret
  std::uint64_t value_generation = 1;  // Bumped on every independent rotation

  std::string bound_key_fingerprint;  // Empty for bearer tokens
  std::string bound_key_id;
  std::string proof_method;

  ManageCredential manage;

  std::int64_t issued_at = 0;
  std::int64_t expires_at = 0;
  std::uint64_t expires_in = 0;
  TokenLifecycle lifecycle = TokenLifecycle::Active;
  std::int64_t revoked_at = 0;
  std::string revoke_reason;
};

/// Security anomaly record appended whenever an attack / protocol violation is
/// rejected.
struct Anomaly {
  std::int64_t at_unix = 0;
  std::string grant_id;
  std::string code;
  std::string detail;
};

/// Public, copyable view of an issued token (returned by the engine).
struct TokenView {
  std::string grant_id;
  std::string label;
  std::vector<std::string> scope;
  TokenKind kind = TokenKind::KeyBound;
  std::vector<std::string> flags;
  std::string value;
  std::uint64_t value_generation = 1;
  std::string bound_key_fingerprint;
  std::string bound_key_id;
  std::string proof_method;
  std::string manage_uri;
  std::string manage_handle;
  std::int64_t expires_at = 0;
  std::uint64_t expires_in = 0;
  TokenLifecycle lifecycle = TokenLifecycle::Active;
};

/// Response to createGrant.
struct GrantCreated {
  std::string grant_id;
  GrantState state = GrantState::Processing;

  ContinueCredential continue_credential;  // Current (first-generation) token

  bool interaction_enabled = false;
  std::string interact_redirect_uri;  // AS user-facing interaction page
  std::string server_nonce;           // AS interaction random (hash #2)
  std::string interact_ref;           // Interaction reference (hash #3)
  std::int64_t interaction_expires_at = 0;
  std::uint64_t interaction_expires_in = 0;
};

/// Request to the continue endpoint.
struct ContinueRequest {
  std::string endpoint_url;       // Must match the issued continue.uri
  std::string continue_token;    // Current continue.access_token
  std::string interact_ref;       // Present after a redirect callback
  KeyProof key_proof;             // Client key proof for this continuation
};

/// Response to continueGrant.
struct ContinueResponse {
  std::string grant_id;
  GrantState state = GrantState::Processing;
  int wait_seconds = 0;  // Non-zero for a pending poll (GNAP `wait`)

  bool rotated = false;  // True when the presented token was consumed/rotated
  ContinueCredential next_continue;  // New credential when negotiation continues
  bool has_next_continue = false;

  std::vector<TokenView> tokens;  // Populated when state becomes Approved
};

/// Result of the AS-side interaction completion (resource owner decision).
/// Carries the exact redirect the AS sends to the client finish URI.
struct InteractionCallback {
  std::string grant_id;
  std::string interact_ref;
  std::string client_nonce;
  std::string server_nonce;
  std::string grant_endpoint;
  std::string hash;  // base64url SHA-256 interaction hash
  std::string callback_url;  // finish URI + ?interact_ref=&hash=
  std::string interaction_redirect_uri;
  bool approved = false;
};

/// Token management request (rotate / revoke) against a per-token manage URI.
struct ManageRequest {
  std::string endpoint_url;     // Must match TokenView.manage_uri
  std::string manage_handle;    // Independent manage.access_token
  KeyProof key_proof;           // Required for key-bound tokens
};

/// Injectable clock / randomness so tests are deterministic.
using RandomBytesFn = std::function<void(std::uint8_t*, std::size_t)>;
using NowFn = std::function<std::int64_t()>;

struct ServerOptions {
  std::string issuer_base_url = "https://as.example.com";
  std::uint64_t continue_ttl_seconds = 600;
  std::uint64_t interaction_ttl_seconds = 300;
  std::uint64_t token_ttl_seconds = 3600;
  int poll_wait_seconds = 5;
  RandomBytesFn random_bytes;  // Defaults to OS CSPRNG
  NowFn now;                   // Defaults to time(nullptr)
};

}  // namespace gnap
