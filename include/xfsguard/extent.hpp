// SPDX-License-Identifier: MIT
//
// extent.hpp - Decoder/encoder for the XFS 128-bit bit-packed BMAP extent
// record and checked interval arithmetic.

#pragma once

#include "xfsguard/endian.hpp"
#include "xfsguard/format.hpp"

#include <cstdint>
#include <limits>

namespace xfsguard {

// In-core representation of one decoded xfs_bmbt_rec.
struct ExtentRecord {
    bool state = false;          // br_state: true = unwritten/preallocated
    uint64_t startOff = 0;       // br_startoff (54 bits, logical blocks)
    uint64_t startBlock = 0;     // br_startblock (52 bits, physical fsb)
    uint32_t blockCount = 0;     // br_blockcount (21 bits)
};

// Decode a 16-byte big-endian packed extent record.  The bit layout is:
//   l0 (bytes 0..7, BE u64):
//     bit 63      : br_state
//     bits 62..9  : br_startoff (54 bits)
//     bits 8..0   : high 9 bits of br_startblock
//   l1 (bytes 8..15, BE u64):
//     bits 63..21 : low 43 bits of br_startblock
//     bits 20..0  : br_blockcount (21 bits)
inline ExtentRecord decodeBmbtRec(const uint8_t record[BMBT_REC_SIZE]) {
    const uint64_t l0 = beLoad64(record);
    const uint64_t l1 = beLoad64(record + 8);

    ExtentRecord extent;
    extent.state = ((l0 >> 63) & 1ULL) != 0;
    extent.startOff = (l0 >> 9) & BMBT_STARTOFF_MAX;
    extent.startBlock = ((l0 & 0x1FFULL) << 43) | (l1 >> 21);
    extent.blockCount =
        static_cast<uint32_t>(l1 & static_cast<uint64_t>(BMBT_BLOCKCOUNT_MAX));
    return extent;
}

// Encode an in-core extent back into the 16-byte on-disk packed form.
// Values are masked to their field widths; callers performing validation
// must reject out-of-range values before encoding untrusted input.
inline void encodeBmbtRec(uint8_t record[BMBT_REC_SIZE],
                          const ExtentRecord& extent) {
    const uint64_t startOff = extent.startOff & BMBT_STARTOFF_MAX;
    const uint64_t startBlock = extent.startBlock & BMBT_STARTBLOCK_MAX;
    const uint64_t blockCount =
        static_cast<uint64_t>(extent.blockCount) & BMBT_BLOCKCOUNT_MAX;

    const uint64_t l0 =
        (static_cast<uint64_t>(extent.state ? 1 : 0) << 63) |
        (startOff << 9) |
        ((startBlock >> 43) & 0x1FFULL);
    const uint64_t l1 =
        ((startBlock & ((1ULL << 43) - 1)) << 21) | blockCount;

    beStore64(record, l0);
    beStore64(record + 8, l1);
}

// Checked addition `start + length` for 64-bit block intervals.
// Returns true (and leaves *end untouched) on overflow.
inline bool intervalEndOverflow(uint64_t start, uint64_t length,
                                uint64_t* end) {
    if (length > std::numeric_limits<uint64_t>::max() - start) {
        return true;
    }
    if (end != nullptr) {
        *end = start + length;
    }
    return false;
}

} // namespace xfsguard
