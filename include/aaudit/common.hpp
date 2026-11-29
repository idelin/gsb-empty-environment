#ifndef AAUDIT_COMMON_HPP
#define AAUDIT_COMMON_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace aaudit {

class ByteView {
public:
    constexpr ByteView() noexcept = default;
    constexpr ByteView(const std::uint8_t* data, std::size_t size) noexcept
        : data_(data), size_(size) {}

    explicit ByteView(const std::vector<std::uint8_t>& bytes) noexcept
        : data_(bytes.data()), size_(bytes.size()) {}

    explicit ByteView(std::string_view text) noexcept
        : data_(reinterpret_cast<const std::uint8_t*>(text.data())),
          size_(text.size()) {}

    constexpr const std::uint8_t* data() const noexcept { return data_; }
    constexpr std::size_t size() const noexcept { return size_; }
    constexpr bool empty() const noexcept { return size_ == 0; }

    constexpr std::uint8_t operator[](std::size_t index) const noexcept {
        return data_[index];
    }

    constexpr ByteView subview(std::size_t offset, std::size_t length) const noexcept {
        return ByteView(data_ + offset, length);
    }

private:
    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
};

inline ByteView view_of(const std::vector<std::uint8_t>& bytes) noexcept {
    return ByteView(bytes);
}

inline ByteView view_of(std::string_view text) noexcept {
    return ByteView(text);
}

enum class Endian {
    Big,
    Little,
};

inline std::uint16_t read_u16(ByteView bytes, std::size_t offset, Endian endian) noexcept {
    const auto* p = bytes.data() + offset;
    if (endian == Endian::Big) {
        return static_cast<std::uint16_t>(
            (static_cast<std::uint16_t>(p[0]) << 8U) |
            static_cast<std::uint16_t>(p[1]));
    }
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(p[0]) |
        (static_cast<std::uint16_t>(p[1]) << 8U));
}

inline std::uint32_t read_u32(ByteView bytes, std::size_t offset, Endian endian) noexcept {
    const auto* p = bytes.data() + offset;
    if (endian == Endian::Big) {
        return (static_cast<std::uint32_t>(p[0]) << 24U) |
               (static_cast<std::uint32_t>(p[1]) << 16U) |
               (static_cast<std::uint32_t>(p[2]) << 8U) |
               static_cast<std::uint32_t>(p[3]);
    }
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8U) |
           (static_cast<std::uint32_t>(p[2]) << 16U) |
           (static_cast<std::uint32_t>(p[3]) << 24U);
}

inline std::uint64_t read_u64(ByteView bytes, std::size_t offset, Endian endian) noexcept {
    std::uint64_t value = 0;
    if (endian == Endian::Big) {
        for (std::size_t i = 0; i < 8; ++i) {
            value = (value << 8U) | static_cast<std::uint64_t>(bytes[offset + i]);
        }
        return value;
    }
    for (std::size_t i = 0; i < 8; ++i) {
        value |= static_cast<std::uint64_t>(bytes[offset + i]) << (8U * i);
    }
    return value;
}

enum class ErrorCode : std::uint16_t {
    None = 0,
    Truncated,
    IllegalTag,
    DepthLimitExceeded,
    ElementLimitExceeded,
    UnmatchedEndTag,
    DanglingTagName,
    InvalidTagName,
    PayloadTooLarge,
    TrailingData,

    HfaTooSmall,
    HfaBadMagic,
    HfaMisaligned,
    HfaBadHeaderSize,
    HfaSizeMismatch,
    HfaBadTableHeader,
    HfaDuplicateTable,
    HfaUnknownTable,
    HfaMissingTable,
    HfaUnsupportedWidth,
    HfaBadLength,
    HfaEcInvalid,
    HfaReservedPermissionBit,
    HfaDefOutOfRange,
    HfaDefCycle,
    HfaRootDefaultNotSelf,
    HfaTransitionOverflow,
    HfaTransitionOutOfRange,
    HfaChkOutOfRange,
    HfaNextOutOfRange,
    NoHfaBlob,
    AuditViolation,
};

struct Error {
    ErrorCode code = ErrorCode::None;
    std::size_t offset = 0;
    std::string message;

    explicit operator bool() const noexcept { return code != ErrorCode::None; }
};

class Status {
public:
    Status() = default;

    static Status success() { return Status(); }

    static Status failure(ErrorCode code, std::size_t offset, std::string message) {
        Status status;
        status.error_.code = code;
        status.error_.offset = offset;
        status.error_.message = std::move(message);
        return status;
    }

    bool ok() const noexcept { return error_.code == ErrorCode::None; }
    explicit operator bool() const noexcept { return ok(); }

    const Error& error() const noexcept { return error_; }

private:
    Error error_{};
};

template <typename T>
struct Result {
    Status status;
    T value{};

    bool ok() const noexcept { return status.ok(); }
    explicit operator bool() const noexcept { return ok(); }
};

inline std::string_view error_code_name(ErrorCode code) noexcept {
    switch (code) {
    case ErrorCode::None: return "none";
    case ErrorCode::Truncated: return "truncated";
    case ErrorCode::IllegalTag: return "illegal_tag";
    case ErrorCode::DepthLimitExceeded: return "depth_limit_exceeded";
    case ErrorCode::ElementLimitExceeded: return "element_limit_exceeded";
    case ErrorCode::UnmatchedEndTag: return "unmatched_end_tag";
    case ErrorCode::DanglingTagName: return "dangling_tag_name";
    case ErrorCode::InvalidTagName: return "invalid_tag_name";
    case ErrorCode::PayloadTooLarge: return "payload_too_large";
    case ErrorCode::TrailingData: return "trailing_data";
    case ErrorCode::HfaTooSmall: return "hfa_too_small";
    case ErrorCode::HfaBadMagic: return "hfa_bad_magic";
    case ErrorCode::HfaMisaligned: return "hfa_misaligned";
    case ErrorCode::HfaBadHeaderSize: return "hfa_bad_header_size";
    case ErrorCode::HfaSizeMismatch: return "hfa_size_mismatch";
    case ErrorCode::HfaBadTableHeader: return "hfa_bad_table_header";
    case ErrorCode::HfaDuplicateTable: return "hfa_duplicate_table";
    case ErrorCode::HfaUnknownTable: return "hfa_unknown_table";
    case ErrorCode::HfaMissingTable: return "hfa_missing_table";
    case ErrorCode::HfaUnsupportedWidth: return "hfa_unsupported_width";
    case ErrorCode::HfaBadLength: return "hfa_bad_length";
    case ErrorCode::HfaEcInvalid: return "hfa_ec_invalid";
    case ErrorCode::HfaReservedPermissionBit: return "hfa_reserved_permission_bit";
    case ErrorCode::HfaDefOutOfRange: return "hfa_def_out_of_range";
    case ErrorCode::HfaDefCycle: return "hfa_def_cycle";
    case ErrorCode::HfaRootDefaultNotSelf: return "hfa_root_default_not_self";
    case ErrorCode::HfaTransitionOverflow: return "hfa_transition_overflow";
    case ErrorCode::HfaTransitionOutOfRange: return "hfa_transition_out_of_range";
    case ErrorCode::HfaChkOutOfRange: return "hfa_chk_out_of_range";
    case ErrorCode::HfaNextOutOfRange: return "hfa_next_out_of_range";
    case ErrorCode::NoHfaBlob: return "no_hfa_blob";
    case ErrorCode::AuditViolation: return "audit_violation";
    }
    return "unknown";
}

inline std::size_t align_up(std::size_t value, std::size_t alignment) noexcept {
    if (alignment == 0) {
        return value;
    }
    const std::size_t remainder = value % alignment;
    if (remainder == 0) {
        return value;
    }
    return value + (alignment - remainder);
}

}  // namespace aaudit

#endif
