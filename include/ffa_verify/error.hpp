#pragma once

#include <string>

namespace ffa_verify {

enum class ErrorCode {
    Ok = 0,
    NullBuffer,
    BufferTooShort,
    OffsetOverflow,
    OffsetOutOfBounds,
    InvalidHeader,
    InvalidEndpointSize,
    InvalidEndpointCount,
    EndpointArrayOutOfBounds,
    InvalidEndpointOffsetAlignment,
    DuplicateEndpointId,
    InvalidAccessPermission,
    WriteExecuteCombination,
    ReservedBitsSet,
    InvalidMemoryAttributes,
    InvalidTransactionFlags,
    TransactionTypeMismatch,
    InvalidCompositeOffset,
    CompositeHeaderOutOfBounds,
    AddressRangeArrayOutOfBounds,
    InvalidPageAlignment,
    ZeroPageCount,
    AddressWrap,
    OverlappingRanges,
    PageCountMismatch,
    EmptyEndpointSet,
    DonateRequiresSingleEndpoint,
    InvalidTransactionKind,
    HandleNotFound,
    HandleAlreadyExists,
    InvalidCaller,
    TagMismatch,
    EndpointNotAuthorized,
    PermissionSubsetViolation,
    RetrieveStateInvalid,
    RelinquishStateInvalid,
    ReclaimBeforeRelinquish,
    ReclaimStateInvalid,
    OwnershipTransferred,
    OverlappingActiveMemory,
    InvalidRequest,
    InternalError
};

struct Status {
    ErrorCode code = ErrorCode::Ok;
    std::string detail;

    bool ok() const noexcept { return code == ErrorCode::Ok; }

    static Status success() { return Status{}; }

    static Status failure(ErrorCode code, std::string detail = {}) {
        return Status{code, std::move(detail)};
    }
};

const char* error_code_name(ErrorCode code) noexcept;

}  // namespace ffa_verify
