// SPDX-License-Identifier: MIT
//
// sevenzip_guard: static, dependency-free (C++17 standard library only)
// vulnerability detection for 7-Zip (.7z) archives.
//
// The scanner parses and audits 7z metadata *before* an extraction library
// touches the archive.  It rejects malformed SignatureHeader fields,
// truncated/non-canonical REAL_UINT64 numbers, invalid stream graphs
// (bind-pair cycles, duplicate/out-of-range bindings), out-of-bounds or
// overlapping packed stream intervals, excessive EncodedHeader nesting and
// decompression-bomb expansion ratios.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace szguard {

enum class Severity {
    Error,    // Archive must be rejected before extraction.
    Warning   // Suspicious/unsupported but not a hard structural violation.
};

// Stable diagnostic codes.  New codes may be appended; never renumber.
enum class IssueCode {
    Ok = 0,

    // SignatureHeader (32 bytes)
    InputEmpty,
    FileTooSmall,
    BadMagic,
    UnsupportedVersion,
    StartHeaderCrcMismatch,
    OffsetOverflow,
    NextHeaderOutOfBounds,
    NextHeaderCrcMismatch,
    NextHeaderOversizeLimit,

    // REAL_UINT64 / generic metadata framing
    NumberTruncated,
    NumberNonCanonical,
    MetadataTruncated,
    InvalidProperty,
    UnknownProperty,
    CountLimitExceeded,

    // PackInfo
    PackPosOverflow,
    PackStreamOutOfBounds,
    PackSizesMissing,
    PackSizeCountMismatch,
    PackIntervalsOverlap,
    PackStreamMapping,

    // UnpackInfo / Folders / Coders / BindPairs
    FolderMalformed,
    ExternalFolderUnsupported,
    InvalidCoderId,
    BindCountInconsistent,
    FolderNoPackedInput,
    BindIndexOutOfRange,
    DuplicateBindEndpoint,
    PackedIndexOutOfRange,
    DuplicatePackedIndex,
    PackedInputInconsistent,
    CoderCycle,
    UnpackSizeMissing,
    SubStreamSizeInconsistent,

    // EncodedHeader recursion / bombs
    EncodedHeaderDepthExceeded,
    EncodedHeaderOpaque,
    BombFolderRatio,
    BombTotalRatio,
    BombAbsoluteSize,

    // File access
    IoError
};

struct Issue {
    IssueCode code = IssueCode::Ok;
    Severity severity = Severity::Error;
    std::string message;
    uint64_t fileOffset = 0;  // Best-effort absolute offset in the archive.
    int depth = 0;           // EncodedHeader nesting depth (0 = outer header).
};

// Budget / policy knobs.  Defaults are conservative for a mail-gateway /
// file-admission sandbox; callers may tighten or relax them.
struct Limits {
    // Maximum accepted NextHeaderSize (the metadata blob named by the
    // SignatureHeader).  Larger blobs are refused without parsing.
    uint64_t maxNextHeaderSize = 256ULL * 1024 * 1024;  // 256 MiB

    // Maximum number of nested EncodedHeader layers descended through.
    uint32_t maxEncodedHeaderDepth = 8;

    uint64_t maxFiles = 1ULL << 20;
    uint64_t maxFoldersPerStreams = 4096;
    uint64_t maxCodersPerFolder = 64;
    // Cap on total global input/output stream indices inside one Folder.
    uint64_t maxStreamIndices = 1ULL << 20;
    uint64_t maxPackStreams = 1ULL << 20;
    uint64_t maxCoderProperties = 64ULL * 1024 * 1024;

    // Reject a folder when unpackBytes > packBytes * maxFolderRatio.
    uint64_t maxFolderRatio = 1024;
    // Reject a StreamsInfo scope when sum(folder unpack) >
    // sum(pack sizes) * maxTotalRatio.
    uint64_t maxTotalRatio = 1024;

    // Absolute decompressed-size ceilings (defense in depth).
    uint64_t maxFolderUnpackBytes = 2ULL * 1024 * 1024 * 1024;  // 2 GiB
    uint64_t maxTotalUnpackBytes = 8ULL * 1024 * 1024 * 1024;   // 8 GiB

    bool verifyCrc32 = true;
    bool rejectNonCanonicalNumbers = true;
    // When true, EncodedHeader layers using non-COPY codecs cannot be
    // recursively inspected by this metadata-only engine and produce a
    // Warning.  When false they are hard errors (fail closed).
    bool allowOpaqueEncodedHeaders = true;
};

struct FolderAudit {
    std::size_t scopeIndex = 0;
    std::size_t folderIndex = 0;
    int encodedDepth = 0;
    uint64_t coderCount = 0;
    uint64_t totalInStreams = 0;
    uint64_t totalOutStreams = 0;
    uint64_t bindCount = 0;
    uint64_t packedStreamCount = 0;
    uint64_t packBytes = 0;
    uint64_t unpackBytes = 0;
    uint64_t expansionRatioNumerator = 0;  // unpack
    uint64_t expansionRatioDenominator = 0; // pack
    bool cyclic = false;
};

struct PackInterval {
    uint64_t start = 0;  // Absolute file offset (inclusive).
    uint64_t end = 0;    // Absolute file offset (exclusive).
    int encodedDepth = 0;
};

struct Report {
    bool accepted = false;  // True iff no Severity::Error issue was found.

    std::vector<Issue> issues;
    std::vector<FolderAudit> folders;
    std::vector<PackInterval> packIntervals;

    uint64_t fileSize = 0;
    uint32_t signatureVersionMajor = 0;
    uint32_t signatureVersionMinor = 0;
    uint32_t startHeaderCrc = 0;
    uint64_t nextHeaderOffset = 0;  // Relative to byte 32.
    uint64_t nextHeaderSize = 0;
    uint32_t nextHeaderCrc = 0;
    uint64_t nextHeaderAbsoluteOffset = 0;

    int maxEncodedDepthReached = 0;
    std::size_t streamsScopeCount = 0;
    std::size_t folderCount = 0;
    uint64_t totalPackBytes = 0;
    uint64_t totalUnpackBytes = 0;

    bool hasIssue(IssueCode code) const;
    bool hasError(IssueCode code) const;
    std::size_t errorCount() const;
    std::size_t warningCount() const;
    std::string summary() const;
};

// Scan an in-memory archive image.  The buffer must remain valid for the
// duration of the call; the scanner never retains pointers into it.
Report scanBytes(const uint8_t* data, std::size_t size,
                 const Limits& limits = Limits{});
Report scanSpan(const std::vector<uint8_t>& bytes,
                const Limits& limits = Limits{});

// Read and scan an archive file.  Returns IoError in the report if the
// file cannot be opened/read.
Report scanFile(const std::string& path,
                const Limits& limits = Limits{});

const char* issueCodeName(IssueCode code);
const char* issueCodeDescription(IssueCode code);

}  // namespace szguard
