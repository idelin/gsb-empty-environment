// SPDX-License-Identifier: MIT
//
// xfsguard - embeddable offline static detector for untrusted Linux XFS v5
// disk images (cloud image admission / host import gating).
//
// The core entry point is scanImage(); it operates on a read-only memory
// buffer (for example an mmap()'d image or a loaded artifact) and never
// mutates the input.  The library is pure C++17 with no third-party
// dependencies.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace xfsguard {

const char* libraryVersion();

enum class Severity : uint8_t {
    Error, // metadata violates the XFS format or a safety invariant
    Warning // suspicious but not independently fatal
};

// Stable machine-readable issue codes.  The string returned by
// issueCodeName() is intended for logs, admission decisions and tests.
enum class IssueCode : uint16_t {
    Ok = 0,
    ImageTooSmall,
    SbMagicBad,
    SbVersionBad,
    SbFeaturesBad,
    SbGeometryBad,
    SbCrcMismatch,
    AgHeaderUnreadable,
    AgfMagicBad,
    AgfVersionBad,
    AgfSeqnoBad,
    AgfLengthBad,
    AgfCrcMismatch,
    AgiMagicBad,
    AgiVersionBad,
    AgiSeqnoBad,
    AgiLengthBad,
    AgiCrcMismatch,
    AgRootBad,
    BtreeMagicBad,
    BtreeCrcMismatch,
    BtreeLevelBad,
    BtreeNumrecsBad,
    BtreeBlockTruncated,
    BtreeSiblingMismatch,
    BtreeSiblingCycle,
    BtreeKeyOutOfRange,
    BtreeChildOutOfRange,
    BtreeTraversalLimit,
    InodeLocationBad,
    InodeMagicBad,
    InodeVersionBad,
    InodeFormatBad,
    InodeCrcMismatch,
    InodeExtentCountTooLarge,
    InodeForkOverlap,
    InodeForkOutOfBounds,
    ExtentBadCount,
    ExtentLogicalOrder,
    ExtentLogicalOverlap,
    ExtentLogicalOverflow,
    ExtentPhysOutOfAg,
    ExtentPhysOverflow,
    PhysBlockConflict,
    MetadataRegionOverlap,
    InternalError
};

const char* issueCodeName(IssueCode code);

struct Issue {
    IssueCode code = IssueCode::Ok;
    Severity severity = Severity::Error;
    std::string codeName;
    std::string message;

    // Best-effort localization of the problem inside the image.
    uint64_t offset = UINT64_MAX; // byte offset in the image
    uint32_t agno = UINT32_MAX;    // allocation group
    uint32_t agbno = UINT32_MAX;  // block inside the AG
    uint64_t ino = UINT64_MAX;     // (agno << 32) | agino when known
};

struct BlockOwner {
    uint32_t agno = UINT32_MAX;
    uint32_t agino = UINT32_MAX; // inode index inside the AG
    uint8_t fork = 0;            // 0 = data fork, 1 = attribute fork
    std::string label;            // human readable, e.g. "ag0:ino128/data"
};

// A physical block interval expressed in AG-relative coordinates.
struct PhysRange {
    uint32_t agno = 0;
    uint32_t agbno = 0;
    uint32_t count = 0; // number of filesystem blocks
};

struct Conflict {
    PhysRange range;
    std::vector<BlockOwner> owners; // distinct files/forks sharing the range
    bool overlapsMetadata = false;  // overlaps reserved/metadata blocks
    std::string kind;               // e.g. "cross-inode-sharing"
    std::string description;
};

struct ScanStats {
    uint64_t imageBytes = 0;
    uint32_t blockSize = 0;
    uint32_t inodeSize = 0;
    uint32_t agBlocks = 0;
    uint32_t agCount = 0;
    uint32_t agsScanned = 0;
    uint32_t agfCrcOk = 0;
    uint32_t agiCrcOk = 0;
    uint32_t inodesParsed = 0;
    uint64_t extentRecords = 0;
    uint32_t inobtRecords = 0;
    uint32_t btreeBlocksVisited = 0;
    uint32_t conflicts = 0;
};

struct Options {
    bool verifyCrc = true;
    bool scanGlobalConflicts = true;

    // Resource bounds for adversarial metadata (prevents tree-walk loops
    // and pathological allocation from stalling an admission host).
    size_t maxBtreeBlocks = 4096;
    size_t maxIssuesPerCode = 1024;
};

struct Report {
    bool clean = true;       // no Error-severity issues
    bool fatal = false;      // superblock could not be parsed
    std::vector<Issue> issues;
    std::vector<Conflict> conflicts;
    ScanStats stats;

    bool hasCode(IssueCode code) const;
    size_t countCode(IssueCode code) const;
    size_t errorCount() const;
    size_t warningCount() const;
    std::string summary() const;
};

// Scan an in-memory image.  The buffer is only read.
Report scanImage(const uint8_t* data, size_t size,
                 const Options& options = Options{});

// Convenience overload for a loaded image container.
Report scanImage(const std::vector<uint8_t>& image,
                 const Options& options = Options{});

// Load an image file and scan it.  Uses std::ifstream; for very large images
// prefer mmap() + scanImage(ptr, size) in the embedding host.
Report scanFile(const std::string& path,
                const Options& options = Options{});

} // namespace xfsguard
