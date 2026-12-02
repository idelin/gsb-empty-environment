#include "knx_firewall/common.hpp"

namespace knxfw {

const char* errorCodeToString(ErrorCode code) {
    switch (code) {
        case ErrorCode::Ok: return "Ok";
        case ErrorCode::BufferTooShort: return "BufferTooShort";
        case ErrorCode::BadHeaderLength: return "BadHeaderLength";
        case ErrorCode::BadProtocolVersion: return "BadProtocolVersion";
        case ErrorCode::BadServiceType: return "BadServiceType";
        case ErrorCode::TotalLengthMismatch: return "TotalLengthMismatch";
        case ErrorCode::ReservedFieldViolation: return "ReservedFieldViolation";
        case ErrorCode::CryptoCallbackMissing: return "CryptoCallbackMissing";
        case ErrorCode::CcmAuthenticationFailed: return "CcmAuthenticationFailed";
        case ErrorCode::ReplayDetected: return "ReplayDetected";
        case ErrorCode::SequenceSaturated: return "SequenceSaturated";
        case ErrorCode::SequenceWrapDetected: return "SequenceWrapDetected";
        case ErrorCode::CemiTruncated: return "CemiTruncated";
        case ErrorCode::CemiAdditionalInfoTruncated:
            return "CemiAdditionalInfoTruncated";
        case ErrorCode::CemiUnsupportedMessageCode:
            return "CemiUnsupportedMessageCode";
        case ErrorCode::AclDenied: return "AclDenied";
        case ErrorCode::SecurityLevelInsufficient:
            return "SecurityLevelInsufficient";
        case ErrorCode::InternalError: return "InternalError";
    }
    return "UnknownErrorCode";
}

std::string errorCodeDescription(ErrorCode code) {
    switch (code) {
        case ErrorCode::Ok:
            return "Verification succeeded";
        case ErrorCode::BufferTooShort:
            return "Frame buffer is shorter than the required fixed fields";
        case ErrorCode::BadHeaderLength:
            return "KNXnet/IP header length is not 0x06";
        case ErrorCode::BadProtocolVersion:
            return "KNXnet/IP protocol version is not 0x10";
        case ErrorCode::BadServiceType:
            return "Service Type is not the Secure Wrapper 0x0950";
        case ErrorCode::TotalLengthMismatch:
            return "KNXnet/IP Total Length does not match the buffer length";
        case ErrorCode::ReservedFieldViolation:
            return "A reserved or fixed field/bit was tampered with";
        case ErrorCode::CryptoCallbackMissing:
            return "No AES-128-CCM verify/decrypt callback was injected";
        case ErrorCode::CcmAuthenticationFailed:
            return "AES-128-CCM MIC verification failed";
        case ErrorCode::ReplayDetected:
            return "Duplicate or stale sequence number (replay)";
        case ErrorCode::SequenceSaturated:
            return "48-bit Sequence Identifier reached 0xFFFFFFFFFFFF saturation";
        case ErrorCode::SequenceWrapDetected:
            return "48-bit Sequence Identifier wrap after saturation";
        case ErrorCode::CemiTruncated:
            return "cEMI fixed fields or NPDU are truncated";
        case ErrorCode::CemiAdditionalInfoTruncated:
            return "cEMI Additional Information TLV chain overruns its bounds";
        case ErrorCode::CemiUnsupportedMessageCode:
            return "cEMI Message Code is not an L_Data family code";
        case ErrorCode::AclDenied:
            return "Sender is not authorized to write the target group address";
        case ErrorCode::SecurityLevelInsufficient:
            return "Frame security level is below the ACL/group requirement";
        case ErrorCode::InternalError:
            return "Internal verification error";
    }
    return std::string("Unknown error code ") +
           std::to_string(static_cast<int>(code));
}

}  // namespace knxfw
