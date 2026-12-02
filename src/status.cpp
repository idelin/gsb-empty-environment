#include "ft_wlc/status.hpp"

namespace ft_wlc {

const char* errorCodeName(ErrorCode code) {
    switch (code) {
        case ErrorCode::Ok: return "Ok";
        case ErrorCode::InvalidArgument: return "InvalidArgument";
        case ErrorCode::TruncatedElement: return "TruncatedElement";
        case ErrorCode::InvalidIeSequence: return "InvalidIeSequence";
        case ErrorCode::MissingRsne: return "MissingRsne";
        case ErrorCode::MissingMdie: return "MissingMdie";
        case ErrorCode::MissingFtie: return "MissingFtie";
        case ErrorCode::InvalidRsne: return "InvalidRsne";
        case ErrorCode::UnsupportedAkm: return "UnsupportedAkm";
        case ErrorCode::InvalidPmkidList: return "InvalidPmkidList";
        case ErrorCode::InvalidMdie: return "InvalidMdie";
        case ErrorCode::InvalidFtie: return "InvalidFtie";
        case ErrorCode::FtieSubelementOverflow: return "FtieSubelementOverflow";
        case ErrorCode::DuplicateKhId: return "DuplicateKhId";
        case ErrorCode::InvalidSubelement: return "InvalidSubelement";
        case ErrorCode::MicCountMismatch: return "MicCountMismatch";
        case ErrorCode::MicVerificationFailed: return "MicVerificationFailed";
        case ErrorCode::KeyDerivationFailed: return "KeyDerivationFailed";
        case ErrorCode::KeyNameBindingMismatch: return "KeyNameBindingMismatch";
        case ErrorCode::IdentityMismatch: return "IdentityMismatch";
        case ErrorCode::NonceMismatch: return "NonceMismatch";
        case ErrorCode::ReplayedSNonce: return "ReplayedSNonce";
        case ErrorCode::ReplayedANonce: return "ReplayedANonce";
        case ErrorCode::StageOrderViolation: return "StageOrderViolation";
        case ErrorCode::SessionNotFound: return "SessionNotFound";
        case ErrorCode::FrameParseError: return "FrameParseError";
        case ErrorCode::UnsupportedMicAlgorithm: return "UnsupportedMicAlgorithm";
    }
    return "Unknown";
}

}  // namespace ft_wlc
