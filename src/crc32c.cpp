#include "vhdx_audit/crc32c.hpp"

namespace vhdx_audit {

namespace {

constexpr std::uint32_t kCrc32cReflectedPoly = 0x82F63B78u;

struct CrcTable {
    std::uint32_t entries[256]{};

    CrcTable() {
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t crc = i;
            for (int bit = 0; bit < 8; ++bit) {
                crc = (crc & 1u) != 0 ? (crc >> 1) ^ kCrc32cReflectedPoly : (crc >> 1);
            }
            entries[i] = crc;
        }
    }
};

const CrcTable& crcTable() {
    static const CrcTable table;
    return table;
}

}  // namespace

std::uint32_t crc32c(const std::uint8_t* data, std::size_t length) noexcept {
    if (data == nullptr || length == 0) {
        return 0u;
    }
    const CrcTable& table = crcTable();
    std::uint32_t crc = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < length; ++i) {
        const std::uint32_t index = (crc ^ static_cast<std::uint32_t>(data[i])) & 0xFFu;
        crc = table.entries[index] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFu;
}

}  // namespace vhdx_audit
