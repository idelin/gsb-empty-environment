#ifndef JFSVERIFY_XTREE_HPP
#define JFSVERIFY_XTREE_HPP

#include <cstdint>
#include <string>
#include <vector>

#include "jfsverify/byte_image.hpp"
#include "jfsverify/diagnostics.hpp"
#include "jfsverify/xad.hpp"

namespace jfsverify {

struct TreeLimits {
    unsigned max_depth = 16;
    std::size_t max_nodes_per_inode = 4096;
    std::size_t max_leaf_chain_nodes = 8192;
    std::uint64_t logical_address_space = kMaxLogicalBlocks;
};

// Points at the inline xtroot_t (288-byte union) embedded in an inode
// image.  root_image_offset is the byte offset of the xtroot_t start.
struct InodeTreeRef {
    std::uint64_t inode = 0;
    std::size_t root_image_offset = 0;
};

struct XtHeader {
    std::uint64_t next = 0;       // header.next: next sibling leaf block
    std::uint64_t prev = 0;       // header.prev: previous sibling leaf block
    std::uint8_t flag = 0;        // BT_ROOT / BT_LEAF / BT_INTERNAL bits
    std::uint16_t next_index = 0;  // next free slot index (== entry count base)
    std::uint16_t max_entry = 0;   // exclusive slot capacity
    std::uint16_t reserved2 = 0;
    Pxd self;                     // header.self: this page's own extent
};

struct XtNode {
    std::uint64_t location_key = 0;  // external block, or kInlineRootKey
    std::size_t image_offset = 0;
    bool is_inline_root = false;
    XtHeader header;
    std::vector<Xad> entries;
    std::uint64_t min_logical_key = 0;
    std::uint64_t max_logical_end = 0;

    bool has_flag(std::uint8_t bit) const { return (header.flag & bit) != 0; }
    bool is_leaf() const { return (header.flag & kBtLeaf) != 0; }
    bool is_internal() const { return (header.flag & kBtInternal) != 0; }
};

constexpr std::uint64_t kInlineRootKey = UINT64_C(0xFFFFFFFFFFFFFFFF);

struct ExtentRecord {
    std::uint64_t inode = 0;
    std::uint64_t logical_offset = 0;
    std::uint64_t length = 0;
    std::uint64_t phys_start = 0;
    std::uint64_t phys_end = 0;
    std::uint64_t node_key = 0;
};

struct ByteRange {
    std::uint64_t start = 0;
    std::uint64_t end = 0;  // exclusive
};

// Collects every active leaf data extent across all verified inode trees
// and checks global physical non-overlap.
class ExtentIndex {
public:
    void add(const ExtentRecord& record);
    const std::vector<ExtentRecord>& records() const noexcept {
        return records_;
    }
    void check_overlaps(Report& report) const;

private:
    std::vector<ExtentRecord> records_;
};

// Verifies one inode XTree starting at the inline xtroot_t.  Performs the
// full multi-level walk with cycle/depth/budget guards, node-local key and
// overlap rules, parent separator containment, physical range checks and
// the leaf sibling doubly-linked list validation.  Leaf data extents are
// appended to extent_index; visited node byte ranges are appended to
// visited_nodes (when non-null) for metadata-overlap analysis.
bool verify_xtree_root(const ImageView& image, std::size_t root_offset,
                       std::uint64_t inode, std::uint32_t block_size,
                       std::uint64_t aggregate_blocks,
                       const TreeLimits& limits, ExtentIndex& extent_index,
                       Report& report,
                       std::vector<ByteRange>* visited_nodes = nullptr);

// Exposed for unit tests: decodes a 32-byte xtheader from a node view.
bool decode_xt_header(const ImageView& node, XtHeader& header);

}  // namespace jfsverify

#endif  // JFSVERIFY_XTREE_HPP
