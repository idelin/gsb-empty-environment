#include "gnap/types.hpp"

namespace gnap {

const char* toString(GrantState state) {
  switch (state) {
    case GrantState::Processing:
      return "processing";
    case GrantState::Pending:
      return "pending";
    case GrantState::Approved:
      return "approved";
    case GrantState::Finalized:
      return "finalized";
  }
  return "unknown";
}

bool canTransition(GrantState from, GrantState to) {
  if (from == to) return false;
  if (to == GrantState::Finalized) {
    return from == GrantState::Processing || from == GrantState::Pending ||
           from == GrantState::Approved;
  }
  switch (from) {
    case GrantState::Processing:
      return to == GrantState::Pending || to == GrantState::Approved;
    case GrantState::Pending:
      return to == GrantState::Approved;
    case GrantState::Approved:
      return false;  // Only Finalized may follow Approved.
    case GrantState::Finalized:
      return false;  // Terminal.
  }
  return false;
}

const char* toString(TokenKind kind) {
  return kind == TokenKind::KeyBound ? "key-bound" : "bearer";
}

const char* toString(TokenLifecycle lifecycle) {
  switch (lifecycle) {
    case TokenLifecycle::Active:
      return "active";
    case TokenLifecycle::Rotated:
      return "rotated";
    case TokenLifecycle::Revoked:
      return "revoked";
  }
  return "unknown";
}

const char* errorCodeName(ErrorCode code) {
  switch (code) {
    case ErrorCode::Ok:
      return "ok";
    case ErrorCode::InvalidRequest:
      return "invalid_request";
    case ErrorCode::UnsupportedHashMethod:
      return "unsupported_hash_method";
    case ErrorCode::KeyProofMissing:
      return "key_proof_missing";
    case ErrorCode::KeyProofInvalid:
      return "key_proof_invalid";
    case ErrorCode::KeyMismatch:
      return "key_mismatch";
    case ErrorCode::UnknownGrant:
      return "unknown_grant";
    case ErrorCode::UnknownContinueToken:
      return "unknown_continue_token";
    case ErrorCode::ContinueTokenReplayed:
      return "continue_token_replayed";
    case ErrorCode::ContinueTokenCrossGrant:
      return "continue_token_cross_grant";
    case ErrorCode::ContinueTokenExpired:
      return "continue_token_expired";
    case ErrorCode::ContinueEndpointMismatch:
      return "continue_endpoint_mismatch";
    case ErrorCode::InteractionNotStarted:
      return "interaction_not_started";
    case ErrorCode::InteractionExpired:
      return "interaction_expired";
    case ErrorCode::InteractionNotCompleted:
      return "interaction_not_completed";
    case ErrorCode::InteractionDenied:
      return "interaction_denied";
    case ErrorCode::InteractionHashMismatch:
      return "interaction_hash_mismatch";
    case ErrorCode::InteractRefMismatch:
      return "interact_ref_mismatch";
    case ErrorCode::InvalidStateTransition:
      return "invalid_state_transition";
    case ErrorCode::GrantFinalized:
      return "grant_finalized";
    case ErrorCode::GrantRevoked:
      return "grant_revoked";
    case ErrorCode::UnknownToken:
      return "unknown_token";
    case ErrorCode::TokenRotated:
      return "token_rotated";
    case ErrorCode::TokenRevoked:
      return "token_revoked";
    case ErrorCode::TokenExpired:
      return "token_expired";
    case ErrorCode::ManageHandleInvalid:
      return "manage_handle_invalid";
    case ErrorCode::ManageEndpointMismatch:
      return "manage_endpoint_mismatch";
    case ErrorCode::InternalError:
      return "internal_error";
  }
  return "unknown";
}

const char* gnapErrorCode(ErrorCode code) {
  switch (code) {
    case ErrorCode::Ok:
      return "ok";
    case ErrorCode::InvalidRequest:
    case ErrorCode::KeyProofMissing:
      return "invalid_request";
    case ErrorCode::UnsupportedHashMethod:
      return "invalid_request";
    case ErrorCode::KeyProofInvalid:
    case ErrorCode::KeyMismatch:
      return "invalid_key";
    case ErrorCode::UnknownGrant:
      return "unknown_grant";
    case ErrorCode::UnknownContinueToken:
    case ErrorCode::ContinueTokenReplayed:
    case ErrorCode::ContinueTokenCrossGrant:
    case ErrorCode::ContinueTokenExpired:
    case ErrorCode::ContinueEndpointMismatch:
      return "invalid_continue";
    case ErrorCode::InteractionNotStarted:
    case ErrorCode::InteractionExpired:
    case ErrorCode::InteractionNotCompleted:
    case ErrorCode::InteractionDenied:
    case ErrorCode::InteractionHashMismatch:
    case ErrorCode::InteractRefMismatch:
      return "invalid_interact";
    case ErrorCode::InvalidStateTransition:
    case ErrorCode::GrantFinalized:
    case ErrorCode::GrantRevoked:
      return "invalid_request";
    case ErrorCode::UnknownToken:
    case ErrorCode::TokenRotated:
    case ErrorCode::TokenRevoked:
    case ErrorCode::TokenExpired:
      return "invalid_token";
    case ErrorCode::ManageHandleInvalid:
    case ErrorCode::ManageEndpointMismatch:
      return "invalid_token";
    case ErrorCode::InternalError:
      return "internal_error";
  }
  return "invalid_request";
}

}  // namespace gnap
