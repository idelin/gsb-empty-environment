// Bit-exact parser for the 128-byte ZFS blkptr_t.
//
// Layout (all multi-byte fields little-endian):
//   [0,   48)  dva_t blk_dva[3]
//   [48,  56)  uint64 blk_prop
//   [56,  72)  uint64 blk_pad[2]
//   [72,  80)  uint64 blk_phys_birth
//   [80,  88)  uint64 blk_birth
//   [88,  96)  uint64 blk_fill
//   [96, 128)  zio_cksum_t blk_cksum
//
// dva_t word 0: bits [0,24) asize (512B units) | bits [24,31) grid |
//               bits [32,64) vdev
// dva_t word 1: bits [0,63) offset (512B units) | bit 63 = G (gang)
//
// blk_prop: bits [0,16) lsize+1 (512B units) | bits [16,32) psize+1 |
//           bits [32,39) comp | bit 39 embedded | bits [40,48) cksum |
//           bits [48,56) type | bits [56,61) lvl | bit 62 dedup |
//           bit 63 byteorder (1 = little-endian payload)
#ifndef ZFSV_BLKPTR_H
#define ZFSV_BLKPTR_H

#include <cstdint>

#include "zfsv/types.h"

namespace zfsv {

struct DvaInfo {
    bool empty = true;
    uint64_t asize_raw = 0;  // allocated size, 512-byte units
    uint32_t vdev = 0;
    uint8_t grid = 0;
    bool gang = false;
    uint64_t offset_raw = 0; // offset, 512-byte units

    uint64_t asize_bytes() const { return asize_raw << kSectorShift; }
};

struct BlkptrInfo {
    DvaInfo dva[kDvaCount];
    uint64_t lsize_raw = 0; // stored (biased by 1), 512-byte units
    uint64_t psize_raw = 0; // stored (biased by 1), 512-byte units
    uint8_t comp = 0;
    bool embedded = false;
    uint8_t cksum = 0;
    uint8_t type = 0;
    uint8_t lvl = 0;
    bool dedup = false;
    bool byteorder = false; // 1 = little-endian payload
    uint64_t phys_birth = 0;
    uint64_t birth = 0;
    uint64_t fill = 0;
    Checksum cksum_words{};
    bool empty = true;

    uint64_t lsize_bytes() const { return (lsize_raw + 1) << kSectorShift; }
    uint64_t psize_bytes() const { return (psize_raw + 1) << kSectorShift; }
};

// Parses 128 bytes at `p` (little-endian) into a BlkptrInfo.
BlkptrInfo parse_blkptr(const uint8_t* p);

// Serializes a BlkptrInfo back to 128 bytes (used by tests/embedding tools
// that build synthetic images).
void encode_blkptr(const BlkptrInfo& bp, uint8_t* out);

// DMU object types <= 63 are SPA-owned metadata in practice; combined with
// "lvl > 0" this drives the mandatory-checksum policy.
bool is_metadata_type(uint8_t type);

} // namespace zfsv

#endif // ZFSV_BLKPTR_H
