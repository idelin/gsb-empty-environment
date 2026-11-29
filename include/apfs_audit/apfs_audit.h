#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace apfs_audit {

inline constexpr std::uint32_t kMinBlockSize = 4096;
inline constexpr std::uint32_t kMaxBlockSize = 65536;
inline constexpr std::uint64_t kFletcherModulus = 0xFFFFFFFFULL;

enum class AuditError {
    None = 0,
    InvalidArgument,
    TruncatedImage,
    InvalidBlockSize,
    ChecksumMismatch,
    InvalidObjectHeader,
    InvalidCheckpoint,
    InvalidContainer,
    InvalidOmap,
    InvalidBTree,
    BTreeCycle,
    InvalidVolume,
    ExtentOverflow,
    ExtentOutOfBounds,
    CrossVolumeOverlap,
    MetadataOverwrite,
};

struct Extent {
    std::uint64_t physical_block = 0;
    std::uint64_t block_count = 0;
};

struct VolumeReport {
    std::uint64_t volume_oid = 0;
    std::uint32_t fs_index = 0;
    std::uint32_t reserved = 0;
    std::uint64_t root_tree_oid = 0;
    std::uint64_t omap_oid = 0;
    std::vector<Extent> extents;
};

struct AuditReport {
    std::uint32_t block_size = 0;
    std::uint32_t reserved = 0;
    std::uint64_t block_count = 0;
    std::vector<VolumeReport> volumes;
    std::vector<std::uint64_t> metadata_blocks;
};

struct AuditResult {
    AuditError error = AuditError::None;
    std::string message;
    AuditReport report;

    explicit operator bool() const noexcept { return error == AuditError::None; }
};

std::uint64_t fletcher64(const std::uint8_t* block, std::size_t block_size);
bool verifyChecksum(const std::uint8_t* block, std::size_t block_size);
AuditResult auditImage(const std::uint8_t* image, std::size_t image_size);
AuditResult auditImage(const std::vector<std::uint8_t>& image);

const char* toString(AuditError error) noexcept;

}  // namespace apfs_audit
