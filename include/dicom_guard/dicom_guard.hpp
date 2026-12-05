#pragma once
#ifndef DICOM_GUARD_DICOM_GUARD_HPP
#define DICOM_GUARD_DICOM_GUARD_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace dicom_guard {

inline constexpr std::uint32_t kUndefinedLength = 0xFFFFFFFFu;
inline constexpr std::uint32_t kItemTag = 0xFFFEE000u;
inline constexpr std::uint32_t kItemDelimTag = 0xFFFEE00Du;
inline constexpr std::uint32_t kSeqDelimTag = 0xFFFEE0DDu;
inline constexpr std::uint32_t kPixelDataTag = 0x7FE00010u;
inline constexpr std::uint32_t kMetaGroupLengthTag = 0x00020000u;
inline constexpr std::uint32_t kTransferSyntaxUidTag = 0x00020010u;
inline constexpr std::size_t kPreambleSize = 128;
inline constexpr std::size_t kPart10HeaderSize = 132;
inline constexpr std::size_t kMaxPrivateCreatorLength = 64;

enum class Severity : unsigned char {
    Info = 0,
    Low = 1,
    Medium = 2,
    High = 3,
    Critical = 4
};

enum class FindingCode : unsigned int {
    Ok = 0,
    FileOpenFailed,
    FileTooShort,
    BadPreambleMagic,
    NonZeroPreamble,
    DatasetMissing,
    TruncatedData,
    LengthExceedsBuffer,
    OddValueLength,
    UnknownVr,
    VrReservedBitsNonZero,
    TagOrderViolation,
    UndefinedLengthNotAllowed,
    MetaGroupLengthMismatch,
    MissingTransferSyntaxUid,
    UnknownTransferSyntaxUid,
    UnsupportedTransferSyntax,
    ItemHeaderTruncated,
    ItemLengthExceedsBuffer,
    ItemOddLength,
    SequenceStructureInvalid,
    DelimiterMalformed,
    SequenceTruncated,
    UndefinedSequenceMissingDelimiter,
    UndefinedItemMissingDelimiter,
    NestingDepthExceeded,
    ItemCountExceeded,
    BotLengthNotMultipleOf4,
    BotOffsetWrapAround,
    BotOffsetOutOfBounds,
    BotOffsetOverlap,
    BotTargetNotFragment,
    PrivateCreatorMalformed,
    PrivateTagUndeclaredBlock,
    PrivateTagInflation
};

struct Finding {
    FindingCode code = FindingCode::Ok;
    Severity severity = Severity::Info;
    std::uint16_t group = 0;
    std::uint16_t element = 0;
    std::uint64_t offset = 0;
    std::string message;
};

struct Options {
    std::size_t maxNestingDepth = 64;
    std::size_t maxItems = 200000;
    std::size_t maxFindings = 4096;
    bool checkTagOrder = true;
    bool checkAlignment = true;
    bool checkReservedBits = true;
    bool checkBot = true;
    bool checkPrivateTags = true;
};

struct TransferSyntaxInfo {
    std::string uid;
    std::string name;
    bool explicitVr = true;
    bool bigEndian = false;
    bool encapsulated = false;
    bool deflated = false;
    bool recognized = false;
};

struct ScanResult {
    bool completed = false;
    bool blocked = false;
    std::vector<Finding> findings;
    std::size_t suppressedFindings = 0;
    TransferSyntaxInfo transferSyntax;
    std::string sopClassUid;
    std::string sopInstanceUid;
    std::string implementationClassUid;
    std::uint64_t dataElements = 0;
    std::uint64_t items = 0;
    std::size_t maxDepthSeen = 0;
    std::vector<std::uint32_t> botOffsets;

    bool hasCode(FindingCode code) const;
    std::size_t countCode(FindingCode code) const;
    bool clean() const;
    std::string report() const;
};

ScanResult scanBytes(const std::uint8_t* data, std::size_t size,
                     const Options& options = {});
ScanResult scan(const std::vector<std::uint8_t>& data,
                const Options& options = {});
ScanResult scanFile(const std::string& path, const Options& options = {});

const char* findingCodeName(FindingCode code);
const char* severityName(Severity severity);
Severity defaultSeverity(FindingCode code);
std::string formatFinding(const Finding& finding);

}  // namespace dicom_guard

#endif  // DICOM_GUARD_DICOM_GUARD_HPP
