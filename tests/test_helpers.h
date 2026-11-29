#pragma once

#include "apfs_audit/apfs_audit.h"

#include <array>
#include <cstdint>
#include <vector>

namespace apfs_audit_test {

constexpr std::uint32_t kBlockSize = apfs_audit::kMinBlockSize;
constexpr std::uint64_t kXid = 100;
constexpr std::uint32_t kObjPhysical = 0x40000000U;
constexpr std::uint32_t kTypeNxSuperblock = 0x00000001U;
constexpr std::uint32_t kTypeBTree = 0x00000002U;
constexpr std::uint32_t kTypeOmap = 0x0000000bU;
constexpr std::uint32_t kTypeCheckpointMap = 0x0000000cU;
constexpr std::uint32_t kTypeFs = 0x0000000dU;
constexpr std::uint32_t kSubtypeOmap = 0x0000000cU;
constexpr std::uint32_t kSubtypeFsTree = 0x00000001U;
constexpr std::uint16_t kBtnRootLeafFixed = 0x0007U;
constexpr std::uint16_t kBtnRoot = 0x0001U;
constexpr std::uint16_t kBtnFixed = 0x0004U;
constexpr std::uint32_t kBTreePhysical = 0x00000002U;
constexpr std::uint8_t kJObjFileExtent = 0x0bU;

struct DiskLayout {
    std::uint64_t blocks = 26;
    std::uint64_t nxsb = 0;
    std::uint64_t checkpoint = 1;
    std::uint64_t checkpoint_data = 3;
    std::uint64_t container_omap = 5;
    std::uint64_t container_omap_tree = 6;
    std::uint64_t volume0 = 15;
    std::uint64_t volume0_omap = 13;
    std::uint64_t volume0_omap_tree = 18;
    std::uint64_t volume0_root = 19;
    std::uint64_t volume1 = 14;
    std::uint64_t volume1_omap = 12;
    std::uint64_t volume1_omap_tree = 20;
    std::uint64_t volume1_root = 21;
};

inline void putLe16(std::vector<std::uint8_t>& block, std::size_t offset, std::uint16_t value) {
    block[offset] = static_cast<std::uint8_t>(value);
    block[offset + 1U] = static_cast<std::uint8_t>(value >> 8U);
}

inline void putLe32(std::vector<std::uint8_t>& block, std::size_t offset, std::uint32_t value) {
    block[offset] = static_cast<std::uint8_t>(value);
    block[offset + 1U] = static_cast<std::uint8_t>(value >> 8U);
    block[offset + 2U] = static_cast<std::uint8_t>(value >> 16U);
    block[offset + 3U] = static_cast<std::uint8_t>(value >> 24U);
}

inline void putLe64(std::vector<std::uint8_t>& block, std::size_t offset, std::uint64_t value) {
    putLe32(block, offset, static_cast<std::uint32_t>(value));
    putLe32(block, offset + 4U, static_cast<std::uint32_t>(value >> 32U));
}

inline std::uint16_t getLe16(const std::vector<std::uint8_t>& block, std::size_t offset) {
    return static_cast<std::uint16_t>(block[offset] |
                                      static_cast<std::uint16_t>(block[offset + 1U] << 8U));
}

inline void putHeader(std::vector<std::uint8_t>& block, std::uint64_t oid, std::uint64_t xid,
                      std::uint32_t type, std::uint32_t subtype) {
    putLe64(block, 8, oid);
    putLe64(block, 16, xid);
    putLe32(block, 24, type);
    putLe32(block, 28, subtype);
}

inline void checksumBlock(std::vector<std::uint8_t>& block) {
    const std::uint64_t checksum = apfs_audit::fletcher64(block.data(), block.size());
    putLe64(block, 0, checksum);
}

inline std::vector<std::uint8_t> makeBlock() {
    return std::vector<std::uint8_t>(kBlockSize, 0);
}

inline void writeNxsb(std::vector<std::vector<std::uint8_t>>& image, const DiskLayout& layout) {
    auto& block = image[layout.nxsb];
    putHeader(block, 0, kXid, kObjPhysical | kTypeNxSuperblock, 0x4253584eU);
    putLe32(block, 32, kBlockSize);
    putLe64(block, 40, layout.blocks);
    putLe64(block, 160, layout.container_omap);
    putLe64(block, 176, 1001);
    putLe64(block, 184, 2001);
    putLe32(block, 104, 2);
    putLe32(block, 108, 1);
    putLe64(block, 112, layout.checkpoint);
    putLe64(block, 120, layout.checkpoint_data);
    putLe32(block, 128, 0);
    putLe32(block, 132, 0);
    putLe32(block, 136, 0);
    putLe32(block, 140, 2);
    putLe32(block, 144, 0);
    putLe32(block, 148, 1);
    checksumBlock(block);
}

inline void writeOmap(std::vector<std::vector<std::uint8_t>>& image, std::uint64_t block_number,
                      std::uint64_t oid, std::uint64_t tree_oid) {
    auto& block = image[block_number];
    putHeader(block, oid, kXid, kObjPhysical | kTypeOmap, 0);
    putLe32(block, 40, 0);
    putLe32(block, 44, 0);
    putLe32(block, 48, 0);
    putLe32(block, 52, 0);
    putLe64(block, 56, tree_oid);
    checksumBlock(block);
}

inline void writeOmapTree(std::vector<std::vector<std::uint8_t>>& image, std::uint64_t block_number,
                          std::uint64_t root_oid,
                          const std::vector<std::array<std::uint64_t, 4>>& mappings,
                          const std::vector<std::array<std::uint64_t, 4>>* key_mappings = nullptr) {
    auto& block = image[block_number];
    putHeader(block, root_oid, kXid, kObjPhysical | kTypeBTree, kSubtypeOmap);
    putLe16(block, 32, kBtnRootLeafFixed);
    putLe16(block, 34, 0);
    putLe32(block, 36, static_cast<std::uint32_t>(mappings.size()));
    putLe16(block, 40, 112);
    putLe16(block, 42, 0);
    putLe16(block, 44, 0);
    putLe16(block, 46, 0);
    putLe32(block, 72, kBTreePhysical);
    putLe32(block, 76, kBlockSize);
    putLe32(block, 80, 16);
    putLe32(block, 84, 16);

    const std::uint32_t value_origin = kBlockSize - 40U;
    for (std::uint32_t index = 0; index < mappings.size(); ++index) {
        const std::uint32_t toc = 112U + (index * 8U);
        putLe16(block, toc, static_cast<std::uint16_t>(index * 16U));
        const std::uint32_t value_kvoff = (index + 1U) * 16U;
        const std::uint32_t value_cursor = value_origin - value_kvoff;
        putLe16(block, toc + 2U, static_cast<std::uint16_t>(value_kvoff));

        const std::uint32_t key_pos = 112U +
                                      static_cast<std::uint32_t>(mappings.size() * 8U) + (index * 16U);
        const auto& key_mapping = key_mappings == nullptr ? mappings[index] : (*key_mappings)[index];
        putLe64(block, key_pos, key_mapping[0]);
        putLe64(block, key_pos + 8U, key_mapping[1]);
        const auto& value_mapping = mappings[index];
        putLe32(block, value_cursor, static_cast<std::uint32_t>(value_mapping[2]));
        putLe32(block, value_cursor + 4U,
                kBlockSize);
        putLe64(block, value_cursor + 8U, value_mapping[3]);
    }
    checksumBlock(block);
}

inline void writeApsb(std::vector<std::vector<std::uint8_t>>& image, std::uint64_t block_number,
                      std::uint64_t oid, std::uint32_t fs_index, std::uint64_t omap_oid,
                      std::uint64_t root_tree_oid) {
    auto& block = image[block_number];
    putHeader(block, oid, kXid, kTypeFs, 0x42535041U);
    putLe32(block, 32, fs_index);
    putLe64(block, 96, omap_oid);
    putLe64(block, 104, root_tree_oid);
    checksumBlock(block);
}

inline void writeFsRoot(std::vector<std::vector<std::uint8_t>>& image, std::uint64_t block_number,
                        std::uint64_t root_oid, std::uint64_t record_oid,
                        std::uint64_t physical_block, std::uint64_t block_count) {
    auto& block = image[block_number];
    putHeader(block, root_oid, kXid, kObjPhysical | kTypeBTree, kSubtypeFsTree);
    putLe16(block, 32, kBtnRootLeafFixed);
    putLe16(block, 34, 0);
    putLe32(block, 36, 1);
    putLe16(block, 40, 112);
    putLe32(block, 72, 0);
    putLe32(block, 76, kBlockSize);
    putLe32(block, 80, 28);
    putLe32(block, 84, 16);

    constexpr std::uint32_t key_pos = 120;
    constexpr std::uint32_t value_pos = kBlockSize - 40U - 16U;
    putLe16(block, 112, 0);
    putLe16(block, 114, 16);
    block[key_pos] = kJObjFileExtent;
    putLe64(block, key_pos + 4U, record_oid);
    putLe64(block, key_pos + 12U, 0);
    putLe64(block, key_pos + 20U, 0);
    putLe64(block, value_pos, block_count);
    putLe64(block, value_pos + 8U, physical_block);
    checksumBlock(block);
}

inline void writeVolumeDescriptor(std::vector<std::vector<std::uint8_t>>& image,
                                  std::uint64_t descriptor_block, std::uint64_t volume_oid) {
    auto& block = image[descriptor_block];
    putHeader(block, volume_oid, kXid, kObjPhysical | kTypeCheckpointMap, 0);
    putLe32(block, 32, kTypeFs);
    putLe64(block, 40, volume_oid);
    putLe64(block, 48, kXid);
    putLe64(block, 56, 0);
    putLe32(block, 64, kBlockSize);
    checksumBlock(block);
}

inline std::vector<std::uint8_t> flatten(std::vector<std::vector<std::uint8_t>>& blocks) {
    std::vector<std::uint8_t> image;
    image.reserve(blocks.size() * kBlockSize);
    for (auto& block : blocks) {
        image.insert(image.end(), block.begin(), block.end());
    }
    return image;
}

inline std::vector<std::vector<std::uint8_t>> makeValidBlocks(const DiskLayout& layout = {}) {
    std::vector<std::vector<std::uint8_t>> blocks(layout.blocks, makeBlock());
    writeVolumeDescriptor(blocks, layout.checkpoint, 1001);
    writeVolumeDescriptor(blocks, layout.checkpoint + 1U, 2001);
    writeNxsb(blocks, layout);

    writeOmap(blocks, layout.container_omap, 501, layout.container_omap_tree);
    const std::vector<std::array<std::uint64_t, 4>> container_omap_entries = {
        {1001, kXid, 0, layout.volume0},
        {2001, kXid, 0, layout.volume1},
        {1002, kXid, 0, layout.volume0_omap},
        {2002, kXid, 0, layout.volume1_omap},
    };
    writeOmapTree(blocks, layout.container_omap_tree, layout.container_omap_tree,
                  container_omap_entries);

    writeApsb(blocks, layout.volume0, 1001, 0, 1002, 1003);
    writeOmap(blocks, layout.volume0_omap, 1002, layout.volume0_omap_tree);
    writeOmapTree(blocks, layout.volume0_omap_tree, layout.volume0_omap_tree, {
        {1003, kXid, 0, layout.volume0_root},
    });
    writeFsRoot(blocks, layout.volume0_root, 1003, 3001, 22, 2);

    writeApsb(blocks, layout.volume1, 2001, 1, 2002, 2003);
    writeOmap(blocks, layout.volume1_omap, 2002, layout.volume1_omap_tree);
    writeOmapTree(blocks, layout.volume1_omap_tree, layout.volume1_omap_tree, {
        {2003, kXid, 0, layout.volume1_root},
    });
    writeFsRoot(blocks, layout.volume1_root, 2003, 4001, 24, 2);
    return blocks;
}

inline std::vector<std::uint8_t> makeValidImage(const DiskLayout& layout = {}) {
    auto blocks = makeValidBlocks(layout);
    return flatten(blocks);
}

}  // namespace apfs_audit_test
