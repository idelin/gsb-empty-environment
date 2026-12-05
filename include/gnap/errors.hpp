// SPDX-License-Identifier: MIT
#pragma once

#include <string>
#include <utility>

namespace gnap {

/// Stable, machine-readable failure codes for the GNAP core engine.
enum class ErrorCode {
  Ok = 0,
  InvalidRequest,          // Malformed or semantically incomplete request
  UnsupportedHashMethod,   // Client requested an interaction hash we cannot do
  KeyProofMissing,         // No key proof material supplied
  KeyProofInvalid,         // Injected verifier rejected the signature
  KeyMismatch,             // Presented key does not match the grant/token binding
  UnknownGrant,            // Grant id does not exist
  UnknownContinueToken,    // Continue token value is not known
  ContinueTokenReplayed,   // A consumed (rotated) continue token was presented
  ContinueTokenCrossGrant, // Continue token belongs to a different grant instance
  ContinueTokenExpired,
  ContinueEndpointMismatch,// Request target URL differs from issued continue URI
  InteractionNotStarted,
  InteractionExpired,
  InteractionNotCompleted, // User interaction has not finished yet
  InteractionDenied,       // Resource owner denied the interaction
  InteractionHashMismatch, // Callback hash did not validate (constant-time)
  InteractRefMismatch,     // interact_ref does not match the session
  InvalidStateTransition,  // State machine transition is not allowed
  GrantFinalized,          // Grant reached the terminal Finalized state
  GrantRevoked,            // Grant was explicitly revoked
  UnknownToken,            // Access token / manage handle not known
  TokenRotated,            // Old access token value used after rotation
  TokenRevoked,            // Token was precisely revoked
  TokenExpired,            // Access token past its expires_at
  ManageHandleInvalid,     // Manage handle missing/unknown/revoked
  ManageEndpointMismatch,  // Manage request target URL differs from manage URI
  InternalError
};

const char* errorCodeName(ErrorCode code);

/// Maps an internal code to the GNAP RFC 9635 error `code` string used in
/// JSON error bodies (best-effort protocol mapping).
const char* gnapErrorCode(ErrorCode code);

/// Operation status. @p anomaly is true when the rejection must be recorded in
/// the server's security anomaly log (replay, cross-instance mixing, hash
/// forgery, key mismatch, revoked-credential use, ...).
struct Status {
  ErrorCode code = ErrorCode::Ok;
  std::string message;
  bool anomaly = false;

  bool ok() const { return code == ErrorCode::Ok; }

  static Status success() { return Status{}; }
  static Status failure(ErrorCode c, std::string msg = {},
                        bool flag_anomaly = false) {
    return Status{c, std::move(msg), flag_anomaly};
  }
};

/// Result carrier: either a value or a non-OK status.
template <typename T>
struct Result {
  Status status;
  T value{};

  bool ok() const { return status.ok(); }
  explicit operator bool() const { return ok(); }

  const T& operator*() const& { return value; }
  T& operator*() & { return value; }
  const T* operator->() const { return &value; }
  T* operator->() { return &value; }
};

/// Stable anomaly codes written to the security audit log.
namespace anomaly {
constexpr const char* kInvalidKeyProof = "invalid_key_proof";
constexpr const char* kKeyMismatch = "key_mismatch";
constexpr const char* kContinueUnknown = "continue_token_unknown";
constexpr const char* kContinueReplay = "continue_token_replay";
constexpr const char* kContinueCrossGrant = "continue_token_cross_grant";
constexpr const char* kContinueEndpointMismatch = "continue_endpoint_mismatch";
constexpr const char* kContinueExpired = "continue_token_expired";
constexpr const char* kInteractionHashForgery = "interaction_hash_forgery";
constexpr const char* kInteractRefTamper = "interact_ref_tamper";
constexpr const char* kInteractionExpired = "interaction_expired";
constexpr const char* kInteractionDenied = "interaction_denied";
constexpr const char* kGrantFinalizedUse = "grant_finalized_use";
constexpr const char* kTokenUnknownUse = "token_unknown_use";
constexpr const char* kTokenRotatedUse = "token_rotated_use";
constexpr const char* kTokenRevokedUse = "token_revoked_use";
constexpr const char* kTokenRotateRevoked = "token_rotate_after_revoke";
constexpr const char* kManageHandleInvalid = "manage_handle_invalid";
constexpr const char* kManageEndpointMismatch = "manage_endpoint_mismatch";
constexpr const char* kManageAfterFinalize = "manage_after_grant_finalized";
}  // namespace anomaly

}  // namespace gnap
