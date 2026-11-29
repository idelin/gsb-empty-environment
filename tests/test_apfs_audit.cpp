#include "test_helpers.h"

#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void expect(bool condition, const std::string& name) {
    if (condition) {
        std::printf("PASS %s\n", name.c_str());
    } else {
        std::printf("FAIL %s\n", name.c_str());
        ++g_failures;
    }
}

void expectError(const std::vector<std::uint8_t>& image, apfs_audit::AuditError expected,
                 const std::string& name) {
    const auto result = apfs_audit::auditImage(image);
    expect(!result && result.error == expected, name + " (" + apfs_audit::toString(expected) + ")");
}

void recalculate(std::vector<std::vector<std::uint8_t>>& blocks, std::size_t block_index) {
    apfs_audit_test::checksumBlock(blocks[block_index]);
}

}  // namespace

int main() {
    using namespace apfs_audit_test;

    {
        auto image = makeValidImage();
        auto result = apfs_audit::auditImage(image);
        expect(static_cast<bool>(result), "valid minimal container, OMAP, APSB, and extents");
        if (!result) {
            return 1;
        }
        expect(result.report.block_size == kBlockSize && result.report.block_count == 26,
               "valid image reports block geometry");
        expect(result.report.volumes.size() == 2, "valid image discovers both volumes");
        expect(result.report.volumes[0].extents.size() == 1 &&
               result.report.volumes[1].extents.size() == 1,
               "valid image extracts one extent from each volume");
        expect(result.report.metadata_blocks.size() >= 9,
               "valid image tracks NXSB, checkpoint, OMAP, and B-tree metadata blocks");
    }

    {
        auto blocks = makeValidBlocks();
        blocks[0][100] = static_cast<std::uint8_t>(blocks[0][100] ^ 0x01U);
        expectError(flatten(blocks), apfs_audit::AuditError::ChecksumMismatch,
                    "single-byte NXSB tampering is detected");
    }

    {
        auto blocks = makeValidBlocks();
        blocks[6][200] = static_cast<std::uint8_t>(blocks[6][200] ^ 0x01U);
        expectError(flatten(blocks), apfs_audit::AuditError::ChecksumMismatch,
                    "single-byte B-tree tampering is detected by checksum");
    }

    {
        auto blocks = makeValidBlocks();
        putLe16(blocks[6], 114, 8);
        recalculate(blocks, 6);
        expectError(flatten(blocks), apfs_audit::AuditError::InvalidBTree,
                    "overlapping OMAP key and value areas are rejected");
    }

    {
        auto blocks = makeValidBlocks();
        putLe16(blocks[6], 114, 4095);
        recalculate(blocks, 6);
        expectError(flatten(blocks), apfs_audit::AuditError::InvalidBTree,
                    "out-of-bounds B-tree value offset is rejected");
    }

    {
        auto blocks = makeValidBlocks();
        blocks[25] = blocks[6];
        putLe16(blocks[6], 32, kBtnRoot | kBtnFixed);
        putLe16(blocks[6], 34, 1);
        putLe32(blocks[6], 36, 1);
        putLe64(blocks[6], 4048, 25);
        recalculate(blocks, 6);
        recalculate(blocks, 25);
        expectError(flatten(blocks), apfs_audit::AuditError::BTreeCycle,
                    "self-referential OMAP B-tree node is blocked");
    }

    {
        auto blocks = makeValidBlocks();
        blocks[25] = blocks[6];
        putLe16(blocks[6], 32, kBtnRoot | kBtnFixed);
        putLe16(blocks[6], 34, 1);
        putLe32(blocks[6], 36, 1);
        putLe64(blocks[6], 4048, 25);
        putLe16(blocks[25], 34, 2);
        recalculate(blocks, 6);
        recalculate(blocks, 25);
        expectError(flatten(blocks), apfs_audit::AuditError::InvalidBTree,
                    "non-decreasing B-tree child level is rejected");
    }

    {
        auto blocks = makeValidBlocks();
        putLe64(blocks[19], 4048, 30);
        recalculate(blocks, 19);
        expectError(flatten(blocks), apfs_audit::AuditError::ExtentOutOfBounds,
                    "extent beyond the container is rejected");
    }

    {
        auto blocks = makeValidBlocks();
        putLe64(blocks[19], 4048, 24);
        recalculate(blocks, 19);
        expectError(flatten(blocks), apfs_audit::AuditError::CrossVolumeOverlap,
                    "cross-volume overlapping extents are rejected");
    }

    {
        auto blocks = makeValidBlocks();
        putLe64(blocks[21], 4048, 6);
        recalculate(blocks, 21);
        expectError(flatten(blocks), apfs_audit::AuditError::MetadataOverwrite,
                    "data extent overwriting a B-tree metadata block is rejected");
    }

    {
        auto blocks = makeValidBlocks();
        putLe64(blocks[19], 4048, 15);
        recalculate(blocks, 19);
        expectError(flatten(blocks), apfs_audit::AuditError::MetadataOverwrite,
                    "data extent overwriting an APSB block is rejected");
    }

    {
        auto blocks = makeValidBlocks();
        putLe64(blocks[21], 4040, std::numeric_limits<std::uint64_t>::max());
        recalculate(blocks, 21);
        expectError(flatten(blocks), apfs_audit::AuditError::ExtentOverflow,
                    "64-bit wrapping extent is rejected");
    }

    {
        auto blocks = makeValidBlocks();
        putLe32(blocks[0], 40, 27);
        recalculate(blocks, 0);
        expectError(flatten(blocks), apfs_audit::AuditError::InvalidContainer,
                    "container total block count larger than image is rejected");
    }

    {
        auto blocks = makeValidBlocks();
        putLe32(blocks[0], 32, 8192);
        recalculate(blocks, 0);
        auto truncated = flatten(blocks);
        truncated.resize(truncated.size() - 1U);
        expectError(truncated, apfs_audit::AuditError::TruncatedImage,
                    "block size incompatible with image length is rejected");
    }

    if (g_failures == 0) {
        std::printf("All tests passed\n");
        return 0;
    }
    std::printf("%d test(s) failed\n", g_failures);
    return 1;
}
