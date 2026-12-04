// SPDX-License-Identifier: MIT
//
// hevc_guard - embeddable, zero-dependency C++17 static analyzer for
// HEVC / H.265 (ITU-T H.265) Annex-B byte streams.
//
// The library is offline and allocation-only-through-std-vector; it never
// touches the filesystem unless Analyzer::analyzeFile() is used and never
// throws from the parsing pipeline (malformed input is reported as Findings).

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace hevc_guard {

/// Severity of a structured finding.
enum class Severity : std::uint8_t {
    Info = 0,
    Warning = 1,
    Error = 2,
};

/// Stable, machine-readable vulnerability / malformed-syntax codes.
enum class FindingCode : std::uint16_t {
    None = 0,

    // Input / Annex-B container / NALU header / RBSP layer.
    EmptyInput,
    InputReadError,
    NoStartCode,
    NaluHeaderTruncated,
    ForbiddenZeroBit,
    ReservedNalUnitType,
    NonBaseLayerId,
    InvalidTemporalId,
    IllegalEmulationPrevention,
    BareStartCodeInRbsp,
    BitstreamOverrun,
    ExpGolombOverflow,

    // SPS (NAL unit type 33) semantic checks.
    InvalidSpsId,
    InvalidMaxSubLayersMinus1,
    InvalidChromaFormatIdc,
    InvalidPictureWidth,
    InvalidPictureHeight,
    InvalidPictureDimensions,
    InvalidCodingBlockSize,
    InvalidBitDepth,
    ScalingListMatrixIndexOutOfRange,
    ScalingListCoefficientOutOfRange,
    TooManyShortTermRefPicSets,
    RefPicSetCountExceedsDpb,
    InvalidRefRpsIndex,
    MalformedSps,

    // PPS (NAL unit type 34) semantic checks.
    InvalidPpsId,
    DanglingSpsReference,
    TileGridOverflow,
    InvalidInitQp,
    MalformedPps,

    // Slice segment header (NAL unit types 0..21) semantic checks.
    DanglingPpsReference,
    SliceAddressOutOfRange,
    MalformedSliceHeader,
};

/// One structured alert emitted by the analyzer.
struct Finding {
    FindingCode code = FindingCode::None;
    Severity severity = Severity::Error;
    /// Stable identifier string, e.g. "ExpGolombOverflow".
    std::string codeName;
    /// Human readable description including the offending values.
    std::string message;
    /// Syntax location hint, e.g. "SPS[0]/scaling_list_data[0][0]".
    std::string location;
    /// Index of the owning NALU in stream order (SIZE_MAX if unknown).
    std::size_t naluIndex = static_cast<std::size_t>(-1);
    /// Decoded nal_unit_type (-1 when the header could not be decoded).
    int naluType = -1;
    /// Byte offset of the NALU header inside the original input.
    std::size_t inputOffset = 0;
    /// Bit offset inside the unescaped RBSP where the failure was detected.
    std::size_t bitOffset = 0;
};

/// Decoded Annex-B NALU record (one per start-code delimited unit).
struct NaluRecord {
    std::size_t index = 0;
    std::size_t startCodeOffset = 0;
    std::size_t startCodeLength = 0;  // 3 or 4
    std::size_t headerOffset = 0;    // offset of the 2-byte NAL header
    std::size_t length = 0;          // header + payload bytes up to next start code

    std::uint8_t forbiddenZeroBit = 0;
    std::uint8_t nalUnitType = 0;
    std::uint8_t nuhLayerId = 0;
    std::uint8_t nuhTemporalIdPlus1 = 0;
    bool headerPresent = false;
};

/// Complete result of analyzing one Annex-B byte stream.
struct AnalysisResult {
    std::vector<Finding> findings;
    std::vector<NaluRecord> nalus;

    std::size_t spsCount = 0;
    std::size_t ppsCount = 0;
    std::size_t sliceCount = 0;
    bool hasIdr = false;

    /// True when no Error-severity finding was emitted.
    bool ok() const;

    /// True if at least one finding with the given code exists.
    bool has(FindingCode code) const;

    /// First finding with the given code, or nullptr.
    const Finding* first(FindingCode code) const;

    /// Number of findings with the given code.
    std::size_t count(FindingCode code) const;

    std::size_t errorCount() const;
    std::size_t warningCount() const;
    std::size_t infoCount() const;

    /// Multi-line human readable report.
    std::string reportText() const;

    /// Machine readable JSON document (single line, no external JSON dep).
    std::string toJson() const;
};

/// Stateless analyzer. Instances are cheap and may be shared across threads
/// (each analyze() call only touches its own local tables).
class Analyzer {
public:
    /// Analyze an in-memory Annex-B buffer. `data` may be nullptr only when
    /// `size` is 0.
    AnalysisResult analyze(const std::uint8_t* data, std::size_t size) const;
    AnalysisResult analyze(const std::vector<std::uint8_t>& data) const;

    /// Read and analyze a file. A read failure yields an InputReadError finding.
    AnalysisResult analyzeFile(const std::string& path) const;
};

/// Convenience free functions.
AnalysisResult analyzeAnnexB(const std::uint8_t* data, std::size_t size);
AnalysisResult analyzeAnnexB(const std::vector<std::uint8_t>& data);

/// Stable name for a finding code (never returns nullptr).
const char* findingCodeName(FindingCode code) noexcept;

/// Default severity for a finding code.
Severity defaultSeverity(FindingCode code) noexcept;

/// Short label for a severity.
const char* severityName(Severity severity) noexcept;

}  // namespace hevc_guard
