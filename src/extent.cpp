// SPDX-License-Identifier: MIT

#include "xfsguard_internal.hpp"

namespace xfsguard {

void validateExtentArray(ScanContext& ctx, const InodeRef& owner,
                         uint8_t fork, const uint8_t* records,
                         size_t count, size_t availableBytes) {
    const Geometry& geo = ctx.geo;

    uint64_t previousOff = 0;
    uint64_t previousEnd = 0;
    bool havePrevious = false;
    bool previousEndValid = true;

    for (size_t i = 0; i < count; ++i) {
        const size_t recordOffsetInArray = i * BMBT_REC_SIZE;
        if (recordOffsetInArray + BMBT_REC_SIZE > availableBytes) {
            ctx.addIssue(IssueCode::InodeExtentCountTooLarge,
                         Severity::Error,
                         "extent record " + std::to_string(i) +
                             " exceeds the containing fork/block bounds",
                         0, owner.agno, UINT32_MAX,
                         (static_cast<uint64_t>(owner.agno) << 32) |
                             owner.agino);
            break;
        }

        const uint8_t* record = records + recordOffsetInArray;
        const ExtentRecord extent = decodeBmbtRec(record);
        ++ctx.extentRecords;

        const uint64_t imageOffset =
            static_cast<uint64_t>(records - ctx.data) +
            recordOffsetInArray;

        if (extent.blockCount == 0) {
            ctx.addIssue(IssueCode::ExtentBadCount, Severity::Error,
                         "extent " + std::to_string(i) + " in " +
                             inodeLabel(owner, fork) +
                             " has br_blockcount == 0",
                         imageOffset, owner.agno, UINT32_MAX,
                         (static_cast<uint64_t>(owner.agno) << 32) |
                             owner.agino);
        }

        // Logical interval checks: 64-bit overflow, strict ordering and
        // non-overlapping sorted ranges (contiguous adjacency is legal).
        uint64_t logicalEnd = 0;
        const bool logicalOverflow =
            intervalEndOverflow(extent.startOff, extent.blockCount,
                                &logicalEnd);
        if (logicalOverflow) {
            ctx.addIssue(IssueCode::ExtentLogicalOverflow, Severity::Error,
                         "extent " + std::to_string(i) + " in " +
                             inodeLabel(owner, fork) +
                             " logical interval overflows uint64",
                         imageOffset, owner.agno, UINT32_MAX,
                         (static_cast<uint64_t>(owner.agno) << 32) |
                             owner.agino);
        }

        if (havePrevious) {
            if (extent.startOff <= previousOff) {
                ctx.addIssue(IssueCode::ExtentLogicalOrder, Severity::Error,
                             "extent " + std::to_string(i) + " startoff " +
                                 std::to_string(extent.startOff) +
                                 " is not strictly increasing after " +
                                 std::to_string(previousOff) + " in " +
                                 inodeLabel(owner, fork),
                             imageOffset, owner.agno, UINT32_MAX,
                             (static_cast<uint64_t>(owner.agno) << 32) |
                                 owner.agino);
            } else if (previousEndValid && !logicalOverflow &&
                       extent.startOff < previousEnd) {
                ctx.addIssue(IssueCode::ExtentLogicalOverlap,
                             Severity::Error,
                             "extent " + std::to_string(i) +
                                 " logical range overlaps the previous "
                                 "interval ending at " +
                                 std::to_string(previousEnd) + " in " +
                                 inodeLabel(owner, fork),
                             imageOffset, owner.agno, UINT32_MAX,
                             (static_cast<uint64_t>(owner.agno) << 32) |
                                 owner.agino);
            }
        }
        previousOff = extent.startOff;
        previousEnd = logicalEnd;
        previousEndValid = !logicalOverflow;
        havePrevious = true;

        // Physical block decomposition into (agno, agbno) and AG bounds.
        uint64_t physicalEnd = 0;
        const bool physicalOverflow =
            intervalEndOverflow(extent.startBlock, extent.blockCount,
                                &physicalEnd);

        uint64_t agno64 = 0;
        uint32_t agbno = 0;
        bool physicalValid = false;

        if (physicalOverflow) {
            ctx.addIssue(IssueCode::ExtentPhysOverflow, Severity::Error,
                         "extent " + std::to_string(i) + " in " +
                             inodeLabel(owner, fork) +
                             " physical interval overflows uint64",
                         imageOffset, owner.agno, UINT32_MAX,
                         (static_cast<uint64_t>(owner.agno) << 32) |
                             owner.agino);
        } else {
            agno64 = extent.startBlock / geo.agBlocks;
            agbno = static_cast<uint32_t>(extent.startBlock % geo.agBlocks);
            const bool agInRange = agno64 < geo.agCount;
            const bool spanInAg =
                static_cast<uint64_t>(agbno) + extent.blockCount <=
                geo.agBlocks;
            if (!agInRange || !spanInAg) {
                ctx.addIssue(
                    IssueCode::ExtentPhysOutOfAg, Severity::Error,
                    "extent " + std::to_string(i) + " in " +
                        inodeLabel(owner, fork) +
                        " physical block " +
                        std::to_string(extent.startBlock) +
                        " decodes to (agno=" + std::to_string(agno64) +
                        ", agbno=" + std::to_string(agbno) + ") count " +
                        std::to_string(extent.blockCount) +
                        " outside AG geometry (agCount=" +
                        std::to_string(geo.agCount) + ", agBlocks=" +
                        std::to_string(geo.agBlocks) + ")",
                    imageOffset,
                    agInRange ? static_cast<uint32_t>(agno64) : UINT32_MAX,
                    agbno,
                    (static_cast<uint64_t>(owner.agno) << 32) |
                        owner.agino);
            } else {
                physicalValid = true;
            }
        }

        ctx.extents.push_back(CollectedExtent{
            owner, fork, extent.startOff, static_cast<uint32_t>(agno64),
            agbno,
            extent.blockCount, physicalValid});
    }
}

} // namespace xfsguard
