#ifndef CRAMFS_GUARD_SRC_CRC32_HPP
#define CRAMFS_GUARD_SRC_CRC32_HPP

#include <cstddef>
#include <cstdint>

namespace cramfs_guard::detail {

/// Standard CRC-32/ISO-HDLC (the zlib/PNG polynomial 0xEDB88320 reflected,
/// init/xorout 0xFFFFFFFF).
std::uint32_t crc32Ieee(const std::uint8_t* data, std::size_t length);

}  // namespace cramfs_guard::detail

#endif
