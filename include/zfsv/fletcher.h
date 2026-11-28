// ZFS Fletcher-4 checksum (256-bit: a, b, c, d running sums over 64-bit
// words), in both little-endian ("native" on x86) and big-endian
// ("byteswapped") word interpretations, as used by OpenZFS
// zio_checksum_fletcher_4_native / _byteswap.
#ifndef ZFSV_FLETCHER_H
#define ZFSV_FLETCHER_H

#include <cstddef>
#include <cstdint>

#include "zfsv/types.h"

namespace zfsv {

enum class Endian { kLittle, kBig };

// Computes the ZFS Fletcher-4 checksum of `size` bytes at `data`.
// `size` must be a multiple of 8 (all ZFS checksummed regions are).
// Behaviour is undefined-by-contract otherwise; callers in this library
// only pass sector multiples.
Checksum fletcher4(const void* data, size_t size, Endian endian);

inline Checksum fletcher4_le(const void* data, size_t size) {
    return fletcher4(data, size, Endian::kLittle);
}

inline Checksum fletcher4_be(const void* data, size_t size) {
    return fletcher4(data, size, Endian::kBig);
}

} // namespace zfsv

#endif // ZFSV_FLETCHER_H
