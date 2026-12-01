#pragma once

// Faithful minimal Btrfs image builder used by the unit tests and by the
// btrfs-fixture generator tool. Every image produced here has internally
// consistent checksums unless the caller mutates bytes after finish().

#include "btrfs_format.hpp"
#include "byte_codec.hpp"
#include "checksums.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace btrfs_guard::fixture {

namespace fmt = btrfs_guard::fmt;
namespace codec = btrfs_guard::codec;

constexpr std::uint64_t kImageSize = 4ULL * 1024ULL * 1024ULL;
constexpr std::uint64_t kSysLogical = 0x00020000ULL;
constexpr std::uint64_t kSysPhysical = 0x00020000ULL;
constexpr std::uint64_t kSysLength = 0x00100000ULL;
constexpr std::uint64_t kChunkRoot = 0x00020000ULL;
constexpr std::uint64_t kRootChunkLogical = 0x00200000ULL;
constexpr std::uint64_t kRootChunkPhysical = 0x00200000ULL;
constexpr std::uint64_t kRootChunkLength = 0x00100000ULL;
constexpr std::uint64_t kRootInternal = 0x00201000ULL;
constexpr std::uint64_t kLeafA = 0x00202000ULL;
constexpr std::uint64_t kLeafB = 0x00203000ULL;
constexpr std::uint64_t kP1 = 0x00204000ULL;
constexpr std::uint64_t kP2 = 0x00205000ULL;

constexpr std::uint64_t kRootTreeOwner = 1ULL;
constexpr std::uint64_t kChunkTreeOwner = 4ULL;
constexpr std::uint8_t kRootItemKeyType = 132U;

struct StripeSpec {
    std::uint64_t devid = 1;
    std::uint64_t physical = 0;
};

struct ChunkSpec {
    std::uint64_t logical = 0;
    std::uint64_t length = 0;
    std::uint64_t stripe_length = 65536;
    std::uint64_t type = fmt::kBlockGroupMetadata;
    std::uint16_t sub_stripes = 0;
    std::vector<StripeSpec> stripes;
};

std::vector<std::uint8_t> serializeChunkBody(const ChunkSpec& chunk) {
    const std::size_t size =
        fmt::kChunkFixedSize +
        chunk.stripes.size() * fmt::kStripeSize;
    std::vector<std::uint8_t> out(size, 0);
    std::uint8_t* ch = out.data();

    codec::storeLe64(ch + fmt::kChunkLength, chunk.length);
    codec::storeLe64(ch + fmt::kChunkOwner, 0);
    codec::storeLe64(ch + fmt::kChunkStripeLen, chunk.stripe_length);
    codec::storeLe64(ch + fmt::kChunkType, chunk.type);
    codec::storeLe32(ch + fmt::kChunkIoAlign, 4096U);
    codec::storeLe16(ch + fmt::kChunkNumStripes,
                     static_cast<std::uint16_t>(chunk.stripes.size()));
    codec::storeLe16(ch + fmt::kChunkSubStripes, chunk.sub_stripes);

    for (std::size_t i = 0; i < chunk.stripes.size(); ++i) {
        std::uint8_t* stripe =
            ch + fmt::kChunkFixedSize + i * fmt::kStripeSize;
        codec::storeLe64(stripe + fmt::kStripeDevid,
                         chunk.stripes[i].devid);
        codec::storeLe64(stripe + fmt::kStripePhysicalOffset,
                         chunk.stripes[i].physical);
    }
    return out;
}

// sys_chunk_array entry: btrfs_disk_key followed by the chunk body.
std::vector<std::uint8_t> serializeChunkEntry(const ChunkSpec& chunk) {
    const std::vector<std::uint8_t> body = serializeChunkBody(chunk);
    std::vector<std::uint8_t> out(fmt::kDiskKeySize + body.size(), 0);
    std::uint8_t* base = out.data();
    codec::storeLe64(base + fmt::kKeyObjectid, 0);
    base[fmt::kKeyType] = fmt::kKeyTypeChunkItem;
    codec::storeLe64(base + fmt::kKeyOffset, chunk.logical);
    std::memcpy(base + fmt::kDiskKeySize, body.data(), body.size());
    return out;
}

struct LeafItemSpec {
    std::uint64_t objectid = 0;
    std::uint8_t type = fmt::kKeyTypeChunkItem;
    std::uint64_t key_offset = 0;
    std::uint32_t data_offset = 0; // 0 => auto-pack from node end
    std::uint32_t data_size = 0;
    std::vector<std::uint8_t> data;
};

struct KeyPtrSpec {
    std::uint64_t objectid;
    std::uint8_t type;
    std::uint64_t key_offset;
    std::uint64_t blockptr;
    std::uint64_t generation = 1;
};

class ImageBuilder {
public:
    ImageBuilder(std::uint64_t image_size = kImageSize,
                 std::uint32_t nodesize = 4096,
                 std::uint16_t csum_type = 0)
        : buffer_(static_cast<std::size_t>(image_size), 0),
          nodesize_(nodesize), csum_type_(csum_type) {
        fsid_ = std::array<std::uint8_t, 16>{
            0x10, 0x21, 0x32, 0x43, 0x54, 0x65, 0x76, 0x87,
            0x98, 0xA9, 0xBA, 0xCB, 0xDC, 0xED, 0xFE, 0x0F};
    }

    std::uint8_t* at(std::uint64_t offset) {
        return buffer_.data() + static_cast<std::size_t>(offset);
    }

    void putU8(std::uint64_t offset, std::uint8_t value) {
        at(offset)[0] = value;
    }
    void putU16(std::uint64_t offset, std::uint16_t value) {
        codec::storeLe16(at(offset), value);
    }
    void putU32(std::uint64_t offset, std::uint32_t value) {
        codec::storeLe32(at(offset), value);
    }
    void putU64(std::uint64_t offset, std::uint64_t value) {
        codec::storeLe64(at(offset), value);
    }

    void writeSuperblock(std::uint64_t root, std::uint64_t chunk_root,
                         std::uint8_t root_level,
                         std::uint8_t chunk_root_level,
                         const std::vector<std::uint8_t>& sys_array,
                         std::uint64_t total_bytes) {
        const std::uint64_t sb = fmt::kSuperblockPhysical;
        std::memcpy(at(sb + fmt::kSbFsUuid), fsid_.data(), fsid_.size());
        putU64(sb + fmt::kSbBytenr, fmt::kSuperblockPhysical);
        putU64(sb + fmt::kSbFlags, 1ULL);
        std::memcpy(at(sb + fmt::kSuperblockMagicOffset),
                    fmt::kSuperblockMagic, fmt::kMagicSize);
        putU64(sb + fmt::kSbGeneration, 1ULL);
        putU64(sb + fmt::kSbRoot, root);
        putU64(sb + fmt::kSbChunkRoot, chunk_root);
        putU64(sb + fmt::kSbTotalBytes, total_bytes);
        putU64(sb + fmt::kSbNumDevices, 1ULL);
        putU32(sb + fmt::kSbSectorsize, 4096U);
        putU32(sb + fmt::kSbNodesize, nodesize_);
        putU32(sb + fmt::kSbLeafsize, nodesize_);
        putU32(sb + fmt::kSbStripesize, 65536U);
        putU32(sb + fmt::kSbSysChunkArraySize,
               static_cast<std::uint32_t>(sys_array.size()));
        if (!sys_array.empty()) {
            std::memcpy(at(sb + fmt::kSbSysChunkArray), sys_array.data(),
                        sys_array.size());
        }
        putU16(sb + fmt::kSbCsumType, csum_type_);
        putU8(sb + fmt::kSbRootLevel, root_level);
        putU8(sb + fmt::kSbChunkRootLevel, chunk_root_level);
        putU64(sb + fmt::kSbDevItemDevid, 1ULL);
        putU64(sb + fmt::kSbDevItemTotalBytes, total_bytes);
    }

    void writeNodeHeader(std::uint64_t physical, std::uint64_t bytenr,
                         std::uint8_t level, std::uint32_t nritems,
                         std::uint64_t owner) {
        regions_.push_back(NodeRegion{physical, nodesize_});
        std::memset(at(physical), 0, static_cast<std::size_t>(nodesize_));
        std::memcpy(at(physical + fmt::kHeaderFsUuid), fsid_.data(),
                    fsid_.size());
        putU64(physical + fmt::kHeaderBytenr, bytenr);
        putU64(physical + fmt::kHeaderFlags, 1ULL);
        putU64(physical + fmt::kHeaderOwner, owner);
        putU32(physical + fmt::kHeaderNritems, nritems);
        putU8(physical + fmt::kHeaderLevel, level);
    }

    void writeLeaf(std::uint64_t physical, std::uint64_t logical,
                   std::uint64_t owner, std::vector<LeafItemSpec> items) {
        writeNodeHeader(physical, logical, 0,
                        static_cast<std::uint32_t>(items.size()), owner);
        std::uint32_t cursor = nodesize_;
        for (std::size_t i = 0; i < items.size(); ++i) {
            LeafItemSpec& item = items[i];
            if (!item.data.empty() && item.data_size == 0U) {
                item.data_size =
                    static_cast<std::uint32_t>(item.data.size());
            }
            if (item.data_offset == 0U && item.data_size != 0U) {
                cursor = static_cast<std::uint32_t>(cursor - item.data_size);
                item.data_offset = cursor;
            }

            std::uint8_t* header =
                at(physical + fmt::kHeaderSize +
                   i * static_cast<std::size_t>(fmt::kItemSize));
            codec::storeLe64(header + fmt::kKeyObjectid, item.objectid);
            header[fmt::kKeyType] = item.type;
            codec::storeLe64(header + fmt::kKeyOffset, item.key_offset);
            codec::storeLe32(header + fmt::kItemDataOffset,
                             item.data_offset);
            codec::storeLe32(header + fmt::kItemDataSize, item.data_size);

            if (!item.data.empty()) {
                std::memcpy(at(physical + item.data_offset),
                            item.data.data(), item.data.size());
            }
        }
    }

    void writeInternal(std::uint64_t physical, std::uint64_t logical,
                       std::uint8_t level, std::uint64_t owner,
                       const std::vector<KeyPtrSpec>& pointers,
                       std::uint64_t bytenr_override = 0) {
        const std::uint64_t header_bytenr =
            (bytenr_override != 0) ? bytenr_override : logical;
        writeNodeHeader(physical, header_bytenr, level,
                        static_cast<std::uint32_t>(pointers.size()), owner);
        for (std::size_t i = 0; i < pointers.size(); ++i) {
            const KeyPtrSpec& pointer = pointers[i];
            std::uint8_t* header =
                at(physical + fmt::kHeaderSize +
                   i * static_cast<std::size_t>(fmt::kKeyPtrSize));
            codec::storeLe64(header + fmt::kKeyObjectid, pointer.objectid);
            header[fmt::kKeyType] = pointer.type;
            codec::storeLe64(header + fmt::kKeyOffset, pointer.key_offset);
            codec::storeLe64(header + fmt::kKeyPtrBlockptr,
                             pointer.blockptr);
            codec::storeLe64(header + fmt::kKeyPtrGeneration,
                             pointer.generation);
        }
    }

    std::vector<std::uint8_t> finish() {
        for (const NodeRegion& region : regions_) {
            std::uint8_t* node = at(region.physical);
            std::uint8_t digest[fmt::kCsumSize] = {};
            btrfs_guard::checksum::computeDigest(
                csum_type_, node + fmt::kCsumSize,
                static_cast<std::size_t>(region.size) - fmt::kCsumSize,
                digest);
            std::memcpy(node + fmt::kHeaderCsum, digest, fmt::kCsumSize);
        }

        std::uint8_t* sb = at(fmt::kSuperblockPhysical);
        std::uint8_t digest[fmt::kCsumSize] = {};
        btrfs_guard::checksum::computeDigest(
            csum_type_, sb + fmt::kSuperblockCsumStart,
            fmt::kSuperblockCsumEnd - fmt::kSuperblockCsumStart, digest);
        std::memcpy(sb + fmt::kSbCsum, digest, fmt::kCsumSize);
        return buffer_;
    }

private:
    struct NodeRegion {
        std::uint64_t physical;
        std::uint32_t size;
    };

    std::vector<std::uint8_t> buffer_;
    std::array<std::uint8_t, 16> fsid_{};
    std::uint32_t nodesize_;
    std::uint16_t csum_type_;
    std::vector<NodeRegion> regions_;
};

ChunkSpec sysChunkSpec() {
    ChunkSpec chunk;
    chunk.logical = kSysLogical;
    chunk.length = kSysLength;
    chunk.type = fmt::kBlockGroupSystem;
    chunk.stripes.push_back(StripeSpec{1, kSysPhysical});
    return chunk;
}

ChunkSpec rootChunkSpec() {
    ChunkSpec chunk;
    chunk.logical = kRootChunkLogical;
    chunk.length = kRootChunkLength;
    chunk.type = fmt::kBlockGroupMetadata;
    chunk.stripes.push_back(StripeSpec{1, kRootChunkPhysical});
    return chunk;
}

LeafItemSpec chunkLeafItem(const ChunkSpec& chunk) {
    LeafItemSpec item;
    item.objectid = 0;
    item.type = fmt::kKeyTypeChunkItem;
    item.key_offset = chunk.logical;
    item.data = serializeChunkBody(chunk);
    return item;
}

void writeChunkStage(ImageBuilder& builder, std::uint64_t root_bytenr,
                     std::uint8_t root_level,
                     const std::vector<ChunkSpec>& extra_chunks = {}) {
    const ChunkSpec sys_chunk = sysChunkSpec();
    const ChunkSpec root_chunk = rootChunkSpec();

    std::vector<LeafItemSpec> items;
    items.push_back(chunkLeafItem(sys_chunk));
    items.push_back(chunkLeafItem(root_chunk));
    for (const ChunkSpec& extra : extra_chunks) {
        items.push_back(chunkLeafItem(extra));
    }
    builder.writeLeaf(kChunkRoot, kChunkRoot, kChunkTreeOwner,
                      std::move(items));

    const std::vector<std::uint8_t> sys_array =
        serializeChunkEntry(sys_chunk);
    builder.writeSuperblock(root_bytenr, kChunkRoot, root_level, 0,
                            sys_array, kImageSize);
}

void writeStandardRootTree(ImageBuilder& builder) {
    const std::vector<KeyPtrSpec> root_pointers = {
        KeyPtrSpec{1, kRootItemKeyType, 0, kLeafA, 1},
        KeyPtrSpec{256, 84, 0, kLeafB, 1},
    };
    builder.writeInternal(kRootInternal, kRootInternal, 1, kRootTreeOwner,
                           root_pointers);

    LeafItemSpec leaf_a;
    leaf_a.objectid = 1;
    leaf_a.type = kRootItemKeyType;
    leaf_a.key_offset = 0;
    leaf_a.data.assign(128, 0xAA);
    builder.writeLeaf(kLeafA, kLeafA, kRootTreeOwner, {leaf_a});

    LeafItemSpec leaf_b0;
    leaf_b0.objectid = 256;
    leaf_b0.type = 84;
    leaf_b0.key_offset = 0;
    leaf_b0.data.assign(64, 0xBB);
    LeafItemSpec leaf_b1;
    leaf_b1.objectid = 256;
    leaf_b1.type = 84;
    leaf_b1.key_offset = 1;
    leaf_b1.data.assign(128, 0xCC);
    builder.writeLeaf(kLeafB, kLeafB, kRootTreeOwner,
                      {leaf_b0, leaf_b1});
}

std::vector<std::uint8_t> buildCompliant(std::uint16_t csum_type = 0) {
    ImageBuilder builder(kImageSize, 4096, csum_type);
    writeChunkStage(builder, kRootInternal, 1);
    writeStandardRootTree(builder);
    return builder.finish();
}

std::vector<std::uint8_t> buildCycle() {
    ImageBuilder builder(kImageSize, 4096, 0);
    writeChunkStage(builder, kRootInternal, 1);
    const std::vector<KeyPtrSpec> self_pointer = {
        KeyPtrSpec{1, kRootItemKeyType, 0, kRootInternal, 1},
    };
    builder.writeInternal(kRootInternal, kRootInternal, 1,
                           kRootTreeOwner, self_pointer);
    return builder.finish();
}

enum class LeafAttack { Overlap, HeaderIntrusion, OutOfBounds };

std::vector<std::uint8_t> buildLeafAttack(LeafAttack attack) {
    ImageBuilder builder(kImageSize, 4096, 0);
    writeChunkStage(builder, kRootInternal, 1);
    const std::vector<KeyPtrSpec> pointers = {
        KeyPtrSpec{1, kRootItemKeyType, 0, kLeafB, 1},
    };
    builder.writeInternal(kRootInternal, kRootInternal, 1,
                           kRootTreeOwner, pointers);

    std::vector<LeafItemSpec> items;
    if (attack == LeafAttack::Overlap) {
        LeafItemSpec first;
        first.objectid = 1;
        first.type = kRootItemKeyType;
        first.key_offset = 0;
        first.data_offset = 4096U - 200U;
        first.data_size = 150U;
        LeafItemSpec second;
        second.objectid = 1;
        second.type = kRootItemKeyType;
        second.key_offset = 1;
        second.data_offset = 4096U - 120U;
        second.data_size = 100U;
        items = {first, second};
    } else if (attack == LeafAttack::HeaderIntrusion) {
        LeafItemSpec bad;
        bad.objectid = 1;
        bad.type = kRootItemKeyType;
        bad.key_offset = 0;
        bad.data_offset = 120U;
        bad.data_size = 64U;
        items = {bad};
    } else {
        LeafItemSpec bad;
        bad.objectid = 1;
        bad.type = kRootItemKeyType;
        bad.key_offset = 0;
        bad.data_offset = 4086U;
        bad.data_size = 30U;
        items = {bad};
    }
    builder.writeLeaf(kLeafB, kLeafB, kRootTreeOwner, std::move(items));
    return builder.finish();
}

std::vector<std::uint8_t> buildSharedChild() {
    ImageBuilder builder(kImageSize, 4096, 0);
    writeChunkStage(builder, kRootInternal, 2);
    const std::vector<KeyPtrSpec> root_pointers = {
        KeyPtrSpec{1, kRootItemKeyType, 0, kP1, 1},
        KeyPtrSpec{2, kRootItemKeyType, 1, kP2, 1},
    };
    builder.writeInternal(kRootInternal, kRootInternal, 2, kRootTreeOwner,
                           root_pointers);
    const std::vector<KeyPtrSpec> shared_pointer = {
        KeyPtrSpec{1, kRootItemKeyType, 0, kLeafA, 1},
    };
    builder.writeInternal(kP1, kP1, 1, kRootTreeOwner, shared_pointer);
    builder.writeInternal(kP2, kP2, 1, kRootTreeOwner, shared_pointer);
    LeafItemSpec shared_leaf;
    shared_leaf.objectid = 1;
    shared_leaf.type = kRootItemKeyType;
    shared_leaf.key_offset = 0;
    shared_leaf.data.assign(32, 0x01);
    builder.writeLeaf(kLeafA, kLeafA, kRootTreeOwner, {shared_leaf});
    return builder.finish();
}

std::vector<std::uint8_t> buildChunkAttack(const std::string& kind) {
    ChunkSpec evil;
    evil.type = fmt::kBlockGroupMetadata;
    if (kind == "physical-oob") {
        evil.logical = 0x00500000ULL;
        evil.length = 0x1000ULL;
        evil.stripes.push_back(StripeSpec{1, kImageSize - 64ULL});
    } else if (kind == "logical-overflow") {
        evil.logical = UINT64_MAX - 0x100ULL;
        evil.length = 0x200ULL;
        evil.stripes.push_back(StripeSpec{1, 0x00300000ULL});
    } else if (kind == "logical-overlap") {
        evil.logical = kRootChunkLogical + 100ULL;
        evil.length = 0x1000ULL;
        evil.stripes.push_back(StripeSpec{1, 0x00210000ULL});
    } else {
        return {};
    }
    ImageBuilder builder(kImageSize, 4096, 0);
    writeChunkStage(builder, kRootInternal, 1, {evil});
    writeStandardRootTree(builder);
    return builder.finish();
}

} // namespace btrfs_guard::fixture
