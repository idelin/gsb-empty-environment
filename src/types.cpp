#include "lorawan11/types.hpp"

namespace lorawan11 {

const char* statusToString(Status status) {
    switch (status) {
        case Status::Ok: return "ok";
        case Status::InvalidArgument: return "invalid argument";
        case Status::FrameTooShort: return "frame too short";
        case Status::BadMhdr: return "unsupported or inconsistent MHDR";
        case Status::TruncatedFhdr: return "truncated FHDR/FOpts";
        case Status::BadFOptsLength: return "bad FOpts length";
        case Status::TruncatedJoinAccept: return "truncated JoinAccept";
        case Status::BadJoinAcceptLayout: return "malformed JoinAccept layout";
        case Status::UnsupportedProtocol: return "unsupported protocol version";
        case Status::ForwardingMicMismatch: return "forwarding MIC verification failed";
        case Status::ServiceMicMismatch: return "service MIC verification failed";
        case Status::MicMismatch: return "MIC verification failed";
        case Status::ReplayDetected: return "replayed frame detected";
        case Status::StaleFrameCounter: return "frame counter outside replay window";
        case Status::ProtocolDowngradeBlocked: return "protocol downgrade blocked";
    }
    return "unknown status";
}

}  // namespace lorawan11
