// SPDX-License-Identifier: MIT

#include "xfsguard_internal.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <vector>

namespace xfsguard {

namespace {

struct FileInterval {
    uint32_t agbno;
    uint32_t end; // exclusive
    uint64_t ownerId;
    InodeRef owner;
    uint8_t fork;
};

std::string ownerLabelOf(const CollectedExtent& extent) {
    return inodeLabel(extent.owner, extent.fork);
}

void emitConflict(ScanContext& ctx, const PhysRange& range,
                   const std::vector<BlockOwner>& owners,
                   bool metadataOverlap, const std::string& kind,
                   const std::string& description) {
    Conflict conflict;
    conflict.range = range;
    conflict.owners = owners;
    conflict.overlapsMetadata = metadataOverlap;
    conflict.kind = kind;
    conflict.description = description;
    ctx.report.conflicts.push_back(std::move(conflict));

    const uint64_t imageOffset =
        ctx.geo.agBlockBytes(range.agno, range.agbno);
    ctx.addIssue(metadataOverlap ? IssueCode::MetadataRegionOverlap
                                 : IssueCode::PhysBlockConflict,
                 Severity::Error, description, imageOffset, range.agno,
                 range.agbno);
}

BlockOwner makeOwner(const CollectedExtent& extent) {
    BlockOwner owner;
    owner.agno = extent.owner.agno;
    owner.agino = extent.owner.agino;
    owner.fork = extent.fork;
    owner.label = ownerLabelOf(extent);
    return owner;
}

} // namespace

void runConflictScan(ScanContext& ctx) {
    const Geometry& geo = ctx.geo;

    // Group valid file extents by allocation group.
    std::vector<FileInterval> intervals;
    intervals.reserve(ctx.extents.size());
    for (const CollectedExtent& extent : ctx.extents) {
        if (!extent.physicalValid) continue;
        const uint64_t end64 =
            static_cast<uint64_t>(extent.agbno) + extent.length;
        if (end64 > geo.agBlocks) continue; // already reported
        intervals.push_back(FileInterval{
            extent.agbno, static_cast<uint32_t>(end64),
            inodeOwnerKey(extent.owner, extent.fork), extent.owner,
            extent.fork});
    }

    std::sort(intervals.begin(), intervals.end(),
              [](const FileInterval& a, const FileInterval& b) {
                  return std::tie(a.owner.agno, a.agbno, a.end) <
                         std::tie(b.owner.agno, b.agbno, b.end);
              });

    std::set<std::string> emitted;

    // 1) Cross-file / cross-fork physical sharing via sweep line.
    size_t index = 0;
    while (index < intervals.size()) {
        const uint32_t agno = intervals[index].owner.agno;
        size_t groupEnd = index;
        while (groupEnd < intervals.size() &&
               intervals[groupEnd].owner.agno == agno) {
            ++groupEnd;
        }

        std::vector<std::pair<uint32_t, size_t>> active; // (end, index in group)
        for (size_t gi = index; gi < groupEnd; ++gi) {
            const size_t local = gi - index;
            const FileInterval& current = intervals[gi];

            active.erase(
                std::remove_if(active.begin(), active.end(),
                               [&](const std::pair<uint32_t, size_t>& entry) {
                                   return entry.first <= current.agbno;
                               }),
                active.end());

            for (const auto& entry : active) {
                const FileInterval& other = intervals[index + entry.second];
                if (other.ownerId == current.ownerId) continue;

                const uint32_t overlapStart = current.agbno;
                const uint32_t overlapEnd =
                    std::min(current.end, other.end);
                if (overlapEnd <= overlapStart) continue;

                const std::string dedupKey =
                    std::to_string(agno) + ":" +
                    std::to_string(overlapStart) + ":" +
                    std::to_string(overlapEnd) + ":" +
                    std::to_string(std::min(current.ownerId, other.ownerId)) +
                    ":" +
                    std::to_string(std::max(current.ownerId, other.ownerId));
                if (!emitted.insert(dedupKey).second) continue;

                const CollectedExtent* curExtent = nullptr;
                const CollectedExtent* otherExtent = nullptr;
                for (const CollectedExtent& e : ctx.extents) {
                    if (e.owner.agno == current.owner.agno &&
                        e.owner.agino == current.owner.agino &&
                        e.fork == current.fork &&
                        e.agbno == current.agbno) {
                        curExtent = &e;
                    }
                    if (e.owner.agno == other.owner.agno &&
                        e.owner.agino == other.owner.agino &&
                        e.fork == other.fork &&
                        e.agbno == other.agbno) {
                        otherExtent = &e;
                    }
                }

                std::vector<BlockOwner> owners;
                if (curExtent) owners.push_back(makeOwner(*curExtent));
                else owners.push_back(BlockOwner{
                    current.owner.agno, current.owner.agino, current.fork,
                    inodeLabel(current.owner, current.fork)});
                if (otherExtent) owners.push_back(makeOwner(*otherExtent));
                else owners.push_back(BlockOwner{
                    other.owner.agno, other.owner.agino, other.fork,
                    inodeLabel(other.owner, other.fork)});

                const std::string description =
                    "physical block range ag" + std::to_string(agno) +
                    "b[" + std::to_string(overlapStart) + "," +
                    std::to_string(overlapEnd) + ") is shared by " +
                    owners[0].label + " and " + owners[1].label;
                emitConflict(ctx,
                             PhysRange{agno, overlapStart,
                                       overlapEnd - overlapStart},
                             owners, false, "cross-inode-sharing",
                             description);
            }

            active.emplace_back(current.end, local);
        }

        index = groupEnd;
    }

    // 2) File extents overlapping registered metadata / reserved blocks.
    std::map<uint32_t, std::vector<uint32_t>> metaBlocksByAg;
    for (uint64_t key : ctx.metadataBlocks) {
        const uint32_t agno = static_cast<uint32_t>(key / geo.agBlocks);
        const uint32_t agbno = static_cast<uint32_t>(key % geo.agBlocks);
        if (agno < geo.agCount) {
            metaBlocksByAg[agno].push_back(agbno);
        }
    }

    for (auto& [agno, blocks] : metaBlocksByAg) {
        std::sort(blocks.begin(), blocks.end());
        blocks.erase(std::unique(blocks.begin(), blocks.end()), blocks.end());

        // Merge contiguous metadata blocks into ranges.
        std::vector<PhysRange> metaRanges;
        for (uint32_t block : blocks) {
            if (!metaRanges.empty() &&
                metaRanges.back().agbno + metaRanges.back().count == block) {
                ++metaRanges.back().count;
            } else {
                metaRanges.push_back(PhysRange{agno, block, 1});
            }
        }

        std::vector<FileInterval> agIntervals;
        for (const FileInterval& interval : intervals) {
            if (interval.owner.agno == agno) agIntervals.push_back(interval);
        }
        std::sort(agIntervals.begin(), agIntervals.end(),
                  [](const FileInterval& a, const FileInterval& b) {
                      return a.agbno < b.agbno;
                  });

        size_t metaIndex = 0;
        for (const FileInterval& interval : agIntervals) {
            while (metaIndex < metaRanges.size() &&
                   metaRanges[metaIndex].agbno +
                           metaRanges[metaIndex].count <=
                       interval.agbno) {
                ++metaIndex;
            }
            for (size_t mi = metaIndex; mi < metaRanges.size(); ++mi) {
                const PhysRange& meta = metaRanges[mi];
                const uint32_t metaEnd = meta.agbno + meta.count;
                if (meta.agbno >= interval.end) break;
                const uint32_t overlapStart =
                    std::max(interval.agbno, meta.agbno);
                const uint32_t overlapEnd =
                    std::min(interval.end, metaEnd);
                if (overlapEnd <= overlapStart) continue;

                const std::string dedupKey =
                    "meta:" + std::to_string(agno) + ":" +
                    std::to_string(overlapStart) + ":" +
                    std::to_string(overlapEnd) + ":" +
                    std::to_string(interval.ownerId);
                if (!emitted.insert(dedupKey).second) continue;

                const CollectedExtent* extent = nullptr;
                for (const CollectedExtent& e : ctx.extents) {
                    if (e.owner.agno == interval.owner.agno &&
                        e.owner.agino == interval.owner.agino &&
                        e.fork == interval.fork &&
                        e.agbno == interval.agbno) {
                        extent = &e;
                        break;
                    }
                }
                std::vector<BlockOwner> owners;
                if (extent) owners.push_back(makeOwner(*extent));
                else owners.push_back(BlockOwner{
                    interval.owner.agno, interval.owner.agino, interval.fork,
                    inodeLabel(interval.owner, interval.fork)});

                const std::string description =
                    "file extent of " + owners[0].label +
                    " overlaps XFS metadata/reserved blocks ag" +
                    std::to_string(agno) + "b[" +
                    std::to_string(overlapStart) + "," +
                    std::to_string(overlapEnd) + ")";
                emitConflict(ctx,
                             PhysRange{agno, overlapStart,
                                       overlapEnd - overlapStart},
                             owners, true, "metadata-region-overlap",
                             description);
            }
        }
    }
}

} // namespace xfsguard
