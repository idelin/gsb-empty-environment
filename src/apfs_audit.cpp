#include "apfs_audit/apfs_audit.h"

#include <algorithm>
#include <limits>
#include <set>
#include <sstream>
#include <tuple>
#include <utility>

namespace apfs_audit {
namespace {

constexpr std::uint32_t kBTreeHeaderSize = 72;
constexpr std::uint32_t kBTreeInfoSize = 40;
constexpr std::uint32_t kTocEntrySize = 8;
constexpr std::uint32_t kOmapKeySize = 16;
constexpr std::uint32_t kOmapValueSize = 16;
constexpr std::uint32_t kFsExtentKeySize = 28;
constexpr std::uint32_t kFsExtentValueSize = 16;

constexpr std::uint32_t kObjTypeMask = 0x0000ffffU;
constexpr std::uint32_t kObjPhysical = 0x40000000U;
constexpr std::uint32_t kTypeNxSuperblock = 0x00000001U;
constexpr std::uint32_t kTypeBTree = 0x00000002U;
constexpr std::uint32_t kTypeBTreeNode = 0x00000003U;
constexpr std::uint32_t kTypeOmap = 0x0000000bU;
constexpr std::uint32_t kTypeCheckpointMap = 0x0000000cU;
constexpr std::uint32_t kTypeFs = 0x0000000dU;
constexpr std::uint32_t kSubtypeOmap = 0x0000000cU;
constexpr std::uint32_t kSubtypeFsTree = 0x00000001U;

constexpr std::uint16_t kBtnRoot = 0x0001U;
constexpr std::uint16_t kBtnLeaf = 0x0002U;
constexpr std::uint16_t kBtnFixed = 0x0004U;
constexpr std::uint32_t kBTreePhysical = 0x00000002U;
constexpr std::uint8_t kJObjFileExtent = 0x0bU;

constexpr std::uint32_t kMagicNxsb = 0x4253584eU;
constexpr std::uint32_t kMagicApsb = 0x42535041U;
constexpr std::uint64_t kMaxUint64 = std::numeric_limits<std::uint64_t>::max();

struct ByteRange {
    std::uint64_t start = 0;
    std::uint64_t end = 0;
};

struct OmapEntry {
    std::uint64_t oid = 0;
    std::uint64_t xid = 0;
    std::uint32_t flags = 0;
    std::uint32_t size = 0;
    std::uint64_t physical_block = 0;
};

struct BTreeVisitState {
    std::set<std::uint64_t> visited_oids;
    std::set<std::uint64_t> visited_physical_blocks;
    std::set<std::uint64_t> fs_record_keys;
};

class Auditor {
public:
    Auditor(const std::uint8_t* image, std::size_t image_size)
        : image_(image), image_size_(image_size) {}

    AuditResult run() {
        if (image_ == nullptr || image_size_ < kMinBlockSize) {
            return failure(AuditError::InvalidArgument, "image is null or smaller than one block");
        }

        const std::uint8_t* nx = image_;
        block_size_ = readLe32(nx, 32);
        block_count_ = readLe64(nx, 40);
        if (block_size_ < kMinBlockSize || block_size_ > kMaxBlockSize ||
            (block_size_ & (block_size_ - 1U)) != 0U) {
            return failure(AuditError::InvalidBlockSize, "invalid APFS block size");
        }
        if ((image_size_ % static_cast<std::size_t>(block_size_)) != 0U) {
            return failure(AuditError::TruncatedImage, "image size is not a whole number of blocks");
        }
        const std::uint64_t image_blocks = image_size_ / static_cast<std::size_t>(block_size_);
        if (block_count_ == 0 || block_count_ > image_blocks) {
            return failure(AuditError::InvalidContainer, "container block count exceeds image size");
        }
        if (!verifyChecksum(nx, block_size_)) {
            return failure(AuditError::ChecksumMismatch, "container superblock Fletcher-64 mismatch");
        }
        if (readLe32(nx, 24) != (kObjPhysical | kTypeNxSuperblock)) {
            return failure(AuditError::InvalidObjectHeader, "invalid NXSB object type");
        }
        if (readLe32(nx, 28) != kMagicNxsb) {
            return failure(AuditError::InvalidContainer, "NXSB magic mismatch");
        }
        if (readLe64(nx, 8) != 0) {
            return failure(AuditError::InvalidObjectHeader, "container superblock oid must be zero");
        }
        container_xid_ = readLe64(nx, 16);
        if (container_xid_ == 0U) {
            return failure(AuditError::InvalidObjectHeader, "NXSB transaction id must be non-zero");
        }

        auto checkpoint = validateCheckpoint(nx);
        if (!checkpoint.second) {
            return checkpoint_error_;
        }
        addMetadataRange(ByteRange{0, 1}, "NXSB");
        addMetadataRange(checkpoint.first, "checkpoint");
        const std::uint64_t data_base = readLe64(nx, 120);
        const std::uint64_t data_count = readLe32(nx, 148);
        const std::uint64_t data_end = checkedAdd(data_base, data_count);
        if (data_end == kMaxUint64 || data_end > block_count_) {
            return failure(AuditError::InvalidCheckpoint, "checkpoint data range is outside the container");
        }
        addMetadataRange(ByteRange{data_base, data_end},
                         "checkpoint data");

        auto omap_block = blockAt(readLe64(nx, 160));
        if (!omap_block.second) {
            return failure(AuditError::InvalidOmap, "container OMAP block is outside image");
        }
        std::vector<OmapEntry> container_omap;
        BTreeVisitState container_omap_visit;
        AuditError omap_error = loadOmap(omap_block.first, container_xid_, container_omap,
                                         container_omap_visit);
        if (omap_error != AuditError::None) {
            return failure(omap_error, last_message_);
        }

        const std::uint64_t checkpoint_count = readLe32(nx, 140);
        for (std::uint64_t index = 0; index < checkpoint_count; ++index) {
            auto descriptor = blockAt(checkpoint.first.start + index);
            if (!descriptor.second) {
                return failure(AuditError::InvalidCheckpoint, "checkpoint descriptor points outside image");
            }
            if (!verifyChecksum(descriptor.first, block_size_)) {
                return failure(AuditError::ChecksumMismatch, "checkpoint descriptor checksum mismatch");
            }
            const std::uint32_t descriptor_type = readLe32(descriptor.first, 24) & kObjTypeMask;
            if (descriptor_type == kTypeCheckpointMap) {
                const std::uint64_t mapped_type = readLe32(descriptor.first, 32);
                if (mapped_type != kTypeFs) {
                    continue;
                }
                const std::uint64_t volume_oid = readLe64(descriptor.first, 40);
                auto volume_block_number = lookupOmap(container_omap, volume_oid, container_xid_);
                if (!volume_block_number.ok) {
                    return failure(AuditError::InvalidOmap, volume_block_number.error);
                }
                auto volume_block = blockAt(volume_block_number.physical_block);
                if (!volume_block.second) {
                    return failure(AuditError::InvalidVolume, "resolved volume block is outside image");
                }
                AuditError volume_error = parseVolume(volume_block.first,
                                                       volume_block_number.physical_block,
                                                       volume_oid, container_omap);
                if (volume_error != AuditError::None) {
                    return failure(volume_error, last_message_);
                }
                continue;
            }
            if (descriptor_type != kTypeCheckpointMap) {
                continue;
            }
        }

        AuditError overlap_error = detectExtentViolations();
        if (overlap_error != AuditError::None) {
            return failure(overlap_error, last_message_);
        }

        report_.block_size = block_size_;
        report_.block_count = block_count_;
        std::copy(metadata_block_set_.begin(), metadata_block_set_.end(),
                  std::back_inserter(report_.metadata_blocks));
        return AuditResult{AuditError::None, {}, report_};
    }

private:
    using BlockResult = std::pair<const std::uint8_t*, bool>;

    const std::uint8_t* image_ = nullptr;
    std::size_t image_size_ = 0;
    std::uint32_t block_size_ = 0;
    std::uint64_t block_count_ = 0;
    std::uint64_t container_xid_ = 0;
    AuditReport report_;
    AuditResult checkpoint_error_;
    std::string last_message_;
    std::set<std::uint64_t> metadata_block_set_;
    std::vector<ByteRange> metadata_ranges_;

    AuditResult failure(AuditError error, std::string message) {
        last_message_ = std::move(message);
        return AuditResult{error, last_message_, report_};
    }

    AuditError setError(AuditError error, std::string message) {
        last_message_ = std::move(message);
        return error;
    }

    BlockResult blockAt(std::uint64_t block_number) const {
        if (block_number >= block_count_ || block_number > kMaxUint64 / block_size_) {
            return {nullptr, false};
        }
        const std::uint64_t byte_offset = block_number * block_size_;
        if (byte_offset > image_size_ ||
            static_cast<std::uint64_t>(image_size_ - byte_offset) < block_size_) {
            return {nullptr, false};
        }
        return {image_ + byte_offset, true};
    }

    std::pair<ByteRange, bool> validateCheckpoint(const std::uint8_t* nx) {
        const std::uint32_t desc_blocks = readLe32(nx, 104);
        const std::uint32_t data_blocks = readLe32(nx, 108);
        const std::uint64_t desc_base = readLe64(nx, 112);
        const std::uint64_t data_base = readLe64(nx, 120);
        const std::uint32_t next_desc = readLe32(nx, 128);
        const std::uint32_t next_data = readLe32(nx, 132);
        const std::uint32_t desc_index = readLe32(nx, 136);
        const std::uint64_t desc_count = readLe32(nx, 140);
        const std::uint32_t data_index = readLe32(nx, 144);
        const std::uint64_t data_count = readLe32(nx, 148);
        if (desc_count > desc_blocks || data_count > data_blocks) {
            checkpoint_error_ = failure(AuditError::InvalidCheckpoint, "checkpoint window exceeds its area");
            return {{}, false};
        }
        if (desc_index >= desc_blocks || data_index >= data_blocks ||
            next_desc >= desc_blocks || next_data >= data_blocks) {
            checkpoint_error_ = failure(AuditError::InvalidCheckpoint, "checkpoint index is outside its area");
            return {{}, false};
        }

        if (desc_count == 0) {
            checkpoint_error_ = failure(AuditError::InvalidCheckpoint, "invalid checkpoint descriptor count");
            return {{}, false};
        }
        if (desc_base >= block_count_ || data_base >= block_count_) {
            checkpoint_error_ = failure(AuditError::InvalidCheckpoint, "checkpoint base outside container");
            return {{}, false};
        }
        if (desc_count > block_count_ || data_count > block_count_) {
            checkpoint_error_ = failure(AuditError::InvalidCheckpoint, "checkpoint length outside container");
            return {{}, false};
        }
        const std::uint64_t desc_end = checkedAdd(desc_base, desc_count);
        const std::uint64_t data_end = checkedAdd(data_base, data_count);
        if (desc_end == kMaxUint64 || data_end == kMaxUint64 ||
            desc_end > block_count_ || data_end > block_count_) {
            checkpoint_error_ = failure(AuditError::InvalidCheckpoint, "checkpoint range wraps or exceeds container");
            return {{}, false};
        }
        if (rangesOverlap(ByteRange{desc_base, desc_end}, ByteRange{data_base, data_end})) {
            checkpoint_error_ = failure(AuditError::InvalidCheckpoint, "descriptor and data checkpoint areas overlap");
            return {{}, false};
        }
        return {ByteRange{desc_base, desc_end}, true};
    }

    AuditError loadOmap(const std::uint8_t* omap_block, std::uint64_t expected_xid,
                        std::vector<OmapEntry>& entries, BTreeVisitState& visit) {
        if (!verifyChecksum(omap_block, block_size_)) {
            return setError(AuditError::ChecksumMismatch, "OMAP Fletcher-64 mismatch");
        }
        if ((readLe32(omap_block, 24) & kObjTypeMask) != kTypeOmap) {
            return setError(AuditError::InvalidOmap, "invalid OMAP object type");
        }
        if (readLe64(omap_block, 16) != expected_xid) {
            return setError(AuditError::InvalidOmap, "OMAP xid is not monotonic with its parent");
        }
        const std::uint64_t tree_oid = readLe64(omap_block, 56);
        auto tree_block = blockAt(tree_oid);
        if (!tree_block.second) {
            return setError(AuditError::InvalidOmap, "OMAP B-tree root block is outside image");
        }
        addMetadataRange(ByteRange{tree_oid, tree_oid + 1}, "OMAP B-tree root");
        return traverseOmapTree(tree_block.first, expected_xid, entries, visit);
    }

    AuditError traverseOmapTree(const std::uint8_t* node, std::uint64_t expected_xid,
                                std::vector<OmapEntry>& entries, BTreeVisitState& visit) {
        if (!verifyChecksum(node, block_size_)) {
            return setError(AuditError::ChecksumMismatch, "B-tree node Fletcher-64 mismatch");
        }
        const std::uint32_t object_type = readLe32(node, 24);
        const std::uint32_t base_type = object_type & kObjTypeMask;
        if ((object_type & kObjPhysical) == 0U ||
            (base_type != kTypeBTree && base_type != kTypeBTreeNode)) {
            return setError(AuditError::InvalidBTree, "B-tree node has an invalid physical object type");
        }
        if (readLe32(node, 28) != kSubtypeOmap) {
            return setError(AuditError::InvalidBTree, "OMAP B-tree subtype mismatch");
        }
        if (readLe64(node, 16) != expected_xid) {
            return setError(AuditError::InvalidBTree, "B-tree xid is not monotonic with its parent");
        }

        const std::uint64_t node_oid = readLe64(node, 8);
        if (node_oid >= block_count_) {
            return setError(AuditError::InvalidBTree, "B-tree node oid is outside the container");
        }
        if (visit.visited_oids.count(node_oid) != 0 ||
            visit.visited_physical_blocks.count(node_oid) != 0) {
            return setError(AuditError::BTreeCycle, "B-tree node pointer cycle detected");
        }
        visit.visited_oids.insert(node_oid);
        visit.visited_physical_blocks.insert(node_oid);
        addMetadataRange(ByteRange{node_oid, node_oid + 1}, "B-tree node");

        const std::uint16_t flags = readLe16(node, 32);
        const std::uint16_t level = readLe16(node, 34);
        const std::uint32_t nkeys = readLe32(node, 36);
        const std::uint16_t table_space = readLe16(node, 40);
        const std::uint16_t free_space = readLe16(node, 42);
        const std::uint16_t key_free_list = readLe16(node, 44);
        const std::uint16_t value_free_list = readLe16(node, 46);
        if ((flags & kBtnFixed) == 0U) {
            return setError(AuditError::InvalidBTree, "OMAP B-tree must use fixed-size records");
        }
        if (free_space > block_size_ || key_free_list > block_size_ || value_free_list > block_size_) {
            return setError(AuditError::InvalidBTree, "B-tree free-list offset is outside its block");
        }
        if ((flags & kBtnRoot) != 0U && level == 0U) {
            if (readLe32(node, kBTreeHeaderSize) != kBTreePhysical) {
                return setError(AuditError::InvalidBTree, "OMAP B-tree must be physically addressed");
            }
        }
        const std::uint32_t minimum_table_space = ((flags & kBtnRoot) != 0U)
                                                      ? kBTreeHeaderSize + kBTreeInfoSize
                                                      : kBTreeHeaderSize;
        if (nkeys == 0U || table_space < minimum_table_space) {
            return setError(AuditError::InvalidBTree, "B-tree table space is invalid");
        }
        const std::uint32_t table_entries_size = nkeys * kTocEntrySize;
        if (table_entries_size > block_size_ - table_space) {
            return setError(AuditError::InvalidBTree, "B-tree TOC extends beyond its block");
        }
        std::vector<ByteRange> key_ranges;
        std::vector<ByteRange> value_ranges;
        std::set<std::pair<std::uint64_t, std::uint64_t>> node_keys;
        key_ranges.reserve(nkeys);
        value_ranges.reserve(nkeys);

        for (std::uint32_t index = 0; index < nkeys; ++index) {
            const std::uint32_t toc_offset = table_space + (index * kTocEntrySize);
            const std::uint16_t key_offset = readLe16(node, toc_offset);
            const std::uint16_t value_offset = readLe16(node, toc_offset + 2U);
            const std::uint32_t omap_key_base = table_space + table_entries_size;
            auto key_range = validateKeyOffset(omap_key_base, key_offset, kOmapKeySize);
            if (!key_range.second) {
                return AuditError::InvalidBTree;
            }
            auto value_range = validateValueOffset(flags, value_offset, kOmapValueSize);
            if (!value_range.second) {
                return AuditError::InvalidBTree;
            }
            if (rangesOverlap(key_range.first, value_range.first)) {
                return setError(AuditError::InvalidBTree, "B-tree key and value areas overlap");
            }
            for (const ByteRange& existing_key : key_ranges) {
                if (rangesOverlap(existing_key, key_range.first)) {
                    return setError(AuditError::InvalidBTree, "B-tree key areas overlap each other");
                }
            }
            for (const ByteRange& existing_value : value_ranges) {
                if (rangesOverlap(existing_value, value_range.first)) {
                    return setError(AuditError::InvalidBTree, "B-tree value areas overlap each other");
                }
            }
            for (const ByteRange& existing_key : key_ranges) {
                if (rangesOverlap(existing_key, value_range.first)) {
                    return setError(AuditError::InvalidBTree, "B-tree key and value areas overlap");
                }
            }
            key_ranges.push_back(key_range.first);
            value_ranges.push_back(value_range.first);

            const std::uint64_t key_oid = readLe64(node, key_range.first.start);
            const std::uint64_t key_xid = readLe64(node, key_range.first.start + 8U);
            if (!node_keys.insert({key_oid, key_xid}).second) {
                return setError(AuditError::InvalidBTree, "duplicate OMAP (oid, xid) key");
            }
            if (index != 0U) {
                const auto previous = *std::prev(node_keys.find({key_oid, key_xid}));
                if (!(previous < std::make_pair(key_oid, key_xid))) {
                    return setError(AuditError::InvalidBTree, "OMAP (oid, xid) keys are not strictly ascending");
                }
            }

            if ((flags & kBtnLeaf) != 0U) {
                if (level != 0U) {
                    return setError(AuditError::InvalidBTree, "leaf B-tree node must have level zero");
                }
                OmapEntry entry;
                entry.oid = key_oid;
                entry.xid = key_xid;
                entry.flags = readLe32(node, value_range.first.start);
                entry.size = readLe32(node, value_range.first.start + 4U);
                entry.physical_block = readLe64(node, value_range.first.start + 8U);
                if (entry.physical_block >= block_count_ || entry.size > block_size_) {
                    return setError(AuditError::InvalidOmap, "OMAP value points outside the container");
                }
                entries.push_back(entry);
            } else {
                if (level == 0U) {
                    return setError(AuditError::InvalidBTree, "non-leaf B-tree node cannot have level zero");
                }
                const std::uint64_t child_oid = readLe64(node, value_range.first.start + 8U);
                if (visit.visited_oids.count(child_oid) != 0 ||
                    visit.visited_physical_blocks.count(child_oid) != 0) {
                    return setError(AuditError::BTreeCycle, "B-tree child pointer cycle detected");
                }
                auto child = blockAt(child_oid);
                if (!child.second) {
                    return setError(AuditError::InvalidBTree, "B-tree child block is outside the container");
                }
                const std::uint16_t child_level = readLe16(child.first, 34);
                if (child_level != level - 1U) {
                    return setError(AuditError::InvalidBTree, "B-tree child level does not decrease by one");
                }
                AuditError child_error = traverseOmapTree(child.first, expected_xid, entries, visit);
                if (child_error != AuditError::None) {
                    return child_error;
                }
            }
        }
        return AuditError::None;
    }

    std::pair<ByteRange, bool> validateKeyOffset(std::uint32_t key_base,
                                                 std::uint16_t offset, std::uint32_t size) {
        if (offset > block_size_ || static_cast<std::uint64_t>(offset) + size > block_size_ ||
            key_base + static_cast<std::uint32_t>(offset) + size > block_size_) {
            setError(AuditError::InvalidBTree, "B-tree key offset is outside its block");
            return {{}, false};
        }
        return {ByteRange{key_base + offset, key_base + offset + size}, true};
    }

    std::pair<ByteRange, bool> validateValueOffset(std::uint16_t flags,
                                                   std::uint16_t offset, std::uint32_t size) {
        const std::uint32_t value_origin = (flags & kBtnRoot) != 0U
                                               ? block_size_ - kBTreeInfoSize
                                               : block_size_;
        if (offset < size || offset > value_origin) {
            setError(AuditError::InvalidBTree, "B-tree value offset is outside its block");
            return {{}, false};
        }
        const std::uint64_t start = static_cast<std::uint64_t>(value_origin) - offset;
        const std::uint64_t end = start + size;
        if ((flags & kBtnRoot) != 0U && end > block_size_ - kBTreeInfoSize) {
            setError(AuditError::InvalidBTree, "B-tree value overlaps btree_info_t");
            return {{}, false};
        }
        if (start < kBTreeHeaderSize) {
            setError(AuditError::InvalidBTree, "B-tree value overlaps its node header");
            return {{}, false};
        }
        return {ByteRange{start, end}, true};
    }

    AuditError parseVolume(const std::uint8_t* volume, std::uint64_t volume_block_number,
                           std::uint64_t expected_oid,
                           const std::vector<OmapEntry>& container_omap) {
        addMetadataRange(ByteRange{volume_block_number, volume_block_number + 1}, "APSB");
        if (!verifyChecksum(volume, block_size_)) {
            return setError(AuditError::ChecksumMismatch, "APSB Fletcher-64 mismatch");
        }
        if (readLe32(volume, 24) != kTypeFs) {
            return setError(AuditError::InvalidVolume, "invalid APSB object type");
        }
        if (readLe32(volume, 28) != kMagicApsb) {
            return setError(AuditError::InvalidVolume, "APSB magic mismatch");
        }
        if (readLe64(volume, 8) != expected_oid) {
            return setError(AuditError::InvalidVolume, "APSB object identifier does not match its reference");
        }
        if (readLe64(volume, 16) != container_xid_) {
            return setError(AuditError::InvalidVolume, "APSB xid is not monotonic with the container");
        }

        VolumeReport vol;
        vol.volume_oid = expected_oid;
        vol.fs_index = readLe32(volume, 32);
        vol.root_tree_oid = readLe64(volume, 104);
        vol.omap_oid = readLe64(volume, 96);

        auto volume_omap_block_number = lookupOmap(container_omap, vol.omap_oid, container_xid_);
        if (!volume_omap_block_number.ok) {
            return setError(AuditError::InvalidOmap, volume_omap_block_number.error);
        }
        auto volume_omap_block = blockAt(volume_omap_block_number.physical_block);
        if (!volume_omap_block.second) {
            return setError(AuditError::InvalidOmap, "volume OMAP block is outside image");
        }
        addMetadataRange(ByteRange{volume_omap_block_number.physical_block,
                                   volume_omap_block_number.physical_block + 1},
                         "volume OMAP");
        std::vector<OmapEntry> volume_omap;
        BTreeVisitState volume_omap_visit;
        AuditError omap_error = loadOmap(volume_omap_block.first, container_xid_,
                                         volume_omap, volume_omap_visit);
        if (omap_error != AuditError::None) {
            return omap_error;
        }

        auto root_block_number = lookupOmap(volume_omap, vol.root_tree_oid, container_xid_);
        if (!root_block_number.ok) {
            return setError(AuditError::InvalidVolume, root_block_number.error);
        }
        auto root_block = blockAt(root_block_number.physical_block);
        if (!root_block.second) {
            return setError(AuditError::InvalidVolume, "volume root tree block is outside image");
        }
        addMetadataRange(ByteRange{root_block_number.physical_block,
                                   root_block_number.physical_block + 1},
                         "file-system B-tree root");
        BTreeVisitState fs_visit;
        AuditError tree_error = traverseFsTree(root_block.first, vol, volume_omap, fs_visit);
        if (tree_error != AuditError::None) {
            return tree_error;
        }
        report_.volumes.push_back(std::move(vol));
        return AuditError::None;
    }

    AuditError traverseFsTree(const std::uint8_t* node, VolumeReport& volume,
                              const std::vector<OmapEntry>& omap, BTreeVisitState& visit) {
        if (!verifyChecksum(node, block_size_)) {
            return setError(AuditError::ChecksumMismatch, "file-system B-tree Fletcher-64 mismatch");
        }
        const std::uint32_t object_type = readLe32(node, 24);
        const std::uint32_t base_type = object_type & kObjTypeMask;
        if (base_type != kTypeBTree && base_type != kTypeBTreeNode) {
            return setError(AuditError::InvalidBTree, "file-system B-tree has an invalid object type");
        }
        if (readLe32(node, 28) != kSubtypeFsTree) {
            return setError(AuditError::InvalidBTree, "file-system B-tree subtype mismatch");
        }
        if (readLe64(node, 16) != container_xid_) {
            return setError(AuditError::InvalidBTree, "file-system B-tree xid is inconsistent");
        }

        const std::uint64_t node_oid = readLe64(node, 8);
        if (visit.visited_oids.count(node_oid) != 0) {
            return setError(AuditError::BTreeCycle, "file-system B-tree oid cycle detected");
        }
        visit.visited_oids.insert(node_oid);

        const std::uint16_t flags = readLe16(node, 32);
        const std::uint16_t level = readLe16(node, 34);
        const std::uint32_t nkeys = readLe32(node, 36);
        const std::uint16_t table_space = readLe16(node, 40);
        const std::uint16_t free_space = readLe16(node, 42);
        const std::uint16_t key_free_list = readLe16(node, 44);
        const std::uint16_t value_free_list = readLe16(node, 46);
        const std::uint32_t minimum_table_space = ((flags & kBtnRoot) != 0U)
                                                      ? kBTreeHeaderSize + kBTreeInfoSize
                                                      : kBTreeHeaderSize;
        if (nkeys == 0U || table_space < minimum_table_space) {
            return setError(AuditError::InvalidBTree, "file-system B-tree table space is invalid");
        }
        if (free_space > block_size_ || key_free_list > block_size_ || value_free_list > block_size_) {
            return setError(AuditError::InvalidBTree, "file-system free-list offset is outside its block");
        }
        const std::uint32_t table_size = nkeys * kTocEntrySize;
        if (table_size > block_size_ - table_space) {
            return setError(AuditError::InvalidBTree, "file-system B-tree TOC extends beyond its block");
        }
        std::vector<ByteRange> key_ranges;
        std::vector<ByteRange> value_ranges;
        std::set<std::pair<std::uint64_t, std::uint64_t>> node_keys;
        key_ranges.reserve(nkeys);
        value_ranges.reserve(nkeys);

        for (std::uint32_t index = 0; index < nkeys; ++index) {
            const std::uint32_t toc_offset = table_space + (index * kTocEntrySize);
            const std::uint16_t key_offset = readLe16(node, toc_offset);
            const std::uint16_t value_offset = readLe16(node, toc_offset + 2U);
            const std::uint32_t key_size = (flags & kBtnFixed) != 0U
                                               ? kFsExtentKeySize
                                               : static_cast<std::uint32_t>(readLe16(node, toc_offset + 4U));
            const std::uint32_t value_size = (flags & kBtnFixed) != 0U
                                                 ? kFsExtentValueSize
                                                 : static_cast<std::uint32_t>(readLe16(node, toc_offset + 6U));
            if (key_size == 0U || value_size == 0U ||
                key_size > block_size_ || value_size > block_size_) {
                return setError(AuditError::InvalidBTree, "file-system B-tree record size is invalid");
            }
            const std::uint32_t fs_key_base = table_space + table_size;
            auto key_range = validateKeyOffset(fs_key_base, key_offset, key_size);
            if (!key_range.second) {
                return AuditError::InvalidBTree;
            }
            auto value_range = validateValueOffset(flags, value_offset, value_size);
            if (!value_range.second) {
                return AuditError::InvalidBTree;
            }
            if (rangesOverlap(key_range.first, value_range.first)) {
                return setError(AuditError::InvalidBTree, "file-system B-tree key and value overlap");
            }
            for (const ByteRange& existing_key : key_ranges) {
                if (rangesOverlap(existing_key, key_range.first)) {
                    return setError(AuditError::InvalidBTree, "file-system B-tree keys overlap");
                }
            }
            for (const ByteRange& existing_value : value_ranges) {
                if (rangesOverlap(existing_value, value_range.first)) {
                    return setError(AuditError::InvalidBTree, "file-system B-tree values overlap");
                }
            }
            for (const ByteRange& existing_key : key_ranges) {
                if (rangesOverlap(existing_key, value_range.first)) {
                    return setError(AuditError::InvalidBTree, "file-system B-tree key and value overlap");
                }
            }
            key_ranges.push_back(key_range.first);
            value_ranges.push_back(value_range.first);
            if (key_size >= 3U) {
                const std::uint8_t record_type = readByte(node, key_range.first.start);
                const std::uint64_t record_oid = readLe64(node, key_range.first.start + 4U) & 0x0fffffffffffffffULL;
                const std::uint64_t record_xid = readLe64(node, key_range.first.start + 12U);
                if (!node_keys.insert({record_oid, record_xid}).second) {
                    return setError(AuditError::InvalidBTree, "duplicate file-system B-tree key");
                }
                if (index != 0U) {
                    const auto previous = *std::prev(node_keys.find({record_oid, record_xid}));
                    if (!(previous < std::make_pair(record_oid, record_xid))) {
                        return setError(AuditError::InvalidBTree,
                                        "file-system B-tree keys are not strictly ascending");
                    }
                }
                if (!visit.fs_record_keys.insert(record_oid).second) {
                    return setError(AuditError::InvalidBTree, "file-system B-tree record keys are not unique");
                }
                if ((flags & kBtnLeaf) != 0U && level == 0U &&
                    record_type == kJObjFileExtent && key_size >= kFsExtentKeySize &&
                    value_size >= kFsExtentValueSize) {
                    Extent extent;
                    extent.block_count = readLe64(node, value_range.first.start);
                    extent.physical_block = readLe64(node, value_range.first.start + 8U);
                    if (extent.block_count == 0U) {
                        return setError(AuditError::ExtentOverflow, "file extent has zero length");
                    }
                    if (checkedAdd(extent.physical_block, extent.block_count) == kMaxUint64) {
                        return setError(AuditError::ExtentOverflow, "file extent physical range wraps");
                    }
                    volume.extents.push_back(extent);
                }
            }

            if ((flags & kBtnLeaf) == 0U) {
                if (level == 0U || value_size < 16U) {
                    return setError(AuditError::InvalidBTree, "file-system index node is malformed");
                }
                const std::uint64_t child_oid = readLe64(node, value_range.first.start + 8U);
                if (visit.visited_oids.count(child_oid) != 0) {
                    return setError(AuditError::BTreeCycle, "file-system B-tree child cycle detected");
                }
                auto child_block_number = lookupOmap(omap, child_oid, container_xid_);
                if (!child_block_number.ok) {
                    return setError(AuditError::InvalidBTree, child_block_number.error);
                }
                if (visit.visited_physical_blocks.count(child_block_number.physical_block) != 0) {
                    return setError(AuditError::BTreeCycle, "file-system B-tree physical block cycle detected");
                }
                visit.visited_physical_blocks.insert(child_block_number.physical_block);
                auto child = blockAt(child_block_number.physical_block);
                if (!child.second) {
                    return setError(AuditError::InvalidBTree, "file-system B-tree child is outside the container");
                }
                if (readLe16(child.first, 34) != level - 1U) {
                    return setError(AuditError::InvalidBTree, "file-system B-tree child level does not decrease");
                }
                addMetadataRange(ByteRange{child_block_number.physical_block,
                                           child_block_number.physical_block + 1},
                                 "file-system B-tree node");
                AuditError child_error = traverseFsTree(child.first, volume, omap, visit);
                if (child_error != AuditError::None) {
                    return child_error;
                }
            }
        }
        return AuditError::None;
    }

    AuditError detectExtentViolations() {
        for (const VolumeReport& volume : report_.volumes) {
            for (const Extent& extent : volume.extents) {
                const std::uint64_t end = checkedAdd(extent.physical_block, extent.block_count);
                if (end == kMaxUint64) {
                    return setError(AuditError::ExtentOverflow, "file extent physical range wraps");
                }
                if (end > block_count_) {
                    return setError(AuditError::ExtentOutOfBounds, "file extent exceeds the container");
                }
                const ByteRange range{extent.physical_block, end};
                for (const ByteRange& metadata : metadata_ranges_) {
                    if (rangesOverlap(range, metadata)) {
                        return setError(AuditError::MetadataOverwrite,
                                        "data extent overlaps NXSB, checkpoint, OMAP, or B-tree metadata");
                    }
                }
            }
        }

        for (std::size_t left = 0; left < report_.volumes.size(); ++left) {
            for (std::size_t right = left + 1; right < report_.volumes.size(); ++right) {
                for (const Extent& first : report_.volumes[left].extents) {
                    for (const Extent& second : report_.volumes[right].extents) {
                        if (extentsOverlap(first, second)) {
                            return setError(AuditError::CrossVolumeOverlap,
                                            "two volumes reference overlapping physical extents");
                        }
                    }
                }
            }
        }
        return AuditError::None;
    }

    void addMetadataRange(ByteRange range, const std::string&) {
        if (range.start >= range.end || range.end > block_count_) {
            return;
        }
        metadata_ranges_.push_back(range);
        for (std::uint64_t block = range.start; block < range.end; ++block) {
            metadata_block_set_.insert(block);
        }
    }

    static std::uint64_t checkedAdd(std::uint64_t left, std::uint64_t right) {
        if (right > kMaxUint64 - left) {
            return kMaxUint64;
        }
        return left + right;
    }

    static bool rangesOverlap(const ByteRange& left, const ByteRange& right) {
        return left.start < right.end && right.start < left.end;
    }

    static bool extentsOverlap(const Extent& left, const Extent& right) {
        const std::uint64_t left_end = checkedAdd(left.physical_block, left.block_count);
        const std::uint64_t right_end = checkedAdd(right.physical_block, right.block_count);
        if (left_end == kMaxUint64 || right_end == kMaxUint64) {
            return true;
        }
        return left.physical_block < right_end && right.physical_block < left_end;
    }

    struct LookupResult {
        std::uint64_t physical_block = 0;
        bool ok = false;
        std::string error;
    };

    LookupResult lookupOmap(const std::vector<OmapEntry>& entries, std::uint64_t oid,
                            std::uint64_t maximum_xid) const {
        const OmapEntry* best = nullptr;
        for (const OmapEntry& entry : entries) {
            if (entry.oid == oid && entry.xid <= maximum_xid &&
                (best == nullptr || entry.xid > best->xid)) {
                best = &entry;
            }
        }
        if (best == nullptr) {
            std::ostringstream stream;
            stream << "OMAP has no mapping for oid " << oid;
            return {0, false, stream.str()};
        }
        return {best->physical_block, true, {}};
    }

    static std::uint8_t readByte(const std::uint8_t* data, std::size_t offset) {
        return data[offset];
    }

    static std::uint16_t readLe16(const std::uint8_t* data, std::size_t offset) {
        return static_cast<std::uint16_t>(
            static_cast<std::uint16_t>(data[offset]) |
            (static_cast<std::uint16_t>(data[offset + 1U]) << 8U));
    }

    static std::uint32_t readLe32(const std::uint8_t* data, std::size_t offset) {
        return static_cast<std::uint32_t>(data[offset]) |
               (static_cast<std::uint32_t>(data[offset + 1U]) << 8U) |
               (static_cast<std::uint32_t>(data[offset + 2U]) << 16U) |
               (static_cast<std::uint32_t>(data[offset + 3U]) << 24U);
    }

    static std::uint64_t readLe64(const std::uint8_t* data, std::size_t offset) {
        return static_cast<std::uint64_t>(readLe32(data, offset)) |
               (static_cast<std::uint64_t>(readLe32(data, offset + 4U)) << 32U);
    }
};

}  // namespace

std::uint64_t fletcher64(const std::uint8_t* block, std::size_t block_size) {
    if (block == nullptr || block_size < kMinBlockSize || block_size > kMaxBlockSize ||
        (block_size % sizeof(std::uint32_t)) != 0U) {
        return 0;
    }

    std::uint64_t sum1 = 0;
    std::uint64_t sum2 = 0;
    for (std::size_t offset = 0; offset < block_size; offset += sizeof(std::uint32_t)) {
        std::uint32_t word = static_cast<std::uint32_t>(block[offset]) |
                             (static_cast<std::uint32_t>(block[offset + 1U]) << 8U) |
                             (static_cast<std::uint32_t>(block[offset + 2U]) << 16U) |
                             (static_cast<std::uint32_t>(block[offset + 3U]) << 24U);
        if (offset < sizeof(std::uint64_t)) {
            word = 0;
        }
        sum1 = (sum1 + word) % kFletcherModulus;
        sum2 = (sum2 + sum1) % kFletcherModulus;
    }

    const std::uint64_t checksum_end = kFletcherModulus - ((sum1 + sum2) % kFletcherModulus);
    const std::uint64_t checksum_start = kFletcherModulus - ((sum1 + checksum_end) % kFletcherModulus);
    return checksum_start | (checksum_end << 32U);
}

bool verifyChecksum(const std::uint8_t* block, std::size_t block_size) {
    if (block == nullptr || block_size < kMinBlockSize) {
        return false;
    }
    if (block_size > kMaxBlockSize || (block_size & (block_size - 1U)) != 0U) {
        return false;
    }
    const std::uint32_t stored_low = static_cast<std::uint32_t>(block[0]) |
                                     (static_cast<std::uint32_t>(block[1]) << 8U) |
                                     (static_cast<std::uint32_t>(block[2]) << 16U) |
                                     (static_cast<std::uint32_t>(block[3]) << 24U);
    const std::uint32_t stored_high = static_cast<std::uint32_t>(block[4]) |
                                      (static_cast<std::uint32_t>(block[5]) << 8U) |
                                      (static_cast<std::uint32_t>(block[6]) << 16U) |
                                      (static_cast<std::uint32_t>(block[7]) << 24U);
    const std::uint64_t stored = static_cast<std::uint64_t>(stored_low) |
                                 (static_cast<std::uint64_t>(stored_high) << 32U);
    return stored == fletcher64(block, block_size);
}

AuditResult auditImage(const std::uint8_t* image, std::size_t image_size) {
    return Auditor(image, image_size).run();
}

AuditResult auditImage(const std::vector<std::uint8_t>& image) {
    return auditImage(image.data(), image.size());
}

const char* toString(AuditError error) noexcept {
    switch (error) {
        case AuditError::None:
            return "none";
        case AuditError::InvalidArgument:
            return "invalid argument";
        case AuditError::TruncatedImage:
            return "truncated image";
        case AuditError::InvalidBlockSize:
            return "invalid block size";
        case AuditError::ChecksumMismatch:
            return "Fletcher-64 checksum mismatch";
        case AuditError::InvalidObjectHeader:
            return "invalid object header";
        case AuditError::InvalidCheckpoint:
            return "invalid checkpoint descriptor area";
        case AuditError::InvalidContainer:
            return "invalid container superblock";
        case AuditError::InvalidOmap:
            return "invalid object map";
        case AuditError::InvalidBTree:
            return "invalid B-tree";
        case AuditError::BTreeCycle:
            return "B-tree cycle";
        case AuditError::InvalidVolume:
            return "invalid volume superblock";
        case AuditError::ExtentOverflow:
            return "extent arithmetic overflow";
        case AuditError::ExtentOutOfBounds:
            return "extent out of bounds";
        case AuditError::CrossVolumeOverlap:
            return "cross-volume extent overlap";
        case AuditError::MetadataOverwrite:
            return "metadata block overwrite";
    }
    return "unknown audit error";
}

}  // namespace apfs_audit
