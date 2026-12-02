#pragma once

#include <cstddef>

namespace u2f {

// Stable, machine-readable result codes for every rejection path.
// `Error::Ok` (0) is the only success value.
enum class Error {
    Ok = 0,

    // Caller / environment contract violations.
    InvalidArgument = 1,
    CallbackMissing = 2,

    // Raw APDU frame framing.
    TruncatedFrame = 10,
    TrailingBytes = 11,
    BadStatusWord = 12,
    BadReservedByte = 13,
    BadPublicKeyPoint = 14,
    InvalidKeyHandleLength = 15,

    // Hand-written DER delimiter / structure checks.
    DerEncodingError = 20,
    CertificateStructureError = 21,
    SignatureEncodingError = 22,

    // clientData JSON policy.
    JsonParseError = 30,
    ClientDataMissingField = 31,
    ClientDataTypMismatch = 32,
    ChallengeMismatch = 33,
    OriginMismatch = 34,

    // User presence / physical touch.
    UserPresenceNotSet = 40,
    UserPresenceReservedBits = 41,

    // Counter monotonicity / clone detection.
    CounterEqualReplay = 50,
    CounterRollback = 51,

    // ECDSA P-256 callback outcome.
    SignatureVerificationFailed = 60,
};

// Short stable identifier such as "CounterRollback", suitable for logs/metrics.
const char* error_name(Error error) noexcept;

// Human-readable description of the failure class.
const char* error_description(Error error) noexcept;

} // namespace u2f
