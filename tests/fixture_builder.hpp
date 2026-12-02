#ifndef JV_FIXTURE_BUILDER_HPP
#define JV_FIXTURE_BUILDER_HPP

#include <cstdint>
#include <cstring>
#include <vector>

#include "jfsverify/dmap.hpp"
#include "jfsverify/superblock.hpp"
#include "jfsverify/verifier.hpp"
#include "jfsverify/xad.hpp"

// Shared synthetic JFS disk-image builder for the unit tests.  Every field
// is written with the same little-endian layout the library decodes, so the
// legal fixture is a genuine (if compact) three-level XTree + dmap image.
namespace jvfixture {

constexpr std::uint32_t kBlockSize = 4096;
constexpr std::uint32_t kImageBlocks = 1024;
constexpr std::size_t kImageSize =
    static_cast<std::size_t>(kImageBlocks) * kBlockSize;

constexpr std::size_t kPrimarySbOff = jfsverify::kPrimarySuperblockOffset;
constexpr std::size_t kBackupSbOff = jfsverify::kBackupSuperblockOffset;

constexpr std::size_t kInodeOff = 64U * kBlockSize;  // block 64
constexpr std::size_t kRootInInodeOff = 0x80;
constexpr std::size_t kRootOff = kInodeOff + kRootInInodeOff;  // 0x40080
constexpr std::uint64_t kRootInode = 2;

constexpr std::uint64_t kDmapPageBlock = 16;
constexpr std::uint64_t kDmapBaseBlock = 256;

constexpr std::uint64_t kP1Block = 100;
constexpr std::uint64_t kP2Block = 101;
constexpr std::uint64_t kL1Block = 200;
constexpr std::uint64_t kL2Block = 201;
constexpr std::uint64_t kL3Block = 202;
constexpr std::uint64_t kL4Block = 203;

class ImageWriter {
public:
    std::vector<std::uint8_t> data;

    explicit ImageWriter(std::size_t size = kImageSize) : data(size, 0) {}

    void put_bytes(std::size_t offset, const void* src, std::size_t length) {
        std::memcpy(data.data() + offset, src, length);
    }

    void u8(std::size_t offset, std::uint8_t value) { data[offset] = value; }

    void u16(std::size_t offset, std::uint16_t value) {
        data[offset + 0] = static_cast<std::uint8_t>(value & 0xFFU);
        data[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
    }

    void u32(std::size_t offset, std::uint32_t value) {
        for (int i = 0; i < 4; ++i) {
            data[offset + i] =
                static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFU);
        }
    }

    void u64(std::size_t offset, std::uint64_t value) {
        for (int i = 0; i < 8; ++i) {
            data[offset + i] =
                static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFU);
        }
    }

    void write_xad(std::size_t xad_offset, const jfsverify::Xad& xad) {
        jfsverify::encode_xad(data.data() + xad_offset, xad);
    }

    // Writes a 32-byte xtheader at node_offset (the node start).
    void write_header(std::size_t node_offset, std::uint8_t flag,
                      std::uint16_t next_index, std::uint16_t max_entry,
                      std::uint64_t next, std::uint64_t prev,
                      std::uint64_t self_address = 0,
                      std::uint32_t self_length = 0) {
        u64(node_offset + 0x00, next);
        u64(node_offset + 0x08, prev);
        u8(node_offset + 0x10, flag);
        u8(node_offset + 0x11, 0);  // rsrvd1
        u16(node_offset + 0x12, next_index);
        u16(node_offset + 0x14, max_entry);
        u16(node_offset + 0x16, 0);  // rsrvd2
        std::uint8_t pxd[8] = {0};
        jfsverify::encode_pxd(pxd, self_address, self_length);
        put_bytes(node_offset + 0x18, pxd, 8);
    }

    void write_superblock(std::size_t offset,
                          std::uint64_t size_blocks = kImageBlocks,
                          std::uint32_t ag_size = 256) {
        const char magic[4] = {'J', 'F', 'S', '1'};
        put_bytes(offset + jfsverify::kSbOffMagic, magic, 4);
        u32(offset + jfsverify::kSbOffVersion, jfsverify::kJfsVersion);
        u64(offset + jfsverify::kSbOffSize, size_blocks);
        u32(offset + jfsverify::kSbOffBsize, kBlockSize);
        u16(offset + jfsverify::kSbOffL2Bsize, 12);
        u16(offset + jfsverify::kSbOffL2Bfactor, 3);  // log2(4096/512)
        u32(offset + jfsverify::kSbOffPbsize, 512);
        u16(offset + jfsverify::kSbOffL2Pbsize, 9);
        u16(offset + 0x1e, 0);  // s_pad
        u32(offset + jfsverify::kSbOffAgsize, ag_size);
        u32(offset + 0x24, 0);  // s_flags
        u32(offset + 0x28, 0);  // s_state
    }

    std::size_t block_offset(std::uint64_t block) const {
        return static_cast<std::size_t>(block) * kBlockSize;
    }

    std::size_t xad_slot_offset(std::uint64_t node_block,
                                std::uint16_t slot) const {
        return block_offset(node_block) +
               static_cast<std::size_t>(slot) * jfsverify::kXadSize;
    }
};

// The six canonical leaf data extents.  Logical and physical lengths are
// equal (one xad maps `len` blocks on each side).  Physical ranges are
// disjoint and inside the dmap-covered [256,512) window.
struct CanonicalExtent {
    std::uint64_t logical_off;
    std::uint64_t length;
    std::uint64_t phys_start;
};

inline const std::vector<CanonicalExtent>& canonical_extents() {
    static const std::vector<CanonicalExtent> extents = {
        {0, 64, 260},    // L1 X1: logical [0,64)    phys [260,324)
        {64, 56, 324},   // L1 X2: logical [64,120)  phys [324,380)
        {120, 40, 380},  // L2 X3: logical [120,160) phys [380,420)
        {160, 24, 420},  // L2 X4: logical [160,184) phys [420,444)
        {256, 40, 444},  // L3 X5: logical [256,296) phys [444,484)
        {300, 20, 484},  // L4 X6: logical [300,320) phys [484,504)
    };
    return extents;
}

inline jfsverify::DmapGeometry canonical_dmap_geometry() {
    return jfsverify::DmapGeometry{8, 4};
}

// Constructs a decoded Xad from the semantic triple (logical offset,
// length, physical address); flag defaults to 0 for index/data entries.
inline jfsverify::Xad make_xad(std::uint64_t logical_offset,
                                std::uint64_t length,
                                std::uint64_t phys_addr,
                                std::uint8_t flag = 0) {
    return jfsverify::Xad{flag, logical_offset, length, phys_addr};
}

// Marks every block of the canonical extents as allocated in both bitmap
// copies and writes a self-consistent dmap page (nfree + recomputed stree).
inline void write_canonical_dmap(ImageWriter& writer) {
    const jfsverify::DmapGeometry geometry = canonical_dmap_geometry();
    const std::size_t page = writer.block_offset(kDmapPageBlock);

    std::vector<std::uint32_t> working(geometry.words, 0);
    for (const CanonicalExtent& extent : canonical_extents()) {
        for (std::uint64_t block = extent.phys_start;
             block < extent.phys_start + extent.length; ++block) {
            const std::uint64_t relative = block - kDmapBaseBlock;
            const std::uint32_t word =
                static_cast<std::uint32_t>(relative / 32U);
            const std::uint32_t bit =
                static_cast<std::uint32_t>(relative % 32U);
            working[word] |= (1U << bit);
        }
    }

    std::uint32_t free_blocks = 0;
    for (std::uint32_t block = 0; block < geometry.blocks(); ++block) {
        const std::uint32_t word = block / 32U;
        const std::uint32_t bit = block % 32U;
        if ((working[word] & (1U << bit)) == 0) {
            ++free_blocks;
        }
    }
    const std::vector<std::uint16_t> stree =
        jfsverify::compute_dmap_stree(working, geometry);

    writer.u32(page + jfsverify::kDmapOffNblocks, geometry.blocks());
    writer.u32(page + jfsverify::kDmapOffNfree, free_blocks);
    writer.u32(page + jfsverify::kDmapOffFlags, 0);
    writer.u32(page + jfsverify::kDmapOffReserved, 0);

    for (std::uint32_t word = 0; word < geometry.words; ++word) {
        const std::size_t persistent_off =
            page + jfsverify::dmap_persistent_offset(geometry) +
            static_cast<std::size_t>(word) * 4U;
        const std::size_t working_off =
            page + jfsverify::dmap_working_offset(geometry) +
            static_cast<std::size_t>(word) * 4U;
        writer.u32(persistent_off, working[word]);
        writer.u32(working_off, working[word]);
    }
    for (std::uint32_t node = 0; node < geometry.stree_nodes(); ++node) {
        writer.u16(page + jfsverify::dmap_stree_offset(geometry) +
                       static_cast<std::size_t>(node) * 2U,
                   stree[node]);
    }
}

struct CanonicalFixture {
    ImageWriter writer;
    jfsverify::VerificationPlan plan;
};

// Builds the legal image: primary+backup superblock, one inode with an
// inline root (level 1, internal), two external internal pages (level 2)
// and four linked leaf pages (level 3), plus a consistent dmap.
inline CanonicalFixture make_canonical_fixture() {
    CanonicalFixture fixture;
    ImageWriter& w = fixture.writer;

    w.write_superblock(kPrimarySbOff);
    w.write_superblock(kBackupSbOff);

    const std::uint8_t root_flag =
        jfsverify::kBtRoot | jfsverify::kBtInternal | jfsverify::kDxdIndex;
    const std::uint8_t internal_flag = jfsverify::kBtInternal;
    const std::uint8_t leaf_flag = jfsverify::kBtLeaf;

    // --- Inline root (level 1, internal) at kRootOff ---
    w.write_header(kRootOff, root_flag, /*next_index=*/4,
                   jfsverify::kXtRootMaxSlot, /*next=*/0, /*prev=*/0);
    w.write_xad(kRootOff + 2 * jfsverify::kXadSize,
                make_xad(0, 1, kP1Block));
    w.write_xad(kRootOff + 3 * jfsverify::kXadSize,
                make_xad(256, 1, kP2Block));

    // --- External internal page P1 (level 2) ---
    w.write_header(w.block_offset(kP1Block), internal_flag, 4,
                   jfsverify::kXtPageMaxSlot, 0, 0, kP1Block, 1);
    w.write_xad(w.xad_slot_offset(kP1Block, 2),
                make_xad(0, 1, kL1Block));
    w.write_xad(w.xad_slot_offset(kP1Block, 3),
                make_xad(120, 1, kL2Block));

    // --- External internal page P2 (level 2) ---
    w.write_header(w.block_offset(kP2Block), internal_flag, 4,
                   jfsverify::kXtPageMaxSlot, 0, 0, kP2Block, 1);
    w.write_xad(w.xad_slot_offset(kP2Block, 2),
                make_xad(256, 1, kL3Block));
    w.write_xad(w.xad_slot_offset(kP2Block, 3),
                make_xad(300, 1, kL4Block));

    // --- Leaf pages (level 3) with the global sibling chain L1->L2->L3->L4
    struct LeafBuild {
        std::uint64_t block;
        std::uint64_t next;
        std::uint64_t prev;
        std::uint16_t next_index;
        std::vector<jfsverify::Xad> xads;
    };
    const std::vector<LeafBuild> leaves = {
        {kL1Block, kL2Block, 0, 4,
         {make_xad(0, 64, 260), make_xad(64, 56, 324)}},
        {kL2Block, kL3Block, kL1Block, 4,
         {make_xad(120, 40, 380), make_xad(160, 24, 420)}},
        {kL3Block, kL4Block, kL2Block, 3, {make_xad(256, 40, 444)}},
        {kL4Block, 0, kL3Block, 3, {make_xad(300, 20, 484)}},
    };
    for (const LeafBuild& leaf : leaves) {
        w.write_header(w.block_offset(leaf.block), leaf_flag,
                       leaf.next_index, jfsverify::kXtPageMaxSlot, leaf.next,
                       leaf.prev, leaf.block, 1);
        for (std::size_t i = 0; i < leaf.xads.size(); ++i) {
            w.write_xad(w.xad_slot_offset(leaf.block,
                                          static_cast<std::uint16_t>(2 + i)),
                        leaf.xads[i]);
        }
    }

    write_canonical_dmap(w);

    fixture.plan.superblock.primary_offset = kPrimarySbOff;
    fixture.plan.superblock.backup_offset = kBackupSbOff;
    fixture.plan.trees.push_back(jfsverify::InodeTreeRef{kRootInode, kRootOff});
    jfsverify::DmapRef dmap_ref;
    dmap_ref.page_block = kDmapPageBlock;
    dmap_ref.base_block = kDmapBaseBlock;
    dmap_ref.geometry = canonical_dmap_geometry();
    fixture.plan.dmaps.push_back(dmap_ref);
    return fixture;
}

// --- Mutation helpers used by the negative tests ---

inline std::size_t dmap_stree_node_offset(std::uint32_t node) {
    const jfsverify::DmapGeometry geometry = canonical_dmap_geometry();
    return static_cast<std::size_t>(kDmapPageBlock) * kBlockSize +
           jfsverify::dmap_stree_offset(geometry) +
           static_cast<std::size_t>(node) * 2U;
}

inline std::size_t dmap_working_word_offset(std::uint32_t word) {
    const jfsverify::DmapGeometry geometry = canonical_dmap_geometry();
    return static_cast<std::size_t>(kDmapPageBlock) * kBlockSize +
           jfsverify::dmap_working_offset(geometry) +
           static_cast<std::size_t>(word) * 4U;
}

// Sets (or clears) the allocation bit of one physical block in both bitmap
// copies.  Call recompute_dmap_summary() afterwards to keep nfree/stree
// consistent with the modified bitmap.
inline void set_dmap_bit(std::vector<std::uint8_t>& image,
                         std::uint64_t physical_block, bool allocated) {
    const jfsverify::DmapGeometry geometry = canonical_dmap_geometry();
    const std::uint64_t relative = physical_block - kDmapBaseBlock;
    const std::uint32_t word = static_cast<std::uint32_t>(relative / 32U);
    const std::uint32_t bit = static_cast<std::uint32_t>(relative % 32U);
    const std::uint32_t mask = 1U << bit;
    for (std::size_t array_offset :
         {jfsverify::dmap_persistent_offset(geometry),
          jfsverify::dmap_working_offset(geometry)}) {
        const std::size_t off =
            static_cast<std::size_t>(kDmapPageBlock) * kBlockSize +
            array_offset + static_cast<std::size_t>(word) * 4U;
        std::uint32_t value = 0;
        value |= static_cast<std::uint32_t>(image[off + 0]);
        value |= static_cast<std::uint32_t>(image[off + 1]) << 8;
        value |= static_cast<std::uint32_t>(image[off + 2]) << 16;
        value |= static_cast<std::uint32_t>(image[off + 3]) << 24;
        if (allocated) {
            value |= mask;
        } else {
            value &= ~mask;
        }
        image[off + 0] = static_cast<std::uint8_t>(value & 0xFFU);
        image[off + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
        image[off + 2] = static_cast<std::uint8_t>((value >> 16) & 0xFFU);
        image[off + 3] = static_cast<std::uint8_t>((value >> 24) & 0xFFU);
    }
}

// Recomputes nfree and every stree node from the working bitmap and writes
// them back, producing a dmap that is internally consistent but may
// contradict the XTree.
inline void recompute_dmap_summary(std::vector<std::uint8_t>& image) {
    const jfsverify::DmapGeometry geometry = canonical_dmap_geometry();
    const std::size_t page =
        static_cast<std::size_t>(kDmapPageBlock) * kBlockSize;
    std::vector<std::uint32_t> working(geometry.words, 0);
    for (std::uint32_t word = 0; word < geometry.words; ++word) {
        const std::size_t off =
            page + jfsverify::dmap_working_offset(geometry) +
            static_cast<std::size_t>(word) * 4U;
        working[word] = static_cast<std::uint32_t>(image[off + 0]) |
                        (static_cast<std::uint32_t>(image[off + 1]) << 8) |
                        (static_cast<std::uint32_t>(image[off + 2]) << 16) |
                        (static_cast<std::uint32_t>(image[off + 3]) << 24);
    }
    std::uint32_t free_blocks = 0;
    for (std::uint32_t block = 0; block < geometry.blocks(); ++block) {
        const std::uint32_t word = block / 32U;
        const std::uint32_t bit = block % 32U;
        if ((working[word] & (1U << bit)) == 0) {
            ++free_blocks;
        }
    }
    const std::vector<std::uint16_t> stree =
        jfsverify::compute_dmap_stree(working, geometry);
    auto write_u32 = [&](std::size_t off, std::uint32_t value) {
        for (int i = 0; i < 4; ++i) {
            image[off + i] =
                static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFU);
        }
    };
    auto write_u16 = [&](std::size_t off, std::uint16_t value) {
        image[off + 0] = static_cast<std::uint8_t>(value & 0xFFU);
        image[off + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
    };
    write_u32(page + jfsverify::kDmapOffNfree, free_blocks);
    for (std::uint32_t node = 0; node < geometry.stree_nodes(); ++node) {
        write_u16(page + jfsverify::dmap_stree_offset(geometry) +
                      static_cast<std::size_t>(node) * 2U,
                  stree[node]);
    }
}

}  // namespace jvfixture

#endif  // JV_FIXTURE_BUILDER_HPP
