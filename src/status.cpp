#include "wapi/types.hpp"

namespace wapi {

const char* statusString(Status s) noexcept {
    switch (s) {
        case Status::kOk: return "ok";
        case Status::kInvalidArgument: return "invalid argument";
        case Status::kShortBuffer: return "short buffer";
        case Status::kBadVersion: return "bad WAI version";
        case Status::kBadReserved: return "non-zero reserved field";
        case Status::kBadLength: return "length limit exceeded";
        case Status::kUnknownType: return "unknown WAI type";
        case Status::kUnknownSubtype: return "unknown WAI subtype";
        case Status::kBadSequence: return "bad packet sequence";
        case Status::kBadFragment: return "bad fragment";
        case Status::kOverlapFragment: return "overlapping fragment";
        case Status::kOutOfOrderFragment: return "out-of-order fragment";
        case Status::kIllegalStateTransition: return "illegal state transition";
        case Status::kBindingMismatch: return "challenge/key-id binding mismatch";
        case Status::kReplay: return "replay detected";
        case Status::kParityViolation: return "unicast PN parity violation";
        case Status::kPnRollback: return "packet number rollback";
        case Status::kUnknownKey: return "unknown key index";
        case Status::kBadMic: return "CBC-MAC verification failed";
        case Status::kUnsupported: return "unsupported operation";
    }
    return "unknown status";
}

}  // namespace wapi
