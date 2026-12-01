#include "smb311/bytes.hpp"

namespace smb311 {

std::uint16_t load_le16(const std::uint8_t* data) noexcept {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(data[0]) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[1]) << 8U));
}

std::uint32_t load_le32(const std::uint8_t* data) noexcept {
    return static_cast<std::uint32_t>(data[0]) |
           (static_cast<std::uint32_t>(data[1]) << 8U) |
           (static_cast<std::uint32_t>(data[2]) << 16U) |
           (static_cast<std::uint32_t>(data[3]) << 24U);
}

std::uint64_t load_le64(const std::uint8_t* data) noexcept {
    return static_cast<std::uint64_t>(load_le32(data)) |
           (static_cast<std::uint64_t>(load_le32(data + 4)) << 32U);
}

std::uint16_t load_be16(const std::uint8_t* data) noexcept {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[0]) << 8U) |
        static_cast<std::uint16_t>(data[1]));
}

std::uint32_t load_be24(const std::uint8_t* data) noexcept {
    return (static_cast<std::uint32_t>(data[0]) << 16U) |
           (static_cast<std::uint32_t>(data[1]) << 8U) |
           static_cast<std::uint32_t>(data[2]);
}

std::uint32_t load_be32(const std::uint8_t* data) noexcept {
    return (static_cast<std::uint32_t>(data[0]) << 24U) |
           (static_cast<std::uint32_t>(data[1]) << 16U) |
           (static_cast<std::uint32_t>(data[2]) << 8U) |
           static_cast<std::uint32_t>(data[3]);
}

std::uint64_t load_be64(const std::uint8_t* data) noexcept {
    return (static_cast<std::uint64_t>(load_be32(data)) << 32U) |
           static_cast<std::uint64_t>(load_be32(data + 4));
}

void store_le16(std::uint8_t* data, std::uint16_t value) noexcept {
    data[0] = static_cast<std::uint8_t>(value & 0xFFU);
    data[1] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
}

void store_le32(std::uint8_t* data, std::uint32_t value) noexcept {
    data[0] = static_cast<std::uint8_t>(value & 0xFFU);
    data[1] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
    data[2] = static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
    data[3] = static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
}

void store_le64(std::uint8_t* data, std::uint64_t value) noexcept {
    store_le32(data, static_cast<std::uint32_t>(value & 0xFFFFFFFFULL));
    store_le32(data + 4, static_cast<std::uint32_t>(value >> 32U));
}

void store_be16(std::uint8_t* data, std::uint16_t value) noexcept {
    data[0] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
    data[1] = static_cast<std::uint8_t>(value & 0xFFU);
}

void store_be24(std::uint8_t* data, std::uint32_t value) noexcept {
    data[0] = static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
    data[1] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
    data[2] = static_cast<std::uint8_t>(value & 0xFFU);
}

void store_be32(std::uint8_t* data, std::uint32_t value) noexcept {
    data[0] = static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
    data[1] = static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
    data[2] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
    data[3] = static_cast<std::uint8_t>(value & 0xFFU);
}

void store_be64(std::uint8_t* data, std::uint64_t value) noexcept {
    store_be32(data, static_cast<std::uint32_t>(value >> 32U));
    store_be32(data + 4, static_cast<std::uint32_t>(value & 0xFFFFFFFFULL));
}

std::string to_hex(ByteSpan bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string output;
    output.reserve(bytes.size * 2U);
    for (std::size_t index = 0; index < bytes.size; ++index) {
        const std::uint8_t value = bytes.data[index];
        output.push_back(kHex[(value >> 4U) & 0x0FU]);
        output.push_back(kHex[value & 0x0FU]);
    }
    return output;
}

}  // namespace smb311
