#include "shim6/error.hpp"

namespace shim6 {

const char* errorName(ProtocolError error) {
    switch (error) {
    case ProtocolError::None: return "None";
    case ProtocolError::TruncatedMessage: return "TruncatedMessage";
    case ProtocolError::InvalidLength: return "InvalidLength";
    case ProtocolError::InvalidHeaderLength: return "InvalidHeaderLength";
    case ProtocolError::BadChecksum: return "BadChecksum";
    case ProtocolError::UnsupportedPFlag: return "UnsupportedPFlag";
    case ProtocolError::UnknownMessageType: return "UnknownMessageType";
    case ProtocolError::BadContextTag: return "BadContextTag";
    case ProtocolError::NonCanonicalOptionLength: return "NonCanonicalOptionLength";
    case ProtocolError::DuplicateOption: return "DuplicateOption";
    case ProtocolError::MissingOption: return "MissingOption";
    case ProtocolError::InvalidLocatorList: return "InvalidLocatorList";
    case ProtocolError::InvalidAddress: return "InvalidAddress";
    case ProtocolError::UnauthorizedLocator: return "UnauthorizedLocator";
    case ProtocolError::GenerationRollback: return "GenerationRollback";
    case ProtocolError::ValidatorEncoding: return "ValidatorEncoding";
    case ProtocolError::ValidatorMismatch: return "ValidatorMismatch";
    case ProtocolError::ValidatorExpired: return "ValidatorExpired";
    case ProtocolError::ValidatorFutureWindow: return "ValidatorFutureWindow";
    case ProtocolError::ValidatorKeyUnknown: return "ValidatorKeyUnknown";
    case ProtocolError::ValidatorReplay: return "ValidatorReplay";
    case ProtocolError::NonceMismatch: return "NonceMismatch";
    case ProtocolError::ContextTagCollision: return "ContextTagCollision";
    case ProtocolError::ContextNotFound: return "ContextNotFound";
    case ProtocolError::StateViolation: return "StateViolation";
    case ProtocolError::ProbeNonceMismatch: return "ProbeNonceMismatch";
    case ProtocolError::ProbeStateInvalid: return "ProbeStateInvalid";
    case ProtocolError::PathSwitchRejected: return "PathSwitchRejected";
    case ProtocolError::TableCapacityExceeded: return "TableCapacityExceeded";
    case ProtocolError::RandomFailure: return "RandomFailure";
    }
    return "UnknownError";
}

} // namespace shim6
