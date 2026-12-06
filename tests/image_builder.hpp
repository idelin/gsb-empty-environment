#pragma once

#include "hammer2_audit/hammer2_audit.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace h2test {

using h2audit::BlockRefView;
using h2audit::BlockType;
using h2audit::Code;
using h2audit::kBlockRefDataOffOffset;
using h2audit::kBlockRefSize;
using h2audit::kBlockSetCount;
using h2audit::kFreemapSlotSize;
using h2audit::kFreemapBlockSetOffset;
using h2audit::kMaxVolumeSlots;
using h2audit::kSrootBlockSetOffset;
using h2audit::kSupportedVolumeVersion;
using h2audit::kVolumeHeaderCrcDataSize;
using h2audit::kVolumeHeaderCrcOffset;
using h2audit::kVolumeHeaderMagic;
using h2audit::kVolumeHeaderMirrorTidOffset;
using h2audit::kVolumeHeaderSize;
using h2audit::kVolumeHeaderVersionOffset;
using h2audit::kVolumeHeaderVolumeSizeOffset;

inline void putU8(std::vector<std::uint8_t>& image, std::size_t offset,
                  std::uint8_t value) {
    image[offset] = value;
}

inline void putU16(std::vector<std::uint8_t>& image, std::size_t offset,
                   std::uint16_t value) {
    image[offset] = static_cast<std::uint8_t>(value & 0xFFU);
    image[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
}

inline void putU32(std::vector<std::uint8_t>& image, std::size_t offset,
                   std::uint32_t value) {
    for (unsigned byte = 0; byte < 4U; ++byte) {
        image[offset + byte] =
            static_cast<std::uint8_t>((value >> (8U * byte)) & 0xFFU);
    }
}

inline void putU64(std::vector<std::uint8_t>& image, std::size_t offset,
                   std::uint64_t value) {
    for (unsigned byte = 0; byte < 8U; ++byte) {
        image[offset + byte] =
            static_cast<std::uint8_t>((value >> (8U * byte)) & 0xFFU);
    }
}

inline std::uint64_t getU64(const std::vector<std::uint8_t>& image,
                             std::size_t offset) {
    std::uint64_t value = 0;
    for (unsigned byte = 0; byte < 8U; ++byte) {
        value |= static_cast<std::uint64_t>(image[offset + byte]) << (8U * byte);
    }
    return value;
}

struct RefSpec {
    std::uint8_t type = static_cast<std::uint8_t>(BlockType::Empty);
    std::uint8_t methods = 0;
    std::uint16_t flags = 0;
    std::uint64_t key = 0;
    std::uint64_t keybits = 0;
    std::uint64_t mirror_tid = 1;
    std::uint64_t data_off = 0;
    std::uint32_t data_crc = 0;

    static RefSpec block(BlockType type, std::uint64_t physical_offset,
                         std::uint8_t radix, std::uint64_t key = 0,
                         std::uint64_t keybits = 0,
                         std::uint64_t mirror_tid = 1,
                         std::uint32_t data_crc = 0) {
        RefSpec spec;
        spec.type = static_cast<std::uint8_t>(type);
        spec.key = key;
        spec.keybits = keybits;
        spec.mirror_tid = mirror_tid;
        spec.data_off =
            (physical_offset & ~std::uint64_t(0x3FULL)) |
            static_cast<std::uint64_t>(radix & 0x3FU);
        spec.data_crc = data_crc;
        return spec;
    }
};

inline void writeRef(std::vector<std::uint8_t>& image, std::uint64_t offset,
                     const RefSpec& spec) {
    const std::size_t position = static_cast<std::size_t>(offset);
    std::fill(image.begin() + position,
              image.begin() + position + kBlockRefSize, 0);
    putU8(image, position + 0, spec.type);
    putU8(image, position + 1, spec.methods);
    putU16(image, position + 2, spec.flags);
    putU64(image, position + 8, spec.key);
    putU64(image, position + 16, spec.keybits);
    putU64(image, position + 24, spec.mirror_tid);
    putU64(image, position + 32, spec.data_off);
    putU32(image, position + 40, spec.data_crc);
}

class ImageBuilder {
public:
    explicit ImageBuilder(std::uint64_t volume_size = 1ULL << 20)
        : volume_size_(volume_size),
          image_(static_cast<std::size_t>(volume_size), 0),
          cursor_(static_cast<std::uint64_t>(kMaxVolumeSlots) *
                  kVolumeHeaderSize) {}

    std::uint64_t allocate(std::uint8_t radix) {
        const std::uint64_t block_size = 1ULL << radix;
        const std::uint64_t aligned =
            (cursor_ + block_size - 1U) & ~(block_size - 1U);
        if (aligned + block_size > volume_size_) {
            throw std::runtime_error("test image allocation exceeds volume size");
        }
        cursor_ = aligned + block_size;
        return aligned;
    }

    void writeRefAt(std::uint64_t offset, const RefSpec& spec) {
        writeRef(image_, offset, spec);
    }

    void fillByte(std::uint64_t offset, std::uint64_t length,
                  std::uint8_t value) {
        std::fill(image_.begin() + static_cast<std::ptrdiff_t>(offset),
                  image_.begin() +
                      static_cast<std::ptrdiff_t>(offset + length),
                  value);
    }

    const std::vector<std::uint8_t>& image() const { return image_; }
    std::vector<std::uint8_t>& mutableImage() { return image_; }
    std::vector<std::uint8_t> takeImage() { return std::move(image_); }

    void writeHeader(std::uint32_t slot, std::uint64_t mirror_tid,
                     const std::array<RefSpec, kBlockSetCount>& sroot,
                     const std::array<RefSpec, kBlockSetCount>& freemap,
                     std::uint32_t version = kSupportedVolumeVersion) {
        const std::size_t base =
            static_cast<std::size_t>(slot) * kVolumeHeaderSize;
        putU64(image_, base + 0, kVolumeHeaderMagic);
        putU32(image_, base + kVolumeHeaderVersionOffset, version);
        putU64(image_, base + kVolumeHeaderMirrorTidOffset, mirror_tid);
        putU64(image_, base + kVolumeHeaderVolumeSizeOffset, volume_size_);
        for (std::uint32_t index = 0; index < kBlockSetCount; ++index) {
            writeRef(image_,
                     static_cast<std::uint64_t>(base) +
                         kSrootBlockSetOffset + index * kBlockRefSize,
                     sroot[index]);
            writeRef(image_,
                     static_cast<std::uint64_t>(base) +
                         kFreemapBlockSetOffset + index * kBlockRefSize,
                     freemap[index]);
        }
        const std::uint32_t crc =
            h2audit::crc32Ieee(image_.data() + base, kVolumeHeaderCrcDataSize);
        putU32(image_, base + kVolumeHeaderCrcOffset, crc);
    }

    void writeMirroredHeaders(
        const std::array<RefSpec, kBlockSetCount>& sroot,
        const std::array<RefSpec, kBlockSetCount>& freemap) {
        for (std::uint32_t slot = 0; slot < kMaxVolumeSlots; ++slot) {
            writeHeader(slot, 1000ULL + slot, sroot, freemap);
        }
    }

private:
    std::uint64_t volume_size_;
    std::vector<std::uint8_t> image_;
    std::uint64_t cursor_;
};

inline std::array<RefSpec, kBlockSetCount> oneRoot(const RefSpec& root) {
    std::array<RefSpec, kBlockSetCount> roots{};
    roots[0] = root;
    return roots;
}

inline void resealHeader(std::vector<std::uint8_t>& image,
                         std::uint32_t slot) {
    const std::size_t base = static_cast<std::size_t>(slot) * kVolumeHeaderSize;
    if (base + kVolumeHeaderSize > image.size()) {
        return;
    }
    if (getU64(image, base) != kVolumeHeaderMagic) {
        return;
    }
    const std::uint32_t crc =
        h2audit::crc32Ieee(image.data() + base, kVolumeHeaderCrcDataSize);
    putU32(image, base + kVolumeHeaderCrcOffset, crc);
}

inline void resealAllHeaders(std::vector<std::uint8_t>& image) {
    for (std::uint32_t slot = 0; slot < kMaxVolumeSlots; ++slot) {
        resealHeader(image, slot);
    }
}

enum class RootSet { Sroot, Freemap };

inline std::size_t rootRefOffset(std::uint32_t slot, RootSet set,
                                std::uint32_t index) {
    return static_cast<std::size_t>(slot) * kVolumeHeaderSize +
           (set == RootSet::Sroot ? kSrootBlockSetOffset
                                  : kFreemapBlockSetOffset) +
           index * kBlockRefSize;
}

inline void patchAllRootU64(std::vector<std::uint8_t>& image, RootSet set,
                            std::uint32_t index, std::uint32_t field_offset,
                            std::uint64_t value) {
    for (std::uint32_t slot = 0; slot < kMaxVolumeSlots; ++slot) {
        putU64(image, rootRefOffset(slot, set, index) + field_offset, value);
    }
    resealAllHeaders(image);
}

inline void patchAllRootU8(std::vector<std::uint8_t>& image, RootSet set,
                           std::uint32_t index, std::uint32_t field_offset,
                           std::uint8_t value) {
    for (std::uint32_t slot = 0; slot < kMaxVolumeSlots; ++slot) {
        image[rootRefOffset(slot, set, index) + field_offset] = value;
    }
    resealAllHeaders(image);
}

struct ValidLayout {
    std::vector<std::uint8_t> image;
    std::uint64_t sroot_indirect = 0;
    std::uint64_t inode = 0;
    std::uint64_t data = 0;
    std::uint64_t freemap_node = 0;
    std::uint64_t freemap_leaf = 0;
};

inline ValidLayout buildValidImage() {
    ImageBuilder builder;
    ValidLayout layout;
    const std::uint64_t first_physical_slot =
        static_cast<std::uint64_t>(kMaxVolumeSlots) *
        (kVolumeHeaderSize / kFreemapSlotSize);

    layout.sroot_indirect = builder.allocate(10);
    layout.inode = builder.allocate(9);
    layout.data = builder.allocate(8);
    layout.freemap_node = builder.allocate(10);
    layout.freemap_leaf = builder.allocate(14);

    const RefSpec data_ref =
        RefSpec::block(BlockType::Data, layout.data, 8, 0x10000ULL, 8, 101);
    builder.fillByte(layout.data, 256, 0xD5);
    builder.writeRefAt(layout.inode, data_ref);

    const RefSpec inode_ref = RefSpec::block(
        BlockType::Inode, layout.inode, 9, 0x10000ULL, 16, 102);
    builder.writeRefAt(layout.sroot_indirect, inode_ref);

    builder.fillByte(layout.freemap_leaf, 1ULL << 14, 0xFF);
    const RefSpec freemap_leaf_ref = RefSpec::block(
        BlockType::FreemapLeaf, layout.freemap_leaf, 14,
        first_physical_slot, 16, 110);
    builder.writeRefAt(layout.freemap_node, freemap_leaf_ref);

    const RefSpec freemap_node_ref = RefSpec::block(
        BlockType::FreemapNode, layout.freemap_node, 10, 0, 20, 111);
    const RefSpec sroot_root_ref = RefSpec::block(
        BlockType::Indirect, layout.sroot_indirect, 10, 0, 24, 103);

    builder.writeMirroredHeaders(oneRoot(sroot_root_ref),
                                 oneRoot(freemap_node_ref));
    layout.image = builder.takeImage();
    return layout;
}

inline std::vector<std::uint8_t> buildDagBombImage() {
    ImageBuilder builder;
    const std::uint64_t first_physical_slot =
        static_cast<std::uint64_t>(kMaxVolumeSlots) *
        (kVolumeHeaderSize / kFreemapSlotSize);

    const std::uint64_t root = builder.allocate(10);
    const std::uint64_t parent_one = builder.allocate(10);
    const std::uint64_t parent_two = builder.allocate(10);
    const std::uint64_t shared = builder.allocate(10);
    const std::uint64_t data_one = builder.allocate(8);
    const std::uint64_t data_two = builder.allocate(8);
    const std::uint64_t freemap_node = builder.allocate(10);
    const std::uint64_t freemap_leaf = builder.allocate(16);

    builder.fillByte(data_one, 256, 0xA1);
    builder.fillByte(data_two, 256, 0xA2);
    const RefSpec data_one_ref = RefSpec::block(
        BlockType::Data, data_one, 8, 0x100000ULL, 8, 7);
    const RefSpec data_two_ref = RefSpec::block(
        BlockType::Data, data_two, 8, 0x100100ULL, 8, 7);
    builder.writeRefAt(shared, data_one_ref);
    builder.writeRefAt(shared + kBlockRefSize, data_two_ref);

    const RefSpec shared_from_parent_one = RefSpec::block(
        BlockType::Indirect, shared, 10, 0x100000ULL, 10, 8);
    const RefSpec shared_from_parent_two = RefSpec::block(
        BlockType::Indirect, shared, 10, 0x200000ULL, 10, 8);
    builder.writeRefAt(parent_one, shared_from_parent_one);
    builder.writeRefAt(parent_two, shared_from_parent_two);

    const RefSpec parent_one_ref = RefSpec::block(
        BlockType::Indirect, parent_one, 10, 0x100000ULL, 16, 9);
    const RefSpec parent_two_ref = RefSpec::block(
        BlockType::Indirect, parent_two, 10, 0x200000ULL, 16, 9);
    builder.writeRefAt(root, parent_one_ref);
    builder.writeRefAt(root + kBlockRefSize, parent_two_ref);

    builder.fillByte(freemap_leaf, 1ULL << 16, 0xFF);
    const RefSpec freemap_leaf_ref = RefSpec::block(
        BlockType::FreemapLeaf, freemap_leaf, 16,
        first_physical_slot, 18, 10);
    builder.writeRefAt(freemap_node, freemap_leaf_ref);
    const RefSpec freemap_node_ref = RefSpec::block(
        BlockType::FreemapNode, freemap_node, 10, 0, 20, 11);

    const RefSpec root_ref =
        RefSpec::block(BlockType::Indirect, root, 10, 0, 24, 12);
    builder.writeMirroredHeaders(oneRoot(root_ref),
                                 oneRoot(freemap_node_ref));
    return builder.takeImage();
}

}  // namespace h2test
