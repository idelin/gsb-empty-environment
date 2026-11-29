#include "apfs_audit/apfs_audit.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace apfs_audit {

const char* error_code_name(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::invalid_argument:
            return "invalid_argument";
        case ErrorCode::image_too_small:
            return "image_too_small";
        case ErrorCode::invalid_block_size:
            return "invalid_block_size";
        case ErrorCode::invalid_image_bounds:
            return "invalid_image_bounds";
        case ErrorCode::invalid_magic:
            return "invalid_magic";
        case ErrorCode::checksum_mismatch:
            return "checksum_mismatch";
        case ErrorCode::invalid_xid:
            return "invalid_xid";
        case ErrorCode::checkpoint_range_invalid:
            return "checkpoint_range_invalid";
        case ErrorCode::checkpoint_overlap:
            return "checkpoint_overlap";
        case ErrorCode::block_out_of_range:
            return "block_out_of_range";
        case ErrorCode::protected_block_mapping:
            return "protected_block_mapping";
        case ErrorCode::omap_missing:
            return "omap_missing";
        case ErrorCode::omap_invalid:
            return "omap_invalid";
        case ErrorCode::btree_invalid:
            return "btree_invalid";
        case ErrorCode::btree_depth_exceeded:
            return "btree_depth_exceeded";
        case ErrorCode::btree_level_invalid:
            return "btree_level_invalid";
        case ErrorCode::btree_cycle:
            return "btree_cycle";
        case ErrorCode::btree_toc_invalid:
            return "btree_toc_invalid";
        case ErrorCode::btree_key_order_invalid:
            return "btree_key_order_invalid";
        case ErrorCode::omap_mapping_missing:
            return "omap_mapping_missing";
        case ErrorCode::volume_invalid:
            return "volume_invalid";
        case ErrorCode::encryption_state_invalid:
            return "encryption_state_invalid";
        case ErrorCode::snapshot_invalid:
            return "snapshot_invalid";
        case ErrorCode::snapshot_reference_invalid:
            return "snapshot_reference_invalid";
        case ErrorCode::snapshot_xid_invalid:
            return "snapshot_xid_invalid";
        case ErrorCode::limit_exceeded:
            return "limit_exceeded";
    }
    return "unknown";
}

std::uint64_t fletcher64(const std::uint8_t* data, std::size_t size) noexcept {
    if (data == nullptr) {
        return 0;
    }
    constexpr std::uint64_t kModulus = 0xffffffffULL;
    std::uint64_t sum1 = 0;
    std::uint64_t sum2 = 0;
    std::size_t offset = 0;

    while (offset < size) {
        std::uint32_t word = 0;
        for (std::size_t byte = 0; byte < 4; ++byte) {
            if (offset + byte < size) {
                word |= static_cast<std::uint32_t>(data[offset + byte])
                        << static_cast<unsigned int>(byte * 8U);
            }
        }
        sum1 += static_cast<std::uint64_t>(word);
        if (sum1 >= kModulus) {
            sum1 -= kModulus;
        }
        sum2 += sum1;
        if (sum2 >= kModulus) {
            sum2 -= kModulus;
        }
        offset += 4;
    }

    return (sum2 << 32) | sum1;
}

namespace {

constexpr std::size_t kObjectHeaderSize = 32;
constexpr std::size_t kBtreeNodeHeaderSize = 56;
constexpr std::size_t kBtreeInfoSize = 40;
constexpr std::uint64_t kMaximumFileSystems = 100;
constexpr std::uint32_t kObjectTypeMask = 0x0000ffffU;
constexpr std::uint32_t kObjectTypeBtree = 0x00000002U;
constexpr std::uint32_t kObjectTypeBtreeNode = 0x00000003U;
constexpr std::uint32_t kObjectTypeOmap = 0x0000000bU;
constexpr std::uint32_t kObjectTypeFs = 0x0000000dU;
constexpr std::uint32_t kObjectPhysical = 0x40000000U;
constexpr std::uint16_t kBtreeNodeRoot = 0x0001U;
constexpr std::uint16_t kBtreeNodeLeaf = 0x0002U;
constexpr std::uint16_t kBtreeNodeFixedKv = 0x0004U;
constexpr std::uint32_t kBtreePhysical = 0x00000010U;
constexpr std::uint32_t kOmapValDeleted = 0x00000001U;
constexpr std::uint64_t kUnencryptedFlag = 0x00000001ULL;
constexpr std::uint64_t kOneKeyFlag = 0x00000008ULL;
constexpr std::uint64_t kScalablePerFileKeyFlag = 0x00000100ULL;
constexpr std::uint64_t kObjectIdMask = 0x0fffffffffffffffULL;
constexpr std::uint64_t kSnapshotMetadataType = 1;

struct ByteRange {
    std::uint64_t begin = 0;
    std::uint64_t end = 0;
};

struct OmapValue {
    std::uint32_t flags = 0;
    std::uint32_t size = 0;
    std::uint64_t paddr = 0;
};

struct OmapKey {
    std::uint64_t oid = 0;
    std::uint64_t xid = 0;

    bool operator<(const OmapKey& other) const noexcept {
        if (oid != other.oid) {
            return oid < other.oid;
        }
        return xid < other.xid;
    }

    bool operator<=(const OmapKey& other) const noexcept {
        return !(other < *this);
    }
};

struct BtreeMeta {
    std::uint32_t flags = 0;
    std::uint32_t node_size = 0;
    std::uint32_t key_size = 0;
    std::uint32_t val_size = 0;
};

struct NodeEntry {
    std::size_t key_begin = 0;
    std::size_t key_len = 0;
    std::size_t val_begin = 0;
    std::size_t val_len = 0;
};

struct Interval {
    std::size_t begin = 0;
    std::size_t end = 0;
};

enum class BtreeKind {
    omap,
    snapshot
};

using LeafVisitor =
    std::function<bool(const std::uint8_t*, std::size_t, const std::uint8_t*, std::size_t)>;

std::uint16_t load16(const std::uint8_t* data) noexcept {
    return static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[0])
                                      | (static_cast<std::uint16_t>(data[1]) << 8U));
}

std::uint32_t load32(const std::uint8_t* data) noexcept {
    return static_cast<std::uint32_t>(data[0])
           | (static_cast<std::uint32_t>(data[1]) << 8U)
           | (static_cast<std::uint32_t>(data[2]) << 16U)
           | (static_cast<std::uint32_t>(data[3]) << 24U);
}

std::uint64_t load64(const std::uint8_t* data) noexcept {
    return static_cast<std::uint64_t>(load32(data))
           | (static_cast<std::uint64_t>(load32(data + 4)) << 32U);
}

std::string hex_value(std::uint64_t value) {
    char buffer[32] = {};
    std::snprintf(buffer, sizeof(buffer), "0x%llx",
                  static_cast<unsigned long long>(value));
    return std::string(buffer);
}

bool range_contains(const ByteRange& range, std::uint64_t block) noexcept {
    return block >= range.begin && block < range.end;
}

bool ranges_overlap(const ByteRange& left, const ByteRange& right) noexcept {
    return left.begin < right.end && right.begin < left.end;
}

bool valid_fs_protection_class(std::uint32_t value) noexcept {
    return value == 1U || value == 2U || value == 3U || value == 4U || value == 6U
           || value == 14U;
}

class Auditor {
public:
    Auditor(const std::uint8_t* image, std::size_t image_size, const Limits& limits)
        : image_(image), image_size_(image_size), limits_(limits) {}

    Report run() {
        if (image_ == nullptr || image_size_ == 0) {
            fail(ErrorCode::invalid_argument, 0, 0, "image buffer is empty");
            return report_;
        }
        if (image_size_ < 40) {
            fail(ErrorCode::image_too_small, 0, 0, "image is smaller than the NXSB header");
            return report_;
        }
        if (!parse_nxsb()) {
            return report_;
        }
        if (!load_container_omap()) {
            return report_;
        }
        if (!audit_volumes()) {
            return report_;
        }
        return report_;
    }

private:
    bool fail(ErrorCode code, std::uint64_t block, std::uint64_t oid,
              const std::string& detail) {
        Issue issue;
        issue.code = code;
        issue.block = block;
        issue.oid = oid;
        issue.detail = detail;
        report_.issues.push_back(issue);
        return false;
    }

    bool block_ptr(std::uint64_t paddr, const std::uint8_t** result) const {
        if (result == nullptr || block_size_ == 0 || paddr >= block_count_) {
            return false;
        }
        const std::size_t block_size = static_cast<std::size_t>(block_size_);
        const std::size_t max_size = static_cast<std::size_t>(-1);
        if (paddr > static_cast<std::uint64_t>(max_size / block_size)) {
            return false;
        }
        const std::size_t offset = static_cast<std::size_t>(paddr) * block_size;
        if (offset > image_size_ || block_size > image_size_ - offset) {
            return false;
        }
        *result = image_ + offset;
        return true;
    }

    bool checksum_matches(const std::uint8_t* block) const noexcept {
        if (block_size_ < 8 || static_cast<std::size_t>(block_size_) < kObjectHeaderSize) {
            return false;
        }
        const std::size_t covered = static_cast<std::size_t>(block_size_) - 8U;
        return load64(block) == fletcher64(block + 8, covered);
    }

    bool verify_block(std::uint64_t paddr, std::uint64_t oid, ErrorCode range_code,
                      const char* label) {
        const std::uint8_t* block = nullptr;
        if (!block_ptr(paddr, &block)) {
            return fail(range_code, paddr, oid,
                        std::string(label) + " " + hex_value(paddr) + " is outside the image");
        }
        ++report_.blocks_verified;
        if (!checksum_matches(block)) {
            return fail(ErrorCode::checksum_mismatch, paddr, oid,
                        std::string(label) + " " + hex_value(paddr)
                            + " has an invalid Fletcher-64 checksum");
        }
        return true;
    }

    bool validate_region(std::uint64_t base, std::uint64_t blocks, const char* name) {
        if (base > block_count_ || blocks > block_count_ - base) {
            return fail(ErrorCode::checkpoint_range_invalid, base, 0,
                        std::string(name) + " extends beyond nx_block_count");
        }
        return true;
    }

    bool protected_block(std::uint64_t paddr) const noexcept {
        return range_contains(desc_region_, paddr) || range_contains(data_region_, paddr);
    }

    bool parse_nxsb() {
        const std::uint8_t* superblock = image_;
        if (load32(superblock + 32) != kNxsbMagic) {
            return fail(ErrorCode::invalid_magic, 0, 0, "container magic is not NXSB");
        }

        block_size_ = load32(superblock + 36);
        if (block_size_ < 4096U || block_size_ > 65536U
            || (block_size_ & (block_size_ - 1U)) != 0U) {
            return fail(ErrorCode::invalid_block_size, 0, 0,
                        "nx_block_size is not a power of two in [4096, 65536]");
        }
        if (image_size_ < static_cast<std::size_t>(block_size_)) {
            return fail(ErrorCode::image_too_small, 0, 0,
                        "image is smaller than nx_block_size");
        }

        ++report_.blocks_verified;
        const std::size_t covered = static_cast<std::size_t>(block_size_) - 8U;
        if (load64(superblock) != fletcher64(superblock + 8, covered)) {
            return fail(ErrorCode::checksum_mismatch, 0, load64(superblock + 8),
                        "NXSB has an invalid Fletcher-64 checksum");
        }

        block_count_ = load64(superblock + 40);
        if (block_count_ == 0) {
            return fail(ErrorCode::invalid_image_bounds, 0, 0, "nx_block_count is zero");
        }
        const std::uint64_t available_blocks =
            static_cast<std::uint64_t>(image_size_ / static_cast<std::size_t>(block_size_));
        if (block_count_ > available_blocks) {
            return fail(ErrorCode::invalid_image_bounds, 0, 0,
                        "nx_block_count * nx_block_size exceeds image_size");
        }

        nx_xid_ = load64(superblock + 16);
        nx_next_xid_ = load64(superblock + 96);
        if (nx_next_xid_ <= nx_xid_) {
            return fail(ErrorCode::invalid_xid, 0, 0,
                        "nx_next_xid must be greater than the NXSB o_xid");
        }

        const std::uint64_t desc_blocks = load32(superblock + 104);
        const std::uint64_t data_blocks = load32(superblock + 108);
        const std::uint64_t desc_base = load64(superblock + 112);
        const std::uint64_t data_base = load64(superblock + 120);
        if (!validate_region(desc_base, desc_blocks, "checkpoint descriptor area")
            || !validate_region(data_base, data_blocks, "checkpoint data area")) {
            return false;
        }

        desc_region_.begin = desc_base;
        desc_region_.end = desc_base + desc_blocks;
        data_region_.begin = data_base;
        data_region_.end = data_base + data_blocks;
        if (desc_blocks != 0 && data_blocks != 0
            && ranges_overlap(desc_region_, data_region_)) {
            return fail(ErrorCode::checkpoint_overlap, desc_base, 0,
                        "checkpoint descriptor and data areas overlap");
        }

        const std::uint64_t desc_next = load32(superblock + 128);
        const std::uint64_t data_next = load32(superblock + 132);
        const std::uint64_t desc_index = load32(superblock + 136);
        const std::uint64_t desc_len = load32(superblock + 140);
        const std::uint64_t data_index = load32(superblock + 144);
        const std::uint64_t data_len = load32(superblock + 148);
        if ((desc_blocks != 0 && (desc_next >= desc_blocks || desc_index >= desc_blocks))
            || desc_len > desc_blocks) {
            return fail(ErrorCode::checkpoint_range_invalid, desc_base, 0,
                        "checkpoint descriptor index or checkpoint length is invalid");
        }
        if ((data_blocks != 0 && (data_next >= data_blocks || data_index >= data_blocks))
            || data_len > data_blocks) {
            return fail(ErrorCode::checkpoint_range_invalid, data_base, 0,
                        "checkpoint data index or checkpoint length is invalid");
        }

        const std::uint32_t max_file_systems = load32(superblock + 180);
        if (max_file_systems > kMaximumFileSystems
            || static_cast<std::uint64_t>(max_file_systems) > limits_.max_filesystems) {
            return fail(ErrorCode::limit_exceeded, 0, 0,
                        "nx_max_file_systems exceeds the configured audit limit");
        }
        const std::size_t fs_offset = 184;
        const std::size_t fs_bytes =
            static_cast<std::size_t>(kMaximumFileSystems) * sizeof(std::uint64_t);
        if (fs_offset > static_cast<std::size_t>(block_size_)
            || fs_bytes > static_cast<std::size_t>(block_size_) - fs_offset) {
            return fail(ErrorCode::invalid_image_bounds, 0, 0,
                        "nx_fs_oid array does not fit inside the NXSB");
        }
        for (std::uint64_t index = 0; index < kMaximumFileSystems; ++index) {
            const std::uint64_t oid =
                load64(superblock + fs_offset + static_cast<std::size_t>(index) * 8U);
            if (oid != 0) {
                fs_oids_.push_back(oid);
            }
        }
        if (static_cast<std::uint64_t>(fs_oids_.size()) > limits_.max_filesystems) {
            return fail(ErrorCode::limit_exceeded, 0, 0,
                        "nonzero nx_fs_oid entries exceed the configured limit");
        }

        omap_oid_ = load64(superblock + 160);
        if (omap_oid_ == 0) {
            return fail(ErrorCode::omap_missing, 0, 0, "nx_omap_oid is zero");
        }
        return true;
    }

    bool scan_for_object(std::uint32_t object_type, std::uint64_t oid,
                         std::uint64_t* paddr, ErrorCode missing_code,
                         const char* label) {
        bool found = false;
        bool found_bad_checksum = false;
        std::uint64_t bad_checksum_paddr = 0;
        std::uint64_t found_paddr = 0;
        for (std::uint64_t candidate = 0; candidate < block_count_; ++candidate) {
            const std::uint8_t* block = nullptr;
            if (!block_ptr(candidate, &block)) {
                continue;
            }
            if ((load32(block + 24) & kObjectTypeMask) != object_type
                || load64(block + 8) != oid) {
                continue;
            }
            if (!checksum_matches(block)) {
                found_bad_checksum = true;
                bad_checksum_paddr = candidate;
                continue;
            }
            if (found) {
                return fail(ErrorCode::omap_invalid, candidate, oid,
                            std::string("multiple valid ") + label + " objects have oid "
                                + hex_value(oid));
            }
            found = true;
            found_paddr = candidate;
        }
        if (!found) {
            if (found_bad_checksum) {
                return fail(ErrorCode::checksum_mismatch, bad_checksum_paddr, oid,
                            std::string(label) + " has an invalid Fletcher-64 checksum");
            }
            return fail(missing_code, 0, oid,
                        std::string("no valid ") + label + " object has oid " + hex_value(oid));
        }
        *paddr = found_paddr;
        return true;
    }

    bool scan_for_btree_root(std::uint64_t oid, std::uint64_t* paddr) {
        bool found = false;
        bool found_bad_checksum = false;
        std::uint64_t bad_checksum_paddr = 0;
        std::uint64_t found_paddr = 0;
        for (std::uint64_t candidate = 0; candidate < block_count_; ++candidate) {
            const std::uint8_t* block = nullptr;
            if (!block_ptr(candidate, &block)) {
                continue;
            }
            if ((load32(block + 24) & kObjectTypeMask) != kObjectTypeBtree
                || load64(block + 8) != oid
                || (load16(block + 32) & kBtreeNodeRoot) == 0) {
                continue;
            }
            if (!checksum_matches(block)) {
                found_bad_checksum = true;
                bad_checksum_paddr = candidate;
                continue;
            }
            if (found) {
                return fail(ErrorCode::btree_invalid, candidate, oid,
                            "multiple B-tree roots match oid " + hex_value(oid));
            }
            found = true;
            found_paddr = candidate;
        }
        if (!found) {
            if (found_bad_checksum) {
                return fail(ErrorCode::checksum_mismatch, bad_checksum_paddr, oid,
                            "B-tree root has an invalid Fletcher-64 checksum");
            }
            return fail(ErrorCode::omap_mapping_missing, 0, oid,
                        "cannot locate B-tree root oid " + hex_value(oid));
        }
        *paddr = found_paddr;
        return true;
    }

    bool load_container_omap() {
        std::uint64_t omap_paddr = 0;
        if (!scan_for_object(kObjectTypeOmap, omap_oid_, &omap_paddr,
                             ErrorCode::omap_missing, "container Omap")) {
            return false;
        }
        if (protected_block(omap_paddr)) {
            return fail(ErrorCode::protected_block_mapping, omap_paddr, omap_oid_,
                        "container Omap is stored in a checkpoint protected area");
        }
        if (!verify_block(omap_paddr, omap_oid_, ErrorCode::block_out_of_range,
                          "container Omap")) {
            return false;
        }

        const std::uint8_t* omap = nullptr;
        if (!block_ptr(omap_paddr, &omap) || block_size_ < 88U) {
            return fail(ErrorCode::omap_invalid, omap_paddr, omap_oid_,
                        "container Omap block is too small");
        }
        const std::uint32_t tree_type = load32(omap + 40);
        const std::uint64_t tree_oid = load64(omap + 48);
        if ((tree_type & kObjectTypeMask) != kObjectTypeBtree || tree_oid == 0) {
            return fail(ErrorCode::omap_invalid, omap_paddr, omap_oid_,
                        "container Omap has an invalid om_tree_type or om_tree_oid");
        }

        std::uint64_t root_paddr = 0;
        if (!resolve_tree_root(tree_type, tree_oid, nx_xid_, true, &root_paddr)) {
            return false;
        }

        BtreeMeta meta;
        if (!load_btree_meta(root_paddr, &meta)) {
            return false;
        }

        const LeafVisitor visitor = [this](const std::uint8_t* key, std::size_t key_len,
                                           const std::uint8_t* value,
                                           std::size_t value_len) {
            if (key_len != 16U) {
                return fail(ErrorCode::omap_invalid, 0, 0,
                            "Omap key is not 16 bytes");
            }
            if (value_len < 16U) {
                return fail(ErrorCode::omap_invalid, 0, 0,
                            "Omap value is smaller than 16 bytes");
            }

            const OmapKey omap_key{load64(key), load64(key + 8)};
            const OmapValue omap_value{load32(value), load32(value + 4),
                                       load64(value + 8)};
            if (report_.omap_mappings_checked >= limits_.max_omap_mappings) {
                return fail(ErrorCode::limit_exceeded, omap_value.paddr, omap_key.oid,
                            "Omap mapping count exceeds the configured limit");
            }
            if ((omap_value.flags & kOmapValDeleted) == 0) {
                if (omap_value.paddr >= block_count_) {
                    return fail(ErrorCode::block_out_of_range, omap_value.paddr,
                                omap_key.oid,
                                "Omap mapping points beyond nx_block_count");
                }
                if (protected_block(omap_value.paddr)) {
                    return fail(ErrorCode::protected_block_mapping, omap_value.paddr,
                                omap_key.oid,
                                "Omap mapping points into a checkpoint protected area");
                }
            }

            const std::pair<std::uint64_t, std::uint64_t> identity{omap_key.oid,
                                                                   omap_key.xid};
            if (!omap_.emplace(identity, omap_value).second) {
                return fail(ErrorCode::omap_invalid, omap_value.paddr, omap_key.oid,
                            "Omap contains a duplicate (oid, xid) key");
            }
            ++report_.omap_mappings_checked;
            return true;
        };

        const bool physical_tree = (tree_type & kObjectPhysical) != 0;
        return walk_btree(root_paddr, meta, BtreeKind::omap, nx_xid_,
                          physical_tree, visitor);
    }

    bool load_btree_meta(std::uint64_t root_paddr, BtreeMeta* meta) {
        if (meta == nullptr) {
            return fail(ErrorCode::invalid_argument, root_paddr, 0,
                        "missing B-tree metadata output");
        }
        if (!verify_block(root_paddr, 0, ErrorCode::block_out_of_range, "B-tree root")) {
            return false;
        }
        if (protected_block(root_paddr)) {
            return fail(ErrorCode::protected_block_mapping, root_paddr, 0,
                        "B-tree root is stored in a checkpoint protected area");
        }
        if (block_size_ < kBtreeNodeHeaderSize + kBtreeInfoSize) {
            return fail(ErrorCode::btree_invalid, root_paddr, 0,
                        "block size cannot hold a B-tree root footer");
        }

        const std::uint8_t* block = nullptr;
        if (!block_ptr(root_paddr, &block)) {
            return fail(ErrorCode::block_out_of_range, root_paddr, 0,
                        "B-tree root is outside the image");
        }
        if ((load32(block + 24) & kObjectTypeMask) != kObjectTypeBtree
            || (load16(block + 32) & kBtreeNodeRoot) == 0) {
            return fail(ErrorCode::btree_invalid, root_paddr, 0,
                        "B-tree root header is invalid");
        }

        const std::size_t info_offset =
            static_cast<std::size_t>(block_size_) - kBtreeInfoSize;
        const std::uint8_t* info = block + info_offset;
        meta->flags = load32(info);
        meta->node_size = load32(info + 4);
        meta->key_size = load32(info + 8);
        meta->val_size = load32(info + 12);
        if (meta->node_size != block_size_) {
            return fail(ErrorCode::btree_invalid, root_paddr, 0,
                        "bt_node_size does not match nx_block_size");
        }
        return true;
    }

    bool resolve_tree_root(std::uint32_t object_type, std::uint64_t oid,
                           std::uint64_t xid, bool allow_scan,
                           std::uint64_t* paddr) {
        if (paddr == nullptr || oid == 0) {
            return fail(ErrorCode::omap_mapping_missing, 0, oid,
                        "B-tree root object identifier is zero");
        }
        if ((object_type & kObjectPhysical) != 0) {
            if (oid >= block_count_) {
                return fail(ErrorCode::block_out_of_range, oid, oid,
                            "physical B-tree root is beyond nx_block_count");
            }
            *paddr = oid;
            return true;
        }

        OmapValue value;
        if (lookup_omap(oid, xid, &value)) {
            *paddr = value.paddr;
            return true;
        }
        if (allow_scan) {
            return scan_for_btree_root(oid, paddr);
        }
        return fail(ErrorCode::omap_mapping_missing, 0, oid,
                    "B-tree root oid " + hex_value(oid) + " has no Omap mapping");
    }

    bool lookup_omap(std::uint64_t oid, std::uint64_t xid, OmapValue* value) const {
        if (value == nullptr || oid == 0) {
            return false;
        }
        const auto upper = omap_.upper_bound(std::make_pair(oid, xid));
        if (upper == omap_.begin()) {
            return false;
        }
        auto candidate = upper;
        --candidate;
        if (candidate->first.first != oid) {
            return false;
        }
        if ((candidate->second.flags & kOmapValDeleted) != 0) {
            return false;
        }
        *value = candidate->second;
        return true;
    }

    bool walk_btree(std::uint64_t root_paddr, const BtreeMeta& meta,
                    BtreeKind kind, std::uint64_t xid_limit,
                    bool force_physical,
                    const LeafVisitor& visitor) {
        std::vector<std::uint64_t> active;
        std::set<std::uint64_t> visited;
        std::optional<OmapKey> last_leaf_key;
        return walk_btree_node(root_paddr, std::nullopt, true, meta, kind,
                               xid_limit, force_physical, visitor, active, visited,
                               last_leaf_key);
    }

    bool walk_btree_node(std::uint64_t paddr,
                         const std::optional<std::uint16_t>& expected_level,
                         bool is_root, const BtreeMeta& meta, BtreeKind kind,
                         std::uint64_t xid_limit, bool force_physical,
                         const LeafVisitor& visitor,
                         std::vector<std::uint64_t>& active,
                         std::set<std::uint64_t>& visited,
                         std::optional<OmapKey>& last_leaf_key) {
        if (limits_.max_btree_depth == 0
            || active.size() >= static_cast<std::size_t>(limits_.max_btree_depth)) {
            return fail(ErrorCode::btree_depth_exceeded, paddr, 0,
                        "B-tree depth exceeds the configured limit");
        }
        if (std::find(active.begin(), active.end(), paddr) != active.end()) {
            return fail(ErrorCode::btree_cycle, paddr, 0,
                        "B-tree child points back to an active ancestor block");
        }
        if (!visited.insert(paddr).second) {
            return fail(ErrorCode::btree_cycle, paddr, 0,
                        "B-tree node is referenced more than once");
        }
        active.push_back(paddr);

        struct ActiveGuard {
            std::vector<std::uint64_t>& stack;
            ~ActiveGuard() { stack.pop_back(); }
        } guard{active};

        if (protected_block(paddr)) {
            return fail(ErrorCode::protected_block_mapping, paddr, 0,
                        "B-tree node is stored in a checkpoint protected area");
        }
        if (!verify_block(paddr, 0, ErrorCode::block_out_of_range, "B-tree node")) {
            return false;
        }
        ++report_.btree_nodes_checked;
        if (report_.btree_nodes_checked > limits_.max_btree_nodes) {
            return fail(ErrorCode::limit_exceeded, paddr, 0,
                        "B-tree node count exceeds the configured limit");
        }

        const std::uint8_t* block = nullptr;
        if (!block_ptr(paddr, &block)) {
            return fail(ErrorCode::block_out_of_range, paddr, 0,
                        "B-tree node is outside the image");
        }

        const std::uint32_t actual_type = load32(block + 24) & kObjectTypeMask;
        if ((is_root && actual_type != kObjectTypeBtree)
            || (!is_root && actual_type != kObjectTypeBtreeNode)) {
            return fail(ErrorCode::btree_invalid, paddr, 0,
                        "B-tree node has an invalid object type");
        }

        const std::uint16_t flags = load16(block + 32);
        const std::uint16_t level = load16(block + 34);
        const std::uint32_t nkeys = load32(block + 36);
        if ((is_root && (flags & kBtreeNodeRoot) == 0)
            || (!is_root && (flags & kBtreeNodeRoot) != 0)) {
            return fail(ErrorCode::btree_invalid, paddr, 0,
                        "B-tree root flag does not match the node position");
        }
        if (expected_level.has_value() && level != *expected_level) {
            return fail(ErrorCode::btree_level_invalid, paddr, 0,
                        "btn_level does not decrease by exactly one per level");
        }
        if ((level == 0 && (flags & kBtreeNodeLeaf) == 0)
            || (level != 0 && (flags & kBtreeNodeLeaf) != 0)) {
            return fail(ErrorCode::btree_level_invalid, paddr, 0,
                        "btn_level is inconsistent with BTNODE_LEAF");
        }
        if (level != 0 && nkeys == 0) {
            return fail(ErrorCode::btree_invalid, paddr, 0,
                        "an internal B-tree node has no keys");
        }

        const std::size_t payload_end =
            static_cast<std::size_t>(block_size_)
            - (is_root ? kBtreeInfoSize : static_cast<std::size_t>(0));
        if (payload_end < kBtreeNodeHeaderSize) {
            return fail(ErrorCode::btree_invalid, paddr, 0,
                        "B-tree payload is smaller than the node header");
        }

        const std::size_t table_offset = load16(block + 40);
        const std::size_t table_length = load16(block + 42);
        if (table_offset < kBtreeNodeHeaderSize || table_offset > payload_end
            || table_length > payload_end - table_offset) {
            return fail(ErrorCode::btree_toc_invalid, paddr, 0,
                        "btn_table_space is outside the node payload");
        }
        const std::size_t data_start = table_offset + table_length;
        const std::size_t entry_size =
            (flags & kBtreeNodeFixedKv) != 0 ? 4U : 8U;
        if (nkeys > table_length / entry_size) {
            return fail(ErrorCode::btree_toc_invalid, paddr, 0,
                        "TOC does not have room for btn_nkeys entries");
        }

        std::vector<NodeEntry> entries;
        entries.reserve(static_cast<std::size_t>(nkeys));
        std::vector<Interval> intervals;
        intervals.reserve(static_cast<std::size_t>(nkeys) * 2U);

        for (std::uint32_t index = 0; index < nkeys; ++index) {
            const std::size_t toc_offset = table_offset + static_cast<std::size_t>(index)
                                                             * entry_size;
            std::size_t key_offset = 0;
            std::size_t key_length = 0;
            std::size_t value_offset = 0;
            std::size_t value_length = 0;
            if ((flags & kBtreeNodeFixedKv) != 0) {
                key_offset = load16(block + toc_offset);
                value_offset = load16(block + toc_offset + 2);
                key_length = meta.key_size;
                value_length = meta.val_size;
            } else {
                key_offset = load16(block + toc_offset);
                key_length = load16(block + toc_offset + 2);
                value_offset = load16(block + toc_offset + 4);
                value_length = load16(block + toc_offset + 6);
            }

            if (key_length == 0 || key_offset > payload_end - data_start
                || key_length > payload_end - (data_start + key_offset)) {
                return fail(ErrorCode::btree_toc_invalid, paddr, 0,
                            "TOC key range is outside the key/value area");
            }
            if (value_offset > payload_end || value_length > payload_end
                || value_offset > payload_end - data_start) {
                return fail(ErrorCode::btree_toc_invalid, paddr, 0,
                            "TOC value offset is outside the value area");
            }
            const std::size_t value_begin = payload_end - value_offset;
            if (value_begin < data_start
                || value_length > payload_end - value_begin) {
                return fail(ErrorCode::btree_toc_invalid, paddr, 0,
                            "TOC value range is outside the key/value area");
            }

            NodeEntry entry;
            entry.key_begin = data_start + key_offset;
            entry.key_len = key_length;
            entry.val_begin = value_begin;
            entry.val_len = value_length;
            entries.push_back(entry);

            intervals.push_back(Interval{entry.key_begin, entry.key_begin + entry.key_len});
            if (entry.val_len != 0) {
                intervals.push_back(
                    Interval{entry.val_begin, entry.val_begin + entry.val_len});
            }
        }

        std::sort(intervals.begin(), intervals.end(),
                  [](const Interval& left, const Interval& right) {
                      return left.begin < right.begin;
                  });
        for (std::size_t index = 1; index < intervals.size(); ++index) {
            if (intervals[index].begin < intervals[index - 1].end) {
                return fail(ErrorCode::btree_toc_invalid, paddr, 0,
                            "TOC keys and values overlap");
            }
        }
        if (!intervals.empty() && intervals.front().begin < data_start) {
            return fail(ErrorCode::btree_toc_invalid, paddr, 0,
                        "TOC entries overlap the TOC table space");
        }

        std::optional<OmapKey> previous_node_key;
        for (std::size_t index = 0; index < entries.size(); ++index) {
            const NodeEntry& entry = entries[index];
            if (kind == BtreeKind::omap) {
                if (entry.key_len != 16U) {
                    return fail(ErrorCode::omap_invalid, paddr, 0,
                                "Omap B-tree key is not 16 bytes");
                }
                const OmapKey key{load64(block + entry.key_begin),
                                  load64(block + entry.key_begin + 8)};
                if (previous_node_key.has_value() && key <= *previous_node_key) {
                    return fail(ErrorCode::btree_key_order_invalid, paddr, key.oid,
                                "Omap keys are not strictly ordered by (oid, xid)");
                }
                previous_node_key = key;
            }
        }

        if (level == 0) {
            for (const NodeEntry& entry : entries) {
                if (kind == BtreeKind::omap) {
                    const OmapKey key{load64(block + entry.key_begin),
                                      load64(block + entry.key_begin + 8)};
                    if (last_leaf_key.has_value() && key <= *last_leaf_key) {
                        return fail(ErrorCode::btree_key_order_invalid, paddr, key.oid,
                                    "Omap leaf keys are not globally strictly ordered");
                    }
                    last_leaf_key = key;
                }
                if (!visitor(block + entry.key_begin, entry.key_len,
                             block + entry.val_begin, entry.val_len)) {
                    return false;
                }
            }
            return true;
        }

        for (const NodeEntry& entry : entries) {
            if (entry.val_len < 8U) {
                return fail(ErrorCode::btree_invalid, paddr, 0,
                            "internal B-tree value is smaller than an oid_t");
            }
            const std::uint64_t child_oid = load64(block + entry.val_begin);
            std::uint64_t child_paddr = 0;
            if (force_physical || (meta.flags & kBtreePhysical) != 0) {
                if (child_oid >= block_count_) {
                    return fail(ErrorCode::block_out_of_range, child_oid, child_oid,
                                "physical B-tree child is beyond nx_block_count");
                }
                child_paddr = child_oid;
            } else {
                OmapValue value;
                if (!lookup_omap(child_oid, xid_limit, &value)) {
                    return fail(ErrorCode::omap_mapping_missing, paddr, child_oid,
                                "virtual B-tree child oid has no Omap mapping");
                }
                child_paddr = value.paddr;
            }
            const std::uint16_t child_level =
                static_cast<std::uint16_t>(level - static_cast<std::uint16_t>(1));
            if (!walk_btree_node(child_paddr, child_level, false, meta, kind,
                                 xid_limit, force_physical, visitor, active, visited,
                                 last_leaf_key)) {
                return false;
            }
        }
        return true;
    }

    bool resolve_mapped_object(std::uint64_t oid, std::uint64_t xid,
                               const char* label, std::uint64_t* paddr) {
        OmapValue value;
        if (!lookup_omap(oid, xid, &value)) {
            return fail(ErrorCode::snapshot_reference_invalid, 0, oid,
                        std::string(label) + " oid " + hex_value(oid)
                            + " has no valid Omap mapping");
        }
        if (!verify_block(value.paddr, oid, ErrorCode::snapshot_reference_invalid,
                          label)) {
            return false;
        }
        *paddr = value.paddr;
        return true;
    }

    bool audit_volumes() {
        for (const std::uint64_t fs_oid : fs_oids_) {
            OmapValue volume_mapping;
            if (!lookup_omap(fs_oid, nx_xid_, &volume_mapping)) {
                return fail(ErrorCode::omap_mapping_missing, 0, fs_oid,
                            "nx_fs_oid has no valid container Omap mapping");
            }
            if (!verify_block(volume_mapping.paddr, fs_oid,
                              ErrorCode::volume_invalid, "volume superblock")) {
                return false;
            }

            const std::uint8_t* volume = nullptr;
            if (!block_ptr(volume_mapping.paddr, &volume) || block_size_ < 272U) {
                return fail(ErrorCode::volume_invalid, volume_mapping.paddr, fs_oid,
                            "volume superblock block is too small");
            }
            if (load32(volume + 32) != kApsbMagic) {
                return fail(ErrorCode::volume_invalid, volume_mapping.paddr, fs_oid,
                            "volume superblock magic is not APSB");
            }
            if ((load32(volume + 24) & kObjectTypeMask) != kObjectTypeFs) {
                return fail(ErrorCode::volume_invalid, volume_mapping.paddr, fs_oid,
                            "volume superblock object type is not OBJECT_TYPE_FS");
            }

            const std::uint64_t fs_flags = load64(volume + 264);
            const std::uint32_t crypto_flags = load32(volume + 100);
            const std::uint32_t protection_class = load32(volume + 104);
            const std::uint16_t key_length = load16(volume + 114);
            const bool unencrypted = (fs_flags & kUnencryptedFlag) != 0;
            const bool one_key = (fs_flags & kOneKeyFlag) != 0;
            const bool scalable_per_file_key =
                (fs_flags & kScalablePerFileKeyFlag) != 0;
            const unsigned int encryption_mode_count =
                static_cast<unsigned int>(unencrypted)
                + static_cast<unsigned int>(one_key)
                + static_cast<unsigned int>(scalable_per_file_key);
            const bool crypto_material =
                crypto_flags != 0 || protection_class != 0 || key_length != 0;
            if (encryption_mode_count != 1U) {
                return fail(ErrorCode::encryption_state_invalid, volume_mapping.paddr,
                            fs_oid,
                            "apfs_fs_flags must select exactly one encryption mode");
            }
            if (unencrypted && crypto_material) {
                return fail(ErrorCode::encryption_state_invalid, volume_mapping.paddr,
                            fs_oid,
                            "APFS_FS_UNENCRYPTED conflicts with wrapped metadata crypto state");
            }
            if (!unencrypted) {
                if (key_length == 0 || crypto_flags == 0) {
                    return fail(ErrorCode::encryption_state_invalid,
                                volume_mapping.paddr, fs_oid,
                                "encrypted volume lacks wrapped metadata key state");
                }
                if (!valid_fs_protection_class(protection_class)) {
                    return fail(ErrorCode::encryption_state_invalid,
                                volume_mapping.paddr, fs_oid,
                                "encrypted volume has an illegal key protection class");
                }
            }
            ++report_.volumes_checked;

            const std::uint64_t snapshot_tree_oid = load64(volume + 152);
            if (snapshot_tree_oid == 0) {
                continue;
            }
            const std::uint32_t snapshot_tree_type = load32(volume + 124);
            if ((snapshot_tree_type & kObjectTypeMask) != kObjectTypeBtree) {
                return fail(ErrorCode::volume_invalid, volume_mapping.paddr, fs_oid,
                            "apfs_snap_meta_tree_type is not a B-tree type");
            }

            std::uint64_t snapshot_root = 0;
            if (!resolve_tree_root(snapshot_tree_type, snapshot_tree_oid, nx_xid_,
                                   false, &snapshot_root)) {
                return false;
            }
            BtreeMeta snapshot_meta;
            if (!load_btree_meta(snapshot_root, &snapshot_meta)) {
                return false;
            }

            const LeafVisitor visitor = [this](const std::uint8_t* key,
                                               std::size_t key_len,
                                               const std::uint8_t* value,
                                               std::size_t value_len) {
                return audit_snapshot_record(key, key_len, value, value_len);
            };
            if (!walk_btree(snapshot_root, snapshot_meta, BtreeKind::snapshot,
                            nx_xid_,
                            (snapshot_tree_type & kObjectPhysical) != 0, visitor)) {
                return false;
            }
        }
        return true;
    }

    bool audit_snapshot_record(const std::uint8_t* key, std::size_t key_len,
                               const std::uint8_t* value, std::size_t value_len) {
        if (key_len < 8U) {
            return fail(ErrorCode::snapshot_invalid, 0, 0,
                        "snapshot metadata key is smaller than j_key_t");
        }
        const std::uint64_t encoded_key = load64(key);
        const std::uint64_t record_type = encoded_key >> 60U;
        if (record_type != kSnapshotMetadataType) {
            return true;
        }
        const std::uint64_t snapshot_xid = encoded_key & kObjectIdMask;
        if (snapshot_xid == 0 || snapshot_xid > nx_next_xid_) {
            return fail(ErrorCode::snapshot_xid_invalid, 0, 0,
                        "snapshot xid is outside 1..nx_next_xid");
        }
        if (value_len < 50U) {
            return fail(ErrorCode::snapshot_invalid, 0, 0,
                        "snapshot metadata value is smaller than 50 bytes");
        }
        const std::uint16_t name_length = load16(value + 48);
        if (static_cast<std::size_t>(name_length) > value_len - 50U) {
            return fail(ErrorCode::snapshot_invalid, 0, 0,
                        "snapshot name length exceeds the value payload");
        }

        const std::uint64_t extentref_oid = load64(value);
        const std::uint64_t sblock_oid = load64(value + 8);
        if (extentref_oid == 0 || sblock_oid == 0) {
            return fail(ErrorCode::snapshot_reference_invalid, 0, 0,
                        "snapshot extentref_tree_oid or sblock_oid is zero");
        }

        std::uint64_t extentref_paddr = 0;
        if (!resolve_mapped_object(extentref_oid, snapshot_xid,
                                   "snapshot extentref tree", &extentref_paddr)) {
            return false;
        }
        const std::uint8_t* extentref_block = nullptr;
        if (!block_ptr(extentref_paddr, &extentref_block)) {
            return fail(ErrorCode::snapshot_reference_invalid, extentref_paddr,
                        extentref_oid, "snapshot extentref tree is outside the image");
        }
        const std::uint32_t extentref_type = load32(extentref_block + 24) & kObjectTypeMask;
        if (extentref_type != kObjectTypeBtree
            && extentref_type != kObjectTypeBtreeNode) {
            return fail(ErrorCode::snapshot_reference_invalid, extentref_paddr,
                        extentref_oid,
                        "snapshot extentref oid does not point to a B-tree object");
        }
        ++report_.snapshot_references_checked;

        std::uint64_t sblock_paddr = 0;
        if (!resolve_mapped_object(sblock_oid, snapshot_xid, "snapshot sblock",
                                   &sblock_paddr)) {
            return false;
        }
        const std::uint8_t* sblock = nullptr;
        if (!block_ptr(sblock_paddr, &sblock)) {
            return fail(ErrorCode::snapshot_reference_invalid, sblock_paddr,
                        sblock_oid, "snapshot sblock is outside the image");
        }
        if (load32(sblock + 32) != kApsbMagic) {
            return fail(ErrorCode::snapshot_reference_invalid, sblock_paddr,
                        sblock_oid, "snapshot sblock does not contain an APSB");
        }
        ++report_.snapshot_references_checked;
        ++report_.snapshots_checked;
        if (report_.snapshots_checked > limits_.max_snapshots) {
            return fail(ErrorCode::limit_exceeded, sblock_paddr, sblock_oid,
                        "snapshot count exceeds the configured limit");
        }
        return true;
    }

    const std::uint8_t* image_ = nullptr;
    std::size_t image_size_ = 0;
    Limits limits_;
    Report report_;
    std::uint32_t block_size_ = 0;
    std::uint64_t block_count_ = 0;
    std::uint64_t nx_xid_ = 0;
    std::uint64_t nx_next_xid_ = 0;
    std::uint64_t omap_oid_ = 0;
    ByteRange desc_region_;
    ByteRange data_region_;
    std::vector<std::uint64_t> fs_oids_;
    std::map<std::pair<std::uint64_t, std::uint64_t>, OmapValue> omap_;
};

}  // namespace

Report audit_apfs_image(const std::uint8_t* image, std::size_t image_size,
                        const Limits& limits) {
    Auditor auditor(image, image_size, limits);
    return auditor.run();
}

}  // namespace apfs_audit
