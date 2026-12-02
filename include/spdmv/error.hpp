#pragma once

#include <cstdint>
#include <string>

namespace spdmv {

// Unified error codes for every parse / validation / state-machine failure.
// The codes are stable enough for callers (and the test suite) to branch on.
enum class Error {
    Ok = 0,
    Truncated,              // Message is shorter than the fixed structure requires
    LengthMismatch,         // Declared length / trailing domain does not match
    BadHeader,              // Unknown or inconsistent header field
    ReservedBitsSet,        // A protocol reserved field / bit is non-zero
    UnknownCode,            // RequestResponseCode is not supported by this library
    VersionEmpty,           // VERSION advertised no version entries
    VersionNotIntersection, // Selected version is not in the common intersection
    AlgoZeroSelection,      // Algorithm mask has no bit selected
    AlgoMultiBit,           // Algorithm mask selects more than one bit
    AlgoUnsupported,        // Selected bit is not in the offered/supported set
    CapabilityViolation,    // Capability flags violate the DSP0274 dependency matrix
    MeasurementBlockOverflow,  // DMTFSpecMeasurementValueSize escapes its record
    MeasurementRecordMismatch, // Block walk does not consume the declared record
    SignatureInvalid,       // Injected signature verifier rejected the proof
    MacInvalid,             // Injected MAC verifier rejected verification data
    TranscriptOrder,        // Message appended out of the required transcript order
    PhaseSkip,              // A phase was entered without its predecessor
    ReplayDetected,         // A response for an already completed phase was replayed
    NotAllowedInPhase,      // Action is not legal in the current state-machine phase
    ContextTooLong,         // Context label does not fit the fixed 64-byte frame
    CallbackMissing,        // Required injected crypto callback is absent
    Internal                // Defensive internal error
};

const char* errorName(Error code);

struct Status {
    Error code = Error::Ok;
    std::string message;

    Status() = default;
    Status(Error c, std::string msg) : code(c), message(std::move(msg)) {}

    bool ok() const { return code == Error::Ok; }
    explicit operator bool() const { return ok(); }

    static Status success() { return Status{}; }
    static Status failure(Error c, std::string message) {
        return Status{c, std::move(message)};
    }
};

}  // namespace spdmv
