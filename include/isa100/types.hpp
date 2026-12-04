#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace isa100 {

using Byte = std::uint8_t;
using Bytes = std::vector<Byte>;

inline constexpr std::size_t kAes128KeyBytes = 16;
inline constexpr std::size_t kAesBlockBytes = 16;
inline constexpr std::size_t kNonceBytes = 13;
inline constexpr Byte kFrameFormatVersion = 0x10;

// Minimal non-owning contiguous view. std::span is C++20; this keeps the
// engine buildable under strict C++17 with the same ergonomics.
template <typename T>
class Span {
public:
    Span() noexcept = default;
    Span(T* data, std::size_t size) noexcept : data_(data), size_(size) {}

    template <std::size_t N>
    Span(T (&array)[N]) noexcept : data_(array), size_(N) {}

    template <typename U, std::size_t N>
    Span(std::array<U, N>& array) noexcept : data_(array.data()), size_(N) {}

    template <typename U, std::size_t N>
    Span(const std::array<U, N>& array) noexcept : data_(array.data()), size_(N) {}

    Span(std::vector<std::remove_const_t<T>>& vec) noexcept
        : data_(vec.data()), size_(vec.size()) {}

    Span(const std::vector<std::remove_const_t<T>>& vec) noexcept
        : data_(vec.data()), size_(vec.size()) {}

    T* data() const noexcept { return data_; }
    std::size_t size() const noexcept { return size_; }
    bool empty() const noexcept { return size_ == 0; }

    T& operator[](std::size_t index) const noexcept { return data_[index]; }
    T* begin() const noexcept { return data_; }
    T* end() const noexcept { return data_ + size_; }

    Span subspan(std::size_t offset, std::size_t count = kNpos) const noexcept {
        const std::size_t available = offset <= size_ ? size_ - offset : 0;
        const std::size_t length = count == kNpos || count > available ? available : count;
        return Span(data_ + offset, length);
    }

private:
    static constexpr std::size_t kNpos = static_cast<std::size_t>(-1);
    T* data_ = nullptr;
    std::size_t size_ = 0;
};

using ByteSpan = Span<const Byte>;
using MutableByteSpan = Span<Byte>;

enum class ErrorCode : std::uint32_t {
    Ok = 0,
    InvalidArgument,
    TruncatedFrame,
    LengthOutOfBounds,
    FrameTooLarge,
    TrailingPlaintext,
    MalformedFrame,
    MalformedSecurityHeader,
    UnsupportedSecurityLevel,
    MicLengthDowngrade,
    PolicyViolation,
    MicInvalid,
    KeyNotFound,
    KeyRoleViolation,
    UnknownPeer,
    CrossSubnetInjection,
    ShortAddressMismatch,
    NonceReuse,
    ReplayDetected,
    CryptoError,
};

const char* error_code_name(ErrorCode code);

struct Status {
    ErrorCode code = ErrorCode::Ok;
    std::string message;

    bool ok() const noexcept { return code == ErrorCode::Ok; }
    explicit operator bool() const noexcept { return ok(); }

    static Status success() { return Status{}; }

    static Status failure(ErrorCode code, std::string message = {}) {
        return Status{code, std::move(message)};
    }
};

// Lightweight result carrier for C++17 (no std::expected).
template <typename T>
class Result {
public:
    Result(T value) : value_(std::move(value)), status_(Status::success()) {}
    Result(Status status) : status_(std::move(status)) {}

    bool ok() const noexcept { return status_.ok(); }
    const Status& status() const noexcept { return status_; }
    const T& value() const& noexcept { return value_; }
    T& value() & noexcept { return value_; }
    T take() && { return std::move(value_); }

private:
    T value_{};
    Status status_;
};

inline void put_be16(Byte* out, std::uint16_t value) {
    out[0] = static_cast<Byte>(value >> 8);
    out[1] = static_cast<Byte>(value & 0xFFu);
}

inline std::uint16_t get_be16(const Byte* in) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(in[0]) << 8) | in[1]);
}

inline void put_be32(Byte* out, std::uint32_t value) {
    out[0] = static_cast<Byte>(value >> 24);
    out[1] = static_cast<Byte>(value >> 16);
    out[2] = static_cast<Byte>(value >> 8);
    out[3] = static_cast<Byte>(value & 0xFFu);
}

inline std::uint32_t get_be32(const Byte* in) {
    return (static_cast<std::uint32_t>(in[0]) << 24) |
           (static_cast<std::uint32_t>(in[1]) << 16) |
           (static_cast<std::uint32_t>(in[2]) << 8) |
           static_cast<std::uint32_t>(in[3]);
}

// 40-bit big-endian (ISA100.11a ASN). Caller guarantees value < 2^40.
inline void put_be40(Byte* out, std::uint64_t value) {
    out[0] = static_cast<Byte>((value >> 32) & 0xFFu);
    out[1] = static_cast<Byte>((value >> 24) & 0xFFu);
    out[2] = static_cast<Byte>((value >> 16) & 0xFFu);
    out[3] = static_cast<Byte>((value >> 8) & 0xFFu);
    out[4] = static_cast<Byte>(value & 0xFFu);
}

inline std::uint64_t get_be40(const Byte* in) {
    return (static_cast<std::uint64_t>(in[0]) << 32) |
           (static_cast<std::uint64_t>(in[1]) << 24) |
           (static_cast<std::uint64_t>(in[2]) << 16) |
           (static_cast<std::uint64_t>(in[3]) << 8) |
           static_cast<std::uint64_t>(in[4]);
}

inline void put_be64(Byte* out, std::uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        out[i] = static_cast<Byte>((value >> (56 - 8 * i)) & 0xFFu);
    }
}

inline std::uint64_t get_be64(const Byte* in) {
    std::uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
        value = (value << 8) | static_cast<std::uint64_t>(in[i]);
    }
    return value;
}

inline bool constant_time_equal(ByteSpan left, ByteSpan right) {
    if (left.size() != right.size()) {
        return false;
    }
    Byte difference = 0;
    for (std::size_t i = 0; i < left.size(); ++i) {
        difference = static_cast<Byte>(difference ^ left[i] ^ right[i]);
    }
    return difference == 0;
}

} // namespace isa100
