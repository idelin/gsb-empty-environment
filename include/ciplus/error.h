#pragma once

#include <cstdint>

namespace ciplus {

enum class Error : std::uint8_t {
  none = 0,
  invalid_argument,
  invalid_config,
  buffer_too_small,
  invalid_tag,
  invalid_length_encoding,
  length_overflow,
  truncated_input,
  trailing_bytes,
  invalid_datatype_count,
  too_many_datatypes,
  truncated_datatype,
  invalid_state,
  authentication_failed,
  invalid_padding,
  counter_replay,
  counter_exhausted,
  protocol_downgrade,
  identity_mismatch,
  akh_mismatch,
  nonce_mismatch,
  handshake_proof_invalid,
  sensitive_plaintext,
  invalid_sac_frame,
  content_policy_violation,
  crypto_failure,
  internal_error
};

const char* error_name(Error error) noexcept;

struct Status {
  Error code = Error::none;

  constexpr Status() noexcept = default;
  constexpr explicit Status(Error value) noexcept : code(value) {}

  constexpr explicit operator bool() const noexcept {
    return code == Error::none;
  }

  static constexpr Status ok() noexcept {
    return Status(Error::none);
  }
};

}  // namespace ciplus
