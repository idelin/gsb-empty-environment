#pragma once

#include <stdexcept>
#include <string>

namespace nfcsec {

// Stable error codes surfaced by the NFC-SEC stack. The unit tests and
// embedders can branch on these instead of matching on message text.
enum class ErrorCode {
    Ok = 0,
    MalformedPdu,         // Truncated frame, bad length or trailing bytes
    BadSep,               // Unknown SEP SVC/MSG encoding
    BadPid,               // PID is unsupported or disagrees with negotiation
    DowngradeDetected,    // Peer tried to negotiate PID 0x00 plaintext passthrough
    InvalidState,         // PDU/operation not allowed in the current state
    KeyExchangeFailed,    // Injected ECDH callback failed or returned bad material
    KeyConfirmFailed,     // VFY tag mismatch, reflection or transcript divergence
    AuthenticationFailed, // AES-128-GCM tag verification failed
    SequenceReplay,       // Sequence number is old, rolled back or out of order
    SequenceWrap,         // 32-bit sequence space exhausted (wrap blocked)
    SessionTerminated,    // Operation on/after TER or on a failed session
    CryptoError,          // Invalid key/IV/tag length or crypto primitive failure
    InvalidArgument       // Bad caller-supplied configuration
};

const char* error_code_name(ErrorCode code) noexcept;

class NfcSecError : public std::runtime_error {
public:
    NfcSecError(ErrorCode code, const std::string& message)
        : std::runtime_error(message), code_(code) {}

    NfcSecError(ErrorCode code, const char* message)
        : std::runtime_error(message), code_(code) {}

    ErrorCode code() const noexcept { return code_; }

private:
    ErrorCode code_;
};

[[noreturn]] inline void fail(ErrorCode code, const std::string& message) {
    throw NfcSecError(code, message);
}

[[noreturn]] inline void fail(ErrorCode code, const char* message) {
    throw NfcSecError(code, message);
}

}  // namespace nfcsec
