// knx_firewall - zero-dependency C++17 verification library for KNXnet/IP
// Secure Wrapper (Service Type 0x0950, ISO 22510) and its decrypted cEMI
// payload.
//
// This header provides the small shared byte/buffer and error primitives used
// by every module. The library itself never links or implements a cipher:
// AES-128-CCM verify/decrypt is supplied by the caller through an injected
// callback (see secure_wrapper.hpp).

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace knxfw {

using Byte = std::uint8_t;
using ByteVector = std::vector<Byte>;

// Non-owning view over a contiguous byte range. This is the C++17 analogue
// of std::span (which is only available in C++20).
class ByteView {
public:
    ByteView() = default;

    ByteView(const Byte* data, std::size_t size) : data_(data), size_(size) {}

    ByteView(const ByteVector& buffer)
        : data_(buffer.empty() ? nullptr : buffer.data()), size_(buffer.size()) {}

    template <std::size_t N>
    ByteView(const std::array<Byte, N>& array) : data_(array.data()), size_(N) {}

    const Byte* data() const noexcept { return data_; }
    std::size_t size() const noexcept { return size_; }
    bool empty() const noexcept { return size_ == 0; }

    Byte operator[](std::size_t index) const noexcept { return data_[index]; }

    bool operator==(const ByteView& other) const {
        if (size_ != other.size_) {
            return false;
        }
        for (std::size_t i = 0; i < size_; ++i) {
            if (data_[i] != other.data_[i]) {
                return false;
            }
        }
        return true;
    }

    bool operator!=(const ByteView& other) const { return !(*this == other); }

    ByteView subview(std::size_t offset, std::size_t length) const {
        return ByteView(data_ + offset, length);
    }

    ByteView slice(std::size_t offset) const {
        if (offset >= size_) {
            return ByteView{};
        }
        return ByteView(data_ + offset, size_ - offset);
    }

private:
    const Byte* data_ = nullptr;
    std::size_t size_ = 0;
};

// Big-endian (network byte order) decode helpers.
inline std::uint16_t beLoadU16(const Byte* pointer) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(pointer[0]) << 8) |
                                      static_cast<std::uint16_t>(pointer[1]));
}

// Decode a 48-bit big-endian unsigned value (six octets). The result occupies
// the low 48 bits of the returned 64-bit integer.
inline std::uint64_t beLoadU48(const Byte* pointer) {
    std::uint64_t value = 0;
    for (int i = 0; i < 6; ++i) {
        value = (value << 8) | static_cast<std::uint64_t>(pointer[i]);
    }
    return value;
}

inline void beStoreU16(Byte* pointer, std::uint16_t value) {
    pointer[0] = static_cast<Byte>((value >> 8) & 0xFFu);
    pointer[1] = static_cast<Byte>(value & 0xFFu);
}

inline void beStoreU48(Byte* pointer, std::uint64_t value) {
    for (int i = 5; i >= 0; --i) {
        pointer[i] = static_cast<Byte>(value & 0xFFu);
        value >>= 8;
    }
}

// Classification of every rejection produced by the verification pipeline.
// Codes are stable across releases and are safe to assert on in tests and
// firewall integration code.
enum class ErrorCode {
    Ok = 0,

    // Outer frame / wrapper structural problems.
    BufferTooShort,                 // Not enough bytes for the declared fields.
    BadHeaderLength,                // KNXnet/IP header length is not 0x06.
    BadProtocolVersion,             // KNXnet/IP protocol version is not 0x10.
    BadServiceType,                 // Service Type is not 0x0950 Secure Wrapper.
    TotalLengthMismatch,            // Total Length field differs from buffer size.
    ReservedFieldViolation,         // Reserved/fixed fields or reserved bits tampered.

    // Cryptographic stage.
    CryptoCallbackMissing,          // No AES-128-CCM callback was injected.
    CcmAuthenticationFailed,        // CCM MIC verification failed (AAD/cipher/MAC).

    // Freshness / replay stage, keyed by (SessionID, SerialNumber).
    ReplayDetected,                 // Duplicate or stale (out-of-window) sequence.
    SequenceSaturated,              // Sequence equals 0xFFFFFFFFFFFF (saturation).
    SequenceWrapDetected,           // 48-bit counter wrap observed.

    // Inner cEMI stage.
    CemiTruncated,                  // cEMI fixed fields or NPDU run past the payload.
    CemiAdditionalInfoTruncated,     // Additional Information TLV chain overruns.
    CemiUnsupportedMessageCode,     // Message Code is not an L_Data family code.

    // Policy stage.
    AclDenied,                      // Sender has no write right to the group address.
    SecurityLevelInsufficient,      // Frame security level below ACL/group requirement.

    InternalError
};

const char* errorCodeToString(ErrorCode code);
std::string errorCodeDescription(ErrorCode code);

}  // namespace knxfw
