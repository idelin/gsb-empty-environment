#pragma once

#include <cstddef>
#include <cstdint>

namespace sscp {

// RFC 5869 HKDF-SHA256. out_len must not exceed 255*32.
bool hkdf_sha256(const std::uint8_t* salt, std::size_t salt_len,
                 const std::uint8_t* ikm, std::size_t ikm_len,
                 const std::uint8_t* info, std::size_t info_len,
                 std::uint8_t* out, std::size_t out_len);

} // namespace sscp
