#include "ciplus/error.h"

namespace ciplus {

const char* error_name(Error error) noexcept {
  switch (error) {
    case Error::none:
      return "none";
    case Error::invalid_argument:
      return "invalid argument";
    case Error::invalid_config:
      return "invalid configuration";
    case Error::buffer_too_small:
      return "buffer too small";
    case Error::invalid_tag:
      return "invalid APDU tag";
    case Error::invalid_length_encoding:
      return "non-minimal or indefinite length encoding";
    case Error::length_overflow:
      return "length exceeds input";
    case Error::truncated_input:
      return "truncated input";
    case Error::trailing_bytes:
      return "trailing bytes";
    case Error::invalid_datatype_count:
      return "invalid datatype count";
    case Error::too_many_datatypes:
      return "too many datatypes";
    case Error::truncated_datatype:
      return "truncated datatype";
    case Error::invalid_state:
      return "invalid state transition";
    case Error::authentication_failed:
      return "authentication failed";
    case Error::invalid_padding:
      return "invalid ISO/IEC 7816-4 padding";
    case Error::counter_replay:
      return "message counter replay or rollback";
    case Error::counter_exhausted:
      return "message counter exhausted";
    case Error::protocol_downgrade:
      return "protocol version or system-id downgrade";
    case Error::identity_mismatch:
      return "host/CICAM identity mismatch";
    case Error::akh_mismatch:
      return "AKH mismatch";
    case Error::nonce_mismatch:
      return "handshake nonce mismatch";
    case Error::handshake_proof_invalid:
      return "handshake proof invalid";
    case Error::sensitive_plaintext:
      return "sensitive datatype sent in plaintext";
    case Error::invalid_sac_frame:
      return "invalid SAC frame";
    case Error::content_policy_violation:
      return "content-control policy violation";
    case Error::crypto_failure:
      return "cryptographic failure";
    case Error::internal_error:
      return "internal error";
  }
  return "unknown error";
}

}  // namespace ciplus
