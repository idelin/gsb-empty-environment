#include "zfsv/blkptr.h"

namespace zfsv {

namespace {

constexpr uint64_t kDvaAsizeMask = 0xFFFFFFULL; // 24 bits
constexpr uint64_t kDvaOffsetMask = 0x7FFFFFFFFFFFFFFFULL; // 63 bits

} // namespace

BlkptrInfo parse_blkptr(const uint8_t* p) {
    BlkptrInfo bp;
    for (size_t i = 0; i < kDvaCount; ++i) {
        const uint64_t w0 = read_le64(p + i * 16);
        const uint64_t w1 = read_le64(p + i * 16 + 8);
        DvaInfo& d = bp.dva[i];
        d.asize_raw = w0 & kDvaAsizeMask;
        d.grid = static_cast<uint8_t>((w0 >> 24) & 0x7FU);
        d.vdev = static_cast<uint32_t>(w0 >> 32);
        d.offset_raw = w1 & kDvaOffsetMask;
        d.gang = (w1 >> 63) != 0;
        d.empty = (w0 == 0 && w1 == 0);
    }
    const uint64_t prop = read_le64(p + 48);
    bp.lsize_raw = prop & 0xFFFFU;
    bp.psize_raw = (prop >> 16) & 0xFFFFU;
    bp.comp = static_cast<uint8_t>((prop >> 32) & 0x7FU);
    bp.embedded = ((prop >> 39) & 1U) != 0;
    bp.cksum = static_cast<uint8_t>((prop >> 40) & 0xFFU);
    bp.type = static_cast<uint8_t>((prop >> 48) & 0xFFU);
    bp.lvl = static_cast<uint8_t>((prop >> 56) & 0x1FU);
    bp.dedup = ((prop >> 62) & 1U) != 0;
    bp.byteorder = ((prop >> 63) & 1U) != 0;
    bp.phys_birth = read_le64(p + 72);
    bp.birth = read_le64(p + 80);
    bp.fill = read_le64(p + 88);
    for (size_t i = 0; i < 4; ++i) {
        bp.cksum_words.word[i] = read_le64(p + 96 + i * 8);
    }
    // BP_IS_EMPTY(): null identity DVA and zero birth txg.
    bp.empty = bp.dva[0].empty && bp.birth == 0;
    return bp;
}

void encode_blkptr(const BlkptrInfo& bp, uint8_t* out) {
    for (size_t i = 0; i < kDvaCount; ++i) {
        const DvaInfo& d = bp.dva[i];
        if (d.empty) {
            write_le64(out + i * 16, 0);
            write_le64(out + i * 16 + 8, 0);
            continue;
        }
        const uint64_t w0 = (d.asize_raw & kDvaAsizeMask) |
                            (static_cast<uint64_t>(d.grid & 0x7FU) << 24) |
                            (static_cast<uint64_t>(d.vdev) << 32);
        const uint64_t w1 = (d.offset_raw & kDvaOffsetMask) |
                            (d.gang ? (1ULL << 63) : 0ULL);
        write_le64(out + i * 16, w0);
        write_le64(out + i * 16 + 8, w1);
    }
    uint64_t prop = 0;
    prop |= bp.lsize_raw & 0xFFFFU;
    prop |= (bp.psize_raw & 0xFFFFU) << 16;
    prop |= static_cast<uint64_t>(bp.comp & 0x7FU) << 32;
    prop |= bp.embedded ? (1ULL << 39) : 0ULL;
    prop |= static_cast<uint64_t>(bp.cksum) << 40;
    prop |= static_cast<uint64_t>(bp.type) << 48;
    prop |= static_cast<uint64_t>(bp.lvl & 0x1FU) << 56;
    prop |= bp.dedup ? (1ULL << 62) : 0ULL;
    prop |= bp.byteorder ? (1ULL << 63) : 0ULL;
    write_le64(out + 48, prop);
    write_le64(out + 56, 0); // blk_pad[0]
    write_le64(out + 64, 0); // blk_pad[1]
    write_le64(out + 72, bp.phys_birth);
    write_le64(out + 80, bp.birth);
    write_le64(out + 88, bp.fill);
    for (size_t i = 0; i < 4; ++i) {
        write_le64(out + 96 + i * 8, bp.cksum_words.word[i]);
    }
}

bool is_metadata_type(uint8_t type) {
    // DMU_OT_NONE (0) is not metadata; SPA-owned object types occupy
    // 1..63, DMU_OTN_* user types start at 0x40.
    return type >= 1 && type < 0x40;
}

} // namespace zfsv
