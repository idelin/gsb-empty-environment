// Synthetic, self-consistent UFS2 image builder for the unit tests and for
// generating CLI fixtures. It writes the canonical on-disk layout documented
// in src/ufs2_codec.hpp and can deliberately inject every anomaly class the
// auditor must detect. Header-only so the test binary and any future test
// driver can share the exact same fixture factory.

#pragma once

#include "ufs2_audit/ufs2_audit.hpp"
#include "../src/ufs2_codec.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace ufs2audit_tests {

using ufs2audit::crc32cCastagnoli;
using namespace ufs2audit::codec;

struct BuildConfig {
    std::uint32_t fsize = 4096;
    std::uint32_t bsize = 32768;
    std::uint32_t ncg = 4;
    std::uint32_t ipg = 128;
    std::uint32_t fpg = 256;
    std::uint64_t sb_offset = kSbOffsetUfs2;
    ByteOrder order = ByteOrder::Little;
};

// CG-relative layout used by the builder (and understood by the auditor's
// reserved-region policy):
//   fragment [0, R)      : cylinder group header block (struct cg + arrays +
//                          both allocation bitmaps)
//   fragment [8, 16)     : inode table (ipg * 256 == 32768 bytes)
//   fragment [16, 18)    : primary superblock at byte 64 KiB (fsize 4096)
//   fragment [24, fpg)   : data / indirect block area
//   fragment [64, 66)    : canonical 256 KiB superblock search window
constexpr std::uint32_t kCgHeaderFragStart = 0;
constexpr std::uint32_t kIblkno = 8;   // CG-relative fragment offset of inode table
constexpr std::uint32_t kDblkno = 24;  // CG-relative fragment offset of data area
constexpr std::size_t kCgBtotOff = 160;
constexpr std::size_t kCgBoff = 192;      // fragment free bitmap
constexpr std::size_t kCgIusedOff = 256;   // inode used bitmap

class ImageBuilder {
public:
    explicit ImageBuilder(BuildConfig config = {}) : cfg_(config) {
        const std::uint64_t imageBytes =
            static_cast<std::uint64_t>(cfg_.ncg) * cfg_.fpg * cfg_.fsize;
        image_.assign(static_cast<std::size_t>(imageBytes), 0);
        nextDataFrag_ = kDblkno;

        for (std::uint32_t g = 0; g < cfg_.ncg; ++g) {
            buildCylinderGroup(g);
        }
        initFragmentBitmaps();
        writeSuperblock(cfg_.sb_offset);
    }

    const BuildConfig& config() const { return cfg_; }
    std::vector<std::uint8_t>& bytes() { return image_; }
    const std::vector<std::uint8_t>& bytes() const { return image_; }
    std::vector<std::uint8_t> take() { return std::move(image_); }

    std::uint32_t fragsPerBlock() const { return cfg_.bsize / cfg_.fsize; }

    std::uint64_t cgBaseByte(std::uint32_t cg) const {
        return static_cast<std::uint64_t>(cg) * cfg_.fpg * cfg_.fsize;
    }

    std::uint64_t inodeByte(std::uint32_t ino) const {
        const std::uint32_t cg = ino / cfg_.ipg;
        const std::uint32_t cgino = ino % cfg_.ipg;
        return cgBaseByte(cg) +
               static_cast<std::uint64_t>(kIblkno) * cfg_.fsize +
               static_cast<std::uint64_t>(cgino) * kDinodeSize;
    }

    void putU16(std::size_t off, std::uint16_t value) {
        writeU16(image_.data() + off, value, cfg_.order);
    }
    void putU32(std::size_t off, std::uint32_t value) {
        writeU32(image_.data() + off, value, cfg_.order);
    }
    void putI64(std::size_t off, std::int64_t value) {
        writeI64(image_.data() + off, value, cfg_.order);
    }

    // Allocate one fs_bsize block (R fragments, block aligned) in CG0's data
    // area, marking every fragment allocated in the CG fragment bitmap.
    std::uint64_t allocBlock(const std::vector<std::uint8_t>& fill = {}) {
        const std::uint32_t r = fragsPerBlock();
        std::uint64_t block = nextDataFrag_;
        while (blockReservedStart(block)) {
            block += r;
        }
        nextDataFrag_ = block + r;

        if (!fill.empty()) {
            const std::size_t n = std::min(fill.size(),
                                           static_cast<std::size_t>(cfg_.bsize));
            std::memcpy(image_.data() + block * cfg_.fsize, fill.data(), n);
        }
        for (std::uint32_t k = 0; k < r; ++k) {
            setFragmentBit(0, static_cast<std::uint32_t>(block + k), false);
        }
        return block;
    }

    void writeInode(std::uint32_t ino, std::uint16_t mode = 0x81A4u,
                    std::uint16_t nlink = 1, std::uint64_t fileSize = 0) {
        const std::size_t off = static_cast<std::size_t>(inodeByte(ino));
        putU16(off + kInodeOffMode, mode);
        putU16(off + kInodeOffNlink, nlink);
        putU32(off + 4, 0);                 // uid
        putU32(off + 8, 0);                 // gid
        putU32(off + 12, cfg_.bsize);
        putI64(off + kInodeOffSize, static_cast<std::int64_t>(fileSize));
        putI64(off + 24, static_cast<std::int64_t>(0)); // di_blocks
        putU32(off + kInodeOffGen, 1);
        setInodeBitmapUsed(ino);
    }

    void setDirect(std::uint32_t ino, std::uint32_t index, std::int64_t block) {
        const std::size_t off =
            static_cast<std::size_t>(inodeByte(ino)) + kInodeOffDb +
            static_cast<std::size_t>(index) * 8;
        putI64(off, block);
    }

    void setIndirectRoot(std::uint32_t ino, std::uint32_t level,
                         std::int64_t block) {
        const std::size_t off =
            static_cast<std::size_t>(inodeByte(ino)) + kInodeOffIb +
            static_cast<std::size_t>(level) * 8;
        putI64(off, block);
    }

    void setIndirectEntry(std::uint64_t blockFrag, std::uint32_t index,
                          std::int64_t value) {
        const std::size_t off =
            static_cast<std::size_t>(blockFrag) * cfg_.fsize +
            static_cast<std::size_t>(index) * 8;
        putI64(off, value);
    }

    // Fragment bitmap control (canonical cg_boff map: bit set == free).
    void setFragmentFree(std::uint32_t cg, std::uint32_t globalFrag) {
        setFragmentBit(cg, globalFrag, true);
    }
    void setFragmentAllocated(std::uint32_t cg, std::uint32_t globalFrag) {
        setFragmentBit(cg, globalFrag, false);
    }

    void corruptByteAt(std::uint64_t byteOffset, std::uint8_t xorMask = 0x01) {
        image_[static_cast<std::size_t>(byteOffset)] ^= xorMask;
    }

    void writeSuperblockAt(std::uint64_t base) {
        writeSuperblock(base);
    }

private:
    BuildConfig cfg_;
    std::vector<std::uint8_t> image_;
    std::uint64_t nextDataFrag_ = kDblkno;

    bool blockReservedStart(std::uint64_t block) const {
        // All fixture blocks live in CG0; its metadata prefix is reserved.
        if (block < kDblkno) {
            return true;
        }
        const std::uint64_t windows[] = {kSbOffsetUfs2, kSbOffsetPiggy,
                                        cfg_.sb_offset};
        for (std::uint64_t window : windows) {
            const std::uint64_t f0 = window / cfg_.fsize;
            const std::uint64_t f1 =
                (window + kSblockSize + cfg_.fsize - 1) / cfg_.fsize;
            if (block >= f0 && block < f1) {
                return true;
            }
        }
        return false;
    }

    std::uint8_t* fragBitmapPtr(std::uint32_t cg) {
        return image_.data() + cgBaseByte(cg) + kCgBoff;
    }
    std::uint8_t* inodeBitmapPtr(std::uint32_t cg) {
        return image_.data() + cgBaseByte(cg) + kCgIusedOff;
    }

    void setFragmentBit(std::uint32_t cg, std::uint32_t globalFrag, bool set) {
        const std::uint32_t local = globalFrag - cg * cfg_.fpg;
        if (local >= cfg_.fpg) {
            return;
        }
        std::uint8_t* map = fragBitmapPtr(cg);
        const std::size_t byteIndex = local / 8;
        const unsigned bit = local % 8;
        if (set) {
            map[byteIndex] |= static_cast<std::uint8_t>(1u << bit);
        } else {
            map[byteIndex] &= static_cast<std::uint8_t>(~(1u << bit));
        }
    }

    void setInodeBitmapUsed(std::uint32_t ino) {
        const std::uint32_t cg = ino / cfg_.ipg;
        const std::uint32_t cgino = ino % cfg_.ipg;
        std::uint8_t* map = inodeBitmapPtr(cg);
        map[cgino / 8] |= static_cast<std::uint8_t>(1u << (cgino % 8));
    }

    void buildCylinderGroup(std::uint32_t g) {
        const std::size_t base = static_cast<std::size_t>(cgBaseByte(g));
        // cg header fields.
        putU32(base + kCgOffMagic, kCgMagic);
        putU32(base + kCgOffCgx, g);
        writeU16(image_.data() + base + kCgOffOldNcyl, 1, cfg_.order);
        writeU16(image_.data() + base + kCgOffOldNiblk,
                 static_cast<std::uint16_t>(
                     (static_cast<std::uint64_t>(cfg_.ipg) * kDinodeSize +
                      cfg_.bsize - 1) /
                     cfg_.bsize),
                 cfg_.order);
        putU32(base + kCgOffNdblk, cfg_.fpg - kDblkno);
        putU32(base + kCgOffBtotOff, static_cast<std::uint32_t>(kCgBtotOff));
        putU32(base + kCgOffBoff, static_cast<std::uint32_t>(kCgBoff));
        putU32(base + kCgOffIusedOff,
               static_cast<std::uint32_t>(kCgIusedOff));
        // One block-total counter entry for the single declared cylinder.
        putU32(base + kCgBtotOff, cfg_.fpg);
    }

    void initFragmentBitmaps() {
        for (std::uint32_t g = 0; g < cfg_.ncg; ++g) {
            const std::size_t fragMapBytes = (cfg_.fpg + 7) / 8;
            std::memset(fragBitmapPtr(g), 0xFF, fragMapBytes); // all free
            // The whole metadata prefix [cg base, cg base + dblkno) is
            // allocated (clear free bits).
            for (std::uint32_t f = 0; f < kDblkno; ++f) {
                setFragmentBit(g, g * cfg_.fpg + f, false);
            }
            // Inode bitmap starts empty (all inodes free).
            const std::size_t inodeMapBytes = (cfg_.ipg + 7) / 8;
            std::memset(inodeBitmapPtr(g), 0, inodeMapBytes);
        }
    }

    static std::uint32_t log2Pow2(std::uint32_t value) {
        std::uint32_t shift = 0;
        while (value > 1) {
            value >>= 1;
            ++shift;
        }
        return shift;
    }

    void writeSuperblock(std::uint64_t base) {
        const std::size_t b = static_cast<std::size_t>(base);
        const std::uint32_t ratio = cfg_.bsize / cfg_.fsize;

        putU32(b + kFsOffSblkno,
                static_cast<std::uint32_t>(base / cfg_.fsize));
        putU32(b + kFsOffCblkno, 0);
        putU32(b + kFsOffIblkno, kIblkno);
        putU32(b + kFsOffDblkno, kDblkno);
        putU32(b + kFsOffSize, cfg_.ncg * cfg_.fpg);
        putU32(b + kFsOffNcg, cfg_.ncg);
        putU32(b + kFsOffBsize, cfg_.bsize);
        putU32(b + kFsOffFsize, cfg_.fsize);
        putU32(b + kFsOffFrag, ratio);
        putU32(b + kFsOffFpb, ratio);
        putU32(b + kFsOffBshift, log2Pow2(cfg_.bsize));
        putU32(b + kFsOffFshift, log2Pow2(cfg_.fsize));
        putU32(b + kFsOffSbsize, kSblockSize);
        putU32(b + kFsOffCgsize, cfg_.fpg * cfg_.fsize);
        putU32(b + kFsOffIpg, cfg_.ipg);
        putU32(b + kFsOffFpg, cfg_.fpg);
        putU32(b + kFsOffMagic, kUfs2Magic);

        // fs_ckhash: CRC-32C over the 8 KiB superblock window with the
        // checksum field itself zeroed.
        std::memset(image_.data() + b + kFsOffCkhash, 0, 4);
        const std::uint32_t checksum =
            crc32cCastagnoli(image_.data() + b, kSblockSize);
        putU32(b + kFsOffCkhash, checksum);
    }
};

// ----------------------------------------------------------------------
// Scenario factories used by both the in-process unit tests and the
// --gen-fixtures CLI fixture generator.
// ----------------------------------------------------------------------

inline std::vector<std::uint8_t> makeLegalTripleImage(
    BuildConfig config = BuildConfig{}) {
    ImageBuilder builder(config);
    builder.writeInode(2, 0x81A4u, 1, 512ULL * 1024 * 1024);

    const std::uint64_t direct0 = builder.allocBlock(
        std::vector<std::uint8_t>{'D', 'I', 'R', 'E', 'C', 'T', '0'});
    const std::uint64_t direct1 = builder.allocBlock(
        std::vector<std::uint8_t>{'D', 'I', 'R', 'E', 'C', 'T', '1'});
    builder.setDirect(2, 0, static_cast<std::int64_t>(direct0));
    builder.setDirect(2, 1, static_cast<std::int64_t>(direct1));

    // Single indirect root (level 1): one indirect block -> 3 data blocks.
    const std::uint64_t single = builder.allocBlock();
    const std::uint64_t sd0 = builder.allocBlock();
    const std::uint64_t sd1 = builder.allocBlock();
    const std::uint64_t sd2 = builder.allocBlock();
    builder.setIndirectEntry(single, 0, static_cast<std::int64_t>(sd0));
    builder.setIndirectEntry(single, 1, static_cast<std::int64_t>(sd1));
    builder.setIndirectEntry(single, 2, static_cast<std::int64_t>(sd2));
    builder.setIndirectRoot(2, 0, static_cast<std::int64_t>(single));

    // Double indirect root (level 2): double block -> single block -> data.
    const std::uint64_t dbl = builder.allocBlock();
    const std::uint64_t single2 = builder.allocBlock();
    const std::uint64_t dd0 = builder.allocBlock();
    const std::uint64_t dd1 = builder.allocBlock();
    builder.setIndirectEntry(single2, 0, static_cast<std::int64_t>(dd0));
    builder.setIndirectEntry(single2, 1, static_cast<std::int64_t>(dd1));
    builder.setIndirectEntry(dbl, 0, static_cast<std::int64_t>(single2));
    builder.setIndirectRoot(2, 1, static_cast<std::int64_t>(dbl));

    // Triple indirect root (level 3): triple -> double -> single -> data.
    const std::uint64_t triple = builder.allocBlock();
    const std::uint64_t dbl2 = builder.allocBlock();
    const std::uint64_t single3 = builder.allocBlock();
    const std::uint64_t td0 = builder.allocBlock();
    const std::uint64_t td1 = builder.allocBlock();
    builder.setIndirectEntry(single3, 0, static_cast<std::int64_t>(td0));
    builder.setIndirectEntry(single3, 1, static_cast<std::int64_t>(td1));
    builder.setIndirectEntry(dbl2, 0, static_cast<std::int64_t>(single3));
    builder.setIndirectEntry(triple, 0, static_cast<std::int64_t>(dbl2));
    builder.setIndirectRoot(2, 2, static_cast<std::int64_t>(triple));

    return builder.take();
}

inline std::vector<std::uint8_t> makeCrcMismatchImage() {
    std::vector<std::uint8_t> image = makeLegalTripleImage();
    // Flip a byte in unused superblock padding (offset 200 inside the SB),
    // leaving all geometry fields intact so CRC is the sole failure.
    image[kSbOffsetUfs2 + 200] ^= 0x01;
    return image;
}

inline std::vector<std::uint8_t> makeCycleImage() {
    ImageBuilder builder;
    builder.writeInode(2);
    // Single-indirect block whose first slot points back at itself.
    const std::uint64_t loopBlock = builder.allocBlock();
    builder.setIndirectEntry(loopBlock, 0,
                             static_cast<std::int64_t>(loopBlock));
    builder.setIndirectRoot(2, 0, static_cast<std::int64_t>(loopBlock));
    return builder.take();
}

inline std::vector<std::uint8_t> makeParentChildCycleImage() {
    ImageBuilder builder;
    builder.writeInode(2);
    const std::uint64_t blockA = builder.allocBlock(); // double-level root block
    const std::uint64_t blockB = builder.allocBlock(); // single-level block
    // A (double indirect) slot 0 -> B; B (single indirect) slot 0 -> A.
    builder.setIndirectEntry(blockA, 0, static_cast<std::int64_t>(blockB));
    builder.setIndirectEntry(blockB, 0, static_cast<std::int64_t>(blockA));
    builder.setIndirectRoot(2, 1, static_cast<std::int64_t>(blockA));
    return builder.take();
}

inline std::vector<std::uint8_t> makeCrossInodeConflictImage() {
    ImageBuilder builder;
    builder.writeInode(2);
    builder.writeInode(3);
    const std::uint64_t shared = builder.allocBlock(
        std::vector<std::uint8_t>{'S', 'H', 'A', 'R', 'E', 'D'});
    builder.setDirect(2, 0, static_cast<std::int64_t>(shared));
    builder.setDirect(3, 0, static_cast<std::int64_t>(shared));
    return builder.take();
}

inline std::vector<std::uint8_t> makeGhostBitmapImage() {
    ImageBuilder builder;
    builder.writeInode(2);
    const std::uint64_t ghost = builder.allocBlock(
        std::vector<std::uint8_t>{'G', 'H', 'O', 'S', 'T'});
    builder.setDirect(2, 0, static_cast<std::int64_t>(ghost));
    // Simulate bitmap state contradiction: the referenced block is marked
    // free in the cylinder-group fragment bitmap.
    builder.setFragmentFree(0, static_cast<std::uint32_t>(ghost));
    return builder.take();
}

inline std::vector<std::uint8_t> makeBadGeometryImage() {
    BuildConfig config;
    config.fsize = 1024;
    config.bsize = 32768; // ratio 32 > 8 -> rejected
    config.fpg = 256;
    ImageBuilder builder(config);
    builder.writeInode(2);
    return builder.take();
}

inline std::vector<std::uint8_t> makeCgIndexGapImage() {
    std::vector<std::uint8_t> image = makeLegalTripleImage();
    // Corrupt cg_cgx of cylinder group 2 (expected index 2 -> write 7).
    const std::size_t off = 2ULL * 256 * 4096 + kCgOffCgx;
    writeU32(image.data() + off, 7, ByteOrder::Little);
    return image;
}

inline std::vector<std::uint8_t> makeCgMagicBadImage() {
    std::vector<std::uint8_t> image = makeLegalTripleImage();
    const std::size_t off = 1ULL * 256 * 4096 + kCgOffMagic;
    writeU32(image.data() + off, 0xDEADBEEFu, ByteOrder::Little);
    return image;
}

inline std::vector<std::uint8_t> makeReservedPointerImage() {
    ImageBuilder builder;
    builder.writeInode(2);
    // Fragment 16 is the primary superblock window (64 KiB / 4 KiB).
    builder.setDirect(2, 0, 16);
    return builder.take();
}

inline std::vector<std::uint8_t> makeMisalignedPointerImage() {
    ImageBuilder builder;
    builder.writeInode(2);
    builder.setDirect(2, 0, 25); // 25 % 8 != 0
    return builder.take();
}

inline std::vector<std::uint8_t> makeOutOfRangePointerImage() {
    ImageBuilder builder;
    builder.writeInode(2);
    builder.setDirect(2, 0, 100000); // beyond fs_size/ncg*fpg = 1024
    builder.setDirect(2, 1, -1);     // negative signed pointer
    return builder.take();
}

inline std::vector<std::uint8_t> makeBigEndianLegalImage() {
    BuildConfig config;
    config.order = ByteOrder::Big;
    return makeLegalTripleImage(config);
}

inline std::vector<std::uint8_t> make256kSuperblockImage() {
    BuildConfig config;
    config.sb_offset = kSbOffsetPiggy;
    return makeLegalTripleImage(config);
}

} // namespace ufs2audit_tests
