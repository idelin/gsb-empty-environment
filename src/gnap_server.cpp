#include "gnap/gnap_server.hpp"

#include <algorithm>
#include <chrono>
#include <mutex>
#include <set>
#include <stdexcept>
#include <unordered_map>
#include <utility>

#include "gnap/interaction.hpp"
#include "gnap/sha256.hpp"

namespace gnap {

namespace {

std::int64_t systemNowSeconds() {
  return std::chrono::duration_cast<std::chrono::seconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

void systemRandomBytes(std::uint8_t* out, std::size_t len) {
  secureRandomBytes(out, len);
}

std::string defaultFingerprint(const ClientKey& key) {
  return "fp-" + sha256Hex(key.key_id + "|" + key.proof_method + "|" + key.jwk);
}

struct ContinueIndexEntry {
  std::string grant_id;
  std::uint64_t generation = 1;
  bool consumed = false;
  std::string uri;
  std::int64_t expires_at = 0;
};

struct TokenIndexEntry {
  std::string grant_id;
  std::string label;
  bool current = true;
  TokenLifecycle lifecycle = TokenLifecycle::Active;
  std::string manage_handle;
};

struct ManageIndexEntry {
  std::string grant_id;
  std::string label;
  bool revoked = false;
};

struct GrantSession {
  std::string grant_id;
  GrantState state = GrantState::Processing;
  std::string grant_endpoint;
  ClientKey client_key;
  std::string bound_fingerprint;
  std::string bound_key_id;
  std::string proof_method;
  std::vector<TokenRequest> requested_tokens;

  std::vector<ContinueCredential> continue_chain;
  std::uint64_t current_generation = 1;

  bool interaction_enabled = false;
  InteractionFinish finish;
  std::string server_nonce;
  std::string interact_ref;
  std::string interact_redirect_uri;
  std::string interaction_hash;
  std::int64_t interaction_expires_at = 0;
  bool interaction_completed = false;
  bool interaction_approved = false;
  std::string interaction_decision;

  std::vector<IssuedToken> tokens;

  std::int64_t created_at = 0;
  std::int64_t updated_at = 0;
  std::int64_t approved_at = 0;
  std::string close_reason;
};

TokenView makeTokenView(const GrantSession& session, const IssuedToken& token) {
  TokenView view;
  view.grant_id = session.grant_id;
  view.label = token.label;
  view.scope = token.scope;
  view.kind = token.kind;
  view.flags = token.flags;
  view.value = token.value;
  view.value_generation = token.value_generation;
  view.bound_key_fingerprint = token.bound_key_fingerprint;
  view.bound_key_id = token.bound_key_id;
  view.proof_method = token.proof_method;
  view.manage_uri = token.manage.uri;
  view.manage_handle = token.manage.handle;
  view.expires_at = token.expires_at;
  view.expires_in = token.expires_in;
  view.lifecycle = token.lifecycle;
  return view;
}

IssuedToken* findToken(GrantSession& session, const std::string& label) {
  for (auto& token : session.tokens) {
    if (token.label == label) return &token;
  }
  return nullptr;
}

}  // namespace

struct GnapAuthorizationServer::Impl {
  KeyProofVerifier verifier;
  ServerOptions options;
  mutable std::mutex mutex;

  std::unordered_map<std::string, std::unique_ptr<GrantSession>> grants;
  std::unordered_map<std::string, ContinueIndexEntry> continue_index;
  std::unordered_map<std::string, TokenIndexEntry> token_index;
  std::unordered_map<std::string, ManageIndexEntry> manage_index;
  std::unordered_map<std::string, std::string> continue_endpoint_index;
  std::unordered_map<std::string, std::pair<std::string, std::string>>
      manage_endpoint_index;
  std::vector<Anomaly> anomalies_log;

  Impl(KeyProofVerifier v, ServerOptions opts)
      : verifier(std::move(v)), options(std::move(opts)) {
    if (!options.random_bytes) options.random_bytes = systemRandomBytes;
    if (!options.now) options.now = systemNowSeconds;
  }

  std::string randomTokenValue(std::size_t nbytes) {
    std::vector<std::uint8_t> bytes(nbytes);
    options.random_bytes(bytes.data(), bytes.size());
    return base64UrlEncode(bytes.data(), bytes.size(), false);
  }

  std::int64_t now() const { return options.now(); }

  void flagAnomaly(const std::string& grant_id, const std::string& code,
                   const std::string& detail) {
    anomalies_log.push_back(Anomaly{now(), grant_id, code, detail});
  }

  KeyProofVerdict invokeVerifier(const GrantSession& session,
                                 const KeyProof& proof,
                                 const std::string& context) {
    KeyProofRequest request;
    request.key_id = proof.key_id;
    request.proof_method = proof.proof_method;
    request.message = proof.signed_message;
    request.signature = proof.signature;
    request.jwk = session.client_key.jwk;
    request.context = context;
    request.grant_id = session.grant_id;
    if (!verifier) {
      return KeyProofVerdict{false, "", "no key-proof verifier installed"};
    }
    return verifier(request);
  }

  /// Verify a client key proof against the grant's bound fingerprint.
  Status checkGrantKeyBinding(const GrantSession& session,
                              const KeyProof& proof,
                              const std::string& context) {
    if (!proof.present()) {
      flagAnomaly(session.grant_id, anomaly::kInvalidKeyProof,
                  "missing key proof on " + context);
      return Status::failure(ErrorCode::KeyProofMissing,
                             "client key proof is required", true);
    }
    if (!session.proof_method.empty() && !proof.proof_method.empty() &&
        proof.proof_method != session.proof_method) {
      flagAnomaly(session.grant_id, anomaly::kKeyMismatch,
                  "proof method changed: " + proof.proof_method);
      return Status::failure(ErrorCode::KeyMismatch,
                             "key proof method does not match the grant binding",
                             true);
    }
    const KeyProofVerdict verdict = invokeVerifier(session, proof, context);
    if (!verdict.valid) {
      flagAnomaly(session.grant_id, anomaly::kInvalidKeyProof,
                  "verifier rejected " + context + " proof: " + verdict.detail);
      return Status::failure(ErrorCode::KeyProofInvalid,
                             "key proof signature verification failed: " +
                                 verdict.detail,
                             true);
    }
    const std::string fingerprint = verdict.key_fingerprint.empty()
                                        ? defaultFingerprint(session.client_key)
                                        : verdict.key_fingerprint;
    if (proof.key_id != session.bound_key_id ||
        !constantTimeEquals(fingerprint, session.bound_fingerprint)) {
      flagAnomaly(session.grant_id, anomaly::kKeyMismatch,
                  "presented key " + proof.key_id + " (" + fingerprint +
                      ") does not match bound key " + session.bound_key_id +
                      " (" + session.bound_fingerprint + ")");
      return Status::failure(ErrorCode::KeyMismatch,
                             "presented key does not match the key bound to "
                             "this grant/token",
                             true);
    }
    return Status::success();
  }

  /// Verify a key proof against a specific key-bound token.
  Status checkTokenKeyBinding(const GrantSession& session,
                              const IssuedToken& token,
                              const KeyProof& proof,
                              const std::string& context) {
    if (token.kind != TokenKind::KeyBound) return Status::success();
    if (!proof.present()) {
      flagAnomaly(session.grant_id, anomaly::kInvalidKeyProof,
                  "missing key proof for key-bound token " + token.label);
      return Status::failure(ErrorCode::KeyProofMissing,
                             "key-bound token requires a key proof", true);
    }
    const KeyProofVerdict verdict = invokeVerifier(session, proof, context);
    if (!verdict.valid) {
      flagAnomaly(session.grant_id, anomaly::kInvalidKeyProof,
                  "verifier rejected token " + token.label + " proof: " +
                      verdict.detail);
      return Status::failure(ErrorCode::KeyProofInvalid,
                             "key proof signature verification failed", true);
    }
    const std::string fingerprint =
        verdict.key_fingerprint.empty() ? token.bound_key_fingerprint
                                        : verdict.key_fingerprint;
    if (proof.key_id != token.bound_key_id ||
        !constantTimeEquals(fingerprint, token.bound_key_fingerprint)) {
      flagAnomaly(session.grant_id, anomaly::kKeyMismatch,
                  "key mismatch on token " + token.label + ": presented " +
                      proof.key_id + " vs bound " + token.bound_key_id);
      return Status::failure(ErrorCode::KeyMismatch,
                             "presented key does not match the key bound to "
                             "token '" + token.label + "'",
                             true);
    }
    return Status::success();
  }

  void revokeAllTokens(GrantSession& session) {
    const std::int64_t ts = now();
    for (auto& token : session.tokens) {
      if (token.lifecycle != TokenLifecycle::Revoked) {
        token.lifecycle = TokenLifecycle::Revoked;
        token.revoked_at = ts;
        if (token.revoke_reason.empty()) {
          token.revoke_reason = "grant finalized";
        }
      }
      auto value_it = token_index.find(token.value);
      if (value_it != token_index.end()) {
        value_it->second.current = false;
        value_it->second.lifecycle = TokenLifecycle::Revoked;
      }
      token.manage.revoked = true;
      auto manage_it = manage_index.find(token.manage.handle);
      if (manage_it != manage_index.end()) manage_it->second.revoked = true;
    }
  }

  InteractionCallback buildCallback(const GrantSession& session) const {
    InteractionCallback cb;
    cb.grant_id = session.grant_id;
    cb.interact_ref = session.interact_ref;
    cb.client_nonce = session.finish.client_nonce;
    cb.server_nonce = session.server_nonce;
    cb.grant_endpoint = session.grant_endpoint;
    cb.hash = session.interaction_hash;
    cb.approved = session.interaction_approved;
    cb.interaction_redirect_uri = session.interact_redirect_uri;
    if (session.interaction_approved) {
      cb.callback_url = buildInteractionCallbackUrl(
          session.finish.uri, session.interact_ref, session.interaction_hash);
    }
    return cb;
  }
};

std::string proofMessage(const std::vector<std::string>& parts) {
  std::string out;
  for (std::size_t i = 0; i < parts.size(); ++i) {
    if (i) out.push_back('\n');
    out += parts[i];
  }
  return out;
}

GnapAuthorizationServer::GnapAuthorizationServer(KeyProofVerifier verifier,
                                                 ServerOptions options)
    : impl_(std::make_unique<Impl>(std::move(verifier), std::move(options))) {}

GnapAuthorizationServer::~GnapAuthorizationServer() = default;

const ServerOptions& GnapAuthorizationServer::options() const {
  return impl_->options;
}

std::string GnapAuthorizationServer::fingerprintClientKey(
    const ClientKey& key) const {
  return defaultFingerprint(key);
}

Result<GrantCreated> GnapAuthorizationServer::createGrant(
    const GrantRequest& request) {
  Impl& im = *impl_;
  std::lock_guard<std::mutex> lock(im.mutex);

  if (request.grant_endpoint.empty()) {
    return Result<GrantCreated>{
        Status::failure(ErrorCode::InvalidRequest,
                        "grant_endpoint (the POST URL) is required"),
        {}};
  }
  if (request.client_key.key_id.empty() ||
      request.client_key.proof_method.empty()) {
    return Result<GrantCreated>{
        Status::failure(ErrorCode::InvalidRequest,
                        "client.key.key_id and client.key.proof are required"),
        {}};
  }
  if (!request.key_proof.present()) {
    im.flagAnomaly("", anomaly::kInvalidKeyProof,
                   "grant creation without key proof material");
    return Result<GrantCreated>{
        Status::failure(ErrorCode::KeyProofMissing,
                        "grant request must bind a client key proof", true),
        {}};
  }
  if (!supportedInteractionHashMethod(request.interaction.hash_method)) {
    return Result<GrantCreated>{
        Status::failure(ErrorCode::UnsupportedHashMethod,
                        "unsupported interaction hash method: " +
                            request.interaction.hash_method),
        {}};
  }
  if (request.tokens.empty()) {
    return Result<GrantCreated>{
        Status::failure(ErrorCode::InvalidRequest,
                        "at least one named access token is required"),
        {}};
  }
  std::set<std::string> labels;
  for (const TokenRequest& token : request.tokens) {
    if (token.label.empty()) {
      return Result<GrantCreated>{
          Status::failure(ErrorCode::InvalidRequest,
                          "every access token requires a non-empty label"),
          {}};
    }
    if (!labels.insert(token.label).second) {
      return Result<GrantCreated>{
          Status::failure(ErrorCode::InvalidRequest,
                          "duplicate token label: " + token.label),
          {}};
    }
  }
  if (!request.interaction.uri.empty()) {
    if (request.interaction.method != "redirect" &&
        !request.interaction.method.empty()) {
      return Result<GrantCreated>{
          Status::failure(ErrorCode::InvalidRequest,
                          "only the redirect interaction finish method is "
                          "supported by this core"),
          {}};
    }
    if (request.interaction.client_nonce.empty()) {
      return Result<GrantCreated>{
          Status::failure(ErrorCode::InvalidRequest,
                          "interact.finish.nonce (client random) is required "
                          "for redirect interaction"),
          {}};
    }
  }
  if (!im.verifier) {
    return Result<GrantCreated>{
        Status::failure(ErrorCode::InternalError,
                        "no key-proof verifier callback installed"),
        {}};
  }

  // Verify the client key proof before any state is created. A failed proof
  // is an anomaly and leaves no grant instance behind.
  KeyProofRequest proof_request;
  proof_request.key_id = request.key_proof.key_id;
  proof_request.proof_method = request.key_proof.proof_method;
  proof_request.message = request.key_proof.signed_message;
  proof_request.signature = request.key_proof.signature;
  proof_request.jwk = request.client_key.jwk;
  proof_request.context = "grant-create";
  KeyProofVerdict verdict = im.verifier(proof_request);
  if (!verdict.valid) {
    im.flagAnomaly("", anomaly::kInvalidKeyProof,
                   "grant-create proof rejected for key " +
                       request.client_key.key_id + ": " + verdict.detail);
    return Result<GrantCreated>{
        Status::failure(ErrorCode::KeyProofInvalid,
                        "client key proof verification failed: " +
                            verdict.detail,
                        true),
        {}};
  }
  const std::string bound_fingerprint =
      verdict.key_fingerprint.empty()
          ? defaultFingerprint(request.client_key)
          : verdict.key_fingerprint;

  auto session = std::make_unique<GrantSession>();
  session->grant_id = "grt_" + im.randomTokenValue(12);
  session->state = GrantState::Processing;
  session->grant_endpoint = request.grant_endpoint;
  session->client_key = request.client_key;
  session->bound_fingerprint = bound_fingerprint;
  session->bound_key_id = request.client_key.key_id;
  session->proof_method = request.client_key.proof_method;
  session->requested_tokens = request.tokens;
  session->created_at = im.now();
  session->updated_at = session->created_at;

  ContinueCredential first;
  first.token = im.randomTokenValue(24);
  first.uri = im.options.issuer_base_url + "/continue/" + session->grant_id;
  first.generation = 1;
  first.issued_at = session->created_at;
  first.expires_at = session->created_at +
                     static_cast<std::int64_t>(
                         im.options.continue_ttl_seconds);
  session->continue_chain.push_back(first);
  session->current_generation = 1;
  im.continue_index.emplace(
      first.token,
      ContinueIndexEntry{session->grant_id, 1, false, first.uri,
                         first.expires_at});
  im.continue_endpoint_index.emplace(first.uri, session->grant_id);

  GrantCreated created;
  created.grant_id = session->grant_id;
  created.state = GrantState::Processing;
  created.continue_credential = first;

  if (!request.interaction.uri.empty()) {
    session->interaction_enabled = true;
    session->finish = request.interaction;
    if (session->finish.hash_method.empty()) {
      session->finish.hash_method = "sha-256";
    }
    session->server_nonce = im.randomTokenValue(16);
    session->interact_ref = im.randomTokenValue(16);
    session->interact_redirect_uri = im.options.issuer_base_url +
                                      "/interact/" + session->interact_ref;
    session->interaction_expires_at =
        session->created_at +
        static_cast<std::int64_t>(im.options.interaction_ttl_seconds);
    session->interaction_hash = computeInteractionHash(
        InteractionHashInput{session->finish.client_nonce,
                             session->server_nonce, session->interact_ref,
                             session->grant_endpoint});
    if (!canTransition(session->state, GrantState::Pending)) {
      return Result<GrantCreated>{
          Status::failure(ErrorCode::InvalidStateTransition,
                          "cannot open interaction from current state"),
          {}};
    }
    session->state = GrantState::Pending;
    created.state = GrantState::Pending;
    created.interaction_enabled = true;
    created.interact_redirect_uri = session->interact_redirect_uri;
    created.server_nonce = session->server_nonce;
    created.interact_ref = session->interact_ref;
    created.interaction_expires_at = session->interaction_expires_at;
    created.interaction_expires_in = im.options.interaction_ttl_seconds;
  }

  const std::string grant_id = session->grant_id;
  im.grants.emplace(grant_id, std::move(session));
  return Result<GrantCreated>{Status::success(), std::move(created)};
}

Result<ContinueResponse> GnapAuthorizationServer::continueGrant(
    const ContinueRequest& request) {
  Impl& im = *impl_;
  std::lock_guard<std::mutex> lock(im.mutex);

  if (request.endpoint_url.empty() || request.continue_token.empty()) {
    return Result<ContinueResponse>{
        Status::failure(ErrorCode::InvalidRequest,
                        "endpoint_url and continue_token are required"),
        {}};
  }

  auto token_it = im.continue_index.find(request.continue_token);
  if (token_it == im.continue_index.end()) {
    im.flagAnomaly("", anomaly::kContinueUnknown,
                   "continue token presented at " + request.endpoint_url +
                       " is not known");
    return Result<ContinueResponse>{
        Status::failure(ErrorCode::UnknownContinueToken,
                        "unknown continue access token", true),
        {}};
  }
  const std::string grant_id = token_it->second.grant_id;
  auto grant_it = im.grants.find(grant_id);
  if (grant_it == im.grants.end()) {
    return Result<ContinueResponse>{
        Status::failure(ErrorCode::InternalError, "grant session missing"), {}};
  }
  GrantSession& session = *grant_it->second;

  // Endpoint routing: the continue URI is per grant instance. A token used at
  // another instance's endpoint is cross-instance mixing.
  auto endpoint_it = im.continue_endpoint_index.find(request.endpoint_url);
  if (endpoint_it == im.continue_endpoint_index.end()) {
    im.flagAnomaly(grant_id, anomaly::kContinueEndpointMismatch,
                   "continue request to unregistered endpoint " +
                       request.endpoint_url);
    return Result<ContinueResponse>{
        Status::failure(ErrorCode::ContinueEndpointMismatch,
                        "continue endpoint URL does not match the issued "
                        "continue.uri",
                        true),
        {}};
  }
  if (endpoint_it->second != grant_id) {
    im.flagAnomaly(
        grant_id, anomaly::kContinueCrossGrant,
        "continue token of grant " + grant_id + " (generation " +
            std::to_string(token_it->second.generation) +
            ") used at endpoint of grant " + endpoint_it->second);
    return Result<ContinueResponse>{
        Status::failure(ErrorCode::ContinueTokenCrossGrant,
                        "continue token belongs to a different grant instance",
                        true),
        {}};
  }

  if (session.state == GrantState::Finalized) {
    im.flagAnomaly(grant_id, anomaly::kGrantFinalizedUse,
                   "continue request against finalized grant");
    return Result<ContinueResponse>{
        Status::failure(ErrorCode::GrantFinalized,
                        "grant " + grant_id + " is finalized", true),
        {}};
  }

  // Single-use rotation: any token whose generation was already consumed is a
  // replay, including tokens from older rotations.
  if (token_it->second.consumed) {
    im.flagAnomaly(grant_id, anomaly::kContinueReplay,
                   "replayed consumed continue token generation " +
                       std::to_string(token_it->second.generation));
    return Result<ContinueResponse>{
        Status::failure(ErrorCode::ContinueTokenReplayed,
                        "continue token has already been consumed; use the "
                        "rotated token",
                        true),
        {}};
  }
  if (token_it->second.expires_at != 0 &&
      im.now() > token_it->second.expires_at) {
    im.flagAnomaly(grant_id, anomaly::kContinueExpired,
                   "continue token generation " +
                       std::to_string(token_it->second.generation) +
                       " expired");
    return Result<ContinueResponse>{
        Status::failure(ErrorCode::ContinueTokenExpired,
                        "continue token expired", true),
        {}};
  }

  // The continuation must carry a key proof matching the grant binding.
  Status key_status = im.checkGrantKeyBinding(session, request.key_proof,
                                              "continue");
  if (!key_status.ok()) {
    return Result<ContinueResponse>{key_status, {}};
  }

  bool approve_now = false;
  int wait_seconds = 0;
  if (session.interaction_enabled) {
    if (!request.interact_ref.empty()) {
      if (request.interact_ref != session.interact_ref) {
        im.flagAnomaly(grant_id, anomaly::kInteractRefTamper,
                       "presented interact_ref " + request.interact_ref +
                           " does not match session " + session.interact_ref);
        return Result<ContinueResponse>{
            Status::failure(ErrorCode::InteractRefMismatch,
                            "interact_ref does not match the interaction "
                            "bound to this grant",
                            true),
            {}};
      }
      if (!session.interaction_completed) {
        return Result<ContinueResponse>{
            Status::failure(ErrorCode::InteractionNotCompleted,
                            "interaction has not been completed yet"),
            {}};
      }
      if (im.now() > session.interaction_expires_at) {
        im.flagAnomaly(grant_id, anomaly::kInteractionExpired,
                       "interaction window expired before continue");
        return Result<ContinueResponse>{
            Status::failure(ErrorCode::InteractionExpired,
                            "interaction expired", true),
            {}};
      }
      if (!session.interaction_approved) {
        session.state = GrantState::Finalized;
        session.close_reason = "interaction denied: " +
                                session.interaction_decision;
        im.revokeAllTokens(session);
        return Result<ContinueResponse>{
            Status::failure(ErrorCode::InteractionDenied,
                            "resource owner denied the interaction"),
            {}};
      }
      approve_now = true;
    } else {
      // GNAP continue-during-pending poll: answer with `wait` and rotate the
      // credential per the single-use rotation contract.
      wait_seconds = im.options.poll_wait_seconds;
    }
  } else {
    approve_now = true;
  }

  const std::int64_t ts = im.now();

  // Consume the presented token everywhere it is indexed.
  token_it->second.consumed = true;
  for (ContinueCredential& credential : session.continue_chain) {
    if (credential.token == request.continue_token) credential.consumed = true;
  }

  ContinueResponse response;
  response.grant_id = grant_id;
  response.rotated = true;

  if (approve_now) {
    // Final continuation: the negotiation completes and tokens are issued.
    // The newly generated credential is immediately closed as well: the
    // continue channel has served its purpose and management goes through the
    // per-token manage handles.
    if (!canTransition(session.state, GrantState::Approved)) {
      return Result<ContinueResponse>{
          Status::failure(ErrorCode::InvalidStateTransition,
                          std::string("cannot approve grant in state ") +
                              toString(session.state)),
          {}};
    }
    session.state = GrantState::Approved;
    session.approved_at = ts;

    for (const TokenRequest& token_request : session.requested_tokens) {
      IssuedToken token;
      token.label = token_request.label;
      token.scope = token_request.scope;
      token.kind = token_request.bearer ? TokenKind::Bearer
                                         : TokenKind::KeyBound;
      if (token.kind == TokenKind::Bearer) {
        token.flags = {"bearer"};
      }
      token.value = im.randomTokenValue(32);
      token.value_generation = 1;
      if (token.kind == TokenKind::KeyBound) {
        token.bound_key_fingerprint = session.bound_fingerprint;
        token.bound_key_id = session.bound_key_id;
        token.proof_method = session.proof_method;
      }
      token.issued_at = ts;
      token.expires_at =
          ts + static_cast<std::int64_t>(token_request.expires_in);
      token.expires_in = token_request.expires_in;
      token.lifecycle = TokenLifecycle::Active;
      token.manage.uri = im.options.issuer_base_url + "/manage/" + grant_id +
                         "/" + token.label;
      token.manage.handle = im.randomTokenValue(24);
      token.manage.generation = 1;
      token.manage.revoked = false;

      im.token_index.emplace(
          token.value,
          TokenIndexEntry{grant_id, token.label, true,
                          TokenLifecycle::Active, token.manage.handle});
      im.manage_index.emplace(
          token.manage.handle,
          ManageIndexEntry{grant_id, token.label, false});
      im.manage_endpoint_index.emplace(
          token.manage.uri,
          std::make_pair(grant_id, token.label));
      session.tokens.push_back(std::move(token));
    }

    // Close the rotation chain: no live continue credential remains.
    ContinueCredential closing;
    closing.token = im.randomTokenValue(24);
    closing.uri = session.continue_chain.back().uri;
    closing.generation = token_it->second.generation + 1;
    closing.issued_at = ts;
    closing.expires_at = ts;
    closing.consumed = true;
    session.continue_chain.push_back(closing);
    im.continue_index.emplace(
        closing.token,
        ContinueIndexEntry{grant_id, closing.generation, true, closing.uri,
                           ts});

    response.state = GrantState::Approved;
    response.has_next_continue = false;
    response.tokens.reserve(session.tokens.size());
    for (const IssuedToken& token : session.tokens) {
      response.tokens.push_back(makeTokenView(session, token));
    }
  } else {
    // Pending poll: issue the next single-use generation.
    ContinueCredential next;
    next.token = im.randomTokenValue(24);
    next.uri = session.continue_chain.back().uri;
    next.generation = token_it->second.generation + 1;
    next.issued_at = ts;
    next.expires_at =
        ts + static_cast<std::int64_t>(im.options.continue_ttl_seconds);
    session.continue_chain.push_back(next);
    session.current_generation = next.generation;
    im.continue_index.emplace(
        next.token,
        ContinueIndexEntry{grant_id, next.generation, false, next.uri,
                           next.expires_at});
    response.state = GrantState::Pending;
    response.wait_seconds = wait_seconds;
    response.next_continue = next;
    response.has_next_continue = true;
  }

  session.updated_at = ts;
  return Result<ContinueResponse>{Status::success(), std::move(response)};
}

Result<InteractionCallback> GnapAuthorizationServer::completeInteraction(
    const std::string& grant_id, bool approved, const std::string& detail) {
  Impl& im = *impl_;
  std::lock_guard<std::mutex> lock(im.mutex);
  auto grant_it = im.grants.find(grant_id);
  if (grant_it == im.grants.end()) {
    return Result<InteractionCallback>{
        Status::failure(ErrorCode::UnknownGrant,
                        "unknown grant: " + grant_id),
        {}};
  }
  GrantSession& session = *grant_it->second;
  if (!session.interaction_enabled) {
    return Result<InteractionCallback>{
        Status::failure(ErrorCode::InteractionNotStarted,
                        "grant has no redirect interaction"),
        {}};
  }
  if (session.state == GrantState::Finalized) {
    im.flagAnomaly(grant_id, anomaly::kGrantFinalizedUse,
                   "interaction completion on finalized grant");
    return Result<InteractionCallback>{
        Status::failure(ErrorCode::GrantFinalized,
                        "grant is finalized", true),
        {}};
  }
  if (session.interaction_completed) {
    return Result<InteractionCallback>{Status::success(),
                                      im.buildCallback(session)};
  }
  if (im.now() > session.interaction_expires_at) {
    im.flagAnomaly(grant_id, anomaly::kInteractionExpired,
                   "interaction completion after expiry");
    return Result<InteractionCallback>{
        Status::failure(ErrorCode::InteractionExpired,
                        "interaction window expired", true),
        {}};
  }
  session.interaction_completed = true;
  session.interaction_approved = approved;
  session.interaction_decision = detail;
  session.updated_at = im.now();
  if (!approved) {
    session.state = GrantState::Finalized;
    session.close_reason = "interaction denied: " + detail;
    im.revokeAllTokens(session);
  }
  return Result<InteractionCallback>{Status::success(),
                                    im.buildCallback(session)};
}

Result<TokenView> GnapAuthorizationServer::rotateToken(
    const ManageRequest& request) {
  Impl& im = *impl_;
  std::lock_guard<std::mutex> lock(im.mutex);
  if (request.endpoint_url.empty() || request.manage_handle.empty()) {
    return Result<TokenView>{
        Status::failure(ErrorCode::InvalidRequest,
                        "manage endpoint URL and manage handle required"),
        {}};
  }
  auto manage_it = im.manage_index.find(request.manage_handle);
  if (manage_it == im.manage_index.end()) {
    im.flagAnomaly("", anomaly::kManageHandleInvalid,
                   "rotate presented unknown manage handle at " +
                       request.endpoint_url);
    return Result<TokenView>{
        Status::failure(ErrorCode::ManageHandleInvalid,
                        "unknown or revoked manage handle", true),
        {}};
  }
  const std::string grant_id = manage_it->second.grant_id;
  const std::string label = manage_it->second.label;
  auto endpoint_it = im.manage_endpoint_index.find(request.endpoint_url);
  if (endpoint_it == im.manage_endpoint_index.end() ||
      endpoint_it->second.first != grant_id ||
      endpoint_it->second.second != label) {
    im.flagAnomaly(grant_id, anomaly::kManageEndpointMismatch,
                   "manage handle for " + label + " used at mismatched URL " +
                       request.endpoint_url);
    return Result<TokenView>{
        Status::failure(ErrorCode::ManageEndpointMismatch,
                        "manage endpoint does not match the token's manage URI",
                        true),
        {}};
  }
  auto grant_it = im.grants.find(grant_id);
  if (grant_it == im.grants.end()) {
    return Result<TokenView>{
        Status::failure(ErrorCode::UnknownGrant, "grant session missing"), {}};
  }
  GrantSession& session = *grant_it->second;
  IssuedToken* token = findToken(session, label);
  if (token == nullptr) {
    return Result<TokenView>{
        Status::failure(ErrorCode::UnknownToken, "token label not found"), {}};
  }

  if (session.state == GrantState::Finalized) {
    im.flagAnomaly(grant_id, anomaly::kManageAfterFinalize,
                   "rotate requested on token " + label +
                       " of finalized grant");
    return Result<TokenView>{
        Status::failure(ErrorCode::GrantFinalized,
                        "grant is finalized; token management is closed", true),
        {}};
  }
  if (manage_it->second.revoked || token->lifecycle == TokenLifecycle::Revoked ||
      token->manage.revoked) {
    im.flagAnomaly(grant_id, anomaly::kTokenRotateRevoked,
                   "rotate (ticket exchange) attempted on revoked token " +
                       label);
    return Result<TokenView>{
        Status::failure(ErrorCode::TokenRevoked,
                        "token '" + label +
                            "' was revoked and cannot be rotated",
                        true),
        {}};
  }

  Status key_status = im.checkTokenKeyBinding(session, *token,
                                             request.key_proof, "token-manage");
  if (!key_status.ok()) {
    return Result<TokenView>{key_status, {}};
  }

  const std::string previous_value = token->value;
  auto previous_index = im.token_index.find(previous_value);
  if (previous_index != im.token_index.end()) {
    previous_index->second.current = false;
    previous_index->second.lifecycle = TokenLifecycle::Rotated;
  }
  token->value = im.randomTokenValue(32);
  ++token->value_generation;
  im.token_index.emplace(
      token->value,
      TokenIndexEntry{grant_id, label, true, TokenLifecycle::Active,
                      token->manage.handle});
  session.updated_at = im.now();
  return Result<TokenView>{Status::success(), makeTokenView(session, *token)};
}

Result<TokenView> GnapAuthorizationServer::revokeToken(
    const ManageRequest& request) {
  Impl& im = *impl_;
  std::lock_guard<std::mutex> lock(im.mutex);
  if (request.endpoint_url.empty() || request.manage_handle.empty()) {
    return Result<TokenView>{
        Status::failure(ErrorCode::InvalidRequest,
                        "manage endpoint URL and manage handle required"),
        {}};
  }
  auto manage_it = im.manage_index.find(request.manage_handle);
  if (manage_it == im.manage_index.end()) {
    im.flagAnomaly("", anomaly::kManageHandleInvalid,
                   "revoke presented unknown manage handle at " +
                       request.endpoint_url);
    return Result<TokenView>{
        Status::failure(ErrorCode::ManageHandleInvalid,
                        "unknown or revoked manage handle", true),
        {}};
  }
  const std::string grant_id = manage_it->second.grant_id;
  const std::string label = manage_it->second.label;
  auto endpoint_it = im.manage_endpoint_index.find(request.endpoint_url);
  if (endpoint_it == im.manage_endpoint_index.end() ||
      endpoint_it->second.first != grant_id ||
      endpoint_it->second.second != label) {
    im.flagAnomaly(grant_id, anomaly::kManageEndpointMismatch,
                   "revoke manage handle for " + label + " used at mismatched "
                   "URL " + request.endpoint_url);
    return Result<TokenView>{
        Status::failure(ErrorCode::ManageEndpointMismatch,
                        "manage endpoint does not match the token's manage URI",
                        true),
        {}};
  }
  GrantSession& session = *im.grants.at(grant_id);
  IssuedToken* token = findToken(session, label);
  if (token == nullptr) {
    return Result<TokenView>{
        Status::failure(ErrorCode::UnknownToken, "token label not found"), {}};
  }
  if (session.state == GrantState::Finalized &&
      token->lifecycle != TokenLifecycle::Revoked) {
    im.flagAnomaly(grant_id, anomaly::kManageAfterFinalize,
                   "revoke requested on token " + label +
                       " of finalized grant");
    return Result<TokenView>{
        Status::failure(ErrorCode::GrantFinalized,
                        "grant is finalized; token management is closed", true),
        {}};
  }

  Status key_status = im.checkTokenKeyBinding(session, *token,
                                             request.key_proof, "token-manage");
  if (!key_status.ok()) {
    return Result<TokenView>{key_status, {}};
  }

  const std::int64_t ts = im.now();
  token->lifecycle = TokenLifecycle::Revoked;
  token->revoked_at = ts;
  token->revoke_reason = "revoked via manage handle";
  token->manage.revoked = true;
  manage_it->second.revoked = true;
  auto value_it = im.token_index.find(token->value);
  if (value_it != im.token_index.end()) {
    value_it->second.current = false;
    value_it->second.lifecycle = TokenLifecycle::Revoked;
  }
  session.updated_at = ts;
  return Result<TokenView>{Status::success(), makeTokenView(session, *token)};
}

Result<TokenView> GnapAuthorizationServer::authenticateAccessToken(
    const std::string& token_value, const KeyProof& proof) {
  Impl& im = *impl_;
  std::lock_guard<std::mutex> lock(im.mutex);
  if (token_value.empty()) {
    return Result<TokenView>{
        Status::failure(ErrorCode::InvalidRequest, "empty access token"), {}};
  }
  auto value_it = im.token_index.find(token_value);
  if (value_it == im.token_index.end()) {
    im.flagAnomaly("", anomaly::kTokenUnknownUse,
                   "unknown access token presented");
    return Result<TokenView>{
        Status::failure(ErrorCode::UnknownToken, "unknown access token", true),
        {}};
  }
  const std::string grant_id = value_it->second.grant_id;
  const std::string label = value_it->second.label;
  GrantSession& session = *im.grants.at(grant_id);
  IssuedToken* token = findToken(session, label);
  if (token == nullptr) {
    return Result<TokenView>{
        Status::failure(ErrorCode::UnknownToken, "token record missing"), {}};
  }
  if (session.state == GrantState::Finalized) {
    im.flagAnomaly(grant_id, anomaly::kGrantFinalizedUse,
                   "access token used against finalized grant");
    return Result<TokenView>{
        Status::failure(ErrorCode::GrantFinalized,
                        "grant is finalized", true),
        {}};
  }
  if (!value_it->second.current) {
    if (value_it->second.lifecycle == TokenLifecycle::Revoked ||
        token->lifecycle == TokenLifecycle::Revoked) {
      im.flagAnomaly(grant_id, anomaly::kTokenRevokedUse,
                     "revoked access token used: " + label);
      return Result<TokenView>{
          Status::failure(ErrorCode::TokenRevoked,
                          "access token '" + label + "' was revoked", true),
          {}};
    }
    im.flagAnomaly(grant_id, anomaly::kTokenRotatedUse,
                   "rotated (superseded) access token used: " + label);
    return Result<TokenView>{
        Status::failure(ErrorCode::TokenRotated,
                        "access token value was rotated; use the current value",
                        true),
        {}};
  }
  if (token->expires_at != 0 && im.now() > token->expires_at) {
    return Result<TokenView>{
        Status::failure(ErrorCode::TokenExpired, "access token expired"), {}};
  }
  Status key_status = im.checkTokenKeyBinding(session, *token, proof,
                                              "token-use");
  if (!key_status.ok()) {
    return Result<TokenView>{key_status, {}};
  }
  return Result<TokenView>{Status::success(), makeTokenView(session, *token)};
}

Status GnapAuthorizationServer::finalizeGrant(const std::string& grant_id,
                                              const std::string& reason) {
  Impl& im = *impl_;
  std::lock_guard<std::mutex> lock(im.mutex);
  auto grant_it = im.grants.find(grant_id);
  if (grant_it == im.grants.end()) {
    return Status::failure(ErrorCode::UnknownGrant,
                            "unknown grant: " + grant_id);
  }
  GrantSession& session = *grant_it->second;
  if (session.state == GrantState::Finalized) return Status::success();
  session.state = GrantState::Finalized;
  session.close_reason = reason;
  session.updated_at = im.now();
  im.revokeAllTokens(session);
  for (ContinueCredential& credential : session.continue_chain) {
    credential.consumed = true;
    auto index_it = im.continue_index.find(credential.token);
    if (index_it != im.continue_index.end()) index_it->second.consumed = true;
  }
  return Status::success();
}

Status GnapAuthorizationServer::revokeGrant(const std::string& grant_id,
                                           const std::string& reason) {
  return finalizeGrant(grant_id, reason);
}

Result<GrantState> GnapAuthorizationServer::grantState(
    const std::string& grant_id) const {
  const Impl& im = *impl_;
  std::lock_guard<std::mutex> lock(im.mutex);
  auto it = im.grants.find(grant_id);
  if (it == im.grants.end()) {
    return Result<GrantState>{
        Status::failure(ErrorCode::UnknownGrant, "unknown grant: " + grant_id),
        GrantState::Processing};
  }
  return Result<GrantState>{Status::success(), it->second->state};
}

Result<TokenView> GnapAuthorizationServer::tokenView(
    const std::string& grant_id, const std::string& label) const {
  const Impl& im = *impl_;
  std::lock_guard<std::mutex> lock(im.mutex);
  auto grant_it = im.grants.find(grant_id);
  if (grant_it == im.grants.end()) {
    return Result<TokenView>{
        Status::failure(ErrorCode::UnknownGrant, "unknown grant: " + grant_id),
        {}};
  }
  const IssuedToken* token = findToken(*grant_it->second, label);
  if (token == nullptr) {
    return Result<TokenView>{
        Status::failure(ErrorCode::UnknownToken, "unknown token label: " + label),
        {}};
  }
  return Result<TokenView>{Status::success(),
                          makeTokenView(*grant_it->second, *token)};
}

std::vector<Anomaly> GnapAuthorizationServer::anomalies() const {
  const Impl& im = *impl_;
  std::lock_guard<std::mutex> lock(im.mutex);
  return im.anomalies_log;
}

std::size_t GnapAuthorizationServer::anomalyCount() const {
  const Impl& im = *impl_;
  std::lock_guard<std::mutex> lock(im.mutex);
  return im.anomalies_log.size();
}

bool GnapAuthorizationServer::hasAnomaly(const std::string& code) const {
  const Impl& im = *impl_;
  std::lock_guard<std::mutex> lock(im.mutex);
  for (const Anomaly& anomaly : im.anomalies_log) {
    if (anomaly.code == code) return true;
  }
  return false;
}

void GnapAuthorizationServer::clearAnomalies() {
  Impl& im = *impl_;
  std::lock_guard<std::mutex> lock(im.mutex);
  im.anomalies_log.clear();
}

}  // namespace gnap
