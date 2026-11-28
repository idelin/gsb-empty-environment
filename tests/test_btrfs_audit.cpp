#include "btrfs_audit.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {

using btrfs_audit::AuditResult;
using btrfs_audit::Chunk;
using btrfs_audit::ErrorCode;
using btrfs_audit::Stripe;

constexpr std::uint64_t kImageSize = 4ULL * 1024ULL * 1024ULL;
constexpr std::uint32_t kNodesize = 4096U;
constexpr std::uint64_t kChunkLength = 0x100000ULL;
constexpr std::uint64_t kSystemLogical = 0x100000ULL;
constexpr std::uint64_t kSystemPhysical = 0x200000ULL;
constexpr std::uint64_t kDataLogical = 0x200000ULL;
constexpr std::uint64_t kDataPhysical = 0x300000ULL;
constexpr std::uint64_t kRootLeafLogical = kDataLogical + 0x1000ULL;
constexpr std::uint8_t kChunkKeyType = 228U;

struct Key {
    std::uint64_t objectid = 0;
    std::uint8_t type = 0;
    std::uint64_t offset = 0;
};

struct ChunkDef {
    std::uint64_t logical = 0;
    std::uint64_t length = 0;
    std::uint64_t owner = 0;
    std::uint64_t stripe_len = 0;
    std::uint64_t type = 0;
    std::uint16_t sub_stripes = 1;
    std::vector<Stripe> stripes;
};

struct ItemDef {
    Key key;
    std::vector<std::uint8_t> data;
};

void write_le16(std::vector<std::uint8_t>& data,
                std::size_t offset,
                std::uint16_t value) {
    data[offset] = static_cast<std::uint8_t>(value & 0xFFU);
    data[offset + 1] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
}

void write_le32(std::vector<std::uint8_t>& data,
                std::size_t offset,
                std::uint32_t value) {
    data[offset] = static_cast<std::uint8_t>(value & 0xFFU);
    data[offset + 1] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
    data[offset + 2] = static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
    data[offset + 3] = static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
}

void write_le64(std::vector<std::uint8_t>& data,
                std::size_t offset,
                std::uint64_t value) {
    write_le32(data, offset, static_cast<std::uint32_t>(value & 0xFFFFFFFFULL));
    write_le32(data, offset + 4, static_cast<std::uint32_t>(value >> 32U));
}

std::vector<std::uint8_t> encode_key(const Key& key) {
    std::vector<std::uint8_t> bytes(17, 0);
    write_le64(bytes, 0, key.objectid);
    bytes[8] = key.type;
    write_le64(bytes, 9, key.offset);
    return bytes;
}

std::vector<std::uint8_t> encode_chunk(const ChunkDef& chunk) {
    const std::size_t size =
        48U + chunk.stripes.size() * 32U;
    std::vector<std::uint8_t> bytes(size, 0);
    write_le64(bytes, 0, chunk.length);
    write_le64(bytes, 8, chunk.owner);
    write_le64(bytes, 16, chunk.stripe_len);
    write_le64(bytes, 24, chunk.type);
    write_le32(bytes, 32, kNodesize);
    write_le32(bytes, 36, kNodesize);
    write_le32(bytes, 40, kNodesize);
    write_le16(bytes, 44, static_cast<std::uint16_t>(chunk.stripes.size()));
    write_le16(bytes, 46, chunk.sub_stripes);
    for (std::size_t index = 0; index < chunk.stripes.size(); ++index) {
        const std::size_t offset = 48U + index * 32U;
        write_le64(bytes, offset, chunk.stripes[index].devid);
        write_le64(bytes, offset + 8, chunk.stripes[index].physical);
        std::memcpy(bytes.data() + offset + 16,
                    chunk.stripes[index].dev_uuid.data(), 16);
    }
    return bytes;
}

class ImageBuilder {
public:
    ImageBuilder() : image_(kImageSize, 0), fsid_{} {
        for (std::size_t index = 0; index < fsid_.size(); ++index) {
            fsid_[index] = static_cast<std::uint8_t>(index + 1U);
        }
        build();
    }

    std::vector<std::uint8_t>& image() { return image_; }
    const std::vector<std::uint8_t>& image() const { return image_; }

    void build() {
        std::fill(image_.begin(), image_.end(), 0);
        ChunkDef system_chunk = make_system_chunk();
        ChunkDef data_chunk = make_data_chunk();
        write_chunk_leaf({system_chunk, data_chunk});
        write_internal(kDataLogical, 1U,
                       {std::pair<Key, std::uint64_t>{
                           Key{256, 1, 0}, kRootLeafLogical}});
        write_leaf(kRootLeafLogical,
                   {ItemDef{Key{256, 1, 0}, {'v', 'a', 'l', 'i', 'd'}},
                    ItemDef{Key{257, 1, 0}, {'l', 'e', 'a', 'f'}}});
        write_super({system_chunk});
    }

    void rewrite_chunk_leaf(std::vector<ChunkDef> chunks) {
        write_chunk_leaf(std::move(chunks));
    }

    void rewrite_internal(std::uint64_t logical,
                          std::uint8_t level,
                          std::vector<std::pair<Key, std::uint64_t>> entries) {
        write_internal(logical, level, std::move(entries));
    }

    void rewrite_leaf(std::uint64_t logical, std::vector<ItemDef> items) {
        write_leaf(logical, std::move(items));
    }

    void fix_leaf_item_offset(std::uint64_t logical,
                              std::uint32_t item_index,
                              std::uint32_t offset) {
        const std::uint64_t physical = translate_for_test(logical);
        const std::size_t node_offset = static_cast<std::size_t>(physical);
        const std::size_t entry_offset =
            node_offset + 101U + static_cast<std::size_t>(item_index) * 25U;
        write_le32(image_, entry_offset + 17U, offset);
        fix_csum(node_offset, kNodesize);
    }

    void fix_super_csum() {
        fix_csum(static_cast<std::size_t>(btrfs_audit::kSuperblockOffset),
                 static_cast<std::size_t>(btrfs_audit::kSuperblockSize));
    }

    void set_sys_chunk_array_size(std::uint32_t value) {
        write_le32(image_,
                   static_cast<std::size_t>(btrfs_audit::kSuperblockOffset) +
                       0xA0U,
                   value);
        fix_super_csum();
    }

    std::size_t node_offset(std::uint64_t logical) const {
        return static_cast<std::size_t>(translate_for_test(logical));
    }

    std::uint64_t translate_for_test(std::uint64_t logical) const {
        if (logical >= kSystemLogical &&
            logical < kSystemLogical + kChunkLength) {
            return kSystemPhysical + (logical - kSystemLogical);
        }
        if (logical >= kDataLogical && logical < kDataLogical + kChunkLength) {
            return kDataPhysical + (logical - kDataLogical);
        }
        return 0;
    }

    ChunkDef make_system_chunk() const {
        ChunkDef chunk;
        chunk.logical = kSystemLogical;
        chunk.length = kChunkLength;
        chunk.owner = 1;
        chunk.stripe_len = 0x10000ULL;
        chunk.type = 6;
        chunk.stripes.push_back(make_stripe(kSystemPhysical));
        return chunk;
    }

    ChunkDef make_data_chunk() const {
        ChunkDef chunk;
        chunk.logical = kDataLogical;
        chunk.length = kChunkLength;
        chunk.owner = 2;
        chunk.stripe_len = 0x10000ULL;
        chunk.type = 4;
        chunk.stripes.push_back(make_stripe(kDataPhysical));
        return chunk;
    }

    Stripe make_stripe(std::uint64_t physical) const {
        Stripe stripe;
        stripe.devid = 1;
        stripe.physical = physical;
        for (std::size_t index = 0; index < stripe.dev_uuid.size(); ++index) {
            stripe.dev_uuid[index] =
                static_cast<std::uint8_t>(0xA0U + index);
        }
        return stripe;
    }

private:
    void write_header(std::size_t physical,
                      std::uint64_t logical,
                      std::uint8_t level,
                      std::uint32_t nritems) {
        std::memset(image_.data() + physical, 0, kNodesize);
        std::memcpy(image_.data() + physical + 32U, fsid_.data(),
                    fsid_.size());
        write_le64(image_, physical + 48U, logical);
        write_le64(image_, physical + 56U, 0);
        write_le64(image_, physical + 80U, 1);
        write_le64(image_, physical + 88U, 2);
        write_le32(image_, physical + 96U, nritems);
        image_[physical + 100U] = level;
    }

    void write_leaf(std::uint64_t logical, std::vector<ItemDef> items) {
        const std::size_t physical =
            static_cast<std::size_t>(translate_for_test(logical));
        write_header(physical, logical, 0U,
                     static_cast<std::uint32_t>(items.size()));
        std::size_t cursor = physical + kNodesize;
        for (std::size_t index = 0; index < items.size(); ++index) {
            if (items[index].data.size() > cursor) {
                std::cerr << "test fixture item too large\n";
                std::abort();
            }
            cursor -= items[index].data.size();
            if (!items[index].data.empty()) {
                std::memcpy(image_.data() + cursor, items[index].data.data(),
                            items[index].data.size());
            }
            const std::size_t entry =
                physical + 101U + index * 25U;
            const std::vector<std::uint8_t> key = encode_key(items[index].key);
            std::memcpy(image_.data() + entry, key.data(), key.size());
            const std::size_t payload_offset =
                cursor - (physical + 101U);
            write_le32(image_, entry + 17U,
                       static_cast<std::uint32_t>(payload_offset));
            write_le32(image_, entry + 21U,
                       static_cast<std::uint32_t>(items[index].data.size()));
        }
        fix_csum(physical, kNodesize);
    }

    void write_internal(
        std::uint64_t logical,
        std::uint8_t level,
        std::vector<std::pair<Key, std::uint64_t>> entries) {
        const std::size_t physical =
            static_cast<std::size_t>(translate_for_test(logical));
        write_header(physical, logical, level,
                     static_cast<std::uint32_t>(entries.size()));
        for (std::size_t index = 0; index < entries.size(); ++index) {
            const std::size_t entry =
                physical + 101U + index * 33U;
            const std::vector<std::uint8_t> key = encode_key(entries[index].first);
            std::memcpy(image_.data() + entry, key.data(), key.size());
            write_le64(image_, entry + 17U, entries[index].second);
            write_le64(image_, entry + 25U, 1);
        }
        fix_csum(physical, kNodesize);
    }

    void write_chunk_leaf(std::vector<ChunkDef> chunks) {
        std::vector<ItemDef> items;
        items.reserve(chunks.size());
        for (const ChunkDef& chunk : chunks) {
            ItemDef item;
            item.key = Key{chunk.logical, kChunkKeyType, chunk.length};
            item.data = encode_chunk(chunk);
            items.push_back(std::move(item));
        }
        write_leaf(kSystemLogical, std::move(items));
    }

    void write_super(const std::vector<ChunkDef>& sys_chunks) {
        const std::size_t super =
            static_cast<std::size_t>(btrfs_audit::kSuperblockOffset);
        std::memset(image_.data() + super, 0,
                    static_cast<std::size_t>(btrfs_audit::kSuperblockSize));
        const std::array<std::uint8_t, 8> magic = {
            '_', 'B', 'H', 'R', 'f', 'S', '_', 'M'};
        std::memcpy(image_.data() + super + 0x20U, fsid_.data(), fsid_.size());
        write_le64(image_, super + 0x30U, btrfs_audit::kSuperblockOffset);
        std::memcpy(image_.data() + super + 0x40U, magic.data(), magic.size());
        write_le64(image_, super + 0x50U, kDataLogical);
        write_le64(image_, super + 0x58U, kSystemLogical);
        write_le64(image_, super + 0x70U, kImageSize);
        write_le64(image_, super + 0x88U, 1);
        write_le32(image_, super + 0x90U, kNodesize);
        write_le32(image_, super + 0x94U, kNodesize);
        image_[super + 0xC6U] = 1U;
        image_[super + 0xC7U] = 0U;

        std::size_t array_offset =
            static_cast<std::size_t>(
                btrfs_audit::kSuperblockSysChunkArrayOffset);
        for (const ChunkDef& chunk : sys_chunks) {
            const std::vector<std::uint8_t> key =
                encode_key(Key{chunk.logical, kChunkKeyType, chunk.length});
            const std::vector<std::uint8_t> payload = encode_chunk(chunk);
            std::memcpy(image_.data() + super + array_offset, key.data(),
                        key.size());
            std::memcpy(image_.data() + super + array_offset + key.size(),
                        payload.data(), payload.size());
            array_offset += key.size() + payload.size();
        }
        write_le32(image_, super + 0xA0U,
                   static_cast<std::uint32_t>(
                       array_offset -
                       static_cast<std::size_t>(
                           btrfs_audit::kSuperblockSysChunkArrayOffset)));
        fix_super_csum();
    }

    void fix_csum(std::size_t offset, std::size_t size) {
        std::memset(image_.data() + offset, 0, 32U);
        const std::uint32_t checksum =
            btrfs_audit::crc32c(image_.data() + offset + 32U, size - 32U);
        write_le32(image_, offset, checksum);
    }

    std::vector<std::uint8_t> image_;
    std::array<std::uint8_t, 16> fsid_;
};

int failures = 0;

void check(bool condition, const std::string& message) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

void expect_error(const std::string& name,
                  const AuditResult& result,
                  ErrorCode expected) {
    if (result.ok) {
        ++failures;
        std::cerr << "FAIL: " << name << " unexpectedly succeeded\n";
        return;
    }
    if (result.error.code != expected) {
        ++failures;
        std::cerr << "FAIL: " << name << " returned error "
                  << static_cast<std::uint32_t>(result.error.code)
                  << " instead of "
                  << static_cast<std::uint32_t>(expected) << ": "
                  << result.error.message << " at "
                  << result.error.offset << '\n';
    }
}

void test_crc32c_vector() {
    const std::string input = "123456789";
    const std::uint32_t checksum = btrfs_audit::crc32c(
        reinterpret_cast<const std::uint8_t*>(input.data()), input.size());
    check(checksum == 0xE3069283U, "CRC32C Castagnoli test vector");
}

void test_valid_image_and_translation() {
    ImageBuilder builder;
    const AuditResult result =
        btrfs_audit::audit_image(builder.image());
    if (!result.ok) {
        ++failures;
        std::cerr << "FAIL: valid image rejected: " << result.error.message
                  << " at " << result.error.offset << '\n';
        return;
    }

    check(result.chunk_table.chunks().size() == 2U,
          "valid image loads both chunks");
    check(result.chunk_tree.nodes == 1U && result.chunk_tree.leaves == 1U,
          "chunk tree summary");
    check(result.root_tree.nodes == 2U && result.root_tree.leaves == 1U,
          "multi-level root tree summary");
    check(result.root_tree.items == 2U, "root tree leaf item count");

    std::uint64_t physical = 0;
    check(result.chunk_table.translate(kSystemLogical + 0x1234ULL, physical),
          "system chunk translation succeeds");
    check(physical == kSystemPhysical + 0x1234ULL,
          "system chunk physical translation");
    check(result.chunk_table.translate(kDataLogical + 0x2345ULL, physical),
          "data chunk translation succeeds");
    check(physical == kDataPhysical + 0x2345ULL,
          "data chunk physical translation");
    check(!result.chunk_table.translate(0x800000ULL, physical),
          "unmapped logical translation fails");
}

void test_superblock_crc_tamper() {
    ImageBuilder builder;
    builder.image()[static_cast<std::size_t>(
                        btrfs_audit::kSuperblockOffset) +
                    0x20U] ^= 0x01U;
    expect_error("superblock CRC tamper",
                 btrfs_audit::audit_image(builder.image()),
                 ErrorCode::kSuperblockChecksum);
}

void test_node_crc_tamper() {
    ImageBuilder builder;
    builder.image()[builder.node_offset(kRootLeafLogical) + 200U] ^= 0x80U;
    expect_error("node CRC tamper",
                 btrfs_audit::audit_image(builder.image()),
                 ErrorCode::kNodeChecksum);
}

void test_logical_chunk_overlap() {
    ImageBuilder builder;
    ChunkDef system_chunk = builder.make_system_chunk();
    ChunkDef data_chunk = builder.make_data_chunk();
    data_chunk.logical = 0x180000ULL;
    builder.rewrite_chunk_leaf({system_chunk, data_chunk});
    expect_error("logical chunk overlap",
                 btrfs_audit::audit_image(builder.image()),
                 ErrorCode::kChunkLogicalOverlap);
}

void test_physical_superblock_overlap() {
    ImageBuilder builder;
    ChunkDef system_chunk = builder.make_system_chunk();
    ChunkDef data_chunk = builder.make_data_chunk();
    data_chunk.stripes[0].physical = 0x10000ULL;
    builder.rewrite_chunk_leaf({system_chunk, data_chunk});
    expect_error("physical stripe covers superblock",
                 btrfs_audit::audit_image(builder.image()),
                 ErrorCode::kStripeReservedOverlap);
}

void test_physical_chunk_overlap() {
    ImageBuilder builder;
    ChunkDef system_chunk = builder.make_system_chunk();
    ChunkDef data_chunk = builder.make_data_chunk();
    data_chunk.stripes[0].physical = kSystemPhysical + 0x80000ULL;
    builder.rewrite_chunk_leaf({system_chunk, data_chunk});
    expect_error("physical stripe overlap",
                 btrfs_audit::audit_image(builder.image()),
                 ErrorCode::kStripePhysicalOverlap);
}

void test_raid5_profile_rejected() {
    ImageBuilder builder;
    ChunkDef system_chunk = builder.make_system_chunk();
    ChunkDef data_chunk = builder.make_data_chunk();
    data_chunk.type |= 1ULL << 7U;
    builder.rewrite_chunk_leaf({system_chunk, data_chunk});
    expect_error("unsupported RAID5 profile",
                 btrfs_audit::audit_image(builder.image()),
                 ErrorCode::kUnsupportedChunkProfile);
}

void test_tree_pointer_cycle() {
    ImageBuilder builder;
    builder.rewrite_internal(kDataLogical, 1U,
                             {std::pair<Key, std::uint64_t>{
                                 Key{256, 1, 0}, kDataLogical}});
    expect_error("B-tree pointer cycle",
                 btrfs_audit::audit_image(builder.image()),
                 ErrorCode::kTreePointerCycle);
}

void test_unmapped_tree_pointer() {
    ImageBuilder builder;
    builder.rewrite_internal(kDataLogical, 1U,
                             {std::pair<Key, std::uint64_t>{
                                 Key{256, 1, 0}, 0x800000ULL}});
    expect_error("unmapped B-tree pointer",
                 btrfs_audit::audit_image(builder.image()),
                 ErrorCode::kUnmappedLogicalAddress);
}

void test_key_disorder() {
    ImageBuilder builder;
    builder.rewrite_leaf(
        kRootLeafLogical,
        {ItemDef{Key{300, 1, 0}, {'b', 'a', 'd'}},
         ItemDef{Key{200, 1, 0}, {'k', 'e', 'y'}}});
    expect_error("B-tree key disorder",
                 btrfs_audit::audit_image(builder.image()),
                 ErrorCode::kKeyOrder);
}

void test_internal_key_disorder() {
    ImageBuilder builder;
    builder.rewrite_internal(
        kDataLogical, 1U,
        {std::pair<Key, std::uint64_t>{Key{300, 1, 0}, kRootLeafLogical},
         std::pair<Key, std::uint64_t>{Key{200, 1, 0}, kRootLeafLogical}});
    expect_error("internal B-tree key disorder",
                 btrfs_audit::audit_image(builder.image()),
                 ErrorCode::kKeyOrder);
}

void test_leaf_item_overlap() {
    ImageBuilder builder;
    builder.fix_leaf_item_offset(kRootLeafLogical, 0U, 3984U);
    builder.fix_leaf_item_offset(kRootLeafLogical, 1U, 3984U);
    expect_error("leaf item overlap",
                 btrfs_audit::audit_image(builder.image()),
                 ErrorCode::kLeafItemOverlap);
}

void test_leaf_item_out_of_bounds() {
    ImageBuilder builder;
    builder.fix_leaf_item_offset(kRootLeafLogical, 1U, 4096U);
    expect_error("leaf item out of bounds",
                 btrfs_audit::audit_image(builder.image()),
                 ErrorCode::kLeafItemBounds);
}

void test_leaf_item_header_intrusion() {
    ImageBuilder builder;
    builder.fix_leaf_item_offset(kRootLeafLogical, 0U, 0U);
    expect_error("leaf item intrudes into header array",
                 btrfs_audit::audit_image(builder.image()),
                 ErrorCode::kLeafItemBounds);
}

void test_sys_chunk_array_limit() {
    ImageBuilder builder;
    builder.set_sys_chunk_array_size(2049U);
    expect_error("sys chunk array size limit",
                 btrfs_audit::audit_image(builder.image()),
                 ErrorCode::kSysChunkArrayTooLarge);
}

void test_node_identity_tamper() {
    ImageBuilder builder;
    const std::size_t physical = builder.node_offset(kRootLeafLogical);
    write_le64(builder.image(), physical + 48U, kRootLeafLogical + 0x1000ULL);
    const std::uint32_t checksum = btrfs_audit::crc32c(
        builder.image().data() + physical + 32U, kNodesize - 32U);
    write_le32(builder.image(), physical, checksum);
    expect_error("node bytenr tamper",
                 btrfs_audit::audit_image(builder.image()),
                 ErrorCode::kNodeBytenr);
}

}  // namespace

int main() {
    test_crc32c_vector();
    test_valid_image_and_translation();
    test_superblock_crc_tamper();
    test_node_crc_tamper();
    test_logical_chunk_overlap();
    test_physical_superblock_overlap();
    test_physical_chunk_overlap();
    test_raid5_profile_rejected();
    test_tree_pointer_cycle();
    test_unmapped_tree_pointer();
    test_key_disorder();
    test_internal_key_disorder();
    test_leaf_item_overlap();
    test_leaf_item_out_of_bounds();
    test_leaf_item_header_intrusion();
    test_sys_chunk_array_limit();
    test_node_identity_tamper();

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "all btrfs_audit tests passed\n";
    return 0;
}
