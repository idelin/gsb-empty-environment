// Uberblock parsing and vdev label uberblock-array scanning.
//
// uberblock_t (1024 bytes, little-endian):
//   [0,   8)   ub_magic    = 0x00BAB10C
//   [8,   16)  ub_version
//   [16,  24)  ub_txg
//   [24,  32)  ub_guid_sum
//   [32,  40)  ub_timestamp
//   [40, 168)  blkptr_t ub_rootbp
//   [168, 176) ub_software_version
//   ...        (mmp / checkpoint fields, reserved)
//   [984,1024) zio_eck_t tail (see eck.h)
//
// The 128 KB uberblock array lives at offset 0x20000 inside each 256 KB
// vdev label. Slot stride is max(1024, 1 << ashift): 128 slots for
// ashift=9 (1 KB), 32 slots for ashift=12 (4 KB).
#ifndef ZFSV_UBERBLOCK_H
#define ZFSV_UBERBLOCK_H

#include <cstdint>
#include <vector>

#include "zfsv/image.h"
#include "zfsv/types.h"

namespace zfsv {

// Absolute byte offsets of the four vdev labels for an image of `size`
// bytes. Requires size >= kDataRegionBase + kTailReserve.
std::array<uint64_t, 4> vdev_label_offsets(uint64_t image_size);

// Uberblock slot stride in bytes for a given ashift.
uint64_t uberblock_slot_stride(uint32_t ashift);

enum class UberblockParseResult {
    kOk,
    kBadMagic,   // ub_magic mismatch (empty or foreign slot)
    kBadEckMagic, // zec_magic mismatch
    kBadChecksum // Fletcher-4 label checksum mismatch
};

// Parses and cryptographically verifies one 1024-byte uberblock candidate
// located at absolute byte offset `phys_offset` in the image.
UberblockParseResult parse_uberblock(const uint8_t* block,
                                     uint64_t phys_offset,
                                     UberblockInfo& out);

struct UberblockScanResult {
    std::vector<UberblockInfo> valid; // all uberblocks that fully verified
    UberblockScanStats stats;
};

// Scans the uberblock arrays of all four vdev labels. Findings are
// appended for slots whose magic matched but whose tail checksum did not
// (classic high-txg forgery attempt).
UberblockScanResult scan_uberblocks(const IImage& img, uint32_t ashift,
                                    std::vector<Finding>& findings);

// Selects the active uberblock: the valid uberblock with the highest
// ub_txg. Returns Status::UberblockConflict when two verified uberblocks
// share the top txg but carry different root block pointers (label
// split/tamper indicator).
Status select_active_uberblock(const std::vector<UberblockInfo>& valid,
                               UberblockInfo& active, std::string& message);

} // namespace zfsv

#endif // ZFSV_UBERBLOCK_H
