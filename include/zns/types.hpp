#pragma once

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace zns {

enum class ErrorCode {
    InvalidArgument,
    OutOfRange,
    DeviceError,
    CorruptMetadata,
    GeometryMismatch,
    ZoneNotFound,
    ZoneStateConflict,
    OpenZoneLimit,
    ActiveZoneLimit,
    ZoneFull,
    ZoneBusy,
    ZoneHasValidData,
    MappingNotFound,
    NoEvictableZone,
    MetadataFull,
    InvariantViolation
};

const char* errorCodeName(ErrorCode code) noexcept;

class ZnsError : public std::runtime_error {
public:
    ZnsError(ErrorCode code, const std::string& message)
        : std::runtime_error(message), code_(code) {}

    ErrorCode code() const noexcept { return code_; }

private:
    ErrorCode code_;
};

[[noreturn]] void throwError(ErrorCode code, const std::string& message);

class ByteSpan {
public:
    ByteSpan() noexcept = default;

    ByteSpan(const uint8_t* data, std::size_t size) noexcept
        : data_(data), size_(size) {}

    ByteSpan(const std::vector<uint8_t>& bytes) noexcept
        : data_(bytes.data()), size_(bytes.size()) {}

    template <std::size_t N>
    ByteSpan(const uint8_t (&bytes)[N]) noexcept
        : data_(bytes), size_(N) {}

    const uint8_t* data() const noexcept { return data_; }
    std::size_t size() const noexcept { return size_; }
    bool empty() const noexcept { return size_ == 0; }

private:
    const uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
};

}  // namespace zns
