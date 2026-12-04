// SPDX-License-Identifier: MIT
//
// PST NDB layer static validator (C++17, standard library only).
//
// This component performs static, fail-closed inspection of the NDB
// (Node Database) storage layer of a PST image before an archive engine
// imports it.  It recognises the "!BDN" signature and the ANSI (0x0017)
// / Unicode (0x0018) format versions, validates the header root BREFs,
// walks the BBT and NBT B-Trees (level ordering, key ordering, physical
// bounds and extent overlap), and parses the XBLOCK / XXBLOCK indirect
// reference trees (dangling BIDs, reference cycles and lcbTotal
// accumulation wrap).
//
// The parser is deliberately non-mutating: it never modifies the input
// buffer and never follows pointers outside the supplied image.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pst::ndb {

// PST header wVer values understood by the inspection profile.
enum class PstVersion : std::uint16_t {
    Unknown = 0,
    Ansi = 0x0017,     // 32-bit BID / IB, 8-byte BREF
    Unicode = 0x0018,  // 64-bit BID / IB, 16-byte BREF
};

// Stable machine-readable rejection codes.  New codes may be appended;
// existing numeric values must not be renumbered.
enum class IssueCode : std::uint32_t {
    None = 0,

    // Input / header
    InputEmpty = 1,
    InputTooSmall = 2,
    InputExceedsLimit = 3,
    FileOpenFailed = 4,
    BadMagicBdn = 10,
    BadClientMagicSm = 11,
    UnsupportedVersion = 12,
    HeaderTruncated = 13,
    RootBrefTruncated = 14,
    RootBrefOffsetOutOfBounds = 15,
    RootBrefAlignment = 16,
    RootBrefBadBid = 17,

    // BTPAGE / BBT / NBT structural checks
    PageOffsetOutOfBounds = 30,
    PageTailTruncated = 31,
    PageTailInconsistent = 32,
    PageEntryStrideInvalid = 33,
    LevelNotStrictlyDecreasing = 34,
    KeyNotStrictlyIncreasing = 35,
    KeyRangeViolation = 36,
    TreeCycleDetected = 37,
    TreeDepthLimit = 38,
    TreePageBudget = 39,
    RefOffsetOutOfBounds = 40,
    RefAlignment = 41,
    RefZeroBid = 42,
    PhysicalOverlap = 43,
    DuplicateBlockBid = 44,

    // Block / trailer / cross-tree consistency
    BlockTrailerNotFound = 50,
    BlockLengthInvalid = 51,
    BlockBidMismatch = 52,
    BbtLeafBidMismatch = 53,
    NbtBidMissingInBbt = 54,
    CrossTreeLocationMismatch = 55,

    // XBLOCK / XXBLOCK indirect trees
    IndirectHeaderInvalid = 60,
    IndirectMissingBid = 61,
    IndirectCycleDetected = 62,
    IndirectDepthLimit = 63,
    IndirectNodeBudget = 64,
    LcbTotalMismatch = 65,
    LcbTotalOverflow = 66,
    FindingLimitReached = 67,

    InternalError = 99,
};

// One concrete finding.  All offsets are absolute byte offsets inside the
// inspected image (0-based).  `value` carries the offending numeric value
// (key, level, BID or accumulated total) when relevant.
struct Issue {
    IssueCode code = IssueCode::None;
    std::string tree;  // "HEADER", "BBT", "NBT", "XBLOCK", "XXBLOCK"
    std::uint64_t offset = 0;
    std::uint64_t value = 0;
    std::string message;
};

// Tunable safety budgets.  Defaults are generous for real PST files while
// keeping a hostile payload from driving unbounded work.
struct Options {
    std::size_t maxInputBytes = 512ull * 1024 * 1024;
    std::uint32_t maxTreeDepth = 64;
    std::uint64_t maxTreePages = 500000;
    std::uint64_t maxIndirectNodes = 500000;
    bool checkTrailerBid = true;
    bool checkPhysicalOverlap = true;
};

// Aggregated scan result.  `clean()` is true iff no finding was recorded.
struct Report {
    bool recognized = false;
    PstVersion version = PstVersion::Unknown;
    bool unicode = false;
    std::vector<Issue> issues;

    std::uint64_t inputBytes = 0;
    std::uint64_t bbtPagesVisited = 0;
    std::uint64_t nbtPagesVisited = 0;
    std::uint64_t bbtLeafEntries = 0;
    std::uint64_t nbtLeafEntries = 0;
    std::uint64_t blocksResolved = 0;
    std::uint64_t indirectNodesVisited = 0;
    std::uint64_t cycleFindings = 0;

    bool clean() const { return issues.empty(); }
    bool has(IssueCode code) const;
    std::size_t count(IssueCode code) const;
};

// Validate an in-memory PST image.  Never throws for malformed input;
// a top-level failure is reported as IssueCode::InternalError.
Report validate(const std::uint8_t* data, std::size_t size,
                const Options& options = Options{});
Report validate(const std::vector<std::uint8_t>& image,
                const Options& options = Options{});

// Load and validate a PST file from disk.  A missing/unreadable file yields
// a report containing IssueCode::FileOpenFailed.
Report validateFile(const std::string& path,
                    const Options& options = Options{});

// Stable short name for a code (e.g. "KeyNotStrictlyIncreasing").
const char* issueCodeName(IssueCode code);

// Human-readable multi-line report used by the CLI and diagnostics.
std::string formatReport(const Report& report);

// Checked accumulation of block byte lengths.  `overflow` is set when the
// uint64 sum cannot be represented; `total` holds the wrapped-free
// saturated-ish partial result on failure (callers must reject).
struct LengthSum {
    std::uint64_t total = 0;
    bool overflow = false;
};
LengthSum accumulateLengths(const std::uint64_t* lengths, std::size_t count);

// Verify an accumulated indirect-data total against the 32-bit lcbTotal
// field stored in an XBLOCK/XXBLOCK header.  Returns true when the total
// fits uint32 and equals the declared value.  On failure `code` is set to
// LcbTotalOverflow or LcbTotalMismatch.
bool checkLcbTotal(std::uint64_t accumulated,
                   std::uint32_t declaredLcbTotal,
                   IssueCode* code);

}  // namespace pst::ndb
