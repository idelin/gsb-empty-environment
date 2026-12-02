// SPDX-License-Identifier: MIT

#include "xfsguard_internal.hpp"

#include <algorithm>

namespace xfsguard {

namespace {

bool isPowerOfTwo(uint32_t value) {
    return value != 0 && (value & (value - 1)) == 0;
}

} // namespace

bool parseSuperblock(ScanContext& ctx) {
    const uint8_t* sb = ctx.data;
    const size_t len = ctx.size;

    uint32_t magic = 0;
    if (!readBe32(sb, len, SB_OFF_MAGIC, magic)) {
        ctx.addIssue(IssueCode::SbMagicBad, Severity::Error,
                     "superblock is not readable at offset 0", 0);
        return false;
    }
    if (magic != XFS_SB_MAGIC) {
        ctx.addIssue(IssueCode::SbMagicBad, Severity::Error,
                     "bad XFS superblock magic: expected 0x58465342 ('XFSB'), "
                     "got 0x" + [&] {
                         char hex[9];
                         std::snprintf(hex, sizeof(hex), "%08X", magic);
                         return std::string(hex);
                     }(),
                     0);
        return false;
    }

    uint32_t blockSize = 0, agBlocks = 0, agCount = 0, features2 = 0;
    uint16_t versionNum = 0, inodeSize = 0, inopblock = 0;
    uint64_t dblocks = 0, rootIno = 0;
    uint32_t badFeatures2 = 0;

    readBe32(sb, len, SB_OFF_BLOCKSIZE, blockSize);
    readBe64(sb, len, SB_OFF_DBLOCKS, dblocks);
    readBe64(sb, len, SB_OFF_ROOTINO, rootIno);
    readBe32(sb, len, SB_OFF_AGBLOCKS, agBlocks);
    readBe32(sb, len, SB_OFF_AGCOUNT, agCount);
    readBe32(sb, len, SB_OFF_FEATURES2, features2);
    readBe32(sb, len, SB_OFF_BAD_FEATURES2, badFeatures2);
    readBe16(sb, len, SB_OFF_VERSIONNUM, versionNum);
    readBe16(sb, len, SB_OFF_INODESIZE, inodeSize);
    readBe16(sb, len, SB_OFF_INOPBLOCK, inopblock);

    // CRC-32C over the primary 512-byte sector with sb_crc zeroed.
    if (ctx.options.verifyCrc) {
        if (!crc32cVerifyBe(sb, SB_SECTOR_SIZE, SB_OFF_CRC)) {
            ctx.addIssue(IssueCode::SbCrcMismatch, Severity::Error,
                         "superblock CRC-32C mismatch (recomputed with "
                         "sb_crc zeroed)",
                         SB_OFF_CRC);
        }
    }

    // Version 5 marker: low nibble of sb_versionnum == 5 plus the CRC
    // feature bit in sb_features2.
    if ((versionNum & XFS_SB_VERSION_NUM_MASK) != XFS_SB_VERSION_5) {
        ctx.addIssue(IssueCode::SbVersionBad, Severity::Error,
                     "sb_versionnum low nibble is " +
                         std::to_string(versionNum & XFS_SB_VERSION_NUM_MASK) +
                         ", expected XFS v5 (5)",
                     SB_OFF_VERSIONNUM);
    }
    if ((features2 & XFS_SB_VERSION2_CRCBIT) == 0) {
        ctx.addIssue(IssueCode::SbFeaturesBad, Severity::Error,
                     "sb_features2 lacks the CRC feature bit (0x10)",
                     SB_OFF_FEATURES2);
    }
    if (features2 != badFeatures2) {
        ctx.addIssue(IssueCode::SbFeaturesBad, Severity::Error,
                     "sb_features2 (0x" + std::to_string(features2) +
                         ") != sb_bad_features2 (0x" +
                         std::to_string(badFeatures2) + ")",
                     SB_OFF_BAD_FEATURES2);
    }

    bool geometryOk = true;

    if (!isPowerOfTwo(blockSize) || blockSize < XFS_MIN_BLOCKSIZE ||
        blockSize > XFS_MAX_BLOCKSIZE) {
        ctx.addIssue(IssueCode::SbGeometryBad, Severity::Error,
                     "invalid sb_blocksize: " + std::to_string(blockSize) +
                         " (expected power of two in [512, 65536])",
                     SB_OFF_BLOCKSIZE);
        geometryOk = false;
    }
    if (!isPowerOfTwo(inodeSize) || inodeSize < XFS_MIN_INODESIZE ||
        (blockSize != 0 && inodeSize > blockSize)) {
        ctx.addIssue(IssueCode::SbGeometryBad, Severity::Error,
                     "invalid sb_inodesize: " + std::to_string(inodeSize) +
                         " (expected power of two in [256, blocksize])",
                     SB_OFF_INODESIZE);
        geometryOk = false;
    }
    if (inopblock != 0 && blockSize != 0 && inodeSize != 0 &&
        static_cast<uint32_t>(inopblock) != blockSize / inodeSize) {
        ctx.addIssue(IssueCode::SbGeometryBad, Severity::Error,
                     "sb_inopblock (" + std::to_string(inopblock) +
                         ") != sb_blocksize / sb_inodesize (" +
                         std::to_string(blockSize / inodeSize) + ")",
                     SB_OFF_INOPBLOCK);
        geometryOk = false;
    }
    if (agBlocks < AG_RESERVED_HEADER_BLOCKS) {
        ctx.addIssue(IssueCode::SbGeometryBad, Severity::Error,
                     "sb_agblocks too small: " + std::to_string(agBlocks) +
                         " (must reserve blocks 0..3 for SB/AGF/AGI/AGFL)",
                     SB_OFF_AGBLOCKS);
        geometryOk = false;
    }
    if (agCount == 0 || agCount > XFS_MAX_AG_COUNT_SCAN) {
        ctx.addIssue(IssueCode::SbGeometryBad, Severity::Error,
                     "invalid sb_agcount: " + std::to_string(agCount),
                     SB_OFF_AGCOUNT);
        geometryOk = false;
    }
    if (dblocks == 0) {
        ctx.addIssue(IssueCode::SbGeometryBad, Severity::Error,
                     "sb_dblocks is zero", SB_OFF_DBLOCKS);
        geometryOk = false;
    }

    if (geometryOk) {
        const uint64_t fullBlocks =
            static_cast<uint64_t>(agCount) * agBlocks;
        if (dblocks < static_cast<uint64_t>(agCount - 1) * agBlocks ||
            dblocks > fullBlocks) {
            ctx.addIssue(IssueCode::SbGeometryBad, Severity::Error,
                         "sb_dblocks (" + std::to_string(dblocks) +
                         ") inconsistent with agcount*agblocks (" +
                         std::to_string(fullBlocks) + ")",
                         SB_OFF_DBLOCKS);
        }
        if (static_cast<uint64_t>(ctx.data != nullptr ? ctx.size : 0) <
            fullBlocks * blockSize) {
            ctx.addIssue(IssueCode::ImageTooSmall, Severity::Error,
                         "image buffer (" + std::to_string(ctx.size) +
                             " bytes) is smaller than the declared filesystem "
                             "(" + std::to_string(fullBlocks * blockSize) +
                             " bytes); metadata accesses are bounds-checked",
                         0);
        }
    }

    if (!geometryOk) {
        return false;
    }

    ctx.geo.blockSize = blockSize;
    ctx.geo.inodeSize = inodeSize;
    ctx.geo.inopblock = inopblock != 0
                            ? inopblock
                            : static_cast<uint16_t>(blockSize / inodeSize);
    ctx.geo.agBlocks = agBlocks;
    ctx.geo.agCount = agCount;
    ctx.geo.dblocks = dblocks;
    ctx.geo.rootIno = rootIno;
    ctx.geoValid = true;
    return true;
}

} // namespace xfsguard
