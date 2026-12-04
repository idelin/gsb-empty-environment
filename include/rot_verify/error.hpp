#pragma once

#include <cstdint>
#include <utility>

namespace rot_verify {

// Stable, exhaustive error codes for manifest admission and chain arbitration.
// Every rejection path maps to one of these codes so host firmware can log
// and policy-react deterministically.
enum class Error : uint32_t {
    Ok = 0,

    InvalidArgument,
    BufferTooSmall,
    BadMagic,
    UnsupportedStructVersion,
    HeaderFieldInvalid,
    LengthMismatch,
    ImageTooLarge,
    SignedRegionInvalid,
    MisalignedBoundary,
    CodeOutsideSignedRegion,
    CodeRangeInvalid,
    EntryPointOutOfRange,
    ExtensionTableMalformed,
    ExtensionTableOutOfBounds,
    ExtensionEntryTruncated,
    ExtensionOutOfSignedRegion,
    ExtensionFlagsUnsupported,
    UnknownCriticalExtension,
    ExtensionOverlap,
    ExtensionOverlapsCode,

    KeyIdOutOfRange,
    KeyRevoked,
    LifecycleMismatch,
    SecurityVersionRollback,
    CrossStageVersionDowngrade,
    SignatureInvalid,
    CryptoCallbackFailed,

    ChainEmpty,
    ChainOrderViolation,
    CdiMismatch,
};

const char* error_string(Error error) noexcept;

// Lightweight result type that does not rely on exceptions or RTTI.
template <typename T>
class Result {
public:
    Result(T value) : error_(Error::Ok), value_(std::move(value)) {}
    Result(Error error) : error_(error), value_() {}

    bool ok() const noexcept { return error_ == Error::Ok; }
    explicit operator bool() const noexcept { return ok(); }

    Error error() const noexcept { return error_; }
    const T& value() const& { return value_; }
    T& value() & { return value_; }
    T&& take() && { return std::move(value_); }

private:
    Error error_;
    T value_;
};

}  // namespace rot_verify
