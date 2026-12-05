#include "eigrpsec/result.hpp"

namespace eigrpsec {

const char* rejectReasonCode(RejectReason reason) {
    switch (reason) {
        case RejectReason::None: return "NONE";
        case RejectReason::MalformedPacket: return "MALFORMED_PACKET";
        case RejectReason::BadChecksum: return "BAD_CHECKSUM";
        case RejectReason::MissingAuthentication: return "MISSING_AUTHENTICATION";
        case RejectReason::DuplicateAuthentication: return "DUPLICATE_AUTH_TLV";
        case RejectReason::AuthTlvMalformed: return "AUTH_TLV_MALFORMED";
        case RejectReason::AuthDowngradeMd5: return "AUTH_DOWNGRADE_MD5";
        case RejectReason::UnsupportedAuthType: return "UNSUPPORTED_AUTH_TYPE";
        case RejectReason::UnknownKeyId: return "UNKNOWN_KEY_ID";
        case RejectReason::KeyOutsideValidityWindow: return "KEY_OUTSIDE_VALIDITY_WINDOW";
        case RejectReason::BadDigest: return "BAD_DIGEST";
        case RejectReason::ParametersMalformed: return "PARAMETERS_MALFORMED";
        case RejectReason::AsMismatch: return "AS_MISMATCH";
        case RejectReason::VridMismatch: return "VRID_MISMATCH";
        case RejectReason::KValueMismatch: return "K_VALUE_MISMATCH";
        case RejectReason::StaleSequence: return "STALE_SEQUENCE";
        case RejectReason::StaleCrSequence: return "STALE_CR_SEQUENCE";
        case RejectReason::InvalidAck: return "INVALID_ACK";
        case RejectReason::HoldTimerExpired: return "HOLD_TIMER_EXPIRED";
    }
    return "UNKNOWN";
}

std::string rejectReasonMessage(RejectReason reason) {
    switch (reason) {
        case RejectReason::None: return "no rejection";
        case RejectReason::MalformedPacket: return "EIGRP packet framing is malformed";
        case RejectReason::BadChecksum: return "EIGRP IP one's-complement checksum verification failed";
        case RejectReason::MissingAuthentication: return "mandatory SHA-256 authentication TLV is absent";
        case RejectReason::DuplicateAuthentication: return "more than one Authentication TLV (0x0002)";
        case RejectReason::AuthTlvMalformed: return "Authentication TLV is truncated or internally inconsistent";
        case RejectReason::AuthDowngradeMd5: return "peer attempted MD5 (Auth Type 2) downgrade while SHA-256 (Auth Type 3) is mandatory";
        case RejectReason::UnsupportedAuthType: return "authentication type is not supported";
        case RejectReason::UnknownKeyId: return "Authentication Key ID has no matching key in the local key chain";
        case RejectReason::KeyOutsideValidityWindow: return "matched key is outside its accept-lifetime window";
        case RejectReason::BadDigest: return "HMAC-SHA256 digest comparison failed (packet, source address or AS binding tampered)";
        case RejectReason::ParametersMalformed: return "Parameters TLV is too short to carry K-values and Hold Time";
        case RejectReason::AsMismatch: return "autonomous system number mismatch";
        case RejectReason::VridMismatch: return "Virtual Router ID mismatch";
        case RejectReason::KValueMismatch: return "K-values K1-K6 do not match the local configuration";
        case RejectReason::StaleSequence: return "control packet Sequence is not advancing (stale replay)";
        case RejectReason::StaleCrSequence: return "Conditional Receive sequence is not advancing (stale replay)";
        case RejectReason::InvalidAck: return "Ack references a sequence number never sent by this router";
        case RejectReason::HoldTimerExpired: return "neighbor hold timer expired";
    }
    return "unknown rejection";
}

} // namespace eigrpsec
