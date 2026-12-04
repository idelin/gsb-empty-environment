// openexr_guard - static safety inspection for OpenEXR (".exr") images.
//
// This library parses only the structural metadata of an OpenEXR file
// (magic/version word, header attribute list, per-part chunk offset tables
// and chunk headers). It never decompresses pixel data, so it is safe to run
// on untrusted uploads inside a content-moderation pipeline.
//
// C++17, standard library only. No third-party OpenEXR dependency.

#pragma once

#include <cstddef>
#include <cstdint>
#include <ostream>
#include <string>
#include <vector>

namespace openexr_guard {

/// Severity of a single finding.
enum class Severity : std::uint8_t {
    Info = 0,    ///< Informational note (e.g. legal but unusual layout).
    Warning = 1, ///< Suspicious / over-policy value; downstream may reject.
    Error = 2    ///< Structural violation; the file must be blocked.
};

/// Stable machine-readable check identifiers.
enum class Code : std::uint16_t {
    None = 0,

    // Magic / version field
    FileTooShort,
    MagicMismatch,
    UnsupportedFileVersion,
    UnknownVersionFlag,
    VersionFlagConflict,
    MultiPartHeaderTerminatorMissing,
    MultiPartMissingRequiredAttribute,
    DeepFlagWithoutDeepPart,
    DeepPartWithoutDeepFlag,
    PartNameDuplicate,

    // Header attribute list
    AttributeNameNotTerminated,
    AttributeTypeNotTerminated,
    AttributeLengthNegative,
    AttributeLengthOutOfBounds,
    DuplicateAttribute,
    TooManyAttributes,
    MissingRequiredAttribute,
    AttributeValueSizeMismatch,
    InvalidChannelList,
    DuplicateChannel,
    UnknownCompression,
    LongAttributeNameWithoutFlag,
    InvalidTileDescriptor,
    InvalidLineOrder,

    // Windows / geometry
    WindowReversed,
    WindowSpanOverflow,
    PixelAreaOverflow,
    PixelAreaLimitExceeded,
    DataWindowOutsideDisplay,
    ChunkCountOverflow,
    ChunkCountLimitExceeded,

    // Chunk offset tables
    OffsetTableTruncated,
    ChunkCountAttributeInvalid,
    OffsetOutOfBounds,
    OffsetPointsBeforeTables,
    OffsetTableReversed,
    OffsetEntryDuplicate,
    ChunkRangeOverlap,
    ChunkPartIndexMismatch,

    // Chunk headers
    ChunkHeaderTruncated,
    ChunkSizeNegative,
    ChunkDataOutOfBounds,
    ScanlineCoordinateOutOfRange,
    ScanlineCoordinateSequenceMismatch,
    TileCoordinateOutOfRange,
    TileCoordinateSequenceMismatch,
    ChunkDecompressedSizeTooLarge,
    ChunkDeclaredSizeInconsistent,

    // Policy / I/O
    FileTooLarge,
    IoError
};

/// Human-readable name of a check code (stable, suitable for logs/metrics).
const char* codeName(Code code);

/// Human-readable name of a severity.
const char* severityName(Severity severity);

inline std::ostream& operator<<(std::ostream& out, Severity severity) {
    return out << severityName(severity);
}

/// Tunable safety policy. All limits are conservative defaults aimed at
/// blocking parser-exploit classes; embedders may tighten them.
struct Config {
    /// Reject inputs larger than this many bytes (policy check only).
    std::uint64_t maxFileSize = 256ull * 1024 * 1024;

    /// Maximum dataWindow pixel count (width * height) per part.
    std::uint64_t maxPixelCount = (1ull << 30); // ~1.07 billion pixels

    /// Maximum conservative uncompressed footprint of one chunk, derived
    /// from window/tile geometry and channel layout (decompression amplification).
    std::uint64_t maxChunkUncompressedBytes = 128ull * 1024 * 1024;

    /// Maximum number of offset-table entries (chunks) for one part.
    std::uint64_t maxChunkCount = 1'000'000;

    /// Maximum number of attributes parsed inside one header.
    std::uint32_t maxAttributeCount = 200'000;

    /// Maximum number of parts in a multi-part file.
    std::uint32_t maxPartCount = 100'000;

    /// Treat reserved/unknown version flag bits as errors instead of warnings.
    bool rejectUnknownVersionFlags = true;

    /// Run per-chunk header coordinate / size checks.
    bool enableChunkChecks = true;
};

/// One detected issue.
struct Finding {
    Severity severity = Severity::Error;
    Code code = Code::None;
    /// Description including the offending values (safe to log).
    std::string message;
    /// File offset most relevant to the finding (0 when not applicable).
    std::uint64_t offset = 0;
    /// Zero-based part index, or -1 for file/global findings.
    int partIndex = -1;
    /// Zero-based chunk/table-entry index, or -1.
    int chunkIndex = -1;
};

/// Integer axis-aligned window as stored in OpenEXR (int32 coordinates).
struct Window {
    std::int32_t xMin = 0;
    std::int32_t yMin = 0;
    std::int32_t xMax = 0;
    std::int32_t yMax = 0;
};

/// Parsed summary of one OpenEXR part (single-part files have exactly one).
struct PartInfo {
    int index = 0;
    /// Multi-part part name (empty for single-part files without one).
    std::string name;
    /// Declared part type: "scanlineimage", "tiledimage",
    /// "deepscanline", "deeptile" or "" when absent/inferred.
    std::string type;
    bool tiled = false;
    bool deep = false;

    std::uint64_t headerOffset = 8;
    /// File offset immediately after this part's header terminator.
    std::uint64_t headerEnd = 0;
    /// File offset of this part's chunk offset table.
    std::uint64_t tableOffset = 0;
    /// Number of entries in the offset table.
    std::uint64_t chunkCount = 0;

    Window dataWindow;
    Window displayWindow;
    /// width  = xMax - xMin + 1 (uint64, may exceed int32)
    std::uint64_t width = 0;
    /// height = yMax - yMin + 1
    std::uint64_t height = 0;
    /// width * height with overflow detection (0 when it overflowed).
    std::uint64_t pixelCount = 0;
    bool pixelAreaOverflow = false;

    std::uint32_t compression = 0; ///< compression enum (0..9)
    std::int32_t lineOrder = 0;   ///< 0 = increasing Y, 1 = decreasing Y
    std::int32_t tileSizeX = 0;
    std::int32_t tileSizeY = 0;
    std::uint8_t levelMode = 0;    ///< 0 one level, 1 mipmap, 2 ripmap
};

/// Full inspection result.
struct Report {
    std::vector<Finding> findings;
    std::vector<PartInfo> parts;

    std::uint32_t versionField = 0;
    std::uint32_t versionNumber = 0;
    std::uint32_t flags = 0;
    std::size_t fileSize = 0;
    bool magicValid = false;
    /// False when parsing aborted before the offset-table phase.
    bool tablesParsed = false;
    /// True when the internal finding cap was reached.
    bool findingsTruncated = false;

    /// True when no Error-severity finding was recorded (gate accept rule).
    bool accepted() const;
    bool hasErrors() const;
    bool hasWarnings() const;
    std::size_t count(Severity severity) const;
    std::size_t errorCount() const;
    std::size_t warningCount() const;

    /// True if any finding with the given code exists.
    bool hasCode(Code code) const;
    /// First finding with the given code, or nullptr.
    const Finding* findCode(Code code) const;

    /// Human-readable multi-line report (for CLI / logs).
    std::string text() const;
};

/// Inspect an in-memory image buffer.
///
/// @param data  pointer to the complete file bytes (may be a mapped file).
/// @param size  buffer size in bytes.
/// @param config policy limits.
Report scanBytes(const std::uint8_t* data, std::size_t size,
                 const Config& config = Config{});

/// Convenience overload for a byte vector.
Report scanVector(const std::vector<std::uint8_t>& data,
                 const Config& config = Config{});

/// Convenience overload for a string holding raw file bytes.
Report scanString(const std::string& data,
                  const Config& config = Config{});

/// Read and inspect a file from disk. On I/O failure the returned report
/// contains a single Code::IoError finding.
Report scanFile(const std::string& path, const Config& config = Config{});

} // namespace openexr_guard
