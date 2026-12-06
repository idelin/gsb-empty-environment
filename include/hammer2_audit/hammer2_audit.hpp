#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace h2audit {

inline constexpr std::uint64_t kVolumeHeaderMagic = 0x1130201105060708ULL;
inline constexpr std::uint32_t kVolumeHeaderSize = 65536U;
inline constexpr std::uint32_t kMaxVolumeSlots = 4U;
inline constexpr std::uint32_t kBlockRefSize = 128U;
inline constexpr std::uint32_t kBlockSetCount = 4U;
inline constexpr std::uint32_t kSupportedVolumeVersion = 1U;

inline constexpr std::uint32_t kVolumeHeaderVersionOffset = 8U;
inline constexpr std::uint32_t kVolumeHeaderMirrorTidOffset = 16U;
inline constexpr std::uint32_t kVolumeHeaderVolumeSizeOffset = 24U;
inline constexpr std::uint32_t kSrootBlockSetOffset = 64U;
inline constexpr std::uint32_t kFreemapBlockSetOffset = 576U;
inline constexpr std::uint32_t kVolumeHeaderCrcOffset = 1088U;
inline constexpr std::uint32_t kVolumeHeaderCrcDataSize = 1088U;

inline constexpr std::uint32_t kBlockRefTypeOffset = 0U;
inline constexpr std::uint32_t kBlockRefMethodsOffset = 1U;
inline constexpr std::uint32_t kBlockRefFlagsOffset = 2U;
inline constexpr std::uint32_t kBlockRefKeyOffset = 8U;
inline constexpr std::uint32_t kBlockRefKeyBitsOffset = 16U;
inline constexpr std::uint32_t kBlockRefMirrorTidOffset = 24U;
inline constexpr std::uint32_t kBlockRefDataOffOffset = 32U;
inline constexpr std::uint32_t kBlockRefDataCrcOffset = 40U;

inline constexpr std::uint32_t kMinBlockRadix = 6U;
inline constexpr std::uint32_t kMaxBlockRadix = 16U;
inline constexpr std::uint64_t kFreemapSlotSize = 1ULL << 14;

enum class BlockType : std::uint8_t {
    Empty = 0,
    Inode = 1,
    Indirect = 2,
    Data = 3,
    FreemapNode = 4,
    FreemapLeaf = 5,
};

enum class FreemapState : std::uint8_t {
    Unallocated = 0,
    Reserved = 1,
    PendingReclaim = 2,
    Allocated = 3,
};

enum class Severity : std::uint8_t {
    High = 0,
    Critical = 1,
};

enum class Code : std::uint32_t {
    None = 0,
    ImageEmpty,
    ImageReadFailed,
    VolumeHeaderTruncated,
    VolumeMagicMismatch,
    VolumeHeaderCrcInvalid,
    VolumeVersionUnsupported,
    NoValidVolumeHeader,
    VolumeSizeConflict,
    RootBlockSetEmpty,
    UnknownBlockType,
    InvalidKeyBits,
    KeyIntervalOverflow,
    InvalidRadix,
    PhysicalOffsetUnaligned,
    PhysicalRangeOverflow,
    BlockOutsideVolume,
    BlockOutsideFile,
    VolumeHeaderRegionOverlap,
    PhysicalIntervalOverlap,
    ContainerPayloadTruncated,
    RadixCycle,
    SharedNodeDagBomb,
    KeyBitsNotDecreasing,
    KeyIntervalOutOfParent,
    SiblingKeyOverlap,
    FreemapLeafMissing,
    FreemapUnallocatedAlias,
    TraversalBudgetExceeded,
};

struct BlockRefView {
    std::uint8_t type_raw = 0;
    BlockType type = BlockType::Empty;
    std::uint8_t methods = 0;
    std::uint16_t flags = 0;
    std::uint64_t key = 0;
    std::uint64_t keybits = 0;
    std::uint64_t mirror_tid = 0;
    std::uint64_t data_off = 0;
    std::uint32_t data_crc = 0;
    std::uint8_t radix = 0;
    std::uint64_t physical_offset = 0;
};

struct Finding {
    Code code = Code::None;
    Severity severity = Severity::High;
    std::string code_name;
    std::string message;
    std::string path;
    std::uint32_t volume_slot = 0xFFFFFFFFU;
    std::uint32_t ref_index = 0xFFFFFFFFU;
    std::uint64_t physical_offset = 0;
    std::uint64_t block_size = 0;
    std::uint64_t key = 0;
    std::uint64_t keybits = 0;
    std::uint32_t data_crc = 0;
};

struct AuditStats {
    std::uint64_t image_bytes = 0;
    std::uint32_t header_slots_present = 0;
    std::uint32_t valid_volume_headers = 0;
    std::uint32_t active_volume_slot = 0xFFFFFFFFU;
    std::uint32_t active_version = 0;
    std::uint64_t mirror_tid = 0;
    std::uint64_t volume_size = 0;
    std::uint64_t blockrefs_visited = 0;
    std::uint64_t physical_intervals_indexed = 0;
    std::uint64_t freemap_leaves = 0;
};

struct AuditOptions {
    std::uint64_t max_reference_occurrences = 1'000'000;
    std::uint64_t max_findings = 10'000;
};

struct AuditResult {
    bool clean = false;
    std::vector<Finding> findings;
    AuditStats stats;

    bool hasCode(Code code) const;
    const Finding* find(Code code) const;
    std::string report() const;
};

AuditResult auditBytes(const std::uint8_t* image, std::size_t size,
                       const AuditOptions& options = {});

AuditResult auditVector(const std::vector<std::uint8_t>& image,
                        const AuditOptions& options = {});

AuditResult auditFile(const std::string& path,
                      const AuditOptions& options = {});

std::string codeName(Code code);
std::string severityName(Severity severity);
std::uint32_t crc32Ieee(const std::uint8_t* data, std::size_t size);

}  // namespace h2audit
