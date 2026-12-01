#include "cowbtree/crc32c.hpp"

#include <array>

namespace cowbtree {

namespace {

constexpr uint32_t CRC32C_POLYNOMIAL = 0x82F63B78U;

constexpr std::array<uint32_t, 256> make_crc32c_table() {
    std::array<uint32_t, 256> table{};
    for (uint32_t index = 0; index < table.size(); ++index) {
        uint32_t value = index;
        for (unsigned bit = 0; bit < 8U; ++bit) {
            if ((value & 1U) != 0U) {
                value = CRC32C_POLYNOMIAL ^ (value >> 1);
            } else {
                value >>= 1;
            }
        }
        table[index] = value;
    }
    return table;
}

constexpr std::array<uint32_t, 256> CRC32C_TABLE = make_crc32c_table();

}  // namespace

void Crc32c::update(const uint8_t* data, std::size_t size) noexcept {
    if (data == nullptr) {
        return;
    }
    for (std::size_t index = 0; index < size; ++index) {
        const uint32_t table_index =
            (crc_ ^ static_cast<uint32_t>(data[index])) & 0xFFU;
        crc_ = CRC32C_TABLE[table_index] ^ (crc_ >> 8);
    }
}

uint32_t Crc32c::checksum(const uint8_t* data, std::size_t size) noexcept {
    Crc32c crc;
    crc.update(data, size);
    return crc.finalize();
}

uint32_t crc32c(const void* data, std::size_t size) noexcept {
    if (data == nullptr) {
        return 0U;
    }
    return Crc32c::checksum(static_cast<const uint8_t*>(data), size);
}

}  // namespace cowbtree
