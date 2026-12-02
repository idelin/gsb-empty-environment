#include "jfsverify/dmap.hpp"

#include <limits>
#include <sstream>

namespace jfsverify {

bool DmapGeometry::valid() const {
    if (words == 0 || levels == 0 || levels > 11U) {
        return false;
    }
    // Every leaf stree node summarizes exactly one 32-bit bitmap word.
    return words == stree_leaves();
}

namespace {

std::string dmap_context(const DmapPage& page) {
    std::ostringstream out;
    out << "dmap page at block " << page.block_address << " (image byte 0x"
        << std::hex << page.image_offset << std::dec << "), covers blocks ["
        << page.base_block << ", " << page.base_block + page.nblocks << ')';
    return out.str();
}

std::uint32_t count_free_bits(const std::vector<std::uint32_t>& bitmap,
                              std::uint32_t first_block,
                              std::uint32_t last_block) {
    std::uint32_t free_count = 0;
    for (std::uint32_t block = first_block; block < last_block; ++block) {
        const std::uint32_t word_index = block / 32U;
        const std::uint32_t bit = block % 32U;
        if (word_index >= bitmap.size()) {
            return free_count;
        }
        if (((bitmap[word_index] >> bit) & 1U) == 0U) {
            ++free_count;
        }
    }
    return free_count;
}

}  // namespace

std::uint32_t longest_free_run(const std::vector<std::uint32_t>& bitmap,
                               std::uint32_t first_block,
                               std::uint32_t last_block) {
    std::uint32_t best = 0;
    std::uint32_t current = 0;
    for (std::uint32_t block = first_block; block < last_block; ++block) {
        const std::uint32_t word_index = block / 32U;
        const std::uint32_t bit = block % 32U;
        const bool allocated =
            word_index < bitmap.size() &&
            ((bitmap[word_index] >> bit) & 1U) != 0U;
        if (!allocated) {
            ++current;
            if (current > best) {
                best = current;
            }
        } else {
            current = 0;
        }
    }
    return best;
}

std::vector<std::uint16_t> compute_dmap_stree(
    const std::vector<std::uint32_t>& bitmap, const DmapGeometry& geometry) {
    const std::uint32_t node_count = geometry.stree_nodes();
    const std::uint32_t leaf_count = geometry.stree_leaves();
    std::vector<std::uint16_t> tree(node_count, 0);

    for (std::uint32_t node = 0; node < node_count; ++node) {
        const int depth = floor_log2(node + 1U);
        const std::uint32_t depth_base = (1U << depth) - 1U;
        const std::uint32_t position = node - depth_base;
        const std::uint32_t leaves_per_node = leaf_count >> depth;
        const std::uint32_t word_first = position * leaves_per_node;
        const std::uint32_t word_last = word_first + leaves_per_node;
        const std::uint32_t block_first = word_first * 32U;
        const std::uint32_t block_last = word_last * 32U;
        const std::uint32_t run =
            longest_free_run(bitmap, block_first, block_last);
        tree[node] = static_cast<std::uint16_t>(run & 0xFFFFU);
    }
    return tree;
}

bool parse_dmap(const ImageView& image, std::uint64_t block_address,
                std::uint32_t block_size, std::uint64_t base_block,
                const DmapGeometry& geometry, DmapPage& page,
                Report& report) {
    page = DmapPage{};
    page.block_address = block_address;
    page.base_block = base_block;
    page.geometry = geometry;

    if (!geometry.valid()) {
        report.error(IssueCode::DmapBadGeometry,
                     "invalid dmap geometry: words=" +
                         std::to_string(geometry.words) +
                         " levels=" + std::to_string(geometry.levels) +
                         " (require words == 2^(levels-1), levels 1..11)",
                     "dmap block " + std::to_string(block_address));
        return false;
    }

    if (block_size == 0 ||
        block_address >
            static_cast<std::uint64_t>(
                std::numeric_limits<std::size_t>::max()) /
                static_cast<std::uint64_t>(block_size)) {
        report.error(IssueCode::DmapTruncated,
                     "dmap block address overflows byte translation",
                     "dmap block " + std::to_string(block_address));
        return false;
    }
    const std::size_t offset = static_cast<std::size_t>(block_address) *
                               static_cast<std::size_t>(block_size);
    page.image_offset = offset;

    const std::size_t required = dmap_total_bytes(geometry);
    if (image.size() < offset || required > image.size() - offset) {
        report.error(IssueCode::DmapTruncated,
                     "dmap page at block " + std::to_string(block_address) +
                         " is truncated: need " + std::to_string(required) +
                         " bytes at image offset " + std::to_string(offset),
                     "dmap block " + std::to_string(block_address));
        return false;
    }

    if (!image.get_le32(offset + kDmapOffNblocks, page.nblocks) ||
        !image.get_le32(offset + kDmapOffNfree, page.nfree) ||
        !image.get_le32(offset + kDmapOffFlags, page.flags)) {
        report.error(IssueCode::DmapTruncated,
                     "cannot decode dmap header", dmap_context(page));
        return false;
    }

    page.persistent_bitmap.resize(geometry.words);
    page.working_bitmap.resize(geometry.words);
    page.stree.resize(geometry.stree_nodes());

    for (std::uint32_t word = 0; word < geometry.words; ++word) {
        std::uint32_t value = 0;
        if (!image.get_le32(offset + dmap_persistent_offset(geometry) +
                                static_cast<std::size_t>(word) * 4U,
                            value)) {
            report.error(IssueCode::DmapTruncated,
                         "cannot read persistent bitmap word " +
                             std::to_string(word),
                         dmap_context(page));
            return false;
        }
        page.persistent_bitmap[word] = value;

        if (!image.get_le32(offset + dmap_working_offset(geometry) +
                                static_cast<std::size_t>(word) * 4U,
                            value)) {
            report.error(IssueCode::DmapTruncated,
                         "cannot read working bitmap word " +
                             std::to_string(word),
                         dmap_context(page));
            return false;
        }
        page.working_bitmap[word] = value;
    }

    for (std::uint32_t node = 0; node < geometry.stree_nodes(); ++node) {
        std::uint16_t value = 0;
        if (!image.get_le16(offset + dmap_stree_offset(geometry) +
                                static_cast<std::size_t>(node) * 2U,
                            value)) {
            report.error(IssueCode::DmapTruncated,
                         "cannot read stree node " + std::to_string(node),
                         dmap_context(page));
            return false;
        }
        page.stree[node] = value;
    }

    return true;
}

void verify_dmap_self(const DmapPage& page, Report& report) {
    const std::string context = dmap_context(page);
    const DmapGeometry& geometry = page.geometry;

    if (page.nblocks != geometry.blocks()) {
        report.error(IssueCode::DmapBadGeometry,
                     "dmap header nblocks=" + std::to_string(page.nblocks) +
                         " does not match geometry blocks=" +
                         std::to_string(geometry.blocks()),
                     context);
    }

    const std::uint32_t free_bits =
        count_free_bits(page.working_bitmap, 0, geometry.blocks());
    if (page.nfree != free_bits) {
        report.error(IssueCode::DmapNfreeMismatch,
                     "header nfree=" + std::to_string(page.nfree) +
                         " but working bitmap contains " +
                         std::to_string(free_bits) + " free blocks",
                     context);
    }

    for (std::uint32_t word = 0; word < geometry.words; ++word) {
        if (page.persistent_bitmap[word] != page.working_bitmap[word]) {
            report.error(IssueCode::DmapBitmapCopyDiverged,
                         "persistent/working bitmap word " +
                             std::to_string(word) + " diverges: persistent=0x" +
                             [&] {
                                 std::ostringstream o;
                                 o << std::hex
                                   << page.persistent_bitmap[word];
                                 return o.str();
                             }() +
                             " working=0x" +
                             [&] {
                                 std::ostringstream o;
                                 o << std::hex << page.working_bitmap[word];
                                 return o.str();
                             }(),
                         context);
            break;
        }
    }

    const std::vector<std::uint16_t> expected =
        compute_dmap_stree(page.working_bitmap, geometry);
    for (std::uint32_t node = 0; node < expected.size(); ++node) {
        if (node >= page.stree.size() || page.stree[node] != expected[node]) {
            const std::uint16_t actual =
                node < page.stree.size() ? page.stree[node] : 0;
            report.error(
                IssueCode::DmapStreeMismatch,
                "stree node[" + std::to_string(node) + "] value=" +
                    std::to_string(actual) + " does not match the exact "
                                              "maximum contiguous free run "
                                              "of its bitmap interval (" +
                    std::to_string(expected[node]) + ")",
                context + " stree-node=" + std::to_string(node));
        }
    }
}

bool dmap_block_allocated(const DmapPage& page,
                          std::uint64_t relative_block) {
    if (relative_block >= page.nblocks) {
        return false;
    }
    const std::uint32_t word_index =
        static_cast<std::uint32_t>(relative_block / 32U);
    const std::uint32_t bit =
        static_cast<std::uint32_t>(relative_block % 32U);
    if (word_index >= page.working_bitmap.size()) {
        return false;
    }
    return ((page.working_bitmap[word_index] >> bit) & 1U) != 0U;
}

const DmapPage* find_covering_dmap(const std::vector<DmapPage>& pages,
                                   std::uint64_t block) {
    for (const DmapPage& page : pages) {
        if (block >= page.base_block &&
            block < page.base_block + page.nblocks) {
            return &page;
        }
    }
    return nullptr;
}

void verify_extent_allocation(const std::vector<DmapPage>& pages,
                              std::uint64_t inode,
                              std::uint64_t logical_offset,
                              std::uint64_t phys_start,
                              std::uint64_t length, Report& report) {
    std::uint64_t phys_end = 0;
    if (!checked_add(phys_start, length, phys_end)) {
        report.error(IssueCode::XadPhysicalOverflow,
                     "physical extent range overflows uint64",
                     "inode=" + std::to_string(inode) + " logical off=" +
                         std::to_string(logical_offset));
        return;
    }

    const DmapPage* page = find_covering_dmap(pages, phys_start);
    if (page == nullptr) {
        report.error(IssueCode::DmapBlockUncovered,
                     "XTree extent physical blocks [" +
                         std::to_string(phys_start) + ',' +
                         std::to_string(phys_end) +
                         ") are not covered by any dmap bitmap",
                     "inode=" + std::to_string(inode) + " logical off=" +
                         std::to_string(logical_offset));
        return;
    }

    std::uint64_t first_free = std::numeric_limits<std::uint64_t>::max();
    std::uint64_t free_count = 0;
    for (std::uint64_t block = phys_start; block < phys_end; ++block) {
        const std::uint64_t relative = block - page->base_block;
        if (!dmap_block_allocated(*page, relative)) {
            if (first_free == UINT64_MAX) {
                first_free = block;
            }
            ++free_count;
        }
    }

    if (free_count != 0) {
        report.error(
            IssueCode::DmapBlockFreeReference,
            "XTree references " + std::to_string(length) +
                " physical block(s) [" + std::to_string(phys_start) + ',' +
                std::to_string(phys_end) + ") but dmap marks " +
                std::to_string(free_count) +
                " as free; first free block=" + std::to_string(first_free),
            "inode=" + std::to_string(inode) + " logical off=" +
                std::to_string(logical_offset) + " dmap block=" +
                std::to_string(page->block_address));
    }
}

}  // namespace jfsverify
