// lorawan11 - embeddable LoRaWAN 1.1 security verification component.
//
// Core shared types, little-endian helpers and status codes. This header is
// part of the zero-external-dependency C++17 library.
#pragma once

#include <cstddef>
#include <cstdint>
#include <array>
#include <vector>

namespace lorawan11 {

using Byte = uint8_t;

// 128-bit AES key (NwkKey / AppKey / session keys).
using Key128 = std::array<uint8_t, 16>;

// Truncated 32-bit Message Integrity Code carried at the tail of a frame.
using Mic4 = std::array<uint8_t, 4>;

// 64-bit EUI (JoinEUI / DevEUI) stored in on-wire transmission order.
using Eui64 = std::array<uint8_t, 8>;

// Non-owning contiguous byte view. It is the C++17 analogue of std::span and
// keeps the parser zero-copy: parsed structures point into the caller's buffer.
class ByteView {
public:
    ByteView() = default;
    ByteView(const uint8_t* data, std::size_t size) : data_(data), size_(size) {}
    template <std::size_t N>
    ByteView(const std::array<uint8_t, N>& array)
        : data_(array.data()), size_(N) {}
    ByteView(const std::vector<uint8_t>& bytes)
        : data_(bytes.data()), size_(bytes.size()) {}

    const uint8_t* data() const { return data_; }
    std::size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }
    uint8_t operator[](std::size_t index) const { return data_[index]; }
    const uint8_t* begin() const { return data_; }
    const uint8_t* end() const { return data_ + size_; }

    ByteView subview(std::size_t offset, std::size_t count) const {
        return ByteView(data_ + offset, count);
    }

private:
    const uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
};

// Little-endian field accessors used by every LoRaWAN multi-octet field.
inline uint16_t loadLe16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) |
           static_cast<uint16_t>(static_cast<uint16_t>(p[1]) << 8);
}

inline uint32_t loadLe32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline void storeLe16(uint8_t* p, uint16_t value) {
    p[0] = static_cast<uint8_t>(value & 0xFFu);
    p[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
}

inline void storeLe32(uint8_t* p, uint32_t value) {
    p[0] = static_cast<uint8_t>(value & 0xFFu);
    p[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>((value >> 16) & 0xFFu);
    p[3] = static_cast<uint8_t>((value >> 24) & 0xFFu);
}

// Constant-time byte comparison. Returns true only when all n bytes match.
inline bool constantTimeEqual(const uint8_t* a, const uint8_t* b, std::size_t n) {
    uint8_t diff = 0;
    for (std::size_t i = 0; i < n; ++i) {
        diff = static_cast<uint8_t>(diff | static_cast<uint8_t>(a[i] ^ b[i]));
    }
    return diff == 0;
}

// Result / failure taxonomy shared by parser, counter and security pipeline.
enum class Status : uint8_t {
    Ok = 0,
    InvalidArgument,
    FrameTooShort,
    BadMhdr,                // MType/Major inconsistent with the expected flow
    TruncatedFhdr,          // FHDR/FOpts/MIC overruns the buffer
    BadFOptsLength,
    TruncatedJoinAccept,
    BadJoinAcceptLayout,
    UnsupportedProtocol,
    ForwardingMicMismatch,  // FNwkSIntKey forwarding half / legacy MIC failed
    ServiceMicMismatch,     // SNwkSIntKey serving half failed
    MicMismatch,            // generic join MIC failure
    ReplayDetected,
    StaleFrameCounter,
    ProtocolDowngradeBlocked,
};

const char* statusToString(Status status);

}  // namespace lorawan11
