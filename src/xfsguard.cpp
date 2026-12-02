// SPDX-License-Identifier: MIT

#include "xfsguard/xfsguard.hpp"

#include "xfsguard_internal.hpp"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <utility>

namespace xfsguard {

const char* libraryVersion() {
    return "xfsguard 1.0.0 (C++17)";
}

const char* issueCodeName(IssueCode code) {
    switch (code) {
    case IssueCode::Ok: return "OK";
    case IssueCode::ImageTooSmall: return "IMAGE_TOO_SMALL";
    case IssueCode::SbMagicBad: return "SB_MAGIC_BAD";
    case IssueCode::SbVersionBad: return "SB_VERSION_BAD";
    case IssueCode::SbFeaturesBad: return "SB_FEATURES_BAD";
    case IssueCode::SbGeometryBad: return "SB_GEOMETRY_BAD";
    case IssueCode::SbCrcMismatch: return "SB_CRC_MISMATCH";
    case IssueCode::AgHeaderUnreadable: return "AG_HEADER_UNREADABLE";
    case IssueCode::AgfMagicBad: return "AGF_MAGIC_BAD";
    case IssueCode::AgfVersionBad: return "AGF_VERSION_BAD";
    case IssueCode::AgfSeqnoBad: return "AGF_SEQNO_BAD";
    case IssueCode::AgfLengthBad: return "AGF_LENGTH_BAD";
    case IssueCode::AgfCrcMismatch: return "AGF_CRC_MISMATCH";
    case IssueCode::AgiMagicBad: return "AGI_MAGIC_BAD";
    case IssueCode::AgiVersionBad: return "AGI_VERSION_BAD";
    case IssueCode::AgiSeqnoBad: return "AGI_SEQNO_BAD";
    case IssueCode::AgiLengthBad: return "AGI_LENGTH_BAD";
    case IssueCode::AgiCrcMismatch: return "AGI_CRC_MISMATCH";
    case IssueCode::AgRootBad: return "AG_ROOT_BAD";
    case IssueCode::BtreeMagicBad: return "BTREE_MAGIC_BAD";
    case IssueCode::BtreeCrcMismatch: return "BTREE_CRC_MISMATCH";
    case IssueCode::BtreeLevelBad: return "BTREE_LEVEL_BAD";
    case IssueCode::BtreeNumrecsBad: return "BTREE_NUMRECS_BAD";
    case IssueCode::BtreeBlockTruncated: return "BTREE_BLOCK_TRUNCATED";
    case IssueCode::BtreeSiblingMismatch: return "BTREE_SIBLING_MISMATCH";
    case IssueCode::BtreeSiblingCycle: return "BTREE_SIBLING_CYCLE";
    case IssueCode::BtreeKeyOutOfRange: return "BTREE_KEY_OUT_OF_RANGE";
    case IssueCode::BtreeChildOutOfRange: return "BTREE_CHILD_OUT_OF_RANGE";
    case IssueCode::BtreeTraversalLimit: return "BTREE_TRAVERSAL_LIMIT";
    case IssueCode::InodeLocationBad: return "INODE_LOCATION_BAD";
    case IssueCode::InodeMagicBad: return "INODE_MAGIC_BAD";
    case IssueCode::InodeVersionBad: return "INODE_VERSION_BAD";
    case IssueCode::InodeFormatBad: return "INODE_FORMAT_BAD";
    case IssueCode::InodeCrcMismatch: return "INODE_CRC_MISMATCH";
    case IssueCode::InodeExtentCountTooLarge:
        return "INODE_EXTENT_COUNT_TOO_LARGE";
    case IssueCode::InodeForkOverlap: return "INODE_FORK_OVERLAP";
    case IssueCode::InodeForkOutOfBounds: return "INODE_FORK_OUT_OF_BOUNDS";
    case IssueCode::ExtentBadCount: return "EXTENT_BAD_COUNT";
    case IssueCode::ExtentLogicalOrder: return "EXTENT_LOGICAL_ORDER";
    case IssueCode::ExtentLogicalOverlap: return "EXTENT_LOGICAL_OVERLAP";
    case IssueCode::ExtentLogicalOverflow: return "EXTENT_LOGICAL_OVERFLOW";
    case IssueCode::ExtentPhysOutOfAg: return "EXTENT_PHYS_OUT_OF_AG";
    case IssueCode::ExtentPhysOverflow: return "EXTENT_PHYS_OVERFLOW";
    case IssueCode::PhysBlockConflict: return "PHYS_BLOCK_CONFLICT";
    case IssueCode::MetadataRegionOverlap: return "METADATA_REGION_OVERLAP";
    case IssueCode::InternalError: return "INTERNAL_ERROR";
    }
    return "UNKNOWN";
}

bool Report::hasCode(IssueCode code) const {
    for (const Issue& issue : issues) {
        if (issue.code == code) return true;
    }
    return false;
}

size_t Report::countCode(IssueCode code) const {
    size_t count = 0;
    for (const Issue& issue : issues) {
        if (issue.code == code) ++count;
    }
    return count;
}

size_t Report::errorCount() const {
    size_t count = 0;
    for (const Issue& issue : issues) {
        if (issue.severity == Severity::Error) ++count;
    }
    return count;
}

size_t Report::warningCount() const {
    size_t count = 0;
    for (const Issue& issue : issues) {
        if (issue.severity == Severity::Warning) ++count;
    }
    return count;
}

std::string Report::summary() const {
    std::ostringstream out;
    out << (clean ? "PASS" : "REJECT") << ": " << errorCount()
        << " error(s), " << warningCount() << " warning(s), "
        << conflicts.size() << " physical conflict(s); inodes="
        << stats.inodesParsed << ", extents=" << stats.extentRecords
        << ", btree_blocks=" << stats.btreeBlocksVisited;
    return out.str();
}

std::string inodeLabel(const InodeRef& ref, uint8_t fork) {
    std::string label = "ag" + std::to_string(ref.agno) + ":ino" +
                        std::to_string(ref.agino);
    label += (fork == 0) ? "/data" : "/attr";
    return label;
}

void ScanContext::addIssue(IssueCode code, Severity severity,
                           std::string message, uint64_t offset,
                           uint32_t agno, uint32_t agbno, uint64_t ino) {
    if (options.maxIssuesPerCode > 0 &&
        report.countCode(code) >= options.maxIssuesPerCode) {
        return;
    }
    Issue issue;
    issue.code = code;
    issue.severity = severity;
    issue.codeName = issueCodeName(code);
    issue.message = std::move(message);
    issue.offset = offset;
    issue.agno = agno;
    issue.agbno = agbno;
    issue.ino = ino;
    report.issues.push_back(std::move(issue));
}

void ScanContext::addMetadataBlock(uint32_t agno, uint32_t agbno) {
    if (!geoValid || geo.agBlocks == 0) return;
    metadataBlocks.insert(geo.fsbLinear(agno, agbno));
}

Report scanImage(const uint8_t* data, size_t size, const Options& options) {
    ScanContext ctx;
    ctx.data = data;
    ctx.size = size;
    ctx.options = options;

    try {
        if (data == nullptr || size < SB_SECTOR_SIZE) {
            ctx.report.fatal = true;
            ctx.addIssue(IssueCode::ImageTooSmall, Severity::Error,
                         "image buffer is smaller than the 512-byte XFS "
                         "superblock sector");
            ctx.report.clean = false;
            return ctx.report;
        }

        if (!parseSuperblock(ctx)) {
            ctx.report.fatal = true;
            ctx.report.clean = false;
            return ctx.report;
        }

        scanAllocationGroups(ctx);

        if (options.scanGlobalConflicts) {
            runConflictScan(ctx);
        }

        ctx.report.stats.imageBytes = size;
        ctx.report.stats.blockSize = ctx.geo.blockSize;
        ctx.report.stats.inodeSize = ctx.geo.inodeSize;
        ctx.report.stats.agBlocks = ctx.geo.agBlocks;
        ctx.report.stats.agCount = ctx.geo.agCount;
        ctx.report.stats.inodesParsed = static_cast<uint32_t>(
            std::min<uint64_t>(ctx.inodesParsed, UINT32_MAX));
        ctx.report.stats.extentRecords = ctx.extentRecords;
        ctx.report.stats.inobtRecords = static_cast<uint32_t>(
            std::min<uint64_t>(ctx.inobtRecords, UINT32_MAX));
        ctx.report.stats.btreeBlocksVisited = static_cast<uint32_t>(
            std::min<uint64_t>(ctx.btreeBlocksVisited, UINT32_MAX));
        ctx.report.stats.conflicts = static_cast<uint32_t>(
            std::min<uint64_t>(ctx.report.conflicts.size(), UINT32_MAX));

        ctx.report.clean = ctx.report.errorCount() == 0;
    } catch (const std::exception& ex) {
        ctx.addIssue(IssueCode::InternalError, Severity::Error,
                     std::string("scanner exception: ") + ex.what());
        ctx.report.fatal = true;
        ctx.report.clean = false;
    }

    return ctx.report;
}

Report scanImage(const std::vector<uint8_t>& image, const Options& options) {
    return scanImage(image.data(), image.size(), options);
}

Report scanFile(const std::string& path, const Options& options) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        Report report;
        report.fatal = true;
        report.clean = false;
        report.issues.push_back(Issue{
            IssueCode::ImageTooSmall, Severity::Error, "IMAGE_OPEN_FAILED",
            "cannot open image file: " + path});
        report.issues.back().codeName = issueCodeName(IssueCode::ImageTooSmall);
        return report;
    }

    const std::streamsize length = file.tellg();
    if (length < 0) {
        Report report;
        report.fatal = true;
        report.clean = false;
        Issue issue;
        issue.code = IssueCode::ImageTooSmall;
        issue.severity = Severity::Error;
        issue.codeName = issueCodeName(issue.code);
        issue.message = "cannot determine image size: " + path;
        report.issues.push_back(std::move(issue));
        return report;
    }

    std::vector<uint8_t> buffer(static_cast<size_t>(length));
    file.seekg(0, std::ios::beg);
    if (length > 0 &&
        !file.read(reinterpret_cast<char*>(buffer.data()), length)) {
        Report report;
        report.fatal = true;
        report.clean = false;
        Issue issue;
        issue.code = IssueCode::ImageTooSmall;
        issue.severity = Severity::Error;
        issue.codeName = issueCodeName(issue.code);
        issue.message = "failed to read image file: " + path;
        report.issues.push_back(std::move(issue));
        return report;
    }

    return scanImage(buffer, options);
}

} // namespace xfsguard
