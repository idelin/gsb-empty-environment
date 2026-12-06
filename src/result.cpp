#include "gpon/result.hpp"

namespace gponsec {

const char* errorName(GponError code) {
    switch (code) {
        case GponError::Ok: return "Ok";
        case GponError::InvalidArgument: return "InvalidArgument";
        case GponError::CrcMismatch: return "CrcMismatch";
        case GponError::MalformedMessage: return "MalformedMessage";
        case GponError::UnknownMessageType: return "UnknownMessageType";
        case GponError::WrongDirection: return "WrongDirection";
        case GponError::UnauthorizedPort: return "UnauthorizedPort";
        case GponError::PortNotProvisioned: return "PortNotProvisioned";
        case GponError::EncryptionDisabled: return "EncryptionDisabled";
        case GponError::NoActiveKey: return "NoActiveKey";
        case GponError::KeyStateError: return "KeyStateError";
        case GponError::FragmentIncomplete: return "FragmentIncomplete";
        case GponError::FragmentConflict: return "FragmentConflict";
        case GponError::SwitchTimeInPast: return "SwitchTimeInPast";
        case GponError::SwitchTimeConflict: return "SwitchTimeConflict";
        case GponError::ReplayDetected: return "ReplayDetected";
        case GponError::CounterStale: return "CounterStale";
        case GponError::CounterWrapAnomaly: return "CounterWrapAnomaly";
        case GponError::CounterJumpTooLarge: return "CounterJumpTooLarge";
        case GponError::KeyMismatch: return "KeyMismatch";
        case GponError::RngFailure: return "RngFailure";
        case GponError::InternalError: return "InternalError";
    }
    return "Unknown";
}

std::string errorDescription(GponError code) {
    switch (code) {
        case GponError::Ok: return "no error";
        case GponError::InvalidArgument: return "invalid argument";
        case GponError::CrcMismatch: return "PLOAM CRC-8 check failed";
        case GponError::MalformedMessage: return "malformed PLOAM message";
        case GponError::UnknownMessageType: return "unknown PLOAM message type";
        case GponError::WrongDirection: return "PLOAM message direction mismatch";
        case GponError::UnauthorizedPort: return "GEM port is not authorized on this link";
        case GponError::PortNotProvisioned: return "GEM port has no provisioned security policy";
        case GponError::EncryptionDisabled: return "encryption is disabled for this GEM port";
        case GponError::NoActiveKey: return "no active data encryption key";
        case GponError::KeyStateError: return "key activation state machine rejected the event";
        case GponError::FragmentIncomplete: return "encryption key fragments are incomplete";
        case GponError::FragmentConflict: return "conflicting key fragments for the same key index";
        case GponError::SwitchTimeInPast: return "key switching superframe is not in the future";
        case GponError::SwitchTimeConflict: return "conflicting key switching time for the same key index";
        case GponError::ReplayDetected: return "replayed superframe counter or frame";
        case GponError::CounterStale: return "superframe counter went backwards outside a wrap window";
        case GponError::CounterWrapAnomaly: return "illegal superframe counter wrap";
        case GponError::CounterJumpTooLarge: return "superframe counter forward jump exceeds policy";
        case GponError::KeyMismatch: return "decryption key/counter synchronization mismatch";
        case GponError::RngFailure: return "key generation entropy source failure";
        case GponError::InternalError: return "internal engine error";
    }
    return "unknown error";
}

} // namespace gponsec
