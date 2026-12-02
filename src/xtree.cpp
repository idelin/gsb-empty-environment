#include "jfsverify/xtree.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace jfsverify {

void ExtentIndex::add(const ExtentRecord& record) {
    records_.push_back(record);
}

void ExtentIndex::check_overlaps(Report& report) const {
    for (std::size_t i = 0; i < records_.size(); ++i) {
        for (std::size_t j = i + 1; j < records_.size(); ++j) {
            const ExtentRecord& a = records_[i];
            const ExtentRecord& b = records_[j];
            if (a.phys_start < b.phys_end && b.phys_start < a.phys_end) {
                const bool cross_inode = a.inode != b.inode;
                std::ostringstream message;
                message << "physical extent overlap: inode=" << a.inode
                        << " logical off=" << a.logical_offset
                        << " phys [" << a.phys_start << ',' << a.phys_end
                        << ") overlaps inode=" << b.inode
                        << " logical off=" << b.logical_offset
                        << " phys [" << b.phys_start << ',' << b.phys_end << ')';
                report.error(IssueCode::PhysicalExtentOverlap, message.str(),
                             cross_inode ? "cross-inode overlap"
                                         : "same-inode cross-node overlap");
            }
        }
    }
}

bool decode_xt_header(const ImageView& node, XtHeader& header) {
    XtHeader decoded;
    std::uint8_t reserved1 = 0;
    std::uint8_t self_bytes[kXadSize / 2] = {0};
    if (!node.get_le64(0, decoded.next) ||
        !node.get_le64(8, decoded.prev) ||
        !node.get_u8(16, decoded.flag) ||
        !node.get_u8(17, reserved1) ||
        !node.get_le16(18, decoded.next_index) ||
        !node.get_le16(20, decoded.max_entry) ||
        !node.get_le16(22, decoded.reserved2) ||
        !node.read_bytes(24, self_bytes, sizeof(self_bytes))) {
        return false;
    }
    decoded.self = decode_pxd(self_bytes);
    header = decoded;
    return true;
}

namespace {

class XTreeChecker {
public:
    XTreeChecker(const ImageView& image, std::uint64_t inode,
                 std::uint32_t block_size, std::uint64_t aggregate_blocks,
                 const TreeLimits& limits, ExtentIndex& extent_index,
                 Report& report,
                 std::vector<ByteRange>* visited_nodes)
        : image_(image),
          report_(report),
          block_size_(block_size),
          aggregate_blocks_(aggregate_blocks),
          limits_(limits),
          inode_(inode),
          extent_index_(extent_index),
          visited_nodes_(visited_nodes) {}

    bool run(std::size_t root_offset) {
        ImageView root_view;
        const std::string ctx = root_context(root_offset);
        if (!image_.slice(root_offset, kXtRootBytes, root_view)) {
            report_.error(IssueCode::NodeTruncated,
                          "inline xtroot_t region (" +
                              std::to_string(kXtRootBytes) + " bytes) at "
                              "image offset " +
                              std::to_string(root_offset) + " is truncated",
                          ctx);
            return false;
        }
        if (visited_nodes_ != nullptr) {
            visited_nodes_->push_back(
                ByteRange{root_offset, root_offset + kXtRootBytes});
        }
        XtNode root;
        if (!parse_node(root_view, kInlineRootKey, root_offset, true, root)) {
            return false;
        }
        visit_node(root, 0, limits_.logical_address_space, 0, true);
        verify_leaf_chain();
        return report_.ok();
    }

private:
    const ImageView& image_;
    Report& report_;
    std::uint32_t block_size_;
    std::uint64_t aggregate_blocks_;
    const TreeLimits& limits_;
    std::uint64_t inode_;
    ExtentIndex& extent_index_;
    std::vector<ByteRange>* visited_nodes_;

    std::unordered_set<std::uint64_t> visited_keys_;
    std::vector<XtNode> leaves_;
    std::size_t node_count_ = 0;

    std::string root_context(std::size_t root_offset) const {
        std::ostringstream out;
        out << "inode=" << inode_ << " inline xtroot @image 0x" << std::hex
            << root_offset << std::dec;
        return out.str();
    }

    std::string tree_context() const {
        return "inode=" + std::to_string(inode_) + " xtree";
    }

    std::string node_context(const XtNode& node) const {
        std::ostringstream out;
        out << "inode=" << inode_ << ' '
            << (node.is_inline_root ? "inline root" : "xtpage")
            << " key/block=" << node.location_key << " @image 0x" << std::hex
            << node.image_offset << std::dec;
        return out.str();
    }

    bool block_to_offset(std::uint64_t block, std::size_t& offset) const {
        if (block_size_ == 0) {
            return false;
        }
        const std::uint64_t bs = block_size_;
        if (block > static_cast<std::uint64_t>(
                        std::numeric_limits<std::size_t>::max()) /
                        bs) {
            return false;
        }
        offset = static_cast<std::size_t>(block * bs);
        return true;
    }

    bool checked_byte_end(std::uint64_t block_end,
                          std::uint64_t& byte_end) const {
        if (block_size_ == 0) {
            return false;
        }
        if (block_end >
            std::numeric_limits<std::uint64_t>::max() /
                static_cast<std::uint64_t>(block_size_)) {
            return false;
        }
        byte_end = block_end * static_cast<std::uint64_t>(block_size_);
        return true;
    }

    bool parse_node(const ImageView& node_view, std::uint64_t key,
                    std::size_t image_offset, bool inline_root,
                    XtNode& node) {
        node = XtNode{};
        node.location_key = key;
        node.image_offset = image_offset;
        node.is_inline_root = inline_root;

        if (!decode_xt_header(node_view, node.header)) {
            report_.error(IssueCode::NodeTruncated,
                          "cannot decode 32-byte xtheader",
                          node_context(node));
            return false;
        }

        const XtHeader& header = node.header;
        const std::uint16_t capacity =
            inline_root ? kXtRootMaxSlot : kXtPageMaxSlot;
        const std::string ctx = node_context(node);

        const std::uint8_t type_bits = header.flag & kBtTypeMask;
        if (type_bits == 0) {
            report_.error(IssueCode::BadFlag,
                          "header.flag=0x" +
                              [&] {
                                  std::ostringstream o;
                                  o << std::hex
                                    << static_cast<unsigned>(header.flag);
                                  return o.str();
                              }() +
                              " has neither BT_LEAF(0x02) nor BT_INTERNAL(0x04)",
                          ctx);
        }
        if ((header.flag & kBtLeaf) != 0 &&
            (header.flag & kBtInternal) != 0) {
            report_.error(IssueCode::BadFlag,
                          "header.flag sets both BT_LEAF and BT_INTERNAL",
                          ctx);
        }
        if (inline_root && (header.flag & kBtRoot) == 0) {
            report_.error(IssueCode::BadFlag,
                           "inline xtroot header lacks BT_ROOT(0x01)", ctx);
        }
        if (!inline_root && (header.flag & kBtRoot) != 0) {
            report_.error(IssueCode::BadFlag,
                          "external xtpage header carries BT_ROOT(0x01), "
                          "which is reserved for the inode-embedded root",
                          ctx);
        }
        constexpr std::uint8_t kKnownFlagBits =
            kBtRoot | kBtLeaf | kBtInternal | kDxdIndex;
        if ((header.flag & static_cast<std::uint8_t>(~kKnownFlagBits)) != 0) {
            report_.warning(IssueCode::BadFlag,
                            "header.flag has unknown bits 0x" +
                                [&] {
                                    std::ostringstream o;
                                    o << std::hex
                                      << static_cast<unsigned>(
                                             header.flag &
                                             static_cast<std::uint8_t>(
                                                 ~kKnownFlagBits));
                                    return o.str();
                                }(),
                            ctx);
        }

        if (header.next_index < kXtEntryStart) {
            report_.error(IssueCode::BadNextIndex,
                          "nextindex=" + std::to_string(header.next_index) +
                              " is below XTENTRYSTART=" +
                              std::to_string(kXtEntryStart) +
                              " (header aliases slots 0/1)",
                          ctx);
        }
        if (header.max_entry < kXtEntryStart ||
            header.max_entry > capacity) {
            report_.error(IssueCode::SlotCountExceeded,
                          "maxentry=" + std::to_string(header.max_entry) +
                              " outside slot capacity [2," +
                              std::to_string(capacity) + "]",
                          ctx);
        }
        if (header.next_index > header.max_entry) {
            report_.error(IssueCode::SlotCountExceeded,
                          "nextindex=" + std::to_string(header.next_index) +
                              " exceeds maxentry=" +
                              std::to_string(header.max_entry),
                          ctx);
        }

        if (!inline_root && (header.self.address != 0 ||
                             header.self.length != 0)) {
            if (header.self.address != key || header.self.length == 0) {
                report_.error(IssueCode::NodeSelfMismatch,
                              "header.self pxd address=" +
                                  std::to_string(header.self.address) +
                                  " len=" +
                                  std::to_string(header.self.length) +
                                  " does not match node block " +
                                  std::to_string(key),
                              ctx);
            }
        }

        const std::uint16_t safe_end =
            std::min<std::uint16_t>(header.next_index, capacity);
        for (std::uint16_t slot = kXtEntryStart; slot < safe_end; ++slot) {
            std::uint8_t xad_bytes[kXadSize] = {0};
            if (!node_view.read_bytes(
                    static_cast<std::size_t>(slot) * kXadSize, xad_bytes,
                    kXadSize)) {
                report_.error(IssueCode::NodeTruncated,
                              "cannot read xad slot " +
                                  std::to_string(slot),
                              ctx);
                return false;
            }
            node.entries.push_back(decode_xad(xad_bytes));
        }

        for (std::size_t i = 1; i < node.entries.size(); ++i) {
            if (node.entries[i - 1].logical_offset >=
                node.entries[i].logical_offset) {
                report_.error(
                    IssueCode::KeyOrderViolation,
                    "logical offset keys are not strictly increasing at "
                    "slots " + std::to_string(kXtEntryStart + i - 1) +
                        "/" + std::to_string(kXtEntryStart + i) + ": " +
                        std::to_string(node.entries[i - 1].logical_offset) +
                        " >= " +
                        std::to_string(node.entries[i].logical_offset),
                    ctx);
            }
        }

        node.min_logical_key =
            node.entries.empty() ? 0 : node.entries.front().logical_offset;
        node.max_logical_end = node.min_logical_key;
        for (const Xad& entry : node.entries) {
            std::uint64_t end = 0;
            if (entry.logical_end(end)) {
                node.max_logical_end = std::max(node.max_logical_end, end);
            }
        }
        return true;
    }

    void check_physical_range(const Xad& entry, const std::string& ctx,
                              std::uint64_t& end_out) {
        end_out = entry.phys_addr;
        std::uint64_t end = 0;
        if (!entry.phys_end(end)) {
            report_.error(IssueCode::XadPhysicalOverflow,
                          "40-bit physical address " +
                              std::to_string(entry.phys_addr) + " plus 24-bit "
                              "length " + std::to_string(entry.length) +
                              " overflows uint64",
                          ctx + " " + describe_xad(entry));
            return;
        }
        end_out = end;
        if (aggregate_blocks_ != 0 && end > aggregate_blocks_) {
            report_.error(
                IssueCode::XadAddressSpaceExceeded,
                "concatenated physical range [" +
                    std::to_string(entry.phys_addr) + ',' +
                    std::to_string(end) + ") exceeds s_size=" +
                    std::to_string(aggregate_blocks_) + " aggregate blocks",
                ctx + " " + describe_xad(entry));
        }
        std::uint64_t byte_end = 0;
        if (!checked_byte_end(end, byte_end)) {
            report_.error(IssueCode::XadPhysicalOverflow,
                          "physical block end " + std::to_string(end) +
                              " cannot be translated to bytes",
                          ctx + " " + describe_xad(entry));
            return;
        }
        if (byte_end > image_.size()) {
            report_.error(IssueCode::XadPhysicalOutOfImage,
                          "physical range byte end " +
                              std::to_string(byte_end) +
                              " is beyond image size " +
                              std::to_string(image_.size()),
                          ctx + " " + describe_xad(entry));
        }
    }

    void validate_leaf_intervals(const XtNode& node, std::uint64_t lower,
                                 std::uint64_t upper) {
        const std::string ctx = node_context(node);
        std::uint64_t previous_end = 0;
        bool have_previous = false;
        for (std::size_t i = 0; i < node.entries.size(); ++i) {
            const Xad& entry = node.entries[i];
            const std::string entry_ctx =
                ctx + " slot=" +
                std::to_string(kXtEntryStart + i);

            if (entry.length == 0) {
                report_.error(IssueCode::XadDecodeRange,
                              "leaf data xad has zero 24-bit length",
                              entry_ctx);
            }

            std::uint64_t logical_end = 0;
            if (!entry.logical_end(logical_end)) {
                report_.error(IssueCode::XadLogicalOverflow,
                              "logical offset + length overflows uint64",
                              entry_ctx);
            } else {
                if (entry.logical_offset < lower || logical_end > upper) {
                    report_.error(
                        IssueCode::ChildKeyOutOfBounds,
                        "leaf extent logical range [" +
                            std::to_string(entry.logical_offset) + ',' +
                            std::to_string(logical_end) +
                            ") falls outside parent separator bounds [" +
                            std::to_string(lower) + ',' +
                            std::to_string(upper) + ')',
                        entry_ctx);
                }
                if (have_previous && entry.logical_offset < previous_end) {
                    report_.error(
                        IssueCode::ExtentOverlapInNode,
                        "leaf extents overlap: previous interval ends at " +
                            std::to_string(previous_end) +
                            " but slot starts at " +
                            std::to_string(entry.logical_offset),
                        entry_ctx);
                }
                previous_end = logical_end;
                have_previous = true;
            }

            std::uint64_t phys_end = 0;
            check_physical_range(entry, entry_ctx, phys_end);

            ExtentRecord record;
            record.inode = inode_;
            record.logical_offset = entry.logical_offset;
            record.length = entry.length;
            record.phys_start = entry.phys_addr;
            record.phys_end = phys_end;
            record.node_key = node.location_key;
            extent_index_.add(record);
        }
    }

    void validate_internal_keys(const XtNode& node, std::uint64_t lower,
                                std::uint64_t upper) {
        const std::string ctx = node_context(node);
        for (std::size_t i = 0; i < node.entries.size(); ++i) {
            const Xad& entry = node.entries[i];
            const std::string entry_ctx =
                ctx + " slot=" + std::to_string(kXtEntryStart + i);
            if (entry.logical_offset < lower || entry.logical_offset >= upper) {
                report_.error(
                    IssueCode::ChildKeyOutOfBounds,
                    "separator key " +
                        std::to_string(entry.logical_offset) +
                        " outside node key bounds [" +
                        std::to_string(lower) + ',' +
                        std::to_string(upper) + ')',
                    entry_ctx);
            }
            std::uint64_t phys_end = 0;
            check_physical_range(entry, entry_ctx, phys_end);
        }
    }

    void visit_node(const XtNode& node, std::uint64_t lower,
                    std::uint64_t upper, unsigned depth, bool is_root) {
        if (depth > limits_.max_depth) {
            report_.error(IssueCode::TreeDepthExceeded,
                          "XTree depth exceeds max_depth=" +
                              std::to_string(limits_.max_depth),
                          node_context(node));
            return;
        }
        if (node_count_ >= limits_.max_nodes_per_inode) {
            report_.error(IssueCode::NodeBudgetExceeded,
                          "XTree node count exceeds budget=" +
                              std::to_string(limits_.max_nodes_per_inode) +
                              " (possible pointer loop)",
                          tree_context());
            return;
        }
        ++node_count_;
        if (!visited_keys_.insert(node.location_key).second) {
            report_.error(IssueCode::StructuralCycle,
                          "XTree node block " +
                              std::to_string(node.location_key) +
                              " is reachable through more than one path "
                              "(structural pointer cycle/DAG)",
                          node_context(node));
            return;
        }

        const bool leaf = node.is_leaf();
        const bool internal = node.is_internal();
        if (!leaf && !internal) {
            return;  // BadFlag already reported.
        }

        if (leaf) {
            validate_leaf_intervals(node, lower, upper);
            leaves_.push_back(node);
            return;
        }

        validate_internal_keys(node, lower, upper);

        for (std::size_t i = 0; i < node.entries.size(); ++i) {
            const Xad& entry = node.entries[i];
            const std::uint64_t child_lower = entry.logical_offset;
            const std::uint64_t child_upper =
                (i + 1 < node.entries.size())
                    ? node.entries[i + 1].logical_offset
                    : upper;

            std::size_t child_offset = 0;
            if (!block_to_offset(entry.phys_addr, child_offset)) {
                report_.error(
                    IssueCode::ChildNodeOutOfRange,
                    "child xtpage block " + std::to_string(entry.phys_addr) +
                        " cannot be translated to a byte offset",
                    node_context(node) + " slot=" +
                        std::to_string(kXtEntryStart + i));
                continue;
            }

            ImageView child_view;
            if (!image_.slice(child_offset, kXtPageBytes, child_view)) {
                report_.error(
                    IssueCode::ChildNodeOutOfRange,
                    "child xtpage at block " +
                        std::to_string(entry.phys_addr) +
                        " (byte offset " + std::to_string(child_offset) +
                        ") is outside the image or shorter than " +
                        std::to_string(kXtPageBytes) + " bytes",
                    node_context(node) + " slot=" +
                        std::to_string(kXtEntryStart + i) + " " +
                        describe_xad(entry));
                continue;
            }

            XtNode child;
            if (!parse_node(child_view, entry.phys_addr, child_offset, false,
                            child)) {
                continue;
            }
            if (visited_nodes_ != nullptr) {
                visited_nodes_->push_back(
                    ByteRange{child_offset, child_offset + kXtPageBytes});
            }

            if (!child.entries.empty() &&
                child.min_logical_key != child_lower) {
                report_.error(
                    IssueCode::SeparatorKeyMismatch,
                    "child node first key " +
                        std::to_string(child.min_logical_key) +
                        " does not equal parent separator key " +
                        std::to_string(child_lower),
                    node_context(node) + " -> child block " +
                        std::to_string(entry.phys_addr));
            }

            visit_node(child, child_lower, child_upper, depth + 1, false);
        }
        (void)is_root;
    }

    void verify_leaf_chain() {
        if (leaves_.empty()) {
            report_.error(IssueCode::LeafChainIncomplete,
                          "XTree has no reachable leaf nodes",
                          tree_context());
            return;
        }

        std::vector<const XtNode*> sorted;
        sorted.reserve(leaves_.size());
        for (const XtNode& leaf : leaves_) {
            sorted.push_back(&leaf);
        }
        std::sort(sorted.begin(), sorted.end(),
                  [](const XtNode* a, const XtNode* b) {
                      if (a->min_logical_key != b->min_logical_key) {
                          return a->min_logical_key < b->min_logical_key;
                      }
                      return a->location_key < b->location_key;
                  });

        std::unordered_set<std::uint64_t> leaf_keys;
        std::unordered_map<std::uint64_t, const XtNode*> by_key;
        for (const XtNode* leaf : sorted) {
            if (!leaf_keys.insert(leaf->location_key).second) {
                report_.error(IssueCode::StructuralCycle,
                              "duplicate leaf node key " +
                                  std::to_string(leaf->location_key),
                              node_context(*leaf));
            }
            by_key.emplace(leaf->location_key, leaf);
        }

        // Bidirectional pointer integrity against the canonical key order.
        for (std::size_t i = 0; i < sorted.size(); ++i) {
            const XtNode* leaf = sorted[i];
            const std::uint64_t expected_next =
                (i + 1 < sorted.size()) ? sorted[i + 1]->location_key : 0;
            const std::uint64_t expected_prev =
                (i == 0) ? 0 : sorted[i - 1]->location_key;
            const std::string ctx = node_context(*leaf);

            if (leaf->header.next != expected_next) {
                const IssueCode code =
                    (i + 1 == sorted.size())
                        ? IssueCode::LeafChainTerminatorInvalid
                        : IssueCode::LeafChainLinkMismatch;
                report_.error(code,
                              "leaf chain next pointer=" +
                                  std::to_string(leaf->header.next) +
                                  " but canonical successor is " +
                                  std::to_string(expected_next),
                              ctx);
            }
            if (leaf->header.prev != expected_prev) {
                const IssueCode code =
                    (i == 0) ? IssueCode::LeafChainTerminatorInvalid
                             : IssueCode::LeafChainLinkMismatch;
                report_.error(code,
                              "leaf chain prev pointer=" +
                                  std::to_string(leaf->header.prev) +
                                  " but canonical predecessor is " +
                                  std::to_string(expected_prev),
                              ctx);
            }
        }

        // Explicit forward walk with a visited set and hard budget: this is
        // the guard that prevents a crafted ring from driving the forensic
        // parser into an infinite loop.
        std::unordered_set<std::uint64_t> walked;
        const XtNode* current = sorted.front();
        std::size_t steps = 0;
        bool cycle_detected = false;
        while (current != nullptr) {
            if (!walked.insert(current->location_key).second) {
                report_.error(
                    IssueCode::LeafChainCycle,
                    "leaf sibling chain revisits node block/key " +
                        std::to_string(current->location_key) +
                        " — bidirectional leaf pointers form a ring",
                    tree_context());
                cycle_detected = true;
                break;
            }
            if (steps >= limits_.max_leaf_chain_nodes) {
                report_.error(IssueCode::NodeBudgetExceeded,
                              "leaf chain walk exceeds budget=" +
                                  std::to_string(limits_.max_leaf_chain_nodes),
                              tree_context());
                break;
            }
            ++steps;
            const std::uint64_t next_key = current->header.next;
            if (next_key == 0) {
                break;
            }
            auto it = by_key.find(next_key);
            if (it == by_key.end()) {
                report_.error(
                    IssueCode::LeafChainTargetMissing,
                    "leaf next pointer references block " +
                        std::to_string(next_key) +
                        " which is not a reachable XTree leaf page",
                    node_context(*current));
                break;
            }
            current = it->second;
        }

        if (!cycle_detected && walked.size() != sorted.size()) {
            report_.error(IssueCode::LeafChainIncomplete,
                          "leaf chain walk visited " +
                              std::to_string(walked.size()) +
                              " of " + std::to_string(sorted.size()) +
                              " structural leaf nodes",
                          tree_context());
        }
    }
};

}  // namespace

bool verify_xtree_root(const ImageView& image, std::size_t root_offset,
                       std::uint64_t inode, std::uint32_t block_size,
                       std::uint64_t aggregate_blocks,
                       const TreeLimits& limits, ExtentIndex& extent_index,
                       Report& report,
                       std::vector<ByteRange>* visited_nodes) {
    XTreeChecker checker(image, inode, block_size, aggregate_blocks, limits,
                         extent_index, report, visited_nodes);
    return checker.run(root_offset);
}

}  // namespace jfsverify
