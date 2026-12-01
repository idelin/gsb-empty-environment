#ifndef WISCDB_CRC32C_H_
#define WISCDB_CRC32C_H_

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace wiscdb {

[[nodiscard]] std::uint32_t Crc32C(const void* data, std::size_t size) noexcept;

[[nodiscard]] std::uint32_t Crc32CExtend(std::uint32_t state, const void* data,
                                         std::size_t size) noexcept;

[[nodiscard]] inline std::uint32_t Crc32C(std::string_view data) noexcept {
  return Crc32C(data.data(), data.size());
}

}  // namespace wiscdb

#endif  // WISCDB_CRC32C_H_
