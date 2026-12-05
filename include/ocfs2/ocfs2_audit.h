#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace ocfs2_audit {

enum class Severity {
    Warning,
    Error,
};

enum class IssueCode {
    InvalidImageSize,
    SuperblockNotFound,
    InvalidSignature,
    InvalidBlockSize,
    InvalidClusterSize,
    InvalidBlockNumber,
    InvalidMetadataIdentity,
    ChecksumMismatch,
    InvalidExtentList,
    ExtentTreeCycle,
    ExtentDepthMismatch,
    ExtentLogicalOrder,
    ExtentLogicalOverlap,
    ExtentLogicalOverflow,
    ExtentClusterMismatch,
    ExtentPhysicalOverflow,
    ExtentOutOfBounds,
    ExtentReservedBlock,
    ExtentCrossFileOverlap,
    InlineInvalidCount,
    InlineSizeExceedsCount,
    InlineClustersNonzero,
    InlineFlagConflict,
    ChainListInvalid,
    ChainCycle,
    GroupChainMismatch,
    GroupOverlap,
    GroupFreeCountMismatch,
    GroupBitmapSizeInvalid,
    GroupOutOfBounds,
    TraversalLimitExceeded,
};

struct Issue {
    Severity severity = Severity::Error;
    IssueCode code = IssueCode::InvalidMetadataIdentity;
    std::uint64_t block = 0;
    std::uint64_t inode = 0;
    std::string message;
};

struct Report {
    std::vector<Issue> issues;

    [[nodiscard]] bool ok() const noexcept;
    [[nodiscard]] std::size_t errorCount() const noexcept;
};

struct ScanOptions {
    bool verifyChecksums = true;
    bool scanAllInodes = true;
    bool checkCrossFileOverlaps = true;
    std::size_t maxTreeDepth = 32;
    std::size_t maxTraversalSteps = 1'000'000;
    std::vector<std::uint64_t> additionalInodeBlocks;
};

// A reader returns false if the requested byte range cannot be supplied.
using ByteReader =
    std::function<bool(std::uint64_t offset, void *destination, std::size_t length)>;

[[nodiscard]] Report scanImage(const std::uint8_t *data,
                               std::size_t size,
                               const ScanOptions &options = {});
[[nodiscard]] Report scanImage(const std::vector<std::uint8_t> &image,
                               const ScanOptions &options = {});
[[nodiscard]] Report scanReader(std::uint64_t imageSize,
                                ByteReader reader,
                                const ScanOptions &options = {});

// Standard Castagnoli CRC32C (reflected polynomial 0x82F63B78).
[[nodiscard]] std::uint32_t crc32c(const std::uint8_t *data, std::size_t length) noexcept;

[[nodiscard]] const char *toString(IssueCode code) noexcept;
[[nodiscard]] const char *toString(Severity severity) noexcept;

}  // namespace ocfs2_audit
