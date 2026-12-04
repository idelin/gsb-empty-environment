#ifndef BITLOCKER_CONSENSUS_INTERNAL_HPP
#define BITLOCKER_CONSENSUS_INTERNAL_HPP

#include "bitlocker/bitlocker.hpp"

#include <cstring>
#include <limits>
#include <type_traits>

namespace bitlocker::detail {

constexpr std::size_t kInfoSignatureOffset = 0;
constexpr std::size_t kInfoGuidOffset = 8;
constexpr std::size_t kInfoNextNonceOffset = 24;
constexpr std::size_t kInfoReservedOffset = 28;
constexpr std::size_t kInfoMetaOffsetsOffset = 32;
constexpr std::size_t kInfoReservedTailOffset = 56;

constexpr std::size_t kMetaSizeOffset = 0;
constexpr std::size_t kMetaVersionOffset = 4;
constexpr std::size_t kMetaHeaderSizeOffset = 8;
constexpr std::size_t kMetaCopySizeOffset = 12;
constexpr std::size_t kMetaAlgorithmOffset = 16;
constexpr std::size_t kMetaGenerationOffset = 20;
constexpr std::size_t kMetaFlagsOffset = 24;

inline std::uint16_t readLe16(const std::uint8_t* pointer) {
    return static_cast<std::uint16_t>(pointer[0]) |
           static_cast<std::uint16_t>(static_cast<std::uint16_t>(pointer[1]) << 8);
}

inline std::uint32_t readLe32(const std::uint8_t* pointer) {
    return static_cast<std::uint32_t>(pointer[0]) |
           (static_cast<std::uint32_t>(pointer[1]) << 8) |
           (static_cast<std::uint32_t>(pointer[2]) << 16) |
           (static_cast<std::uint32_t>(pointer[3]) << 24);
}

inline std::uint64_t readLe64(const std::uint8_t* pointer) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < 8; ++i) {
        value |= static_cast<std::uint64_t>(pointer[i]) << (8 * i);
    }
    return value;
}

inline void writeLe16(std::uint8_t* pointer, std::uint16_t value) {
    pointer[0] = static_cast<std::uint8_t>(value & 0xFFU);
    pointer[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
}

inline void writeLe32(std::uint8_t* pointer, std::uint32_t value) {
    for (std::size_t i = 0; i < 4; ++i) {
        pointer[i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFU);
    }
}

inline void writeLe64(std::uint8_t* pointer, std::uint64_t value) {
    for (std::size_t i = 0; i < 8; ++i) {
        pointer[i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFU);
    }
}

inline bool checkedAdd(std::size_t left, std::size_t right, std::size_t& result) {
    if (left > std::numeric_limits<std::size_t>::max() - right) {
        return false;
    }
    result = left + right;
    return true;
}

inline bool rangeFits(std::size_t offset, std::size_t length, std::size_t total) {
    std::size_t end = 0;
    return checkedAdd(offset, length, end) && end <= total;
}

inline Status fail(Status status, std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
    return status;
}

inline bool hasSha256(const CryptoHost& crypto, std::string* error) {
    if (!crypto.sha256) {
        fail(Status::CryptoCallbackMissing, error,
             "SHA-256 host callback is not installed");
        return false;
    }
    return true;
}

inline bool sha256(const CryptoHost& crypto, ByteView input,
                   std::array<std::uint8_t, kSha256Size>& digest,
                   std::string* error) {
    if (!crypto.sha256) {
        fail(Status::CryptoCallbackMissing, error,
             "SHA-256 host callback is not installed");
        return false;
    }
    if (!crypto.sha256(input, digest)) {
        fail(Status::CryptoOperationFailed, error, "host SHA-256 callback failed");
        return false;
    }
    return true;
}

const Datum* findDatumByValueType(const Datum& datum, ValueType value_type);
const Datum* findDescendantByValueType(const Datum& root, ValueType value_type);

}  // namespace bitlocker::detail

#endif
