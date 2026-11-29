#ifndef VDEV_AUDIT_VDEV_AUDIT_H
#define VDEV_AUDIT_VDEV_AUDIT_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace vdev_audit {

inline constexpr std::uint64_t kLabelSize = 256ULL * 1024ULL;
inline constexpr std::uint64_t kUberblockRingOffset = 128ULL * 1024ULL;
inline constexpr std::uint64_t kUberblockRingSize = 128ULL * 1024ULL;
inline constexpr std::uint64_t kUberblockSlotSize = 1024ULL;
inline constexpr std::uint64_t kUberblockSlotCount =
    kUberblockRingSize / kUberblockSlotSize;
inline constexpr std::uint64_t kDataStart = 0x400000ULL;
inline constexpr std::uint64_t kTailReserve = 0x80000ULL;
inline constexpr std::uint64_t kZioEckSize = 40ULL;
inline constexpr std::uint64_t kUberblockMagic = 0x00BAB10CULL;
inline constexpr std::uint64_t kZioEckMagic = 0x0210DA7AB10C7A11ULL;
inline constexpr std::uint64_t kMaxBlockSize = 32ULL * 1024ULL * 1024ULL;
inline constexpr std::uint8_t kDmuOtDnode = 10;
inline constexpr std::uint8_t kCompressOff = 2;
inline constexpr std::uint8_t kChecksumFletcher4 = 7;
inline constexpr std::uint8_t kChecksumSha256 = 8;

enum class ByteOrder {
    Little,
    Big,
};

enum class ChecksumAlgorithm {
    None,
    Fletcher4,
    Sha256,
};

enum class Severity {
    Info,
    Warning,
    Error,
};

enum class FindingCode {
    FileReadError,
    ImageTooSmall,
    NoValidUberblock,
    UberblockChecksumInvalid,
    ForgedHighTxgUberblock,
    AmbiguousActiveUberblock,
    ByteOrderMismatch,
    InvalidBlockPointer,
    UnsupportedEmbeddedBlock,
    UnsupportedChecksum,
    UnsupportedCompression,
    InvalidBlockLevel,
    PsizeExceedsAsize,
    LsizePsizeMismatch,
    InvalidDva,
    DvaVdevMismatch,
    DvaOutsideImage,
    DvaOverlapsLabel,
    BlockChecksumMismatch,
    DvaReplicaMismatch,
    InvalidObjsetPointer,
    InvalidDnodeType,
    InvalidDnodeGeometry,
    TxgOrderViolation,
    PointerLoop,
    PhysicalRangeOverlap,
    RecursionLimit,
    BlockLimitExceeded,
};

struct Finding {
    Severity severity = Severity::Error;
    FindingCode code = FindingCode::InvalidBlockPointer;
    std::string message;
    std::uint64_t image_offset = 0;
    std::uint64_t txg = 0;
    std::uint32_t label = UINT32_MAX;
    std::uint32_t slot = UINT32_MAX;
    std::uint32_t dva = UINT32_MAX;
};

struct DvaInfo {
    bool present = false;
    bool gang = false;
    std::uint64_t raw_word0 = 0;
    std::uint64_t raw_word1 = 0;
    std::uint64_t vdev = 0;
    std::uint64_t asize = 0;
    std::uint64_t offset = 0;
    std::uint64_t physical = 0;
};

struct BlockPointer {
    bool hole = false;
    bool embedded = false;
    bool endian_big = false;
    bool dedup = false;
    std::uint64_t prop = 0;
    std::uint64_t lsize = 0;
    std::uint64_t psize = 0;
    std::uint64_t phys_birth = 0;
    std::uint64_t birth = 0;
    std::uint64_t fill = 0;
    std::uint8_t comp = 0;
    std::uint8_t cksum = 0;
    std::uint8_t type = 0;
    std::uint8_t level = 0;
    ChecksumAlgorithm checksum_algorithm = ChecksumAlgorithm::None;
    std::array<DvaInfo, 3> dva{};
    std::array<std::uint64_t, 4> blk_cksum{};
};

struct UberblockInfo {
    bool checksum_valid = false;
    ByteOrder byte_order = ByteOrder::Little;
    ChecksumAlgorithm checksum_algorithm = ChecksumAlgorithm::None;
    std::uint32_t label = 0;
    std::uint32_t slot = 0;
    std::uint64_t image_offset = 0;
    std::uint64_t version = 0;
    std::uint64_t txg = 0;
    std::uint64_t guid_sum = 0;
    std::uint64_t timestamp = 0;
    BlockPointer root;
};

struct LabelInfo {
    std::uint32_t index = 0;
    std::uint64_t offset = 0;
    bool present = false;
    std::size_t valid_slots = 0;
    std::size_t invalid_slots = 0;
};

struct MosInfo {
    bool audited = false;
    std::size_t indirect_blocks = 0;
    std::size_t data_blocks = 0;
    std::size_t copies_verified = 0;
    std::uint8_t dn_type = 0;
    std::uint8_t dn_nlevels = 0;
    std::uint8_t dn_indblkshift = 0;
    std::uint8_t dn_nblkptr = 0;
};

struct AuditOptions {
    std::uint64_t required_vdev = 0;
    bool audit_mos = true;
    std::size_t max_tree_depth = 64;
    std::size_t max_blocks = 1000000;
    std::size_t max_findings = 10000;
};

struct AuditReport {
    bool ok = false;
    std::uint64_t image_size = 0;
    std::array<LabelInfo, 4> labels{};
    std::vector<UberblockInfo> uberblocks;
    std::optional<UberblockInfo> active_uberblock;
    std::vector<UberblockInfo> forged_uberblocks;
    MosInfo mos;
    std::vector<Finding> findings;
    bool findings_truncated = false;

    [[nodiscard]] bool has_error() const noexcept;
    [[nodiscard]] const Finding* first_error() const noexcept;
};

[[nodiscard]] std::array<std::uint8_t, 32> sha256(
    const void* data, std::size_t size) noexcept;

[[nodiscard]] std::array<std::uint64_t, 4> fletcher4(
    const void* data, std::size_t size,
    ByteOrder byte_order = ByteOrder::Little) noexcept;

[[nodiscard]] AuditReport audit(
    const void* image, std::size_t image_size,
    const AuditOptions& options = AuditOptions{});

[[nodiscard]] AuditReport audit_file(
    const std::string& path,
    const AuditOptions& options = AuditOptions{});

[[nodiscard]] const char* to_string(ByteOrder value) noexcept;
[[nodiscard]] const char* to_string(ChecksumAlgorithm value) noexcept;
[[nodiscard]] const char* to_string(Severity value) noexcept;
[[nodiscard]] const char* to_string(FindingCode value) noexcept;

}  // namespace vdev_audit

#endif  // VDEV_AUDIT_VDEV_AUDIT_H
