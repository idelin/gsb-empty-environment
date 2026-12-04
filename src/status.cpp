#include "teap/status.hpp"

namespace teap {

const char* error_code_name(ErrorCode code) {
    switch (code) {
        case ErrorCode::Ok: return "Ok";
        case ErrorCode::InvalidArgument: return "InvalidArgument";
        case ErrorCode::Truncated: return "Truncated";
        case ErrorCode::TrailingBytes: return "TrailingBytes";
        case ErrorCode::InvalidEapHeader: return "InvalidEapHeader";
        case ErrorCode::UnsupportedEapType: return "UnsupportedEapType";
        case ErrorCode::InvalidTeapVersion: return "InvalidTeapVersion";
        case ErrorCode::InvalidTeapFlags: return "InvalidTeapFlags";
        case ErrorCode::InvalidTeapHeader: return "InvalidTeapHeader";
        case ErrorCode::LengthOverflow: return "LengthOverflow";
        case ErrorCode::LengthMismatch: return "LengthMismatch";
        case ErrorCode::FragmentOrder: return "FragmentOrder";
        case ErrorCode::UnexpectedLengthBit: return "UnexpectedLengthBit";
        case ErrorCode::TlvTruncated: return "TlvTruncated";
        case ErrorCode::TlvTrailing: return "TlvTrailing";
        case ErrorCode::UnknownMandatoryTlv: return "UnknownMandatoryTlv";
        case ErrorCode::ReservedTlvBit: return "ReservedTlvBit";
        case ErrorCode::InvalidTlvLength: return "InvalidTlvLength";
        case ErrorCode::InvalidResultValue: return "InvalidResultValue";
        case ErrorCode::InvalidIdentityType: return "InvalidIdentityType";
        case ErrorCode::InvalidPasswordTlv: return "InvalidPasswordTlv";
        case ErrorCode::InvalidCryptoBindingLength: return "InvalidCryptoBindingLength";
        case ErrorCode::InvalidCryptoBindingVersion: return "InvalidCryptoBindingVersion";
        case ErrorCode::CryptoBindingVersionMismatch: return "CryptoBindingVersionMismatch";
        case ErrorCode::CryptoBindingSubTypeMismatch: return "CryptoBindingSubTypeMismatch";
        case ErrorCode::CryptoBindingPolicy: return "CryptoBindingPolicy";
        case ErrorCode::NonceMismatch: return "NonceMismatch";
        case ErrorCode::NonceReplay: return "NonceReplay";
        case ErrorCode::MacMismatch: return "MacMismatch";
        case ErrorCode::MissingCryptoBinding: return "MissingCryptoBinding";
        case ErrorCode::MissingIntermediateResult: return "MissingIntermediateResult";
        case ErrorCode::IntermediateResultFailed: return "IntermediateResultFailed";
        case ErrorCode::EarlyResult: return "EarlyResult";
        case ErrorCode::InvalidState: return "InvalidState";
        case ErrorCode::DuplicateRound: return "DuplicateRound";
        case ErrorCode::InternalCryptoError: return "InternalCryptoError";
    }
    return "Unknown";
}

} // namespace teap
