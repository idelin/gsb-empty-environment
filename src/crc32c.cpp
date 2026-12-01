#include "sctp_fw/crc32c.h"

#include <array>

namespace sctp_fw {
namespace {

constexpr std::array<std::uint32_t, 256> make_crc32c_table() noexcept {
    std::array<std::uint32_t, 256> table{};
    for (std::uint32_t i = 0; i < 256; ++i) {
        std::uint32_t value = i;
        for (std::uint32_t bit = 0; bit < 8; ++bit) {
            value = (value & 1U) != 0U ? ((value >> 1U) ^ 0x82F63B78U) : (value >> 1U);
        }
        table[static_cast<std::size_t>(i)] = value;
    }
    return table;
}

constexpr std::array<std::uint32_t, 256> kCrc32cTable = make_crc32c_table();

std::uint32_t update_crc(std::uint32_t crc, const std::uint8_t* data,
                         std::size_t length) noexcept {
    for (std::size_t i = 0; i < length; ++i) {
        const std::uint32_t index =
            (crc ^ static_cast<std::uint32_t>(data[i])) & 0xFFU;
        crc = kCrc32cTable[static_cast<std::size_t>(index)] ^ (crc >> 8U);
    }
    return crc;
}

}  // namespace

std::uint32_t crc32c(const std::uint8_t* data, std::size_t length) noexcept {
    std::uint32_t crc = 0xFFFFFFFFU;
    if (data != nullptr) {
        crc = update_crc(crc, data, length);
    }
    return crc ^ 0xFFFFFFFFU;
}

std::uint32_t sctp_checksum(const std::uint8_t* packet, std::size_t length) noexcept {
    if (packet == nullptr || length < 12U) {
        return 0;
    }

    static constexpr std::uint8_t kZeroChecksum[4] = {0, 0, 0, 0};
    std::uint32_t crc = 0xFFFFFFFFU;
    crc = update_crc(crc, packet, 8U);
    crc = update_crc(crc, kZeroChecksum, 4U);
    crc = update_crc(crc, packet + 12, length - 12U);
    return crc ^ 0xFFFFFFFFU;
}

}  // namespace sctp_fw
