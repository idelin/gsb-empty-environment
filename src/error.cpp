#include "s2/error.hpp"

namespace s2 {

const char* toString(S2Status status) {
    switch (status) {
        case S2Status::Ok:
            return "Ok";
        case S2Status::InvalidArgument:
            return "invalid argument";
        case S2Status::MalformedFrame:
            return "malformed S2 frame";
        case S2Status::TruncatedFrame:
            return "truncated S2 frame";
        case S2Status::MalformedExtension:
            return "malformed S2 extension";
        case S2Status::UnknownCriticalExtension:
            return "unknown critical S2 extension";
        case S2Status::UnsupportedVersion:
            return "unsupported S2 version";
        case S2Status::HomeIdMismatch:
            return "HomeID mismatch";
        case S2Status::NodeMismatch:
            return "NodeID mismatch";
        case S2Status::UnknownSession:
            return "unknown unicast SPAN session";
        case S2Status::SpanNotEstablished:
            return "SPAN not established";
        case S2Status::SpanStateInvalid:
            return "invalid SPAN state transition";
        case S2Status::MpanNotEstablished:
            return "MPAN not established";
        case S2Status::MpanStateInvalid:
            return "invalid MPAN state transition";
        case S2Status::MosResyncRequired:
            return "MOS multicast resynchronization required";
        case S2Status::LevelDowngrade:
            return "security level downgrade rejected";
        case S2Status::KeyNotConfigured:
            return "S2 key not configured";
        case S2Status::ReplayWindow:
            return "sequence replay or outside window";
        case S2Status::AuthenticationFailed:
            return "CCM authentication failed";
        case S2Status::DrbgFailure:
            return "CTR_DRBG failure";
        case S2Status::CryptoError:
            return "cryptographic operation failed";
        case S2Status::BufferTooSmall:
            return "buffer too small";
    }
    return "unknown status";
}

}  // namespace s2
