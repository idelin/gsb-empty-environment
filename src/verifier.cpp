#include "jfsverify/verifier.hpp"

#include <algorithm>
#include <limits>
#include <utility>
#include <vector>

namespace jfsverify {

namespace {

bool ranges_overlap(std::uint64_t a_start, std::uint64_t a_end,
                    std::uint64_t b_start, std::uint64_t b_end) {
    return a_start < b_end && b_start < a_end;
}

}  // namespace

Report verify_image(const ImageView& image, const VerificationPlan& plan) {
    Report report;

    if (image.empty() || image.data() == nullptr) {
        report.error(IssueCode::ImageReadFailed, "disk image is empty");
        return report;
    }
    if (plan.fallback_block_size == 0) {
        report.error(IssueCode::PlanInvalid,
                     "fallback_block_size must be non-zero");
        return report;
    }

    // 1) Superblock + backup comparison; derive the aggregate block size.
    SuperblockInfo primary_sb;
    const std::uint32_t block_size = verify_superblocks(
        image, plan.superblock, plan.fallback_block_size, primary_sb, report);
    const std::uint64_t aggregate_blocks =
        primary_sb.magic_valid ? primary_sb.size_blocks : 0;

    // 2) Parse and self-check every dmap leaf page.
    std::vector<DmapPage> dmap_pages;
    dmap_pages.reserve(plan.dmaps.size());
    for (const DmapRef& ref : plan.dmaps) {
        DmapPage page;
        if (parse_dmap(image, ref.page_block, block_size, ref.base_block,
                        ref.geometry, page, report)) {
            if (plan.verify_dmap_self_consistency) {
                verify_dmap_self(page, report);
            }
            dmap_pages.push_back(std::move(page));
        }
    }

    // 3) Walk every inode XTree with full structural validation.
    ExtentIndex extent_index;
    std::vector<ByteRange> metadata_ranges;

    // Superblock copies occupy one metadata page each at their fixed offsets.
    metadata_ranges.push_back(ByteRange{
        plan.superblock.primary_offset,
        plan.superblock.primary_offset + kXtPageBytes});
    if (plan.superblock.require_backup) {
        metadata_ranges.push_back(ByteRange{
            plan.superblock.backup_offset,
            plan.superblock.backup_offset + kXtPageBytes});
    }
    // Dmap page locations are metadata even though their bitmap covers other
    // blocks.
    for (const DmapPage& page : dmap_pages) {
        metadata_ranges.push_back(ByteRange{
            page.image_offset,
            page.image_offset + kXtPageBytes});
    }

    for (const InodeTreeRef& tree : plan.trees) {
        verify_xtree_root(image, tree.root_image_offset, tree.inode,
                          block_size, aggregate_blocks, plan.tree_limits,
                          extent_index, report, &metadata_ranges);
    }

    // 4) Global physical non-overlap across all inode extents.
    extent_index.check_overlaps(report);

    // 5) Every active XTree data extent must be allocated in the dmap.
    for (const ExtentRecord& record : extent_index.records()) {
        verify_extent_allocation(dmap_pages, record.inode,
                                 record.logical_offset, record.phys_start,
                                 record.length, report);
    }

    // 6) Data extents must not land on known metadata pages (superblocks,
    //    dmap pages, xtroot regions, external xtpages).
    if (plan.check_extent_metadata_overlap) {
        for (const ExtentRecord& record : extent_index.records()) {
            std::uint64_t byte_start = 0;
            std::uint64_t byte_end = 0;
            if (!checked_add(record.phys_start * block_size, 0, byte_start) ||
                record.phys_end >
                    std::numeric_limits<std::uint64_t>::max() / block_size) {
                continue;  // overflow already reported by the XTree checks
            }
            byte_end = record.phys_end * block_size;
            for (const ByteRange& meta : metadata_ranges) {
                if (ranges_overlap(byte_start, byte_end, meta.start,
                                   meta.end)) {
                    report.error(
                        IssueCode::ExtentHitsMetadata,
                        "data extent of inode=" +
                            std::to_string(record.inode) +
                            " physical byte range [" +
                            std::to_string(byte_start) + ',' +
                            std::to_string(byte_end) +
                            ") intersects metadata range [" +
                            std::to_string(meta.start) + ',' +
                            std::to_string(meta.end) + ']',
                        "logical off=" +
                            std::to_string(record.logical_offset));
                    break;
                }
            }
        }
    }

    return report;
}

bool verify_image_file(const std::string& path, const VerificationPlan& plan,
                       Report& report, std::string& load_error) {
    std::vector<std::uint8_t> bytes;
    if (!load_image_file(path, bytes, load_error)) {
        report.error(IssueCode::ImageReadFailed, load_error);
        return false;
    }
    const ImageView image(bytes);
    report = verify_image(image, plan);
    return report.ok();
}

}  // namespace jfsverify
