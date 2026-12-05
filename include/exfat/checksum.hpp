#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "exfat/upcase.hpp"

namespace exfat {

std::uint16_t checksum16_rotate(const std::uint8_t* bytes,
                                std::size_t size,
                                std::uint16_t initial = 0u) noexcept;

std::uint32_t checksum32_bytes(const std::uint8_t* bytes,
                               std::size_t size,
                               std::uint32_t initial = 0u) noexcept;

// exFAT directory entry set checksum. The SetChecksum field itself
// (File entry bytes 2..3) is skipped.
std::uint16_t directory_set_checksum(const std::uint8_t* entries,
                                     std::size_t slot_count) noexcept;

// exFAT NameHash over up-cased UTF-16LE code units.
std::uint16_t name_hash(const std::u16string& name,
                        const UpCaseTable& upcase) noexcept;

} // namespace exfat
