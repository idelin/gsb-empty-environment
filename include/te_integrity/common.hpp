#pragma once

#include <cstddef>
#include <string>
#include <utility>

namespace te_integrity {

enum class ErrorCode {
    Ok = 0,
    InvalidArgument,
    InvalidTrustedRoot,
    PathNotAbsolute,
    PathNotCanonical,
    PathEscape,
    SymlinkDetected,
    FileNotFound,
    NotRegularFile,
    DuplicatePath,
    InvalidField,
    InvalidMode,
    InvalidDigest,
    SignatureMissing,
    SignatureRejected,
    Untrusted,
    PolicyLocked,
    NotInTsd,
    MetadataUnavailable,
    MetadataMismatch,
    DigestMismatch,
    SuidMismatch,
    CheckFailed,
    CheckDisabled,
    IoError
};

struct Status {
    ErrorCode code = ErrorCode::Ok;
    std::string message;
    std::size_t line = 0;

    Status() = default;

    Status(ErrorCode error_code, std::string error_message = {})
        : code(error_code), message(std::move(error_message)) {}

    Status(ErrorCode error_code, std::string error_message, std::size_t error_line)
        : code(error_code), message(std::move(error_message)), line(error_line) {}

    bool ok() const noexcept { return code == ErrorCode::Ok; }
    explicit operator bool() const noexcept { return ok(); }

    static Status success() { return Status(); }
};

const char* to_string(ErrorCode code) noexcept;
std::string to_string(const Status& status);

}
