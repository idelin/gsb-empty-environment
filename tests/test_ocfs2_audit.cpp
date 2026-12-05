#include "ocfs2/ocfs2_audit.h"
#include "ocfs2/ocfs2_layout.h"

#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

using namespace ocfs2_audit;
namespace layout = ocfs2_audit::layout;

int failures = 0;

void expect(bool condition, const std::string &message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

bool hasIssue(const Report &report, IssueCode code) {
    for (const Issue &issue : report.issues) {
        if (issue.code == code) {
            return true;
        }
    }
    return false;
}

void dump(const Report &report) {
    for (const Issue &issue : report.issues) {
        std::cerr << "  " << toString(issue.severity) << " "
                  << toString(issue.code) << " block=" << issue.block
                  << " inode=" << issue.inode << ": " << issue.message << '\n';
    }
}

void putLe16(std::uint8_t *p, std::uint16_t value) {
    p[0] = static_cast<std::uint8_t>(value & 0xFFu);
    p[1] = static_cast<std::uint8_t>((value >> 8u) & 0xFFu);
}

void putLe32(std::uint8_t *p, std::uint32_t value) {
    p[0] = static_cast<std::uint8_t>(value & 0xFFu);
    p[1] = static_cast<std::uint8_t>((value >> 8u) & 0xFFu);
    p[2] = static_cast<std::uint8_t>((value >> 16u) & 0xFFu);
    p[3] = static_cast<std::uint8_t>((value >> 24u) & 0xFFu);
}

void putLe64(std::uint8_t *p, std::uint64_t value) {
    putLe32(p, static_cast<std::uint32_t>(value & 0xFFFFFFFFu));
    putLe32(p + 4, static_cast<std::uint32_t>(value >> 32u));
}

std::uint32_t bitCount(std::uint64_t value) {
    std::uint32_t bits = 0;
    while (value > 1) {
        value >>= 1u;
        ++bits;
    }
    return bits;
}

class TestImage {
public:
    TestImage(std::uint32_t blockSize, std::uint32_t clusterSize, bool metaEcc)
        : blockSize_(blockSize),
          clusterSize_(clusterSize),
          metaEcc_(metaEcc),
          totalBlocks_(64),
          bytes_(static_cast<std::size_t>(blockSize) * totalBlocks_, 0) {
        build();
    }

    std::uint8_t *block(std::uint64_t blockNo) {
        return bytes_.data() + static_cast<std::size_t>(blockNo * blockSize_);
    }

    const std::uint8_t *block(std::uint64_t blockNo) const {
        return bytes_.data() + static_cast<std::size_t>(blockNo * blockSize_);
    }

    const std::vector<std::uint8_t> &bytes() const {
        return bytes_;
    }

    std::uint32_t blockSize() const {
        return blockSize_;
    }

    std::size_t recordCapacity(std::size_t listOffset) const {
        return (blockSize_ - listOffset - layout::kExtentListHeaderSize) /
               layout::kExtentRecordSize;
    }

    std::size_t chainCapacity() const {
        return (blockSize_ - layout::kDinodeId2 -
                layout::kChainListHeaderSize) /
               layout::kChainRecordSize;
    }

    std::uint32_t blocksPerCluster() const {
        return clusterSize_ / blockSize_;
    }

    void writeInode(std::uint64_t blockNo, std::uint32_t flags,
                    std::uint16_t dynFeatures, std::uint64_t size,
                    std::uint32_t clusters) {
        std::uint8_t *inode = block(blockNo);
        std::memset(inode, 0, blockSize_);
        std::memcpy(inode + layout::kDinodeSignature, layout::kInodeSignature,
                    std::strlen(layout::kInodeSignature));
        putLe16(inode + layout::kDinodeMode, 0100644);
        putLe16(inode + layout::kDinodeLinks, 1);
        putLe32(inode + layout::kDinodeFlags, flags);
        putLe16(inode + layout::kDinodeDynFeatures, dynFeatures);
        putLe64(inode + layout::kDinodeSize, size);
        putLe32(inode + layout::kDinodeClusters, clusters);
        putLe64(inode + layout::kDinodeBlkno, blockNo);
        markMetadata(blockNo);
    }

    void writeExtentList(std::uint64_t blockNo, std::size_t listOffset,
                         std::uint16_t depth, std::uint16_t nextFree) {
        std::uint8_t *inode = block(blockNo);
        std::size_t capacity = recordCapacity(listOffset);
        putLe16(inode + listOffset + layout::kExtentListTreeDepth, depth);
        putLe16(inode + listOffset + layout::kExtentListCount,
                static_cast<std::uint16_t>(capacity));
        putLe16(inode + listOffset + layout::kExtentListNextFree, nextFree);
    }

    void writeExtentRecord(std::uint64_t blockNo, std::size_t listOffset,
                           std::uint16_t index, std::uint32_t cpos,
                           std::uint32_t clusters, std::uint64_t physicalBlock) {
        std::uint8_t *record =
            block(blockNo) + listOffset + layout::kExtentListHeaderSize +
            static_cast<std::size_t>(index) * layout::kExtentRecordSize;
        putLe32(record + layout::kExtentRecCpos, cpos);
        putLe32(record + layout::kExtentRecClusters, clusters);
        putLe64(record + layout::kExtentRecBlkno, physicalBlock);
    }

    void writeExtentBlock(std::uint64_t blockNo, std::uint16_t depth,
                          std::uint16_t nextFree) {
        std::uint8_t *extent = block(blockNo);
        std::memset(extent, 0, blockSize_);
        std::memcpy(extent + layout::kExtentBlockSignatureOffset,
                    layout::kExtentBlockSignature,
                    std::strlen(layout::kExtentBlockSignature));
        putLe64(extent + layout::kExtentBlockBlkno, blockNo);
        putLe32(extent + layout::kExtentBlockFsGeneration, 1);
        writeExtentList(blockNo, layout::kExtentBlockList, depth, nextFree);
        markMetadata(blockNo);
    }

    void writeChainList(std::uint64_t blockNo, std::uint16_t cpg,
                        std::uint16_t bpc, std::uint16_t count,
                        std::uint16_t nextFree, std::uint64_t firstGroup,
                        std::uint32_t freeBits, std::uint32_t totalBits) {
        std::uint8_t *inode = block(blockNo);
        putLe16(inode + layout::kDinodeId2 + layout::kChainListCpg, cpg);
        putLe16(inode + layout::kDinodeId2 + layout::kChainListBpc, bpc);
        putLe16(inode + layout::kDinodeId2 + layout::kChainListCount, count);
        putLe16(inode + layout::kDinodeId2 + layout::kChainListNextFree,
                nextFree);
        std::uint8_t *record =
            inode + layout::kDinodeId2 + layout::kChainListHeaderSize;
        putLe32(record + layout::kChainRecFree, freeBits);
        putLe32(record + layout::kChainRecTotal, totalBits);
        putLe64(record + layout::kChainRecBlkno, firstGroup);
    }

    void writeGroup(std::uint64_t blockNo, std::uint16_t chain,
                    std::uint16_t bits, std::uint16_t freeBits,
                    std::uint64_t nextGroup, std::uint8_t bitmap,
                    std::uint64_t parentInode) {
        std::uint8_t *group = block(blockNo);
        std::memset(group, 0, blockSize_);
        std::memcpy(group + layout::kGroupSignatureOffset,
                    layout::kGroupDescSignature,
                    std::strlen(layout::kGroupDescSignature));
        putLe16(group + layout::kGroupSize, 1);
        putLe16(group + layout::kGroupBits, bits);
        putLe16(group + layout::kGroupFreeBitsCount, freeBits);
        putLe16(group + layout::kGroupChain, chain);
        putLe32(group + layout::kGroupGeneration, 1);
        putLe64(group + layout::kGroupNext, nextGroup);
        putLe64(group + layout::kGroupParentDinode, parentInode);
        putLe64(group + layout::kGroupBlkno, blockNo);
        group[layout::kGroupBitmap] = bitmap;
        markMetadata(blockNo);
    }

    void setInline(std::uint64_t blockNo, std::uint16_t count,
                   std::uint64_t size, std::uint32_t clusters,
                   std::uint16_t extraDyn = 0) {
        std::uint8_t *inode = block(blockNo);
        std::memset(inode + layout::kDinodeId2, 0, blockSize_ -
                                                       layout::kDinodeId2);
        putLe16(inode + layout::kDinodeDynFeatures,
                static_cast<std::uint16_t>(layout::kDynInlineData |
                                           extraDyn));
        putLe64(inode + layout::kDinodeSize, size);
        putLe32(inode + layout::kDinodeClusters, clusters);
        putLe16(inode + layout::kInlineDataAbs, count);
    }

    void finalize() {
        if (!metaEcc_) {
            return;
        }
        for (std::uint64_t blockNo : metadataBlocks_) {
            std::uint8_t *data = block(blockNo);
            std::size_t checkOffset = layout::kDinodeCheck;
            if (signatureAt(blockNo, layout::kExtentBlockSignature)) {
                checkOffset = layout::kExtentBlockCheck;
            } else if (signatureAt(blockNo, layout::kGroupDescSignature)) {
                checkOffset = layout::kGroupCheck;
            }
            if (checkOffset + 8u > blockSize_) {
                continue;
            }
            std::memset(data + checkOffset, 0, 8u);
            putLe32(data + checkOffset, crc32c(data, blockSize_));
        }
    }

private:
    bool signatureAt(std::uint64_t blockNo, const char *signature) const {
        std::size_t offset = layout::kDinodeSignature;
        if (std::strcmp(signature, layout::kExtentBlockSignature) == 0) {
            offset = layout::kExtentBlockSignatureOffset;
        } else if (std::strcmp(signature, layout::kGroupDescSignature) == 0) {
            offset = layout::kGroupSignatureOffset;
        }
        return std::memcmp(block(blockNo) + offset, signature,
                           std::strlen(signature)) == 0;
    }

    void build() {
        std::uint8_t *super = block(layout::kSuperBlockBlock);
        std::memcpy(super + layout::kDinodeSignature,
                    layout::kSuperBlockSignature,
                    std::strlen(layout::kSuperBlockSignature));
        putLe32(super + layout::kDinodeFlags,
                layout::kInodeFlagValid | layout::kInodeFlagSuperBlock);
        putLe64(super + layout::kDinodeBlkno, layout::kSuperBlockBlock);
        putLe32(super + layout::kDinodeId2 + layout::kSuperBlocksizeBits,
                bitCount(blockSize_));
        putLe32(super + layout::kDinodeId2 + layout::kSuperClustersizeBits,
                bitCount(clusterSize_));
        putLe16(super + layout::kDinodeId2 + layout::kSuperMaxSlots, 1);
        putLe32(super + layout::kDinodeId2 + layout::kSuperFeatureIncompat,
                metaEcc_ ? layout::kFeatureIncompatMetaEcc : 0u);
        putLe64(super + layout::kDinodeId2 + layout::kSuperRootBlkno, 3);
        putLe64(super + layout::kDinodeId2 + layout::kSuperSystemDirBlkno, 4);
        putLe64(super + layout::kDinodeId2 + layout::kSuperFirstClusterGroup,
                12);
        markMetadata(layout::kSuperBlockBlock);

        writeInode(3, layout::kInodeFlagValid, 0, 0, 1);
        std::uint64_t fileExtent0 = 30;
        std::uint64_t fileExtent1 = fileExtent0 + blocksPerCluster();
        std::uint64_t rootExtent = fileExtent1 + blocksPerCluster();

        writeExtentList(3, layout::kDinodeId2, 0, 1);
        writeExtentRecord(3, layout::kDinodeId2, 0, 0, 1, rootExtent);

        writeInode(4, layout::kInodeFlagValid | layout::kInodeFlagSystem, 0, 0,
                   0);
        writeExtentList(4, layout::kDinodeId2, 0, 0);

        writeInode(6, layout::kInodeFlagValid, 0, 2 * clusterSize_, 2);
        writeExtentList(6, layout::kDinodeId2, 1, 1);
        writeExtentRecord(6, layout::kDinodeId2, 0, 0, 2, 5);

        writeExtentBlock(5, 0, 2);
        writeExtentRecord(5, layout::kExtentBlockList, 0, 0, 1,
                          fileExtent0);
        writeExtentRecord(5, layout::kExtentBlockList, 1, 1, 1,
                          fileExtent1);

        writeInode(11, layout::kInodeFlagValid | layout::kInodeFlagChain, 0, 0,
                   0);
        writeChainList(11, 1, 1, 1, 1, 12, 2, 2);

        std::uint64_t secondGroup = 12 + blocksPerCluster();
        writeGroup(12, 0, 1, 1, secondGroup, 0x00, 11);
        writeGroup(secondGroup, 0, 1, 1, 0, 0x00, 11);
    }

    void markMetadata(std::uint64_t blockNo) {
        for (std::uint64_t existing : metadataBlocks_) {
            if (existing == blockNo) {
                return;
            }
        }
        metadataBlocks_.push_back(blockNo);
    }

    std::uint32_t blockSize_;
    std::uint32_t clusterSize_;
    bool metaEcc_;
    std::uint64_t totalBlocks_;
    std::vector<std::uint8_t> bytes_;
    std::vector<std::uint64_t> metadataBlocks_;
};

void testCrc32c() {
    const char *input = "123456789";
    std::uint32_t crc =
        crc32c(reinterpret_cast<const std::uint8_t *>(input), 9);
    expect(crc == 0xE3069283u, "Castagnoli CRC32C test vector");
}

void testValidImages() {
    for (std::uint32_t blockSize : {512u, 1024u, 2048u, 4096u}) {
        TestImage image(blockSize, 4096u, true);
        image.finalize();
        Report report = scanImage(image.bytes());
        expect(report.ok(), "valid image with blocksize " +
                                std::to_string(blockSize));
        if (!report.ok()) {
            dump(report);
        }
    }
}

void testDepthInversion() {
    TestImage image(4096u, 4096u, false);
    std::uint8_t *extent = image.block(5);
    putLe16(extent + layout::kExtentBlockList +
                layout::kExtentListTreeDepth,
            1);
    Report report = scanImage(image.bytes());
    expect(hasIssue(report, IssueCode::ExtentDepthMismatch),
           "extent child depth inversion is detected");
    if (!hasIssue(report, IssueCode::ExtentDepthMismatch)) {
        dump(report);
    }
}

void testExtentSelfCycle() {
    TestImage image(4096u, 4096u, false);
    image.writeExtentRecord(5, layout::kExtentBlockList, 0, 0, 1, 5);
    Report report = scanImage(image.bytes());
    expect(hasIssue(report, IssueCode::ExtentTreeCycle),
           "extent tree self-reference is detected");
    if (!hasIssue(report, IssueCode::ExtentTreeCycle)) {
        dump(report);
    }
}

void testCrossFileOverlap() {
    TestImage image(4096u, 4096u, false);
    image.writeInode(30, layout::kInodeFlagValid, 0, image.blockSize(), 1);
    image.writeExtentList(30, layout::kDinodeId2, 0, 1);
    image.writeExtentRecord(30, layout::kDinodeId2, 0, 0, 1, 30);
    Report report = scanImage(image.bytes());
    expect(hasIssue(report, IssueCode::ExtentCrossFileOverlap),
           "cross-file physical extent overlap is detected");
    if (!hasIssue(report, IssueCode::ExtentCrossFileOverlap)) {
        dump(report);
    }
}

void testRefcountOverlapExemption() {
    TestImage image(4096u, 4096u, false);
    putLe16(image.block(6) + layout::kDinodeDynFeatures,
            layout::kDynHasRefcount);
    image.writeInode(30, layout::kInodeFlagValid, 0, image.blockSize(), 1);
    image.writeExtentList(30, layout::kDinodeId2, 0, 1);
    image.writeExtentRecord(30, layout::kDinodeId2, 0, 0, 1, 30);
    Report report = scanImage(image.bytes());
    expect(!hasIssue(report, IssueCode::ExtentCrossFileOverlap),
           "refcount inode is exempt from cross-file overlap checks");
    if (hasIssue(report, IssueCode::ExtentCrossFileOverlap)) {
        dump(report);
    }
}

void testInlineSizeOverflow() {
    TestImage image(4096u, 4096u, false);
    image.setInline(6, 32, 64, 0);
    Report report = scanImage(image.bytes());
    expect(hasIssue(report, IssueCode::InlineSizeExceedsCount),
           "inline i_size larger than id_count is detected");
    if (!hasIssue(report, IssueCode::InlineSizeExceedsCount)) {
        dump(report);
    }
}

void testValidInlineData() {
    TestImage image(4096u, 4096u, false);
    image.setInline(6, 64, 64, 0);
    Report report = scanImage(image.bytes());
    expect(report.ok(), "valid inline data image");
    if (!report.ok()) {
        dump(report);
    }
}

void testInlineAllocationConflict() {
    TestImage image(4096u, 4096u, false);
    image.setInline(6, 64, 64, 0);
    putLe32(image.block(6) + layout::kDinodeId2 + 4, 1);
    Report report = scanImage(image.bytes());
    expect(hasIssue(report, IssueCode::InlineFlagConflict),
           "inline data with external allocation metadata is rejected");
    if (!hasIssue(report, IssueCode::InlineFlagConflict)) {
        dump(report);
    }
}

void testChainCycle() {
    TestImage image(4096u, 4096u, false);
    std::uint64_t secondGroup = 13;
    putLe64(image.block(secondGroup) + layout::kGroupNext, 12);
    Report report = scanImage(image.bytes());
    expect(hasIssue(report, IssueCode::ChainCycle),
           "group descriptor chain cycle is detected");
    if (!hasIssue(report, IssueCode::ChainCycle)) {
        dump(report);
    }
}

void testBitmapFreeCount() {
    TestImage image(4096u, 4096u, false);
    putLe16(image.block(12) + layout::kGroupFreeBitsCount, 0);
    Report report = scanImage(image.bytes());
    expect(hasIssue(report, IssueCode::GroupFreeCountMismatch),
           "group bitmap free count tampering is detected");
    if (!hasIssue(report, IssueCode::GroupFreeCountMismatch)) {
        dump(report);
    }
}

void testGroupChainMismatch() {
    TestImage image(4096u, 4096u, false);
    putLe16(image.block(13) + layout::kGroupChain, 1);
    Report report = scanImage(image.bytes());
    expect(hasIssue(report, IssueCode::GroupChainMismatch),
           "group bg_chain mismatch is detected");
    if (!hasIssue(report, IssueCode::GroupChainMismatch)) {
        dump(report);
    }
}

void testGroupPhysicalOverlap() {
    TestImage image(4096u, 4096u, false);
    putLe16(image.block(12) + layout::kGroupBits, 2);
    putLe16(image.block(12) + layout::kGroupFreeBitsCount, 2);
    Report report = scanImage(image.bytes());
    expect(hasIssue(report, IssueCode::GroupOverlap),
           "overlapping group physical ranges are detected");
    if (!hasIssue(report, IssueCode::GroupOverlap)) {
        dump(report);
    }
}

void testChecksumMismatch() {
    TestImage image(4096u, 4096u, true);
    image.finalize();
    image.block(5)[128] ^= 0x40u;
    Report report = scanImage(image.bytes());
    expect(hasIssue(report, IssueCode::ChecksumMismatch),
           "metadata CRC32C mismatch is detected");
    if (!hasIssue(report, IssueCode::ChecksumMismatch)) {
        dump(report);
    }
}

void testPhysicalOverflowAndBounds() {
    TestImage image(4096u, 4096u, false);
    image.writeExtentRecord(5, layout::kExtentBlockList, 0, 0, 1,
                            0xFFFFFFFFFFFFF000ull);
    Report report = scanImage(image.bytes());
    expect(hasIssue(report, IssueCode::ExtentOutOfBounds) ||
               hasIssue(report, IssueCode::ExtentPhysicalOverflow),
           "physical extent outside the image is detected");
}

void testLogicalOverlap() {
    TestImage image(4096u, 4096u, false);
    image.writeExtentRecord(5, layout::kExtentBlockList, 1, 0, 1, 9);
    Report report = scanImage(image.bytes());
    expect(hasIssue(report, IssueCode::ExtentLogicalOrder) ||
               hasIssue(report, IssueCode::ExtentLogicalOverlap),
           "overlapping logical extent intervals are detected");
}

}  // namespace

int main() {
    testCrc32c();
    testValidImages();
    testDepthInversion();
    testExtentSelfCycle();
    testCrossFileOverlap();
    testRefcountOverlapExemption();
    testInlineSizeOverflow();
    testValidInlineData();
    testInlineAllocationConflict();
    testChainCycle();
    testBitmapFreeCount();
    testGroupChainMismatch();
    testGroupPhysicalOverlap();
    testChecksumMismatch();
    testPhysicalOverflowAndBounds();
    testLogicalOverlap();

    if (failures != 0) {
        std::cerr << failures << " test assertion(s) failed\n";
        return 1;
    }
    std::cout << "All OCFS2 audit tests passed\n";
    return 0;
}
