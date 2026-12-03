#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace eapaka {

using Byte = std::uint8_t;
using Bytes = std::vector<Byte>;

template <std::size_t N>
using FixedBytes = std::array<Byte, N>;

struct ByteView {
    const Byte* data = nullptr;
    std::size_t size = 0;

    ByteView() = default;
    ByteView(const Byte* p, std::size_t n) : data(p), size(n) {}

    template <std::size_t N>
    ByteView(const std::array<Byte, N>& value)
        : data(value.data()), size(value.size()) {}

    ByteView(const Bytes& value) : data(value.data()), size(value.size()) {}

    const Byte& operator[](std::size_t index) const { return data[index]; }
    bool empty() const { return size == 0; }
};

enum class Error {
    Ok = 0,
    InvalidArgument,
    CallbackFailed,
    MalformedFrame,
    EapLengthMismatch,
    UnsupportedEapType,
    ReservedNonZero,
    UnsupportedSubtype,
    TruncatedAttribute,
    InvalidAttributeLength,
    NonZeroPadding,
    DuplicateProtectedAttribute,
    MissingAttribute,
    UnexpectedAttribute,
    InvalidKdfInput,
    KdfBidMismatch,
    KdfDowngrade,
    DuplicateKdf,
    UnsupportedKdf,
    InvalidAutnLength,
    AmfSeparationBitClear,
    InvalidSqn,
    SqnReplay,
    SqnJumpTooLarge,
    ResyncLimitExceeded,
    InvalidAuts,
    AutsMacInvalid,
    MacMismatch,
    ResMismatch,
    InvalidState,
    PeerReject,
    PeerClientError,
};

struct Status {
    Error code = Error::Ok;
    std::string detail;

    Status() = default;
    Status(Error error, std::string message = {})
        : code(error), detail(std::move(message)) {}

    bool ok() const { return code == Error::Ok; }
    explicit operator bool() const { return ok(); }

    static Status success() { return Status{}; }
    static Status failure(Error error, std::string message) {
        return Status{error, std::move(message)};
    }
};

const char* error_name(Error error);
std::string error_message(const Status& status);

inline std::uint16_t load_be16(const Byte* p) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) |
                                      static_cast<std::uint16_t>(p[1]));
}

inline std::uint32_t load_be32(const Byte* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

inline std::uint64_t load_be48(const Byte* p) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < 6; ++i) {
        value = (value << 8) | p[i];
    }
    return value;
}

inline void store_be16(Byte* p, std::uint16_t value) {
    p[0] = static_cast<Byte>(value >> 8);
    p[1] = static_cast<Byte>(value & 0xffu);
}

inline void store_be32(Byte* p, std::uint32_t value) {
    p[0] = static_cast<Byte>(value >> 24);
    p[1] = static_cast<Byte>(value >> 16);
    p[2] = static_cast<Byte>(value >> 8);
    p[3] = static_cast<Byte>(value & 0xffu);
}

inline void store_be48(Byte* p, std::uint64_t value) {
    for (int i = 5; i >= 0; --i) {
        p[i] = static_cast<Byte>(value & 0xffu);
        value >>= 8;
    }
}

bool constant_time_equal(const Byte* left, const Byte* right, std::size_t length);
bool all_zero(const Byte* p, std::size_t length);
Bytes hex_decode(const std::string& text);
std::string hex_encode(ByteView value);
Bytes as_bytes(const std::string& text);

}  // namespace eapaka
