#pragma once

#include <cstdint>
#include <string>
#include <utility>

namespace gsb::auth {

// Unified error codes for the authentication library. The library never uses
// exceptions for protocol failures; every rejected frame maps to one of these.
enum class AuthError : std::uint32_t {
  Ok = 0,
  InvalidConfig = 1,        // bad peer configuration (empty/oversized ids, key)
  MalformedFrame = 2,       // truncation, bad magic/length/TLV/padding
  UnsupportedVersion = 3,   // protocol version mismatch
  InvalidStage = 4,         // unknown stage value on the wire
  UnexpectedStage = 5,      // stage does not match the state-machine phase
  DirectionMismatch = 6,    // direction label does not match the exchange
  IdentityMismatch = 7,     // sender/target entity id does not match config
  ChallengeMismatch = 8,    // echoed bilateral nonce does not match session
  TimestampExpired = 9,     // frame older than the accepted TTL window
  TimestampFuture = 10,     // frame timestamp too far in the future
  DuplicateNonce = 11,      // replayed/duplicate random challenge
  ReflectionDetected = 12,  // a frame echoes a block this peer itself sent
  CryptoFailure = 13,       // AES-GCM authentication/decryption failure
  KeyConfirmationFailed = 14, // key-confirmation tag mismatch -> rollback
  InvalidState = 15,        // operation not allowed in current peer state
  InvalidNonce = 16,        // nonce is zero or otherwise invalid
  FrameTooLarge = 17,       // frame exceeds the embedded size policy
  RngFailure = 18,          // entropy source failed
  DecodeFailed = 19         // generic decoder failure
};

const char* authErrorName(AuthError error);
std::string authErrorString(AuthError error);

// Minimal Result type used by every public operation that produces bytes or a
// decoded object. `Ok` results construct from the success value; failures
// construct from an AuthError.
template <typename T>
class Result {
public:
  Result(T value) : has_value_(true), value_(std::move(value)), error_(AuthError::Ok) {}
  Result(AuthError error) : has_value_(false), value_(), error_(error) {}

  bool ok() const noexcept { return has_value_; }
  explicit operator bool() const noexcept { return has_value_; }

  AuthError error() const noexcept { return error_; }
  const T& value() const { return value_; }
  T& value() { return value_; }
  T take() { return std::move(value_); }

private:
  bool has_value_;
  T value_;
  AuthError error_;
};

}  // namespace gsb::auth
