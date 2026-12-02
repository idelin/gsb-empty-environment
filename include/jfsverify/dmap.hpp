#ifndef JFSVERIFY_DMAP_HPP
#define JFSVERIFY_DMAP_HPP

#include <cstdint>
#include <vector>

#include "jfsverify/byte_image.hpp"
#include "jfsverify/diagnostics.hpp"

namespace jfsverify {

// Geometry of one dmap leaf page in the forensic model used here.
//
// The page carries the working and persistent 32-bit allocation bitmap
// words (bit == 1 means the block is allocated/in use, matching JFS),
// followed by a four-level binary buddy summary tree (stree) stored as
// little-endian u16 node values in heap order.  With levels=4 the tree has
// 2^4-1 = 15 nodes and 2^(4-1) = 8 leaf nodes; each leaf summarizes one
// 32-bit bitmap word, so words must equal stree_leaves().
struct DmapGeometry {
    std::uint32_t words = 8;    // number of u32 bitmap words per copy
    std::uint32_t levels = 4;    // binary tree height including the root

    std::uint32_t blocks() const { return words * 32U; }
    std::uint32_t stree_nodes() const { return (1U << levels) - 1U; }
    std::uint32_t stree_leaves() const { return 1U << (levels - 1U); }
    std::size_t bitmap_bytes() const { return static_cast<std::size_t>(words) * 4U; }
    std::size_t stree_bytes() const { return static_cast<std::size_t>(stree_nodes()) * 2U; }

    bool valid() const;
};

// On-disk layout of a dmap leaf page (all multi-byte fields LE).
constexpr std::size_t kDmapOffNblocks = 0x00;  // u32
constexpr std::size_t kDmapOffNfree = 0x04;    // u32
constexpr std::size_t kDmapOffFlags = 0x08;    // u32
constexpr std::size_t kDmapOffReserved = 0x0c; // u32
constexpr std::size_t kDmapHeaderBytes = 16;

// Byte offsets of the two bitmap copies and the stree within the page.
inline std::size_t dmap_persistent_offset(const DmapGeometry& g) {
    (void)g;
    return kDmapHeaderBytes;
}
inline std::size_t dmap_working_offset(const DmapGeometry& g) {
    return kDmapHeaderBytes + g.bitmap_bytes();
}
inline std::size_t dmap_stree_offset(const DmapGeometry& g) {
    return kDmapHeaderBytes + 2U * g.bitmap_bytes();
}
inline std::size_t dmap_total_bytes(const DmapGeometry& g) {
    return dmap_stree_offset(g) + g.stree_bytes();
}

struct DmapPage {
    std::uint64_t block_address = 0;  // fs block where the page lives
    std::size_t image_offset = 0;     // byte offset in the image
    std::uint64_t base_block = 0;     // first aggregate block covered by bitmap
    std::uint32_t nblocks = 0;
    std::uint32_t nfree = 0;
    std::uint32_t flags = 0;
    DmapGeometry geometry;
    std::vector<std::uint32_t> persistent_bitmap;
    std::vector<std::uint32_t> working_bitmap;
    std::vector<std::uint16_t> stree;
};

// Parses a dmap leaf page located at block_address * block_size.
// base_block is the first physical block described by the bitmap (the
// bitmap index of physical block B is B - base_block).
bool parse_dmap(const ImageView& image, std::uint64_t block_address,
                std::uint32_t block_size, std::uint64_t base_block,
                const DmapGeometry& geometry, DmapPage& page, Report& report);

// Computes the exact stree node values: node i stores the longest run of
// free (zero) bits inside the block interval represented by that heap
// node.  The result has geometry.stree_nodes() entries.
std::vector<std::uint16_t> compute_dmap_stree(
    const std::vector<std::uint32_t>& bitmap, const DmapGeometry& geometry);

// Longest consecutive run of zero bits in [first_block, last_block)
// relative to the bitmap base (block indices are bitmap-relative).
std::uint32_t longest_free_run(const std::vector<std::uint32_t>& bitmap,
                               std::uint32_t first_block,
                               std::uint32_t last_block);

// Full dmap self-consistency: geometry, nfree, working/persistent copies
// and every stree node against the recomputed values.
void verify_dmap_self(const DmapPage& page, Report& report);

// Returns true if bitmap-relative block `relative_block` is marked
// allocated (bit == 1).  Out-of-range blocks return false.
bool dmap_block_allocated(const DmapPage& page,
                          std::uint64_t relative_block);

// Finds the dmap page whose covered range [base_block, base_block+nblocks)
// contains physical block `block`.  Returns nullptr when uncovered.
const DmapPage* find_covering_dmap(const std::vector<DmapPage>& pages,
                                   std::uint64_t block);

// Checks every block of a physical extent against the covering dmap.
// Emits DMAP_BLOCK_UNCOVERED / DMAP_BLOCK_FREE_REFERENCE diagnostics.
void verify_extent_allocation(const std::vector<DmapPage>& pages,
                              std::uint64_t inode,
                              std::uint64_t logical_offset,
                              std::uint64_t phys_start,
                              std::uint64_t length, Report& report);

}  // namespace jfsverify

#endif  // JFSVERIFY_DMAP_HPP
