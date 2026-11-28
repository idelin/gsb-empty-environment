#ifndef BTRFS_AUDIT_H
#define BTRFS_AUDIT_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace btrfs_audit {

inline constexpr std::uint64_t kSuperblockOffset = 0x10000ULL;
inline constexpr std::uint64_t kSuperblockSize = 0x1000ULL;
inline constexpr std::uint64_t kSuperblockReservedEnd = 0x11000ULL;
inline constexpr std::uint64_t kSuperblockSysChunkArrayOffset = 0x32BULL;
inline constexpr std::uint32_t kMaxSysChunkArraySize = 2048U;
inline constexpr std::uint32_t kMinSectorsize = 4096U;
inline constexpr std::uint32_t kMaxNodesize = 65536U;
inline constexpr std::uint8_t kChunkItemKeyType = 228U;

enum class ErrorCode : std::uint32_t {
    kOk = 0,
    kImageTooSmall,
    kSuperblockOutOfBounds,
    kSuperblockMagic,
    kSuperblockChecksum,
    kUnsupportedChecksumType,
    kInvalidSectorsize,
    kInvalidNodesize,
    kTotalBytesExceedsImage,
    kSysChunkArrayTooLarge,
    kSysChunkArrayMalformed,
    kInvalidChunkKey,
    kInvalidChunk,
    kUnsupportedChunkProfile,
    kChunkLogicalOverflow,
    kChunkLogicalOverlap,
    kStripePhysicalOverflow,
    kStripeOutOfBounds,
    kStripeReservedOverlap,
    kStripePhysicalOverlap,
    kUnmappedLogicalAddress,
    kNodeOutOfBounds,
    kNodeChecksum,
    kNodeFsid,
    kNodeBytenr,
    kNodeLevel,
    kNodeNritems,
    kKeyOrder,
    kTreePointerCycle,
    kTreeTooDeep,
    kLeafItemBounds,
    kLeafItemOverlap,
    kInternalError,
};

struct Error {
    ErrorCode code = ErrorCode::kOk;
    std::uint64_t offset = 0;
    std::string message;

    explicit operator bool() const noexcept { return code != ErrorCode::kOk; }
};

struct Stripe {
    std::uint64_t devid = 0;
    std::uint64_t physical = 0;
    std::array<std::uint8_t, 16> dev_uuid{};
};

struct Chunk {
    std::uint64_t logical = 0;
    std::uint64_t length = 0;
    std::uint64_t owner = 0;
    std::uint64_t stripe_len = 0;
    std::uint64_t type = 0;
    std::uint16_t sub_stripes = 1;
    std::vector<Stripe> stripes;
};

class ChunkTable {
public:
    const std::vector<Chunk>& chunks() const noexcept { return chunks_; }

    const Chunk* find(std::uint64_t logical) const noexcept;

    bool translate(std::uint64_t logical,
                   std::uint64_t& physical) const noexcept;

private:
    friend struct AuditAccess;
    std::vector<Chunk> chunks_;
};

struct TreeSummary {
    std::uint64_t root = 0;
    std::uint32_t level = 0;
    std::uint64_t nodes = 0;
    std::uint64_t leaves = 0;
    std::uint64_t items = 0;
};

struct AuditResult {
    bool ok = false;
    Error error;
    std::uint32_t sectorsize = 0;
    std::uint32_t nodesize = 0;
    std::array<std::uint8_t, 16> fsid{};
    ChunkTable chunk_table;
    TreeSummary chunk_tree;
    TreeSummary root_tree;
};

std::uint32_t crc32c(const std::uint8_t* data, std::size_t size) noexcept;

AuditResult audit_image(const std::uint8_t* data, std::size_t size);

AuditResult audit_image(const std::vector<std::uint8_t>& image);

}  // namespace btrfs_audit

#endif
