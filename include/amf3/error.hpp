#pragma once

#include <cstddef>
#include <exception>
#include <string>

namespace amf3 {

// Stable rejection categories.  Adversarial tests and access-layer callers can
// branch on these instead of matching message text.
enum class ErrorCode {
    Ok = 0,
    EmptyInput,            // No bytes were supplied.
    TruncatedInput,        // A U29 / fixed-width value / declared body runs past EOF.
    UnknownMarker,         // Marker byte is not defined for the selected dialect.
    InvalidBoolean,        // AdobeClassic boolean payload byte is neither 0 nor 1.
    InvalidUtf8,           // A UTF-8-vr payload is not well-formed UTF-8.
    LengthOutOfBounds,     // Declared length / stride arithmetic is out of range.
    LimitExceeded,         // A configured policy budget (depth/nodes/members/bytes).
    ReferenceOutOfRange,   // A string/object/traits reference index is past its table.
    CyclicReference,       // A reference points at an object still under construction.
    TraitCountExceeded,    // Inline traits declare more sealed members than allowed.
    DuplicateKey,          // Repeated object/dictionary key or trait member name.
    UnsafeKey,             // NUL byte (or similar smuggling) in a key/class/trait name.
    ExternalizableDenied,  // Externalizable flag set without a trusted decoder.
    InvalidFlag,           // Vector fixed flag / Dictionary weak-keys flag not 0/1.
    TrailingBytes,         // Full consumption required but unparsed bytes remain.
    CallbackError,          // A registered trusted externalizable decoder failed.
    InternalError,         // Library invariant violation (should never happen).
};

const char* errorCodeName(ErrorCode code) noexcept;

// Plain, copyable error information returned by the non-throwing entry point.
struct ErrorInfo {
    ErrorCode code = ErrorCode::Ok;
    std::size_t offset = 0;
    std::string message;

    explicit operator bool() const noexcept { return code != ErrorCode::Ok; }
    std::string describe() const;
};

// Exception thrown by the throwing parse entry points.
class Amf3Error : public std::exception {
public:
    Amf3Error(ErrorCode code, std::size_t offset, std::string message);

    ErrorCode code() const noexcept { return info_.code; }
    std::size_t offset() const noexcept { return info_.offset; }
    const ErrorInfo& info() const noexcept { return info_; }
    const char* what() const noexcept override { return what_.c_str(); }

private:
    ErrorInfo info_;
    std::string what_;
};

[[noreturn]] void throwAmf3Error(ErrorCode code, std::size_t offset,
                                const std::string& message);

}  // namespace amf3
