#include "amf3/error.hpp"

#include <utility>

namespace amf3 {

const char* errorCodeName(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::Ok: return "Ok";
        case ErrorCode::EmptyInput: return "EmptyInput";
        case ErrorCode::TruncatedInput: return "TruncatedInput";
        case ErrorCode::UnknownMarker: return "UnknownMarker";
        case ErrorCode::InvalidBoolean: return "InvalidBoolean";
        case ErrorCode::InvalidUtf8: return "InvalidUtf8";
        case ErrorCode::LengthOutOfBounds: return "LengthOutOfBounds";
        case ErrorCode::LimitExceeded: return "LimitExceeded";
        case ErrorCode::ReferenceOutOfRange: return "ReferenceOutOfRange";
        case ErrorCode::CyclicReference: return "CyclicReference";
        case ErrorCode::TraitCountExceeded: return "TraitCountExceeded";
        case ErrorCode::DuplicateKey: return "DuplicateKey";
        case ErrorCode::UnsafeKey: return "UnsafeKey";
        case ErrorCode::ExternalizableDenied: return "ExternalizableDenied";
        case ErrorCode::InvalidFlag: return "InvalidFlag";
        case ErrorCode::TrailingBytes: return "TrailingBytes";
        case ErrorCode::CallbackError: return "CallbackError";
        case ErrorCode::InternalError: return "InternalError";
    }
    return "UnknownErrorCode";
}

std::string ErrorInfo::describe() const {
    std::string result = errorCodeName(code);
    result += " at offset ";
    result += std::to_string(offset);
    result += ": ";
    result += message;
    return result;
}

Amf3Error::Amf3Error(ErrorCode code, std::size_t offset, std::string message)
    : info_{code, offset, std::move(message)} {
    what_ = info_.describe();
}

[[noreturn]] void throwAmf3Error(ErrorCode code, std::size_t offset,
                                const std::string& message) {
    throw Amf3Error(code, offset, message);
}

}  // namespace amf3
