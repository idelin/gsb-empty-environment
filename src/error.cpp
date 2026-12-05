#include "jpake/error.hpp"

namespace jpake {

const char* error_code_name(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::None: return "None";
        case ErrorCode::InvalidArgument: return "InvalidArgument";
        case ErrorCode::InvalidEncoding: return "InvalidEncoding";
        case ErrorCode::InvalidPointFormat: return "InvalidPointFormat";
        case ErrorCode::PointOutOfRange: return "PointOutOfRange";
        case ErrorCode::InvalidCurvePoint: return "InvalidCurvePoint";
        case ErrorCode::InfinityPoint: return "InfinityPoint";
        case ErrorCode::DegenerateGenerator: return "DegenerateGenerator";
        case ErrorCode::InvalidScalar: return "InvalidScalar";
        case ErrorCode::InvalidState: return "InvalidState";
        case ErrorCode::IdentityMismatch: return "IdentityMismatch";
        case ErrorCode::InvalidProof: return "InvalidProof";
        case ErrorCode::ConfirmationMismatch: return "ConfirmationMismatch";
        case ErrorCode::NotConfirmed: return "NotConfirmed";
        case ErrorCode::Locked: return "Locked";
        case ErrorCode::RandomFailure: return "RandomFailure";
        case ErrorCode::InternalError: return "InternalError";
    }
    return "Unknown";
}

}  // namespace jpake
