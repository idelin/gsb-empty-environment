#include "felica/types.hpp"

#include <sstream>

namespace felica {

const char* errorText(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::Ok:
            return "ok";
        case ErrorCode::InvalidArgument:
            return "invalid argument";
        case ErrorCode::InvalidState:
            return "invalid state";
        case ErrorCode::AlreadyAuthenticated:
            return "already authenticated";
        case ErrorCode::NotAuthenticated:
            return "not authenticated";
        case ErrorCode::IdmMismatch:
            return "IDm mismatch";
        case ErrorCode::ServiceNotAuthorized:
            return "service not authorized";
        case ErrorCode::ServiceReadOnly:
            return "service is read-only";
        case ErrorCode::ServiceNotWritable:
            return "service is not writable";
        case ErrorCode::ServiceNotReadable:
            return "service is not readable";
        case ErrorCode::DecrementOnly:
            return "service only supports decrement";
        case ErrorCode::InvalidServiceCode:
            return "invalid service code";
        case ErrorCode::DuplicateService:
            return "duplicate service code";
        case ErrorCode::DuplicateNode:
            return "duplicate node code";
        case ErrorCode::TooManyItems:
            return "too many list items";
        case ErrorCode::MalformedFrame:
            return "malformed frame";
        case ErrorCode::AuthenticationFailed:
            return "authentication failed";
        case ErrorCode::ReflectionDetected:
            return "ciphertext reflection detected";
        case ErrorCode::MacMismatch:
            return "MAC mismatch";
        case ErrorCode::WcntReplay:
            return "WCNT replay";
        case ErrorCode::WcntSkip:
            return "WCNT skipped";
        case ErrorCode::WcntExhausted:
            return "WCNT exhausted";
        case ErrorCode::BlockNotFound:
            return "block not found";
        case ErrorCode::PendingOperation:
            return "operation already pending";
        case ErrorCode::NoPendingOperation:
            return "no pending operation";
        case ErrorCode::Timeout:
            return "session timeout";
        case ErrorCode::TooManyFailures:
            return "too many consecutive failures";
    }
    return "unknown error";
}

bool constantTimeEqual(const Byte* lhs, const Byte* rhs, std::size_t size) noexcept {
    volatile Byte diff = 0;
    for (std::size_t i = 0; i < size; ++i) {
        diff = static_cast<Byte>(diff | static_cast<Byte>(lhs[i] ^ rhs[i]));
    }
    return diff == 0;
}

std::string toHex(const Byte* data, std::size_t size) {
    std::ostringstream out;
    out << std::hex;
    for (std::size_t i = 0; i < size; ++i) {
        if (i != 0) {
            out << ':';
        }
        out.width(2);
        out.fill('0');
        out << static_cast<unsigned int>(data[i]);
    }
    return out.str();
}

std::string toHex(const std::vector<Byte>& value) {
    return toHex(value.data(), value.size());
}

}  // namespace felica
