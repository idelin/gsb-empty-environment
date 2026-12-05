#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

namespace exfat {

constexpr std::uint32_t kFirstCluster = 2u;
constexpr std::uint32_t kFatFree = 0x00000000u;
constexpr std::uint32_t kFatEof = 0xFFFFFFFFu;
constexpr std::uint32_t kFatBad = 0xFFFFFFF7u;
constexpr std::uint32_t kFatEofMin = 0xFFFFFFF8u;

inline bool is_fat_eof(std::uint32_t value) noexcept {
    return value >= kFatEofMin;
}

enum class Error {
    None = 0,
    InvalidArgument,
    OutOfRange,
    OutOfSpace,
    BitmapCorrupt,
    FatCorrupt,
    ChainCycle,
    ChainLengthMismatch,
    ChecksumMismatch,
    NameHashMismatch,
    EntryTypeMismatch,
    EntryLayoutMismatch,
    EntryDeleted,
    NameTooLong,
    InvalidName,
    ValidDataLengthExceedsDataLength,
    NotFound,
    AlreadyExists,
    DeviceError,
    Unsupported
};

const char* error_message(Error error) noexcept;

class Status {
public:
    Status() noexcept = default;
    Status(Error error) noexcept : error_(error) {}

    bool ok() const noexcept { return error_ == Error::None; }
    explicit operator bool() const noexcept { return ok(); }
    Error error() const noexcept { return error_; }

    void clear() noexcept { error_ = Error::None; }

private:
    Error error_ = Error::None;
};

template <typename T>
class Result {
public:
    Result(T value) : ok_(true), error_(Error::None), value_(std::move(value)) {}
    Result(Error error) : ok_(false), error_(error), value_() {}

    bool ok() const noexcept { return ok_; }
    explicit operator bool() const noexcept { return ok_; }
    Error error() const noexcept { return ok_ ? Error::None : error_; }

    T& value() noexcept { return *value_; }
    const T& value() const noexcept { return *value_; }
    T&& take() noexcept { return std::move(*value_); }

private:
    bool ok_;
    Error error_;
    std::optional<T> value_;
};

inline std::uint16_t read_le16(const std::uint8_t* data) noexcept {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(data[0]) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[1]) << 8u));
}

inline std::uint32_t read_le32(const std::uint8_t* data) noexcept {
    return static_cast<std::uint32_t>(data[0]) |
           (static_cast<std::uint32_t>(data[1]) << 8u) |
           (static_cast<std::uint32_t>(data[2]) << 16u) |
           (static_cast<std::uint32_t>(data[3]) << 24u);
}

inline std::uint64_t read_le64(const std::uint8_t* data) noexcept {
    std::uint64_t value = 0;
    for (unsigned int i = 0; i < 8u; ++i) {
        value |= static_cast<std::uint64_t>(data[i]) << (8u * i);
    }
    return value;
}

inline void write_le16(std::uint8_t* data, std::uint16_t value) noexcept {
    data[0] = static_cast<std::uint8_t>(value & 0xFFu);
    data[1] = static_cast<std::uint8_t>((value >> 8u) & 0xFFu);
}

inline void write_le32(std::uint8_t* data, std::uint32_t value) noexcept {
    data[0] = static_cast<std::uint8_t>(value & 0xFFu);
    data[1] = static_cast<std::uint8_t>((value >> 8u) & 0xFFu);
    data[2] = static_cast<std::uint8_t>((value >> 16u) & 0xFFu);
    data[3] = static_cast<std::uint8_t>((value >> 24u) & 0xFFu);
}

inline void write_le64(std::uint8_t* data, std::uint64_t value) noexcept {
    for (unsigned int i = 0; i < 8u; ++i) {
        data[i] = static_cast<std::uint8_t>((value >> (8u * i)) & 0xFFu);
    }
}

inline std::uint16_t rotate_right_16(std::uint16_t value) noexcept {
    std::uint16_t result = static_cast<std::uint16_t>(value >> 1u);
    if ((value & 1u) != 0u) {
        result = static_cast<std::uint16_t>(result | 0x8000u);
    }
    return result;
}

inline std::uint32_t rotate_right_32(std::uint32_t value) noexcept {
    std::uint32_t result = value >> 1u;
    if ((value & 1u) != 0u) {
        result |= 0x80000000u;
    }
    return result;
}

inline Error clusters_for_length(std::uint64_t length,
                                 std::uint32_t cluster_size,
                                 std::uint32_t* out_clusters) noexcept {
    if (cluster_size == 0u || out_clusters == nullptr) {
        return Error::InvalidArgument;
    }
    if (length == 0u) {
        *out_clusters = 0u;
        return Error::None;
    }
    const std::uint64_t count =
        (length / static_cast<std::uint64_t>(cluster_size)) +
        ((length % static_cast<std::uint64_t>(cluster_size)) == 0u ? 0u : 1u);
    if (count > static_cast<std::uint64_t>(0xFFFFFFFEu)) {
        return Error::OutOfRange;
    }
    *out_clusters = static_cast<std::uint32_t>(count);
    return Error::None;
}

} // namespace exfat
