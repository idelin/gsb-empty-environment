// SPDX-License-Identifier: MIT
//
// GnapAuthorizationServer: the embeddable RFC 9635 GNAP authorization-server
// protocol core. It owns in-memory grant instances and enforces:
//
//   * client key-proof binding at grant creation via an injected verifier;
//   * single-use, per-generation rotation of continue.access_token with replay
//     and cross-instance mixing rejection + anomaly marking;
//   * RFC 9635 interaction-hash issuance and constant-time client-side
//     verification helpers (gnap/interaction.hpp);
//   * multiple named access tokens per grant (key-bound or bearer) each with
//     an independent manage handle, supporting isolated rotation and precise
//     revocation;
//   * the strict processing/pending/approved/finalized state machine and
//     rejection of post-revocation exchanges and key mismatches.
//
// The core is transport-free: the host HTTP layer maps its requests to the
// structs below and maps returned Status codes to HTTP/GNAP error responses
// (gnap/codec.hpp provides JSON mapping).
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "gnap/errors.hpp"
#include "gnap/types.hpp"

namespace gnap {

class GnapAuthorizationServer {
public:
  /// @param verifier Injected signature-verification callback (must outlive
  ///        any call; stored as a std::function by value).
  /// @param options  Endpoint base URLs, TTLs and optional deterministic
  ///        random/clock sources.
  GnapAuthorizationServer(KeyProofVerifier verifier,
                          ServerOptions options = {});
  ~GnapAuthorizationServer();

  GnapAuthorizationServer(const GnapAuthorizationServer&) = delete;
  GnapAuthorizationServer& operator=(const GnapAuthorizationServer&) = delete;

  /// Create a grant instance: verify the client key proof, allocate the grant
  /// id and the first single-use continue credential, and (when a redirect
  /// finish is requested) open the interaction with server nonce/ref.
  Result<GrantCreated> createGrant(const GrantRequest& request);

  /// Continue a grant. The presented continue token is always consumed and a
  /// new generation issued while negotiation continues. Replayed/foreign
  /// tokens are rejected and recorded as anomalies.
  Result<ContinueResponse> continueGrant(const ContinueRequest& request);

  /// Model the AS interaction endpoint completing the resource-owner
  /// decision. On approval this returns the redirect callback carrying the
  /// RFC 9635 interaction hash for the client finish URI.
  Result<InteractionCallback> completeInteraction(const std::string& grant_id,
                                                  bool approved,
                                                  const std::string& detail = "");

  /// Rotate one named token's access value through its independent manage
  /// handle. Sibling tokens are untouched. Key-bound tokens additionally
  /// require a matching key proof.
  Result<TokenView> rotateToken(const ManageRequest& request);

  /// Precisely revoke one named token via its manage handle. Other tokens in
  /// the same grant keep working.
  Result<TokenView> revokeToken(const ManageRequest& request);

  /// Resource-server-side validation of an presented access token. Enforces
  /// rotation/revocation state and key binding for key-bound tokens.
  Result<TokenView> authenticateAccessToken(const std::string& token_value,
                                            const KeyProof& proof);

  /// Terminal grant close / full revocation: every token and continue
  /// credential under the grant is invalidated. Idempotent.
  Status finalizeGrant(const std::string& grant_id,
                       const std::string& reason = "");
  Status revokeGrant(const std::string& grant_id,
                     const std::string& reason = "revoked by authorization server");

  /// Observation helpers.
  Result<GrantState> grantState(const std::string& grant_id) const;
  /// Copy the current view of one named token (reflects rotations/revocations).
  Result<TokenView> tokenView(const std::string& grant_id,
                              const std::string& label) const;
  std::vector<Anomaly> anomalies() const;
  std::size_t anomalyCount() const;
  bool hasAnomaly(const std::string& code) const;
  void clearAnomalies();

  const ServerOptions& options() const;

  /// Canonical binding fingerprint for a client key when the verifier does
  /// not supply one.
  std::string fingerprintClientKey(const ClientKey& key) const;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

/// Frame canonical proof-message parts with LF separators. Generated protocol
/// tokens are base64url (no LF), so the framing is unambiguous. The embedder's
/// signer and the injected verifier callback share this convention.
std::string proofMessage(const std::vector<std::string>& parts);

}  // namespace gnap
