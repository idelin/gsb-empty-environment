#ifndef ICC_VALIDATOR_HPP
#define ICC_VALIDATOR_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace icc {

// Error categories intentionally stay coarse enough for callers to make policy
// decisions while the message contains diagnostic detail.
enum class ErrorCode : std::uint8_t {
    None = 0,
    NullInput,
    ProfileTooSmall,
    ProfileTooLarge,
    ProfileSizeMismatch,
    BadMagic,
    UnsupportedVersion,
    InvalidDeviceClass,
    InvalidColorSpace,
    InvalidPcs,
    InvalidTagCount,
    TagTableOutOfBounds,
    DuplicateTagSignature,
    TagOffsetUnaligned,
    TagOffsetBeforeTagTable,
    TagSizeTooSmall,
    TagRangeOverflow,
    TagOutOfBounds,
    PartialTagOverlap,
    UnsupportedCurveType,
    CurveTruncated,
    InvalidParametricCurve,
    InvalidMluc,
    InvalidLutChannels,
    InvalidGridPoints,
    ClutElementOverflow,
    ClutByteOverflow,
    ClutLimitExceeded,
    LutLengthExceedsTag,
    InvalidSubOffset,
    SubOffsetOverlap
};

// Returns a stable, human-readable name. The returned pointer has static
// storage duration and is never null.
const char* to_string(ErrorCode code) noexcept;

struct ValidationError {
    ErrorCode code = ErrorCode::None;
    std::size_t tag_index = 0;
    std::uint32_t tag_signature = 0;
    // Absolute byte offset in the profile when the error concerns a byte
    // range. Zero is used for errors that concern only the header.
    std::uint64_t offset = 0;
    std::string message;
};

struct ValidationResult {
    bool valid = false;
    ValidationError error;

    explicit operator bool() const noexcept { return valid; }
    bool ok() const noexcept { return valid; }
};

struct ValidationOptions {
    // Both limits apply to the decoded CLUT payload, before any allocation.
    // A value of zero rejects every non-empty CLUT. Set UINT64_MAX to disable
    // the corresponding limit.
    std::uint64_t max_clut_elements = UINT64_C(1) << 24;
    std::uint64_t max_clut_bytes = UINT64_C(64) << 20;
};

// Validates one complete in-memory ICC profile. The caller's buffer must remain
// alive for the duration of the call. No reference is retained afterwards.
ValidationResult validate_profile(const std::uint8_t* data,
                                  std::size_t size,
                                  const ValidationOptions& options = {});

inline ValidationResult validate_profile(const std::vector<std::uint8_t>& data,
                                         const ValidationOptions& options = {}) {
    return validate_profile(data.data(), data.size(), options);
}

// Convenience alias for callers that prefer the shorter spelling.
inline ValidationResult validate(const std::uint8_t* data,
                                 std::size_t size,
                                 const ValidationOptions& options = {}) {
    return validate_profile(data, size, options);
}

inline ValidationResult validate(const std::vector<std::uint8_t>& data,
                                 const ValidationOptions& options = {}) {
    return validate_profile(data, options);
}

// Small embeddable wrapper for applications that want to keep options
// associated with a validator instance.
class ProfileValidator {
public:
    explicit ProfileValidator(ValidationOptions options = {})
        : options_(options) {}

    ValidationResult validate(const std::uint8_t* data,
                              std::size_t size) const {
        return validate_profile(data, size, options_);
    }

    ValidationResult validate(const std::vector<std::uint8_t>& data) const {
        return validate_profile(data, options_);
    }

    const ValidationOptions& options() const noexcept { return options_; }

private:
    ValidationOptions options_;
};

}  // namespace icc

#endif  // ICC_VALIDATOR_HPP
