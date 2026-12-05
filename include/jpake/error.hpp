#pragma once

#include <stdexcept>
#include <string>

namespace jpake {

enum class ErrorCode {
    None = 0,
    InvalidArgument,
    InvalidEncoding,
    InvalidPointFormat,
    PointOutOfRange,
    InvalidCurvePoint,
    InfinityPoint,
    DegenerateGenerator,
    InvalidScalar,
    InvalidState,
    IdentityMismatch,
    InvalidProof,
    ConfirmationMismatch,
    NotConfirmed,
    Locked,
    RandomFailure,
    InternalError
};

class JpakeError : public std::runtime_error {
public:
    JpakeError(ErrorCode code, std::string message)
        : std::runtime_error(std::move(message)), code_(code) {}

    ErrorCode code() const noexcept { return code_; }

private:
    ErrorCode code_;
};

const char* error_code_name(ErrorCode code) noexcept;

}  // namespace jpake
