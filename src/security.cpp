#include "knxsecure/security.hpp"

namespace knxsecure {

const char* errorName(Error error) {
    switch (error) {
    case Error::Ok:
        return "Ok";
    case Error::InvalidArgument:
        return "InvalidArgument";
    case Error::TruncatedFrame:
        return "TruncatedFrame";
    case Error::MalformedFrame:
        return "MalformedFrame";
    case Error::BadChecksum:
        return "BadChecksum";
    case Error::NotExtendedFrame:
        return "NotExtendedFrame";
    case Error::NotSecureApci:
        return "NotSecureApci";
    case Error::InvalidScf:
        return "InvalidScf";
    case Error::UnsupportedService:
        return "UnsupportedService";
    case Error::UnknownKey:
        return "UnknownKey";
    case Error::AuthenticationFailed:
        return "AuthenticationFailed";
    case Error::EmptyPayload:
        return "EmptyPayload";
    case Error::PayloadTooLong:
        return "PayloadTooLong";
    case Error::ReplayDetected:
        return "ReplayDetected";
    case Error::SequenceRollback:
        return "SequenceRollback";
    case Error::SequenceExhausted:
        return "SequenceExhausted";
    case Error::InvalidSequence:
        return "InvalidSequence";
    case Error::ScfPolicyViolation:
        return "ScfPolicyViolation";
    case Error::WrongDestination:
        return "WrongDestination";
    case Error::SyncNotPending:
        return "SyncNotPending";
    case Error::SyncChallengeExpired:
        return "SyncChallengeExpired";
    case Error::SyncChallengeMismatch:
        return "SyncChallengeMismatch";
    case Error::SyncRequestReplay:
        return "SyncRequestReplay";
    case Error::SyncRequestPending:
        return "SyncRequestPending";
    case Error::InternalError:
        return "InternalError";
    }
    return "UnknownError";
}

std::uint8_t SecurityControlField::raw() const {
    std::uint8_t value = static_cast<std::uint8_t>(service) & kServiceMask;
    if (toolAccess) {
        value |= kToolAccessMask;
    }
    if (confidentiality) {
        value |= kConfidentialityMask;
    }
    if (systemBroadcast) {
        value |= kSystemBroadcastMask;
    }
    return value;
}

Error SecurityControlField::parse(std::uint8_t rawValue, SecurityControlField& out) {
    if ((rawValue & kReservedMask) != 0U) {
        return Error::InvalidScf;
    }

    const std::uint8_t serviceBits = rawValue & kServiceMask;
    switch (serviceBits) {
    case 0:
        out.service = SecurityService::Data;
        break;
    case 2:
        out.service = SecurityService::SyncRequest;
        break;
    case 3:
        out.service = SecurityService::SyncResponse;
        break;
    default:
        return Error::UnsupportedService;
    }

    out.toolAccess = (rawValue & kToolAccessMask) != 0U;
    out.confidentiality = (rawValue & kConfidentialityMask) != 0U;
    out.systemBroadcast = (rawValue & kSystemBroadcastMask) != 0U;
    return Error::Ok;
}

bool SecurityControlField::operator==(const SecurityControlField& other) const {
    return toolAccess == other.toolAccess &&
           confidentiality == other.confidentiality &&
           systemBroadcast == other.systemBroadcast &&
           service == other.service;
}

}  // namespace knxsecure
