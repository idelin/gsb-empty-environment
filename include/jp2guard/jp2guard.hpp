#ifndef JP2GUARD_JP2GUARD_HPP
#define JP2GUARD_JP2GUARD_HPP

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace jp2guard {

enum class InputFormat {
    Unknown,
    Jp2,
    RawJ2k,
};

enum class ErrorCode {
    Ok = 0,
    NullInput,
    InputTooShort,
    UnrecognizedFormat,
    InvalidSignature,
    MissingFileType,
    InvalidFileType,
    UnsupportedBrand,
    InvalidBoxHeader,
    ZeroBoxLength,
    BoxOutOfBounds,
    ExtendedLengthOverflow,
    NestingDepthExceeded,
    BoxCountExceeded,
    OverlappingBoxes,
    InvalidCodestream,
    MissingMarker,
    MarkerOutOfBounds,
    InvalidSegmentLength,
    DuplicateMarker,
    MarkerOrder,
    InvalidSIZ,
    GridOverflow,
    ResourceLimitExceeded,
    InvalidComponentDepth,
    InvalidCOD,
    InvalidQCD,
    InvalidTLM,
    InvalidSOT,
    TileIndexOutOfRange,
    DuplicateTilePart,
    OutOfOrderTilePart,
    TilePartBeyondStream,
    MissingSOD,
    MissingEOC,
    TrailingData,
};

/**
 * Resource ceilings applied before any bounded-size allocation or loop.
 *
 * The default sample ceilings are UINT32_MAX so that a 32-bit reference-grid
 * or tile-area multiplication in a downstream decoder cannot silently wrap.
 * Gateways that handle larger imagery can raise the ceilings explicitly.
 */
struct Limits {
    std::size_t maxBoxNestingDepth = 16;
    std::size_t maxBoxes = 100000;
    std::uint32_t maxComponents = 16384;
    std::uint8_t maxBitDepth = 38;
    std::uint64_t maxReferenceGridSamples = std::numeric_limits<std::uint32_t>::max();
    std::uint64_t maxTileSamples = std::numeric_limits<std::uint32_t>::max();
    std::uint64_t maxComponentSamples = std::numeric_limits<std::uint32_t>::max();
    std::uint64_t maxTotalComponentSamples = std::numeric_limits<std::uint32_t>::max();
    std::uint64_t maxTiles = 65536;
    std::uint64_t maxTileParts = 1048576;
};

struct ValidationOptions {
    Limits limits;
};

struct ValidationResult {
    ErrorCode code = ErrorCode::Ok;
    InputFormat format = InputFormat::Unknown;
    std::size_t offset = 0;
    std::size_t boxCount = 0;
    std::uint16_t componentCount = 0;
    std::uint64_t referenceGridSamples = 0;
    std::uint64_t tileCount = 0;
    std::size_t tilePartCount = 0;
    std::string message;

    bool ok() const noexcept { return code == ErrorCode::Ok; }
    explicit operator bool() const noexcept { return ok(); }
};

const char* errorCodeName(ErrorCode code) noexcept;
const char* inputFormatName(InputFormat format) noexcept;

/**
 * Validate a complete JP2 file or a bare JPEG 2000 codestream.
 *
 * Validation is read-only, does not allocate from attacker-controlled sizes,
 * and is intended to run before handing the bytes to an image decoder.
 */
ValidationResult validate(const std::uint8_t* data,
                          std::size_t size,
                          const ValidationOptions& options = {});

ValidationResult validate(const std::vector<std::uint8_t>& data,
                          const ValidationOptions& options = {});

}  // namespace jp2guard

#endif  // JP2GUARD_JP2GUARD_HPP
