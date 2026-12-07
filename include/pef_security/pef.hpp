// SPDX-License-Identifier: MIT
//
// pef_security - static safety analyzer for Apple PEF (Preferred Executable
// Format) containers.
//
// The library is pure C++17 standard library.  It works directly on a raw
// big-endian byte stream (the contents of a PEF container file / data fork)
// and never executes any of the parsed code or bytecode.
//
// Reference layout: Apple CarbonCore PEFBinaryFormat.h (PEF version 1):
//   * 40-byte PEFContainerHeader
//   * 28-byte PEFSectionHeader array (nameOffset + 5 u32 + 4 u8)
//   * PIData pattern-initialization byte streams (section kind 2)
//   * Loader section: 56-byte PEFLoaderInfoHeader, 24-byte imported library
//     entries, 4-byte imported symbol entries, 12-byte relocation headers and
//     the 16-bit relocation chunk bytecode.

#ifndef PEF_SECURITY_PEF_HPP
#define PEF_SECURITY_PEF_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pef {

// Severity of a finding.  Error/Critical findings make a container unsuitable
// for loading by a security-conscious host.
enum class AlertSeverity : std::uint8_t {
    Info = 0,
    Warning = 1,
    Error = 2,
    Critical = 3,
};

// Stable, structured alert codes.  Numeric values are part of the API and are
// intentionally never reused.
enum class AlertCode : std::uint32_t {
    None = 0,

    // Container header / framing.
    TruncatedContainerHeader = 1,
    BadMagicTag1 = 2,
    BadMagicTag2 = 3,
    UnsupportedArchitecture = 4,
    UnsupportedFormatVersion = 5,
    SectionTableTruncated = 6,
    InstantiatedCountExceedsTotal = 7,
    InvalidAlignment = 8,
    ReservedHeaderFieldNonZero = 9,
    UnknownSectionKind = 10,
    InvalidShareKind = 11,

    // Section file ranges and size invariants.
    SectionRangeIntegerOverflow = 20,
    SectionRangeOutOfFile = 21,
    SectionDataOverlapsMetadata = 22,
    SectionOverlap = 23,
    PackedSizeExceedsUnpacked = 24,
    UnpackedSizeExceedsTotal = 25,

    // Permission / W^X policy.
    WritableExecutableSection = 30,
    SectionShareContradiction = 31,

    // Loader tables.
    LoaderSectionMissing = 40,
    LoaderHeaderTruncated = 41,
    LoaderRoutineSectionOutOfRange = 42,
    ImportLibraryTableOutOfBounds = 43,
    ImportSymbolTableOutOfBounds = 44,
    RelocHeaderTableOutOfBounds = 45,
    ImportLibrarySymbolRange = 46,
    LoaderStringOffsetOutOfBounds = 47,
    RelocAreaOffsetOutOfBounds = 48,
    RelocHeaderSectionOutOfRange = 49,
    RelocStreamOutOfBounds = 50,
    RelocInstrOffsetMismatch = 51,
    RelocStreamMisaligned = 52,

    // PIData expansion.
    PidataTruncatedInstruction = 60,
    PidataTruncatedArgument = 61,
    PidataTruncatedLiteralData = 62,
    PidataCountOverflow = 63,
    PidataOutputExceedsUnpacked = 64,
    PidataBombDetected = 65,
    PidataUnknownOpcode = 66,

    // Relocation bytecode.
    RelocTruncatedInstruction = 80,
    RelocUnknownOpcode = 81,
    RelocRepeatBlockUnderflow = 82,
    RelocNestedRepeat = 83,
    RelocRepeatBudgetExhausted = 84,
    RelocSectionIndexOutOfRange = 85,
    RelocImportIndexOutOfRange = 86,
    RelocWriteOutOfSection = 87,
    RelocCursorOutOfSection = 88,
};

struct Alert {
    AlertCode code = AlertCode::None;
    AlertSeverity severity = AlertSeverity::Error;
    std::string message;

    // Location context (all offsets are absolute byte offsets inside the
    // container unless noted otherwise; UINT32_MAX means "not applicable").
    std::uint32_t sectionIndex = UINT32_MAX;
    std::uint64_t offset = 0;
    std::uint64_t detail = 0;

    bool isError() const noexcept {
        return severity == AlertSeverity::Error ||
               severity == AlertSeverity::Critical;
    }
};

const char* alertCodeName(AlertCode code) noexcept;
const char* alertSeverityName(AlertSeverity severity) noexcept;

// Section kind values from PEFBinaryFormat.h.
enum SectionKind : std::uint8_t {
    kSectionCode = 0,            // Code, presumed pure & position independent.
    kSectionUnpackedData = 1,    // Unpacked writeable data.
    kSectionPackedData = 2,      // PIData: packed writeable data.
    kSectionPIData = 2,          // Alias: pattern-initialized data section.
    kSectionConstant = 3,        // Read-only data.
    kSectionLoader = 4,           // Loader tables (non-instantiated).
    kSectionDebug = 5,            // Reserved.
    kSectionExecData = 6,        // Intermixed code and writeable data (RWX).
    kSectionException = 7,       // Reserved.
    kSectionTraceback = 8,       // Reserved.
};

const char* sectionKindName(std::uint8_t kind) noexcept;

// shareKind values for writeable sections (PEFBinaryFormat.h).
enum SectionShareKind : std::uint8_t {
    kSectionShareDefault = 0,
    kSectionShareProcess = 1,   // Shared within a single process.
    kSectionShareGlobal = 4,    // Shared across the whole system.
    kSectionShareProtected = 5, // Readable system-wide, writable only privileged.
};

// Imported/exported symbol classes (PEFBinaryFormat.h).
enum SymbolClass : std::uint8_t {
    kPEFCodeSymbol = 0x00,
    kPEFDataSymbol = 0x01,
    kPEFTVectorSymbol = 0x02,
    kPEFTOCSymbol = 0x03,
    kPEFGlueSymbol = 0x04,
    kPEFUndefinedSymbol = 0x0F,
    kPEFWeakImportSymMask = 0x80,
};

struct SectionInfo {
    std::uint32_t index = 0;
    std::int32_t nameOffset = -1;
    std::uint32_t defaultAddress = 0;
    std::uint32_t totalSize = 0;       // totalLength: fully expanded extent.
    std::uint32_t unpackedSize = 0;   // unpackedLength: initialized part.
    std::uint32_t packedSize = 0;     // containerLength: raw container bytes.
    std::uint32_t containerOffset = 0;
    std::uint8_t kind = 0;
    std::uint8_t shareKind = 0;
    std::uint8_t alignment = 0;      // log2 of preferred alignment.
    std::uint8_t reservedA = 0;

    // Derived range (offset + packedSize in 64-bit, no wrap).
    std::uint64_t dataEnd = 0;
    bool rangeOverflow32 = false;
    bool rangeWithinFile = false;
};

struct ImportedLibraryInfo {
    std::uint32_t nameOffset = 0;
    std::uint32_t oldImpVersion = 0;
    std::uint32_t currentVersion = 0;
    std::uint32_t symbolCount = 0;
    std::uint32_t firstSymbol = 0;
    std::uint8_t options = 0;
};

struct ImportedSymbolInfo {
    std::uint8_t symbolClass = 0;
    std::uint32_t nameOffset = 0;
};

struct RelocHeaderInfo {
    std::uint16_t sectionIndex = 0;
    std::uint16_t reservedA = 0;
    std::uint32_t relocChunkCount = 0;  // Number of 16-bit chunks.
    std::uint32_t firstRelocOffset = 0; // Byte offset into reloc area.
};

struct RelocStreamStats {
    std::uint32_t relocHeaderIndex = 0;
    std::uint32_t targetSectionIndex = 0;
    std::uint64_t chunksDecoded = 0;
    std::uint64_t writeActions = 0;
    std::uint64_t repeatReplays = 0;
    bool completed = false;
};

struct LoaderInfo {
    bool present = false;
    std::uint32_t sectionIndex = UINT32_MAX;
    std::uint32_t dataSize = 0;  // packedSize of the loader section.

    std::int32_t mainSection = -1;
    std::uint32_t mainOffset = 0;
    std::int32_t initSection = -1;
    std::uint32_t initOffset = 0;
    std::int32_t termSection = -1;
    std::uint32_t termOffset = 0;

    std::uint32_t importedLibraryCount = 0;
    std::uint32_t totalImportedSymbolCount = 0;
    std::uint32_t relocSectionCount = 0;
    std::uint32_t relocInstrOffset = 0;
    std::uint32_t loaderStringsOffset = 0;
    std::uint32_t exportHashOffset = 0;
    std::uint32_t exportHashTablePower = 0;
    std::uint32_t exportedSymbolCount = 0;

    std::vector<ImportedLibraryInfo> libraries;
    std::vector<ImportedSymbolInfo> symbols;
    std::vector<RelocHeaderInfo> relocHeaders;
    std::vector<RelocStreamStats> relocStats;
};

struct ContainerInfo {
    char tag1[4] = {'J', 'o', 'y', '!'};
    char tag2[4] = {'p', 'e', 'f', 'f'};
    std::uint32_t architecture = 0;  // Big-endian FourCC, e.g. 'pwpc'.
    std::uint32_t formatVersion = 0;
    std::uint32_t dateTimeStamp = 0;
    std::uint32_t oldDefVersion = 0;
    std::uint32_t oldImpVersion = 0;
    std::uint32_t currentVersion = 0;
    std::uint16_t sectionCount = 0;
    std::uint16_t instantiatedSectionCount = 0;
    std::uint32_t reservedA = 0;

    std::vector<SectionInfo> sections;
    LoaderInfo loader;
};

struct ScanOptions {
    // Maximum number of output bytes a single PIData section may expand to
    // before the analyzer declares a decompression bomb.  Bounds analyzer
    // memory use even when the declared unpackedSize is enormous.
    std::uint64_t maxPidataExpansion = 256ull * 1024 * 1024;

    // Maximum number of simulated relocation word-write actions across the
    // whole Loader stream (repeat expansion is over-approximated).
    std::uint64_t maxRelocWriteActions = 2'000'000;

    // Maximum number of chunk decode steps (including repeat replays) before
    // the relocation VM gives up; guarantees linear-time analysis on hostile
    // bytecode.
    std::uint64_t maxRelocDecodeSteps = 8'000'000;

    // Treat an unknown architecture FourCC as an Error instead of a Warning.
    bool strictArchitecture = false;

    // Enforce the W^X policy: a section that is both writable and executable
    // is reported.  ExecData (kind 6) is always in this set; a Code section
    // carrying a writable shareKind marker is too.
    bool enforceWritableExecutable = true;
};

struct ScanResult {
    bool magicRecognized = false;
    bool headerParsed = false;
    ContainerInfo container;
    std::vector<Alert> alerts;

    bool hasAlert() const noexcept { return !alerts.empty(); }
    bool hasError() const noexcept;
    std::size_t errorCount() const;

    // True when no Error/Critical finding was raised.  Warnings/Info do not
    // block loading under the default policy.
    bool safeToLoad() const noexcept { return !hasError(); }

    // First alert with the given code, or nullptr.
    const Alert* find(AlertCode code) const noexcept;
    std::size_t count(AlertCode code) const noexcept;

    // Human-readable multi-line report.
    std::string report() const;

    // Machine-readable JSON document (alerts + container summary).
    std::string toJson() const;
};

// Analyze a raw PEF container byte buffer.  Never throws on malformed input;
// all structural problems are returned as Alert entries.
ScanResult scanPeF(const std::uint8_t* data, std::size_t size,
                   const ScanOptions& options = ScanOptions{});

ScanResult scanPeF(const std::vector<std::uint8_t>& bytes,
                   const ScanOptions& options = ScanOptions{});

// Convenience: FourCC to printable name ("pwpc" -> "PowerPC").
std::string architectureName(std::uint32_t fourcc);

// Bounded PIData expansion used internally and exposed for tooling/tests.
// On success returns the expanded bytes (at most unpackedLimit and
// options.maxPidataExpansion).  On malicious streams `ok` is false and
// `alerts` contains the precise reason; `output` may contain the prefix that
// was produced before the boundary was crossed.
struct PidataExpandResult {
    bool ok = false;
    std::vector<std::uint8_t> output;
    std::vector<Alert> alerts;
    std::uint64_t instructionsDecoded = 0;
};

PidataExpandResult expandPidata(const std::uint8_t* stream,
                                std::size_t streamSize,
                                std::uint32_t unpackedLimit,
                                const ScanOptions& options = ScanOptions{},
                                std::uint32_t sectionIndex = UINT32_MAX);

}  // namespace pef

#endif  // PEF_SECURITY_PEF_HPP
