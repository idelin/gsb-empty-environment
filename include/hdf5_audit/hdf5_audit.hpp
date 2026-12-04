// SPDX-License-Identifier: MIT
//
// hdf5_audit.hpp - Static vulnerability detection library for HDF5 files.
//
// The library is C++17 only (no third-party dependencies). It parses the
// metadata structures that are reachable from the superblock and applies
// bounded, overflow-checked validation so that malformed / hostile files can
// never drive the scanner into an infinite loop or an oversized allocation.
//
// Intended use by an admission service:
//
//   #include <hdf5_audit/hdf5_audit.hpp>
//   hdf5audit::Config cfg;                 // optional thresholds
//   hdf5audit::AuditReport r = hdf5audit::auditFile(path, cfg);
//   if (!r.accepted) { reject and log r.toJson(); }

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace hdf5audit {

// HDF5 superblock signature: 0x89 'H' 'D' 'F' CR LF 0x1A LF.
inline constexpr unsigned char kHdf5Signature[8] = {
    0x89u, 'H', 'D', 'F', 0x0du, 0x0au, 0x1au, 0x0au};

// Severity of a single finding. Admission policy treats Error/Critical as
// rejection reasons; Warning/Info are recorded for telemetry.
enum class Severity : int {
    Info = 0,
    Warning = 1,
    Error = 2,
    Critical = 3,
};

// Stable machine-readable finding codes. Codes are part of the service ABI:
// do not renumber existing values; append new ones at the end.
enum class Code : uint32_t {
    Ok = 0,
    EmptyInput = 1,
    MagicNotFound = 2,
    SuperblockTruncated = 3,
    UnsupportedSuperblockVersion = 4,
    InvalidOffsetSize = 5,
    InvalidLengthSize = 6,
    SuperblockAddressOutOfBounds = 7,
    FileTooLarge = 8,
    IoError = 9,
    UserBlockDetected = 10,
    RootObjectHeaderMissing = 11,
    ObjectHeaderTruncated = 20,
    ObjectHeaderVersionUnsupported = 21,
    ObjectHeaderFlagsInvalid = 22,
    MessageHeaderTruncated = 23,
    MessageDataTruncated = 24,
    MessageChainBudgetExceeded = 25,
    HierarchyBudgetExceeded = 26,
    ContinuationOffsetOutOfBounds = 30,
    ContinuationLengthInvalid = 31,
    ContinuationCycle = 32,
    ContinuationDepthExceeded = 33,
    ContinuationBudgetExceeded = 34,
    LocalHeapMagicInvalid = 40,
    LocalHeapTruncated = 41,
    LocalHeapPointerOutOfBounds = 42,
    LocalHeapFreeListCycle = 43,
    BTreeMagicInvalid = 50,
    BTreeNodeTruncated = 51,
    BTreePointerOutOfBounds = 52,
    BTreeCycle = 53,
    BTreeDepthExceeded = 54,
    BTreeEntryCountExceeded = 55,
    V2BTreeHeaderInvalid = 56,
    V2BTreeNodeInvalid = 57,
    DataspaceTruncated = 60,
    DataspaceRankTooLarge = 61,
    DataspaceProductOverflow = 62,
    DataspaceProductTooLarge = 63,
    DatatypeSizeInvalid = 64,
    ChunkDimsOverflow = 70,
    ChunkLogicalBlockTooLarge = 71,
    ChunkStoredSizeInvalid = 72,
    ChunkRecordTruncated = 73,
    ChunkDataOutOfBounds = 74,
    CompressionRatioExceeded = 75,
    CompressionRatioInvalid = 76,
    FilterPipelineTruncated = 80,
    FilterCountTooLarge = 81,
    UnknownFilter = 82,
    UnsupportedChunkIndex = 83,
};

struct Finding {
    Code code = Code::Ok;
    Severity severity = Severity::Info;
    std::string message;
    uint64_t offset = 0;          // primary file offset associated with the issue
    std::string context;          // traversal path, e.g. "root-oh@0x60/cont@0x400"
};

// Tunable safety thresholds. All limits are enforced with checked arithmetic
// and bounded traversal budgets; nothing here is derived from attacker data
// before validation.
struct Config {
    uint64_t maxFileBytes = (2ull << 30);          // auditFile loading cap (2 GiB)
    uint32_t maxMagicCandidates = 32;               // signature hits inspected
    uint32_t maxContinuationDepth = 32;             // nested CONT chain depth
    uint32_t maxContinuationBlocks = 256;          // total CONT blocks visited
    uint32_t maxMessagesPerStream = 200000;         // messages in one header/block
    uint32_t maxObjectHeaders = 4096;               // object headers visited
    uint32_t maxBTreeDepth = 64;                   // B-tree descent depth
    uint32_t maxBTreeNodes = 8192;                  // B-tree nodes visited
    uint32_t maxBTreeEntriesPerNode = 65535;       // on-disk count is u16
    uint32_t maxHeapFreeNodes = 100000;             // local heap free-list walk
    uint32_t maxDataspaceRank = 32;                // HDF5 maximum rank
    uint64_t maxDataspaceElements = (1ull << 40);   // policy cap on dim product
    uint64_t maxChunkLogicalBytes = (256ull << 20); // 256 MiB logical chunk cap
    double maxCompressionRatio = 10000.0;          // logical / declared stored
    uint32_t maxFilters = 32;                       // HDF5 pipeline limit
    uint32_t maxFilterValues = 4096;               // cd values per filter
    size_t maxFindings = 512;                      // report cap
};

struct SuperblockInfo {
    bool located = false;
    uint64_t magicOffset = 0;
    uint8_t version = 0;                 // 0, 2 or 3
    uint8_t offsetSize = 0;              // 1, 2, 4 or 8
    uint8_t lengthSize = 0;             // 1, 2, 4 or 8
    uint64_t baseAddress = 0;
    uint64_t extensionAddress = 0;
    uint64_t eofAddress = 0;
    uint64_t driverBlockAddress = 0;    // v0 only
    uint64_t freeSpaceAddress = 0;      // v0 only
    uint64_t rootLinkNameOffset = 0;    // v0 root symbol table entry
    uint32_t rootCacheType = 0;         // v0 root symbol table entry
    uint64_t rootScratchBTree = 0;      // v0 root entry scratch (cache type 1)
    uint64_t rootScratchHeap = 0;       // v0 root entry scratch (cache type 1)
    uint64_t rootOhAddress = 0;
    uint16_t groupLeafK = 0;            // v0 only
    uint16_t groupInternalK = 0;         // v0 only
    uint32_t consistencyFlags = 0;       // v0 only
    uint32_t checksum = 0;               // v2/v3 only
    uint32_t totalHeaderSize = 0;        // decoded superblock byte length
};

struct AuditStats {
    uint64_t messagesParsed = 0;
    uint64_t objectHeadersVisited = 0;
    uint64_t continuationBlocksVisited = 0;
    uint64_t btreeNodesVisited = 0;
    uint64_t heapNodesVisited = 0;
    uint64_t datasetsInspected = 0;
    uint64_t chunkRecordsInspected = 0;
};

struct AuditReport {
    bool accepted = true;               // no Error/Critical finding
    bool truncatedFindings = false;      // hit Config::maxFindings
    uint64_t fileSize = 0;
    SuperblockInfo superblock;
    AuditStats stats;
    std::vector<Finding> findings;

    int countSeverity(Severity s) const;
    bool hasCode(Code code) const;
    const Finding* first(Code code) const;
    std::string toText() const;         // human readable report
    std::string toJson() const;         // machine readable report
};

// Audit an in-memory image. The caller keeps the buffer alive for the call.
AuditReport auditBuffer(const uint8_t* data, size_t size,
                        const Config& config = Config{});

// Convenience overload for owned byte vectors.
AuditReport auditBytes(const std::vector<uint8_t>& bytes,
                       const Config& config = Config{});

// Load and audit a file. I/O failures are reported as IoError findings rather
// than exceptions. Reads at most Config::maxFileBytes.
AuditReport auditFile(const std::string& path,
                      const Config& config = Config{});

const char* codeName(Code code);
const char* severityName(Severity severity);

}  // namespace hdf5audit
