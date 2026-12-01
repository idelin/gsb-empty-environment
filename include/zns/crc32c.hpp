#pragma once

#include <cstddef>
#include <cstdint>

namespace zns {

uint32_t crc32c_update(uint32_t running_crc, const uint8_t* data,
                       std::size_t length) noexcept;

uint32_t crc32c(const uint8_t* data, std::size_t length) noexcept;

uint32_t crc32c(const void* data, std::size_t length) noexcept;

}  // namespace zns
