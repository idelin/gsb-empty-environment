#include "crc32.hpp"

namespace cramfs_guard::detail {

std::uint32_t crc32Ieee(const std::uint8_t* data, std::size_t length) {
    static std::uint32_t table[256];
    static bool table_initialized = false;
    if (!table_initialized) {
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t crc = i;
            for (int bit = 0; bit < 8; ++bit) {
                crc = (crc & 1U) ? (0xEDB88320U ^ (crc >> 1)) : (crc >> 1);
            }
            table[i] = crc;
        }
        table_initialized = true;
    }

    std::uint32_t crc = 0xFFFFFFFFU;
    for (std::size_t i = 0; i < length; ++i) {
        crc = table[(crc ^ data[i]) & 0xFFU] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFU;
}

}  // namespace cramfs_guard::detail
