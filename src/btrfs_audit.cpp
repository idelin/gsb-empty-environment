#include "btrfs_audit.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <utility>
#include <vector>

namespace btrfs_audit {

struct AuditAccess {
    static std::vector<Chunk>& chunks(ChunkTable& table) {
        return table.chunks_;
    }
};

namespace {

constexpr std::size_t kCsumSize = 32;
constexpr std::size_t kFsidOffset = 0x20;
constexpr std::size_t kSuperMagicOffset = 0x40;
constexpr std::size_t kSuperRootOffset = 0x50;
constexpr std::size_t kSuperChunkRootOffset = 0x58;
constexpr std::size_t kSuperTotalBytesOffset = 0x70;
constexpr std::size_t kSuperSectorsizeOffset = 0x90;
constexpr std::size_t kSuperNodesizeOffset = 0x94;
constexpr std::size_t kSuperSysChunkArraySizeOffset = 0xA0;
constexpr std::size_t kSuperCsumTypeOffset = 0xC4;
constexpr std::size_t kSuperRootLevelOffset = 0xC6;
constexpr std::size_t kSuperChunkRootLevelOffset = 0xC7;

constexpr std::size_t kHeaderSize = 101;
constexpr std::size_t kHeaderFsidOffset = 32;
constexpr std::size_t kHeaderBytenrOffset = 48;
constexpr std::size_t kHeaderNritemsOffset = 96;
constexpr std::size_t kHeaderLevelOffset = 100;

constexpr std::size_t kDiskKeySize = 17;
constexpr std::size_t kItemSize = 25;
constexpr std::size_t kKeyPtrSize = 33;
constexpr std::size_t kChunkBaseSize = 48;
constexpr std::size_t kStripeSize = 32;
constexpr std::size_t kSysEntryHeaderSize = kDiskKeySize + kChunkBaseSize;

constexpr std::uint64_t kBlockGroupRaid0 = 1ULL << 3U;
constexpr std::uint64_t kBlockGroupRaid10 = 1ULL << 6U;
constexpr std::uint64_t kBlockGroupRaid5 = 1ULL << 7U;
constexpr std::uint64_t kBlockGroupRaid6 = 1ULL << 8U;

constexpr std::uint32_t kMaxTreeDepth = 64;

struct DiskKey {
    std::uint64_t objectid = 0;
    std::uint8_t type = 0;
    std::uint64_t offset = 0;
};

struct SuperInfo {
    std::uint32_t sectorsize = 0;
    std::uint32_t nodesize = 0;
    std::uint64_t total_bytes = 0;
    std::uint64_t root = 0;
    std::uint64_t chunk_root = 0;
    std::uint8_t root_level = 0;
    std::uint8_t chunk_root_level = 0;
    std::array<std::uint8_t, 16> fsid{};
};

struct PhysicalInterval {
    std::uint64_t start = 0;
    std::uint64_t end = 0;
    std::size_t chunk_index = 0;
};

struct LeafRecord {
    std::size_t start = 0;
    std::uint32_t size = 0;
    DiskKey key;
};

using ChunkItemCallback = std::function<bool(const DiskKey&,
                                             const std::uint8_t*,
                                             std::uint32_t)>;

std::uint16_t read_le16(const std::uint8_t* data) noexcept {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(data[0]) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[1]) << 8U));
}

std::uint32_t read_le32(const std::uint8_t* data) noexcept {
    return static_cast<std::uint32_t>(data[0]) |
           (static_cast<std::uint32_t>(data[1]) << 8U) |
           (static_cast<std::uint32_t>(data[2]) << 16U) |
           (static_cast<std::uint32_t>(data[3]) << 24U);
}

std::uint64_t read_le64(const std::uint8_t* data) noexcept {
    return static_cast<std::uint64_t>(read_le32(data)) |
           (static_cast<std::uint64_t>(read_le32(data + 4)) << 32U);
}

DiskKey read_disk_key(const std::uint8_t* data) noexcept {
    DiskKey key;
    key.objectid = read_le64(data);
    key.type = data[8];
    key.offset = read_le64(data + 9);
    return key;
}

bool key_less(const DiskKey& left, const DiskKey& right) noexcept {
    if (left.objectid != right.objectid) {
        return left.objectid < right.objectid;
    }
    if (left.type != right.type) {
        return left.type < right.type;
    }
    return left.offset < right.offset;
}

bool checked_add(std::uint64_t left,
                 std::uint64_t right,
                 std::uint64_t& result) noexcept {
    if (left > std::numeric_limits<std::uint64_t>::max() - right) {
        return false;
    }
    result = left + right;
    return true;
}

bool checked_mul(std::uint64_t left,
                 std::uint64_t right,
                 std::uint64_t& result) noexcept {
    if (left != 0 && right > std::numeric_limits<std::uint64_t>::max() / left) {
        return false;
    }
    result = left * right;
    return true;
}

bool is_power_of_two(std::uint64_t value) noexcept {
    return value != 0 && (value & (value - 1U)) == 0;
}

bool fail(Error& error,
          ErrorCode code,
          std::uint64_t offset,
          const char* message) {
    error.code = code;
    error.offset = offset;
    error.message = message;
    return false;
}

const std::array<std::uint32_t, 256>& crc32c_table() noexcept {
    static const std::array<std::uint32_t, 256> table = [] {
        std::array<std::uint32_t, 256> values{};
        for (std::size_t index = 0; index < values.size(); ++index) {
            std::uint32_t value = static_cast<std::uint32_t>(index);
            for (unsigned int bit = 0; bit < 8U; ++bit) {
                if ((value & 1U) != 0U) {
                    value = (value >> 1U) ^ 0x82F63B78U;
                } else {
                    value >>= 1U;
                }
            }
            values[index] = value;
        }
        return values;
    }();
    return table;
}

bool checksum_matches(const std::uint8_t* stored,
                      const std::uint8_t* data,
                      std::size_t size) noexcept {
    const std::uint32_t actual = crc32c(data, size);
    std::array<std::uint8_t, kCsumSize> expected{};
    expected[0] = static_cast<std::uint8_t>(actual & 0xFFU);
    expected[1] = static_cast<std::uint8_t>((actual >> 8U) & 0xFFU);
    expected[2] = static_cast<std::uint8_t>((actual >> 16U) & 0xFFU);
    expected[3] = static_cast<std::uint8_t>((actual >> 24U) & 0xFFU);
    return std::memcmp(stored, expected.data(), expected.size()) == 0;
}

bool parse_superblock(const std::uint8_t* image,
                      std::size_t image_size,
                      SuperInfo& info,
                      Error& error) {
    if (image == nullptr || image_size < kSuperblockOffset + kSuperblockSize) {
        return fail(error, ErrorCode::kImageTooSmall, image_size,
                    "image is shorter than the 64 KiB superblock");
    }

    const std::uint8_t* super = image + kSuperblockOffset;
    static constexpr std::uint8_t kMagic[8] = {
        '_', 'B', 'H', 'R', 'f', 'S', '_', 'M'};
    if (std::memcmp(super + kSuperMagicOffset, kMagic, sizeof(kMagic)) != 0) {
        return fail(error, ErrorCode::kSuperblockMagic, kSuperblockOffset,
                    "superblock magic is not _BHRfS_M");
    }

    if (!checksum_matches(super, super + kCsumSize,
                          static_cast<std::size_t>(kSuperblockSize) -
                              kCsumSize)) {
        return fail(error, ErrorCode::kSuperblockChecksum, kSuperblockOffset,
                    "superblock CRC32C mismatch");
    }

    const std::uint16_t csum_type = read_le16(super + kSuperCsumTypeOffset);
    if (csum_type != 0U) {
        return fail(error, ErrorCode::kUnsupportedChecksumType,
                    kSuperblockOffset + kSuperCsumTypeOffset,
                    "only Btrfs CRC32C checksums are supported");
    }

    info.sectorsize = read_le32(super + kSuperSectorsizeOffset);
    info.nodesize = read_le32(super + kSuperNodesizeOffset);
    if (info.sectorsize < kMinSectorsize ||
        info.sectorsize > kMaxNodesize ||
        !is_power_of_two(info.sectorsize)) {
        return fail(error, ErrorCode::kInvalidSectorsize,
                    kSuperblockOffset + kSuperSectorsizeOffset,
                    "sectorsize is not a supported power of two");
    }
    if (info.nodesize < info.sectorsize || info.nodesize > kMaxNodesize) {
        return fail(error, ErrorCode::kInvalidNodesize,
                    kSuperblockOffset + kSuperNodesizeOffset,
                    "nodesize is outside the supported range");
    }

    info.total_bytes = read_le64(super + kSuperTotalBytesOffset);
    if (info.total_bytes > static_cast<std::uint64_t>(image_size)) {
        return fail(error, ErrorCode::kTotalBytesExceedsImage,
                    kSuperblockOffset + kSuperTotalBytesOffset,
                    "total_bytes exceeds the image length");
    }

    info.root = read_le64(super + kSuperRootOffset);
    info.chunk_root = read_le64(super + kSuperChunkRootOffset);
    info.root_level = super[kSuperRootLevelOffset];
    info.chunk_root_level = super[kSuperChunkRootLevelOffset];
    if (info.root_level > kMaxTreeDepth ||
        info.chunk_root_level > kMaxTreeDepth) {
        return fail(error, ErrorCode::kTreeTooDeep, kSuperblockOffset,
                    "superblock declares an unreasonable B-tree depth");
    }

    const std::uint32_t sys_array_size =
        read_le32(super + kSuperSysChunkArraySizeOffset);
    if (sys_array_size > kMaxSysChunkArraySize) {
        return fail(error, ErrorCode::kSysChunkArrayTooLarge,
                    kSuperblockOffset + kSuperSysChunkArraySizeOffset,
                    "sys_chunk_array_size exceeds 2048 bytes");
    }

    std::memcpy(info.fsid.data(), super + kFsidOffset, info.fsid.size());
    return true;
}

bool parse_chunk(const DiskKey& key,
                 const std::uint8_t* chunk_data,
                 std::size_t chunk_data_size,
                 std::uint64_t image_size,
                 Chunk& chunk,
                 Error& error) {
    if (key.type != kChunkItemKeyType) {
        return fail(error, ErrorCode::kInvalidChunkKey, key.objectid,
                    "CHUNK_ITEM key has the wrong type");
    }
    if (chunk_data_size < kChunkBaseSize) {
        return fail(error, ErrorCode::kInvalidChunk, key.objectid,
                    "CHUNK_ITEM payload is truncated");
    }

    chunk.logical = key.objectid;
    chunk.length = read_le64(chunk_data);
    chunk.owner = read_le64(chunk_data + 8);
    chunk.stripe_len = read_le64(chunk_data + 16);
    chunk.type = read_le64(chunk_data + 24);
    const std::uint16_t num_stripes = read_le16(chunk_data + 44);
    chunk.sub_stripes = read_le16(chunk_data + 46);

    if (key.offset != chunk.length) {
        return fail(error, ErrorCode::kInvalidChunkKey, key.objectid,
                    "CHUNK_ITEM key offset does not match chunk length");
    }
    if (chunk.length == 0) {
        return fail(error, ErrorCode::kInvalidChunk, key.objectid,
                    "chunk length is zero");
    }
    if (!is_power_of_two(chunk.stripe_len)) {
        return fail(error, ErrorCode::kInvalidChunk, key.objectid,
                    "chunk stripe_len is not a power of two");
    }
    if ((chunk.type & (kBlockGroupRaid5 | kBlockGroupRaid6)) != 0U) {
        return fail(error, ErrorCode::kUnsupportedChunkProfile, key.objectid,
                    "RAID5/RAID6 chunk mapping is not safely auditable");
    }
    if (num_stripes == 0U) {
        return fail(error, ErrorCode::kInvalidChunk, key.objectid,
                    "chunk has no stripes");
    }

    const std::uint64_t stripe_bytes =
        static_cast<std::uint64_t>(num_stripes) *
        static_cast<std::uint64_t>(kStripeSize);
    const std::uint64_t required_size =
        static_cast<std::uint64_t>(kChunkBaseSize) + stripe_bytes;
    if (required_size != static_cast<std::uint64_t>(chunk_data_size)) {
        return fail(error, ErrorCode::kInvalidChunk, key.objectid,
                    "CHUNK_ITEM size does not match num_stripes");
    }

    std::uint64_t logical_end = 0;
    if (!checked_add(chunk.logical, chunk.length, logical_end)) {
        return fail(error, ErrorCode::kChunkLogicalOverflow, key.objectid,
                    "chunk logical interval overflows uint64");
    }

    chunk.stripes.reserve(static_cast<std::size_t>(num_stripes));
    for (std::uint16_t index = 0; index < num_stripes; ++index) {
        const std::uint8_t* stripe_data =
            chunk_data + kChunkBaseSize +
            static_cast<std::size_t>(index) * kStripeSize;
        Stripe stripe;
        stripe.devid = read_le64(stripe_data);
        stripe.physical = read_le64(stripe_data + 8);
        std::memcpy(stripe.dev_uuid.data(), stripe_data + 16,
                    stripe.dev_uuid.size());

        std::uint64_t physical_end = 0;
        if (!checked_add(stripe.physical, chunk.length, physical_end)) {
            return fail(error, ErrorCode::kStripePhysicalOverflow,
                        stripe.physical,
                        "physical stripe interval overflows uint64");
        }
        if (physical_end > image_size) {
            return fail(error, ErrorCode::kStripeOutOfBounds, stripe.physical,
                        "physical stripe interval exceeds the image length");
        }
        chunk.stripes.push_back(stripe);
    }
    return true;
}

bool parse_sys_chunk_array(const std::uint8_t* super,
                           std::uint64_t image_size,
                           std::vector<Chunk>& chunks,
                           Error& error) {
    const std::uint32_t array_size =
        read_le32(super + kSuperSysChunkArraySizeOffset);
    const std::uint8_t* array = super + kSuperblockSysChunkArrayOffset;
    std::size_t position = 0;

    while (position < static_cast<std::size_t>(array_size)) {
        const std::size_t remaining =
            static_cast<std::size_t>(array_size) - position;
        if (remaining < kSysEntryHeaderSize) {
            return fail(error, ErrorCode::kSysChunkArrayMalformed,
                        kSuperblockOffset + kSuperblockSysChunkArrayOffset +
                            static_cast<std::uint64_t>(position),
                        "truncated entry in sys_chunk_array");
        }

        const std::uint8_t* key_data = array + position;
        const std::uint8_t* chunk_data = key_data + kDiskKeySize;
        const std::uint16_t num_stripes = read_le16(chunk_data + 44);
        const std::size_t entry_size =
            kSysEntryHeaderSize + static_cast<std::size_t>(num_stripes) *
                                      kStripeSize;
        if (entry_size > remaining) {
            return fail(error, ErrorCode::kSysChunkArrayMalformed,
                        kSuperblockOffset + kSuperblockSysChunkArrayOffset +
                            static_cast<std::uint64_t>(position),
                        "sys_chunk_array entry exceeds the declared size");
        }

        Chunk chunk;
        if (!parse_chunk(read_disk_key(key_data), chunk_data,
                         entry_size - kDiskKeySize, image_size, chunk,
                         error)) {
            return false;
        }
        chunks.push_back(std::move(chunk));
        position += entry_size;
    }

    if (position != static_cast<std::size_t>(array_size)) {
        return fail(error, ErrorCode::kSysChunkArrayMalformed,
                    kSuperblockOffset + kSuperblockSysChunkArrayOffset,
                    "sys_chunk_array has trailing bytes");
    }
    return true;
}

bool chunks_equal(const Chunk& left, const Chunk& right) noexcept {
    if (left.logical != right.logical ||
        left.length != right.length ||
        left.owner != right.owner ||
        left.stripe_len != right.stripe_len ||
        left.type != right.type ||
        left.sub_stripes != right.sub_stripes ||
        left.stripes.size() != right.stripes.size()) {
        return false;
    }
    for (std::size_t index = 0; index < left.stripes.size(); ++index) {
        const Stripe& left_stripe = left.stripes[index];
        const Stripe& right_stripe = right.stripes[index];
        if (left_stripe.devid != right_stripe.devid ||
            left_stripe.physical != right_stripe.physical ||
            left_stripe.dev_uuid != right_stripe.dev_uuid) {
            return false;
        }
    }
    return true;
}

bool merge_and_sort_chunks(std::vector<Chunk>& input,
                           std::vector<Chunk>& output,
                           Error& error) {
    std::sort(input.begin(), input.end(),
              [](const Chunk& left, const Chunk& right) {
                  if (left.logical != right.logical) {
                      return left.logical < right.logical;
                  }
                  return left.length < right.length;
              });

    output.clear();
    output.reserve(input.size());
    std::uint64_t max_end = 0;
    bool have_previous = false;

    for (Chunk& chunk : input) {
        if (!output.empty() && chunks_equal(output.back(), chunk)) {
            continue;
        }
        if (have_previous && chunk.logical < max_end) {
            error.code = ErrorCode::kChunkLogicalOverlap;
            error.offset = chunk.logical;
            error.message =
                "logical chunk intervals overlap: start=" +
                std::to_string(chunk.logical) + " length=" +
                std::to_string(chunk.length) + " previous_end=" +
                std::to_string(max_end);
            return false;
        }
        std::uint64_t end = 0;
        if (!checked_add(chunk.logical, chunk.length, end)) {
            error.code = ErrorCode::kChunkLogicalOverflow;
            error.offset = chunk.logical;
            error.message = "logical chunk interval overflows uint64";
            return false;
        }
        output.push_back(std::move(chunk));
        max_end = end;
        have_previous = true;
    }
    return true;
}

std::uint64_t stripe_span(const Chunk& chunk) noexcept {
    const std::uint64_t stripe_len = chunk.stripe_len;
    const std::uint64_t length = chunk.length;
    if (length == 0 || stripe_len == 0) {
        return 0;
    }

    if ((chunk.type & kBlockGroupRaid0) != 0U) {
        const std::uint64_t stripes =
            static_cast<std::uint64_t>(chunk.stripes.size());
        if (stripes == 0) {
            return 0;
        }
        const std::uint64_t groups = length / stripe_len +
                                     (length % stripe_len != 0 ? 1U : 0U);
        const std::uint64_t groups_per_stripe =
            groups / stripes + (groups % stripes != 0 ? 1U : 0U);
        std::uint64_t span = 0;
        if (!checked_mul(groups_per_stripe, stripe_len, span)) {
            return 0;
        }
        return span;
    }

    if ((chunk.type & kBlockGroupRaid10) != 0U) {
        const std::uint64_t total_stripes =
            static_cast<std::uint64_t>(chunk.stripes.size());
        const std::uint64_t copies =
            chunk.sub_stripes == 0U ? 1U
                                    : static_cast<std::uint64_t>(
                                          chunk.sub_stripes);
        const std::uint64_t data_stripes =
            total_stripes / copies == 0 ? 1 : total_stripes / copies;
        const std::uint64_t groups = length / stripe_len +
                                     (length % stripe_len != 0 ? 1U : 0U);
        const std::uint64_t groups_per_stripe =
            groups / data_stripes + (groups % data_stripes != 0 ? 1U : 0U);
        std::uint64_t span = 0;
        if (!checked_mul(groups_per_stripe, stripe_len, span)) {
            return 0;
        }
        return span;
    }

    if ((chunk.type & (kBlockGroupRaid5 | kBlockGroupRaid6)) != 0U) {
        const std::uint64_t total_stripes =
            static_cast<std::uint64_t>(chunk.stripes.size());
        std::uint64_t parity_stripes = 1;
        if ((chunk.type & kBlockGroupRaid6) != 0U) {
            parity_stripes = 2;
        }
        const std::uint64_t data_stripes =
            total_stripes > parity_stripes ? total_stripes - parity_stripes : 1;
        const std::uint64_t groups = length / stripe_len +
                                     (length % stripe_len != 0 ? 1U : 0U);
        const std::uint64_t groups_per_stripe =
            groups / data_stripes + (groups % data_stripes != 0 ? 1U : 0U);
        std::uint64_t span = 0;
        if (!checked_mul(groups_per_stripe, stripe_len, span)) {
            return 0;
        }
        return span;
    }

    return length;
}

bool validate_physical_layout(const std::vector<Chunk>& chunks,
                              std::uint64_t image_size,
                              Error& error) {
    std::vector<PhysicalInterval> intervals;
    for (std::size_t chunk_index = 0; chunk_index < chunks.size();
         ++chunk_index) {
        const Chunk& chunk = chunks[chunk_index];
        const std::uint64_t span = stripe_span(chunk);
        if (span == 0) {
            return fail(error, ErrorCode::kInvalidChunk, chunk.logical,
                        "unable to determine a safe physical stripe span");
        }

        for (const Stripe& stripe : chunk.stripes) {
            std::uint64_t physical_end = 0;
            if (!checked_add(stripe.physical, span, physical_end)) {
                return fail(error, ErrorCode::kStripePhysicalOverflow,
                            stripe.physical,
                            "physical stripe span overflows uint64");
            }
            if (physical_end > image_size) {
                return fail(error, ErrorCode::kStripeOutOfBounds,
                            stripe.physical,
                            "physical stripe span exceeds the image length");
            }
            if (stripe.physical < kSuperblockReservedEnd &&
                physical_end > kSuperblockOffset) {
                return fail(error, ErrorCode::kStripeReservedOverlap,
                            stripe.physical,
                            "physical stripe covers the 64 KiB superblock");
            }
            intervals.push_back(
                PhysicalInterval{stripe.physical, physical_end, chunk_index});
        }
    }

    std::sort(intervals.begin(), intervals.end(),
              [](const PhysicalInterval& left,
                 const PhysicalInterval& right) {
                  if (left.start != right.start) {
                      return left.start < right.start;
                  }
                  if (left.end != right.end) {
                      return left.end < right.end;
                  }
                  return left.chunk_index < right.chunk_index;
              });

    std::multimap<std::uint64_t, std::size_t> active_by_end;
    std::vector<std::size_t> active_per_chunk(chunks.size(), 0);
    std::size_t active_total = 0;

    for (const PhysicalInterval& interval : intervals) {
        while (!active_by_end.empty() &&
               active_by_end.begin()->first <= interval.start) {
            const std::size_t old_chunk = active_by_end.begin()->second;
            if (active_per_chunk[old_chunk] != 0) {
                --active_per_chunk[old_chunk];
            }
            --active_total;
            active_by_end.erase(active_by_end.begin());
        }

        if (active_total > active_per_chunk[interval.chunk_index]) {
            return fail(error, ErrorCode::kStripePhysicalOverlap,
                        interval.start,
                        "physical stripes from different chunks overlap");
        }

        active_by_end.emplace(interval.end, interval.chunk_index);
        ++active_per_chunk[interval.chunk_index];
        ++active_total;
    }
    return true;
}

bool prepare_chunk_table(std::vector<Chunk>& input,
                         ChunkTable& table,
                         std::uint64_t image_size,
                         Error& error) {
    std::vector<Chunk> sorted;
    if (!merge_and_sort_chunks(input, sorted, error)) {
        return false;
    }
    if (!validate_physical_layout(sorted, image_size, error)) {
        return false;
    }
    AuditAccess::chunks(table) = std::move(sorted);
    return true;
}

bool walk_tree(const std::uint8_t* image,
               std::size_t image_size,
               std::uint32_t nodesize,
               const std::array<std::uint8_t, 16>& fsid,
               const ChunkTable& chunk_table,
               std::uint64_t root,
               std::uint8_t root_level,
               const ChunkItemCallback& callback,
               TreeSummary& summary,
               Error& error);

bool walk_node(const std::uint8_t* image,
               std::size_t image_size,
               std::uint32_t nodesize,
               const std::array<std::uint8_t, 16>& fsid,
               const ChunkTable& chunk_table,
               std::uint64_t logical,
               std::uint8_t expected_level,
               const ChunkItemCallback& callback,
               TreeSummary& summary,
               std::set<std::uint64_t>& visited,
               Error& error) {
    if (expected_level > kMaxTreeDepth) {
        return fail(error, ErrorCode::kTreeTooDeep, logical,
                    "B-tree recursion exceeds the depth limit");
    }
    if (!visited.insert(logical).second) {
        return fail(error, ErrorCode::kTreePointerCycle, logical,
                    "B-tree pointer cycle or duplicate child detected");
    }

    std::uint64_t physical = 0;
    if (!chunk_table.translate(logical, physical)) {
        return fail(error, ErrorCode::kUnmappedLogicalAddress, logical,
                    "B-tree node logical address is not mapped by any chunk");
    }
    if (physical > static_cast<std::uint64_t>(image_size) ||
        static_cast<std::uint64_t>(nodesize) >
            static_cast<std::uint64_t>(image_size) - physical) {
        return fail(error, ErrorCode::kNodeOutOfBounds, physical,
                    "B-tree node lies outside the image");
    }

    const std::uint8_t* node = image + static_cast<std::size_t>(physical);
    if (!checksum_matches(node, node + kCsumSize,
                          static_cast<std::size_t>(nodesize) - kCsumSize)) {
        return fail(error, ErrorCode::kNodeChecksum, physical,
                    "B-tree node CRC32C mismatch");
    }
    if (std::memcmp(node + kHeaderFsidOffset, fsid.data(), fsid.size()) != 0) {
        return fail(error, ErrorCode::kNodeFsid, physical,
                    "B-tree node fsid differs from the superblock fsid");
    }
    if (read_le64(node + kHeaderBytenrOffset) != logical) {
        return fail(error, ErrorCode::kNodeBytenr, physical,
                    "B-tree node bytenr differs from its logical address");
    }

    const std::uint8_t level = node[kHeaderLevelOffset];
    if (level != expected_level) {
        return fail(error, ErrorCode::kNodeLevel, physical,
                    "B-tree node level is not the expected level");
    }
    const std::uint32_t nritems = read_le32(node + kHeaderNritemsOffset);
    const std::size_t entry_size =
        level == 0U ? kItemSize : kKeyPtrSize;
    const std::size_t usable = static_cast<std::size_t>(nodesize) - kHeaderSize;
    if (static_cast<std::size_t>(nritems) > usable / entry_size) {
        return fail(error, ErrorCode::kNodeNritems, physical,
                    "B-tree nritems does not fit in the node");
    }
    if (level != 0U && nritems == 0U) {
        return fail(error, ErrorCode::kNodeNritems, physical,
                    "internal B-tree node has no children");
    }

    ++summary.nodes;
    if (level == 0U) {
        ++summary.leaves;
    } else {
        const std::uint8_t child_level = static_cast<std::uint8_t>(level - 1U);
        bool have_previous_key = false;
        DiskKey previous_key;
        for (std::uint32_t index = 0; index < nritems; ++index) {
            const std::uint8_t* entry =
                node + kHeaderSize + static_cast<std::size_t>(index) *
                                          kKeyPtrSize;
            const DiskKey key = read_disk_key(entry);
            if (have_previous_key && !key_less(previous_key, key)) {
                return fail(error, ErrorCode::kKeyOrder, physical,
                            "B-tree internal keys are not strictly increasing");
            }
            previous_key = key;
            have_previous_key = true;
            const std::uint64_t child =
                read_le64(entry + kDiskKeySize);
            if (!walk_node(image, image_size, nodesize, fsid, chunk_table,
                           child, child_level, callback, summary, visited,
                           error)) {
                return false;
            }
        }
        return true;
    }

    const std::size_t data_area_start =
        kHeaderSize + static_cast<std::size_t>(nritems) * kItemSize;
    std::vector<LeafRecord> records;
    records.reserve(static_cast<std::size_t>(nritems));
    bool have_previous_key = false;
    DiskKey previous_key;

    for (std::uint32_t index = 0; index < nritems; ++index) {
        const std::uint8_t* entry =
            node + kHeaderSize + static_cast<std::size_t>(index) * kItemSize;
        LeafRecord record;
        record.key = read_disk_key(entry);
        const std::uint32_t item_offset = read_le32(entry + kDiskKeySize);
        record.size = read_le32(entry + kDiskKeySize + 4);

        if (have_previous_key && !key_less(previous_key, record.key)) {
            return fail(error, ErrorCode::kKeyOrder, physical,
                        "B-tree leaf keys are not strictly increasing");
        }
        previous_key = record.key;
        have_previous_key = true;

        if (static_cast<std::uint64_t>(item_offset) >
            static_cast<std::uint64_t>(usable)) {
            return fail(error, ErrorCode::kLeafItemBounds, physical,
                        "leaf item offset reaches beyond the node");
        }
        record.start =
            kHeaderSize + static_cast<std::size_t>(item_offset);
        if (record.start < data_area_start) {
            return fail(error, ErrorCode::kLeafItemBounds, physical,
                        "leaf item data overlaps the item header array");
        }
        if (static_cast<std::uint64_t>(record.size) >
            static_cast<std::uint64_t>(nodesize) -
                static_cast<std::uint64_t>(record.start)) {
            return fail(error, ErrorCode::kLeafItemBounds, physical,
                        "leaf item data reaches beyond the node");
        }
        records.push_back(record);
    }

    std::sort(records.begin(), records.end(),
              [](const LeafRecord& left, const LeafRecord& right) {
                  if (left.start != right.start) {
                      return left.start < right.start;
                  }
                  return left.size < right.size;
              });
    for (std::size_t index = 1; index < records.size(); ++index) {
        const LeafRecord& previous = records[index - 1U];
        const LeafRecord& current = records[index];
        if (static_cast<std::uint64_t>(previous.start) +
                static_cast<std::uint64_t>(previous.size) >
            static_cast<std::uint64_t>(current.start)) {
            return fail(error, ErrorCode::kLeafItemOverlap, physical,
                        "leaf item data intervals overlap");
        }
    }

    summary.items += static_cast<std::uint64_t>(nritems);
    for (const LeafRecord& record : records) {
        const std::uint8_t* payload =
            node + record.start;
        if (!callback(record.key, payload, record.size)) {
            return false;
        }
    }
    return true;
}

bool walk_tree(const std::uint8_t* image,
               std::size_t image_size,
               std::uint32_t nodesize,
               const std::array<std::uint8_t, 16>& fsid,
               const ChunkTable& chunk_table,
               std::uint64_t root,
               std::uint8_t root_level,
               const ChunkItemCallback& callback,
               TreeSummary& summary,
               Error& error) {
    summary = TreeSummary{};
    summary.root = root;
    summary.level = root_level;
    std::set<std::uint64_t> visited;
    return walk_node(image, image_size, nodesize, fsid, chunk_table, root,
                     root_level, callback, summary, visited, error);
}

}  // namespace

std::uint32_t crc32c(const std::uint8_t* data, std::size_t size) noexcept {
    const std::array<std::uint32_t, 256>& table = crc32c_table();
    std::uint32_t crc = 0xFFFFFFFFU;
    for (std::size_t index = 0; index < size; ++index) {
        const std::uint8_t byte = data[index];
        const std::uint32_t table_index =
            (crc ^ static_cast<std::uint32_t>(byte)) & 0xFFU;
        crc = table[static_cast<std::size_t>(table_index)] ^ (crc >> 8U);
    }
    return crc ^ 0xFFFFFFFFU;
}

const Chunk* ChunkTable::find(std::uint64_t logical) const noexcept {
    const auto iterator = std::upper_bound(
        chunks_.begin(), chunks_.end(), logical,
        [](std::uint64_t address, const Chunk& chunk) {
            return address < chunk.logical;
        });
    if (iterator == chunks_.begin()) {
        return nullptr;
    }
    const Chunk& candidate = *(iterator - 1);
    if (logical - candidate.logical >= candidate.length) {
        return nullptr;
    }
    return &candidate;
}

bool ChunkTable::translate(std::uint64_t logical,
                           std::uint64_t& physical) const noexcept {
    const Chunk* chunk = find(logical);
    if (chunk == nullptr || chunk->stripes.empty() || chunk->stripe_len == 0) {
        return false;
    }

    const std::uint64_t offset = logical - chunk->logical;
    std::uint64_t stripe_index = 0;
    std::uint64_t row = 0;
    std::uint64_t within_stripe = 0;

    if ((chunk->type & kBlockGroupRaid10) != 0U) {
        const std::uint64_t copies =
            chunk->sub_stripes == 0U
                ? 0U
                : static_cast<std::uint64_t>(chunk->sub_stripes);
        const std::uint64_t total_stripes =
            static_cast<std::uint64_t>(chunk->stripes.size());
        if (copies == 0U || total_stripes % copies != 0U) {
            return false;
        }
        const std::uint64_t data_stripes = total_stripes / copies;
        const std::uint64_t group = offset / chunk->stripe_len;
        within_stripe = offset % chunk->stripe_len;
        row = group / data_stripes;
        const std::uint64_t data_index = group % data_stripes;
        stripe_index = data_index * copies;
    } else if ((chunk->type & kBlockGroupRaid0) != 0U) {
        const std::uint64_t stripes =
            static_cast<std::uint64_t>(chunk->stripes.size());
        const std::uint64_t group = offset / chunk->stripe_len;
        within_stripe = offset % chunk->stripe_len;
        row = group / stripes;
        stripe_index = group % stripes;
    } else {
        within_stripe = offset;
    }

    if (stripe_index >= static_cast<std::uint64_t>(chunk->stripes.size())) {
        return false;
    }
    std::uint64_t row_offset = 0;
    if (!checked_mul(row, chunk->stripe_len, row_offset)) {
        return false;
    }
    std::uint64_t stripe_offset = 0;
    if (!checked_add(row_offset, within_stripe, stripe_offset)) {
        return false;
    }
    return checked_add(chunk->stripes[static_cast<std::size_t>(stripe_index)]
                           .physical,
                       stripe_offset, physical);
}

AuditResult audit_image(const std::uint8_t* data, std::size_t size) {
    AuditResult result;
    Error error;
    SuperInfo super;

    if (!parse_superblock(data, size, super, error)) {
        result.error = std::move(error);
        return result;
    }

    result.sectorsize = super.sectorsize;
    result.nodesize = super.nodesize;
    result.fsid = super.fsid;

    const std::uint8_t* superblock = data + kSuperblockOffset;
    std::vector<Chunk> initial_chunks;
    if (!parse_sys_chunk_array(superblock, static_cast<std::uint64_t>(size),
                               initial_chunks, error)) {
        result.error = std::move(error);
        return result;
    }

    ChunkTable initial_table;
    if (!prepare_chunk_table(initial_chunks, initial_table,
                             static_cast<std::uint64_t>(size), error)) {
        result.error = std::move(error);
        return result;
    }

    std::vector<Chunk> tree_chunks;
    const ChunkItemCallback collect_chunk =
        [&tree_chunks, size, &error](const DiskKey& key,
                                     const std::uint8_t* payload,
                                     std::uint32_t payload_size) {
            if (key.type != kChunkItemKeyType) {
                return true;
            }
            Chunk chunk;
            if (!parse_chunk(key, payload,
                             static_cast<std::size_t>(payload_size),
                             static_cast<std::uint64_t>(size), chunk, error)) {
                return false;
            }
            tree_chunks.push_back(std::move(chunk));
            return true;
        };

    if (!walk_tree(data, size, super.nodesize, super.fsid, initial_table,
                   super.chunk_root, super.chunk_root_level, collect_chunk,
                   result.chunk_tree, error)) {
        result.error = std::move(error);
        return result;
    }

    std::vector<Chunk> all_chunks = initial_table.chunks();
    all_chunks.insert(all_chunks.end(),
                      std::make_move_iterator(tree_chunks.begin()),
                      std::make_move_iterator(tree_chunks.end()));
    if (!prepare_chunk_table(all_chunks, result.chunk_table,
                             static_cast<std::uint64_t>(size), error)) {
        result.error = std::move(error);
        return result;
    }

    const ChunkItemCallback accept_item =
        [](const DiskKey&, const std::uint8_t*, std::uint32_t) {
            return true;
        };
    if (!walk_tree(data, size, super.nodesize, super.fsid, result.chunk_table,
                   super.root, super.root_level, accept_item,
                   result.root_tree, error)) {
        result.error = std::move(error);
        return result;
    }

    result.ok = true;
    return result;
}

AuditResult audit_image(const std::vector<std::uint8_t>& image) {
    return audit_image(image.data(), image.size());
}

}  // namespace btrfs_audit
