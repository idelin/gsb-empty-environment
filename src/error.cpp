#include "gsb/auth/error.hpp"

namespace gsb::auth {

const char* authErrorName(AuthError error) {
  switch (error) {
    case AuthError::Ok: return "Ok";
    case AuthError::InvalidConfig: return "InvalidConfig";
    case AuthError::MalformedFrame: return "MalformedFrame";
    case AuthError::UnsupportedVersion: return "UnsupportedVersion";
    case AuthError::InvalidStage: return "InvalidStage";
    case AuthError::UnexpectedStage: return "UnexpectedStage";
    case AuthError::DirectionMismatch: return "DirectionMismatch";
    case AuthError::IdentityMismatch: return "IdentityMismatch";
    case AuthError::ChallengeMismatch: return "ChallengeMismatch";
    case AuthError::TimestampExpired: return "TimestampExpired";
    case AuthError::TimestampFuture: return "TimestampFuture";
    case AuthError::DuplicateNonce: return "DuplicateNonce";
    case AuthError::ReflectionDetected: return "ReflectionDetected";
    case AuthError::CryptoFailure: return "CryptoFailure";
    case AuthError::KeyConfirmationFailed: return "KeyConfirmationFailed";
    case AuthError::InvalidState: return "InvalidState";
    case AuthError::InvalidNonce: return "InvalidNonce";
    case AuthError::FrameTooLarge: return "FrameTooLarge";
    case AuthError::RngFailure: return "RngFailure";
    case AuthError::DecodeFailed: return "DecodeFailed";
  }
  return "UnknownError";
}

std::string authErrorString(AuthError error) {
  return std::string(authErrorName(error));
}

}  // namespace gsb::auth
