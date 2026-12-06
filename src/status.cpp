#include "ptp_security/status.hpp"

namespace ptpsec {

const char* statusName(Status status) {
    switch (status) {
        case Status::Ok: return "Ok";
        case Status::MalformedPacket: return "MalformedPacket";
        case Status::UnsupportedVersion: return "UnsupportedVersion";
        case Status::BadMessageLength: return "BadMessageLength";
        case Status::TlvChainTruncated: return "TlvChainTruncated";
        case Status::AuthenticationTlvMissing: return "AuthenticationTlvMissing";
        case Status::MultipleAuthenticationTlvs: return "MultipleAuthenticationTlvs";
        case Status::AuthenticationTlvNotLast: return "AuthenticationTlvNotLast";
        case Status::UnknownSecurityAssociation: return "UnknownSecurityAssociation";
        case Status::UnknownKeyId: return "UnknownKeyId";
        case Status::InvalidIcvLength: return "InvalidIcvLength";
        case Status::IcvTruncated: return "IcvTruncated";
        case Status::UnsupportedAuthIndicator: return "UnsupportedAuthIndicator";
        case Status::UnsupportedAlgorithm: return "UnsupportedAlgorithm";
        case Status::CryptoError: return "CryptoError";
        case Status::AuthenticationFailed: return "AuthenticationFailed";
        case Status::ReplayDetected: return "ReplayDetected";
        case Status::SequenceOutsideWindow: return "SequenceOutsideWindow";
        case Status::PlaintextMessageRejected: return "PlaintextMessageRejected";
        case Status::DelayedPending: return "DelayedPending";
        case Status::PendingNotFound: return "PendingNotFound";
        case Status::KeyChainAnchorMismatch: return "KeyChainAnchorMismatch";
        case Status::PrematureKeyDisclosure: return "PrematureKeyDisclosure";
        case Status::DisclosureForUnknownPending: return "DisclosureForUnknownPending";
        case Status::InvalidArgument: return "InvalidArgument";
    }
    return "Unknown";
}

} // namespace ptpsec
