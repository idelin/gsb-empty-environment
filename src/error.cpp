#include "matter_case/error.hpp"

namespace matter_case {

const char* errorCodeName(ErrorCode code) {
    switch (code) {
        case ErrorCode::Ok: return "Ok";
        case ErrorCode::InvalidArgument: return "InvalidArgument";
        case ErrorCode::TlvTruncated: return "TlvTruncated";
        case ErrorCode::TlvInvalidControl: return "TlvInvalidControl";
        case ErrorCode::TlvUnsupportedTagControl: return "TlvUnsupportedTagControl";
        case ErrorCode::TlvInvalidLength: return "TlvInvalidLength";
        case ErrorCode::TlvDepthExceeded: return "TlvDepthExceeded";
        case ErrorCode::TlvUnclosedContainer: return "TlvUnclosedContainer";
        case ErrorCode::TlvTrailingBytes: return "TlvTrailingBytes";
        case ErrorCode::TlvDuplicateContextTag: return "TlvDuplicateContextTag";
        case ErrorCode::TlvTypeMismatch: return "TlvTypeMismatch";
        case ErrorCode::TlvMissingField: return "TlvMissingField";
        case ErrorCode::TlvInvalidValue: return "TlvInvalidValue";
        case ErrorCode::CryptoCallbackMissing: return "CryptoCallbackMissing";
        case ErrorCode::CryptoFailed: return "CryptoFailed";
        case ErrorCode::InvalidRandomLength: return "InvalidRandomLength";
        case ErrorCode::InvalidSessionId: return "InvalidSessionId";
        case ErrorCode::InvalidEphemeralPublicKey: return "InvalidEphemeralPublicKey";
        case ErrorCode::InvalidDestinationId: return "InvalidDestinationId";
        case ErrorCode::InvalidMessage: return "InvalidMessage";
        case ErrorCode::HandshakeState: return "HandshakeState";
        case ErrorCode::EcdhFailed: return "EcdhFailed";
        case ErrorCode::HashFailed: return "HashFailed";
        case ErrorCode::HmacFailed: return "HmacFailed";
        case ErrorCode::HkdfFailed: return "HkdfFailed";
        case ErrorCode::AeadFailed: return "AeadFailed";
        case ErrorCode::SignatureInvalid: return "SignatureInvalid";
        case ErrorCode::CertificateParse: return "CertificateParse";
        case ErrorCode::CertificateAlgorithm: return "CertificateAlgorithm";
        case ErrorCode::CertificateValidity: return "CertificateValidity";
        case ErrorCode::CertificateChain: return "CertificateChain";
        case ErrorCode::FabricMismatch: return "FabricMismatch";
        case ErrorCode::FabricIdInvalid: return "FabricIdInvalid";
        case ErrorCode::NodeIdInvalid: return "NodeIdInvalid";
        case ErrorCode::CatInsufficient: return "CatInsufficient";
        case ErrorCode::BasicConstraintsInvalid: return "BasicConstraintsInvalid";
        case ErrorCode::KeyUsageInvalid: return "KeyUsageInvalid";
        case ErrorCode::CrossFabric: return "CrossFabric";
        case ErrorCode::ReplayOrTranscriptMismatch: return "ReplayOrTranscriptMismatch";
    }
    return "Unknown";
}

}  // namespace matter_case
