#ifndef SFNTGUARD_SFNT_GUARD_H
#define SFNTGUARD_SFNT_GUARD_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace sfntguard {

enum class SfntIssueSeverity {
    Warning,
    Error,
};

enum class SfntIssueCode {
    InputTooLarge,
    TruncatedSfntHeader,
    UnsupportedSfntVersion,
    InvalidNumTables,
    InvalidSearchParameters,
    TruncatedTableDirectory,
    UnsortedTableTags,
    DuplicateTableTag,
    MissingRequiredTable,
    TableOffsetMisaligned,
    TableOutOfBounds,
    OverlappingTables,
    TableChecksumMismatch,
    FontChecksumMismatch,
    ChecksumAdjustmentMismatch,
    MalformedHead,
    MalformedMaxp,
    MalformedLoca,
    LocaOffsetNotMonotonic,
    LocaOffsetOutOfBounds,
    MalformedGlyf,
    GlyphHeaderOutOfBounds,
    InvalidComponentIndex,
    ComponentCycle,
    ComponentDepthExceeded,
    MalformedCff2Header,
    MalformedCff2Index,
    MissingCharStrings,
    CharStringsCountMismatch,
    MalformedFdSelect,
    MalformedCharString,
    CharStringStackOverflow,
    CharStringStackUnderflow,
    InvalidSubroutineIndex,
    UnresolvedSubroutineIndex,
    SubroutineCallCycle,
    SubroutineDepthExceeded,
    CharStringOperationLimit,
    TooManyIssues,
};

struct SfntGuardConfig {
    std::size_t maxFileSize = 256u * 1024u * 1024u;
    std::size_t maxTables = 4095;
    std::size_t maxIssues = 512;

    // Hard host limits. A font may request a CFF2 stack of its own, but it is
    // still rejected if it exceeds this value. OpenType permits at most 513.
    std::size_t maxCffStackDepth = 513;
    std::size_t maxCffCallDepth = 10;
    std::size_t maxCffIndexEntries = 65536;
    std::size_t maxCffOperations = 2000000;

    std::size_t maxGlyphComponentDepth = 64;

    bool verifyTableChecksums = true;
    bool verifyFontChecksum = true;
    bool requireRequiredTables = true;
};

struct SfntIssue {
    SfntIssueCode code = SfntIssueCode::MalformedCharString;
    SfntIssueSeverity severity = SfntIssueSeverity::Error;
    std::uint64_t offset = 0;
    std::uint32_t tableTag = 0;
    std::string message;
};

using SfntAnalysisResult = std::vector<SfntIssue>;

SfntAnalysisResult analyze_sfnt(
    const std::uint8_t* data,
    std::size_t size,
    const SfntGuardConfig& config = SfntGuardConfig{});

SfntAnalysisResult analyze_sfnt(
    const std::vector<std::uint8_t>& font,
    const SfntGuardConfig& config = SfntGuardConfig{});

bool has_errors(const SfntAnalysisResult& result);
const char* issue_code_name(SfntIssueCode code);
std::string table_tag_string(std::uint32_t tag);

}  // namespace sfntguard

// Convenience aliases for hosts that consume the component without a namespace.
using sfntguard::SfntAnalysisResult;
using sfntguard::SfntGuardConfig;
using sfntguard::SfntIssue;
using sfntguard::SfntIssueCode;
using sfntguard::SfntIssueSeverity;
using sfntguard::analyze_sfnt;
using sfntguard::has_errors;
using sfntguard::issue_code_name;
using sfntguard::table_tag_string;

#endif  // SFNTGUARD_SFNT_GUARD_H
