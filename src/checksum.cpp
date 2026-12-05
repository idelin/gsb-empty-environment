#include "exfat/checksum.hpp"

namespace exfat {

std::uint16_t checksum16_rotate(const std::uint8_t* bytes,
                                std::size_t size,
                                std::uint16_t initial) noexcept {
    std::uint16_t checksum = initial;
    if (bytes == nullptr) {
        return checksum;
    }
    for (std::size_t i = 0; i < size; ++i) {
        checksum = static_cast<std::uint16_t>(
            rotate_right_16(checksum) + static_cast<std::uint16_t>(bytes[i]));
    }
    return checksum;
}

std::uint32_t checksum32_bytes(const std::uint8_t* bytes,
                               std::size_t size,
                               std::uint32_t initial) noexcept {
    std::uint32_t checksum = initial;
    if (bytes == nullptr) {
        return checksum;
    }
    for (std::size_t i = 0; i < size; ++i) {
        checksum = rotate_right_32(checksum) +
                   static_cast<std::uint32_t>(bytes[i]);
    }
    return checksum;
}

std::uint16_t directory_set_checksum(const std::uint8_t* entries,
                                     std::size_t slot_count) noexcept {
    std::uint16_t checksum = 0u;
    if (entries == nullptr) {
        return checksum;
    }
    for (std::size_t slot = 0; slot < slot_count; ++slot) {
        for (std::size_t offset = 0; offset < 32u; ++offset) {
            if (slot == 0u && (offset == 2u || offset == 3u)) {
                continue;
            }
            const std::uint8_t octet = entries[(slot * 32u) + offset];
            checksum = static_cast<std::uint16_t>(
                rotate_right_16(checksum) +
                static_cast<std::uint16_t>(octet));
        }
    }
    return checksum;
}

std::uint16_t name_hash(const std::u16string& name,
                        const UpCaseTable& upcase) noexcept {
    std::uint16_t checksum = 0u;
    for (const char16_t code_unit : name) {
        const std::uint16_t upper = upcase.to_upper(
            static_cast<std::uint16_t>(code_unit));
        checksum = static_cast<std::uint16_t>(
            rotate_right_16(checksum) + upper);
    }
    return checksum;
}

} // namespace exfat
