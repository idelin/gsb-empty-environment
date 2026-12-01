#include "zns/crc32c.hpp"

namespace zns {

namespace {

constexpr uint32_t kCrc32cPolynomial = 0x82F63B78U;

}  // namespace

uint32_t crc32c_update(uint32_t running_crc, const uint8_t* data,
                       std::size_t length) noexcept {
    uint32_t crc = running_crc;
    for (std::size_t index = 0; index < length; ++index) {
        crc ^= static_cast<uint32_t>(data[index]);
        for (int bit = 0; bit < 8; ++bit) {
            const uint32_t low_bit = crc & 1U;
            crc >>= 1;
            if (low_bit != 0U) {
                crc ^= kCrc32cPolynomial;
            }
        }
    }
    return crc;
}

uint32_t crc32c(const uint8_t* data, std::size_t length) noexcept {
    const uint32_t running = crc32c_update(0xFFFFFFFFU, data, length);
    return running ^ 0xFFFFFFFFU;
}

uint32_t crc32c(const void* data, std::size_t length) noexcept {
    return crc32c(static_cast<const uint8_t*>(data), length);
}

}  // namespace zns
