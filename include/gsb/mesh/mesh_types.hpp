#pragma once

#include <array>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace gsb::mesh {

using Byte = std::uint8_t;
using Bytes = std::vector<Byte>;

class ByteSpan {
public:
    constexpr ByteSpan() noexcept : data_(nullptr), size_(0) {}
    constexpr ByteSpan(const Byte* data, std::size_t size) noexcept
        : data_(data), size_(size) {}
    ByteSpan(const Bytes& bytes) noexcept : data_(bytes.data()), size_(bytes.size()) {}
    template <std::size_t N>
    ByteSpan(const std::array<Byte, N>& array) noexcept
        : data_(array.data()), size_(N) {}

    constexpr const Byte* data() const noexcept { return data_; }
    constexpr std::size_t size() const noexcept { return size_; }
    constexpr bool empty() const noexcept { return size_ == 0; }
    constexpr const Byte& operator[](std::size_t index) const noexcept { return data_[index]; }
    constexpr const Byte* begin() const noexcept { return data_; }
    constexpr const Byte* end() const noexcept { return data_ + size_; }

    ByteSpan subspan(std::size_t offset) const noexcept {
        return offset <= size_ ? ByteSpan(data_ + offset, size_ - offset)
                               : ByteSpan(nullptr, 0);
    }
    ByteSpan subspan(std::size_t offset, std::size_t count) const noexcept {
        if (offset >= size_) return {};
        count = std::min(count, size_ - offset);
        return ByteSpan(data_ + offset, count);
    }

private:
    const Byte* data_;
    std::size_t size_;
};

constexpr std::size_t kAesBlockSize = 16;
constexpr std::size_t kAesKeySize = 16;
constexpr std::size_t kMeshNonceSize = 13;
constexpr std::size_t kNetMicShortSize = 4;
constexpr std::size_t kNetMicLongSize = 8;
constexpr std::size_t kTransMicShortSize = 4;
constexpr std::size_t kTransMicLongSize = 8;

// Host-provided AES-128-ECB primitive. The library never links or implements
// a particular AES implementation; tests and embedders inject their own.
using AesEcbFn = void (*)(const Byte key[kAesKeySize],
                         const Byte input[kAesBlockSize],
                         Byte output[kAesBlockSize],
                         void* user_data);

struct AesEcbCallback {
    AesEcbFn fn = nullptr;
    void* user_data = nullptr;

    bool valid() const noexcept { return fn != nullptr; }
};

enum class MeshStatus : std::uint32_t {
    Ok = 0,
    InvalidArgument,
    AesCallbackMissing,
    PduTooShort,
    PduTooLong,
    BadLength,
    UnknownNid,
    NidMismatch,
    IvIndexOutOfWindow,
    InvalidSourceAddress,
    InvalidDestinationAddress,
    TtlOutOfRange,
    MicMismatch,
    NetMicMismatch,
    TransMicMismatch,
    InvalidCtlMicLength,
    InvalidTransportHeader,
    InvalidAid,
    AppKeyNotFound,
    DevKeyNotFound,
    KeyDomainMismatch,
    InvalidSegmentHeader,
    SegmentOffsetOutOfRange,
    SegmentConflict,
    SegmentIncomplete,
    Replay,
    SeqZeroMismatch,
    SubnetNotAllowed,
    SourceNotAllowed,
    DestinationNotAllowed,
    InternalError
};

const char* status_name(MeshStatus status) noexcept;
std::string status_message(MeshStatus status);

bool is_success(MeshStatus status) noexcept;

std::uint16_t read_be16(const Byte* p) noexcept;
std::uint32_t read_be24(const Byte* p) noexcept;
std::uint32_t read_be32(const Byte* p) noexcept;
void write_be16(Byte* p, std::uint16_t value) noexcept;
void write_be24(Byte* p, std::uint32_t value) noexcept;
void write_be32(Byte* p, std::uint32_t value) noexcept;

bool constant_time_equal(ByteSpan left, ByteSpan right) noexcept;

bool is_valid_unicast_address(std::uint16_t address) noexcept;

} // namespace gsb::mesh
