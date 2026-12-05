#include "nsh_guard/status.hpp"

namespace nshguard {

const char* errorCodeName(ErrorCode code) {
    switch (code) {
        case ErrorCode::Ok: return "Ok";
        case ErrorCode::TruncatedFrame: return "TruncatedFrame";
        case ErrorCode::BadVersion: return "BadVersion";
        case ErrorCode::ReservedBitSet: return "ReservedBitSet";
        case ErrorCode::InvalidLength: return "InvalidLength";
        case ErrorCode::LengthMismatch: return "LengthMismatch";
        case ErrorCode::UnsupportedMdType: return "UnsupportedMdType";
        case ErrorCode::TlvLengthReserved: return "TlvLengthReserved";
        case ErrorCode::TlvOutOfBounds: return "TlvOutOfBounds";
        case ErrorCode::NonZeroPadding: return "NonZeroPadding";
        case ErrorCode::CriticalUnknownTlv: return "CriticalUnknownTlv";
        case ErrorCode::DuplicateMacTlv: return "DuplicateMacTlv";
        case ErrorCode::DuplicateSingletonTlv: return "DuplicateSingletonTlv";
        case ErrorCode::InvalidMacTlv: return "InvalidMacTlv";
        case ErrorCode::UnsupportedMacMode: return "UnsupportedMacMode";
        case ErrorCode::UnsupportedAlgorithm: return "UnsupportedAlgorithm";
        case ErrorCode::InvalidArgument: return "InvalidArgument";
        case ErrorCode::UnknownKeyId: return "UnknownKeyId";
        case ErrorCode::KeySpiScopeViolation: return "KeySpiScopeViolation";
        case ErrorCode::KeyTimeWindowViolation: return "KeyTimeWindowViolation";
        case ErrorCode::MacMismatch: return "MacMismatch";
        case ErrorCode::MissingMacTlv: return "MissingMacTlv";
        case ErrorCode::MacModeDowngrade: return "MacModeDowngrade";
        case ErrorCode::MdTypeOneBypass: return "MdTypeOneBypass";
        case ErrorCode::TtlExpired: return "TtlExpired";
        case ErrorCode::UnknownSpi: return "UnknownSpi";
        case ErrorCode::SiIncreased: return "SiIncreased";
        case ErrorCode::SiOutOfRange: return "SiOutOfRange";
        case ErrorCode::SiNotExpected: return "SiNotExpected";
        case ErrorCode::OamUserData: return "OamUserData";
    }
    return "UnknownErrorCode";
}

}  // namespace nshguard
