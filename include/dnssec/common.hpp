#ifndef DNSSEC_COMMON_HPP
#define DNSSEC_COMMON_HPP

#include <cstddef>
#include <cstdint>

namespace dnssec {

// RFC 9276 / RFC 5155: iterations above this value MUST be refused to limit
// CPU-exhaustion (hash flooding) attacks against validating resolvers.
inline constexpr std::uint16_t kMaxIterations = 100;

// SHA-1 output length used by NSEC3 (Hash Algorithm = 1).
inline constexpr std::size_t kSha1Length = 20;

// Maximum length, in bytes, of an uncompressed wire-encoded domain name.
inline constexpr std::size_t kMaxNameWireLength = 255;

// Maximum length, in bytes, of a single wire label.
inline constexpr std::size_t kMaxLabelLength = 63;

// Why a parse or verification operation failed.  The values are stable and
// may be mapped to log strings by the embedding application.
enum class ErrorCode {
    kOk = 0,
    kEmptyInput,
    kTruncatedInput,
    kLabelTooLong,
    kNameTooLong,
    kCompressionPointerRejected,
    kExtendedLabelRejected,
    kInvalidLabelType,
    kNamePointerLoop,
    kHashAlgorithmUnsupported,
    kReservedFlagsSet,
    kIterationsTooHigh,
    kSaltLengthInvalid,
    kHashLengthInvalid,
    kBitmapWindowOutOfOrder,
    kBitmapWindowDuplicate,
    kBitmapLengthInvalid,
    kBitmapTrailingZero,
    kInvalidBase32Hex,
    kParameterMismatch,
    kNoNsec3Records,
    kClosestEncloserMissing,
    kNextCloserNotCovered,
    kWildcardNotCovered,
    kQnameNotCovered,
    kQtypePresent,
    kCnamePresent,
    kWildcardDoesNotExist,
    kNoProof
};

// Minimal std::expected-style result type (the project targets C++17, where
// std::expected is not yet available).
template <typename T>
class Result {
public:
    static Result success(T value) {
        Result r;
        r.value_ = static_cast<T&&>(value);
        r.ok_ = true;
        return r;
    }

    static Result failure(ErrorCode code) {
        Result r;
        r.error_ = code;
        r.ok_ = false;
        return r;
    }

    bool ok() const noexcept { return ok_; }
    explicit operator bool() const noexcept { return ok_; }

    const T& value() const& { return value_; }
    T& value() & { return value_; }
    T&& value() && { return static_cast<T&&>(value_); }

    ErrorCode error() const noexcept { return error_; }

private:
    Result() = default;
    T value_{};
    ErrorCode error_ = ErrorCode::kOk;
    bool ok_ = false;
};

}  // namespace dnssec

#endif  // DNSSEC_COMMON_HPP
