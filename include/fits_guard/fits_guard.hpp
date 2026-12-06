// SPDX-License-Identifier: MIT
//
// fits_guard — FITS (Flexible Image Transport System) safe ingestion
// validation and blocking library. C++17, standard library only.
//
// The library parses an untrusted FITS byte buffer HDU by HDU (each HDU is
// a sequence of 80-byte ASCII cards terminated by an END card followed by a
// 2880-byte aligned data block). It validates structural keywords, performs
// overflow-safe volume arithmetic and checks every P/Q variable-length array
// heap descriptor of BINTABLE extensions.
//
// All entry points are non-throwing with respect to malformed input: every
// rejection is reported through the returned Report. The library never
// allocates memory proportional to the declared FITS dimensions; it only
// inspects the caller-owned byte buffer.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fitsguard {

// Stable machine-readable rejection codes. Names are returned by
// error_code_name() and are safe to log / branch on in the ingestion
// pipeline.
enum class ErrorCode : int {
    Ok = 0,

    // Input / transport level.
    EmptyInput,
    NullInput,
    InputTooLarge,
    IoError,
    TooManyHdus,

    // Header card syntax and keyword smuggling.
    TruncatedHeader,
    MissingEndCard,
    ControlCharacter,
    NonAsciiCardByte,
    MalformedCard,
    InvalidKeywordCharacter,
    TrailingBytesAfterEnd,
    MissingRequiredKeyword,
    DuplicateKeyword,
    KeywordOrder,
    ExtensionFirstKeyword,
    SimpleNotTrue,
    InvalidLogicalValue,
    InvalidStringValue,
    InvalidIntegerValue,
    IllegalBitpix,

    // Dimension / volume arithmetic.
    NegativeDimension,
    TooManyAxes,
    DimensionTooLarge,
    UnexpectedAxisKeyword,
    DimensionProductOverflow,
    NegativeKeywordValue,
    InvalidGcount,
    SizeOverflow,
    QuotaExceeded,
    TruncatedDataBlock,

    // Table / BINTABLE structure.
    UnsupportedXtension,
    TableAxisCount,
    TooManyTfields,
    InvalidTform,
    RowWidthMismatch,
    TheapWithoutHeap,
    TheapOutOfRange,

    // BINTABLE variable-length heap descriptors.
    HeapNegativeDescriptor,
    HeapCountOverflow,
    HeapOffsetOverflow,
    HeapArrayOutOfBounds,
    HeapScanLimit
};

// Short stable identifier, e.g. "DUPLICATE_KEYWORD".
const char* error_code_name(ErrorCode code) noexcept;

// Human-readable English description of a code.
const char* error_code_text(ErrorCode code) noexcept;

// Policy limits for a validation run. Every limit is explicit so embedding
// services can tune fail-closed thresholds. The defaults are generous for
// normal science files but bounded against obvious abuse.
struct Options {
    // Reject an input buffer larger than this many bytes (0 = unlimited).
    std::uint64_t max_input_bytes = 0;

    // Maximum declared data volume (the Eq. volume below) per HDU in bytes.
    std::uint64_t max_declared_data_bytes = 512ULL * 1024 * 1024;

    // Maximum number of NAXIS axes (FITS spec allows 0..999).
    std::uint32_t max_axes = 999;

    // Maximum value accepted for any NAXISi dimension. Parsed values are
    // signed 64-bit; this caps the usable range before multiplication.
    std::uint64_t max_dimension = (1ULL << 31) - 1;

    // Maximum TFIELDS accepted for TABLE / BINTABLE headers.
    std::uint32_t max_tfields = 100000;

    // Maximum number of HDUs walked in one buffer.
    std::uint32_t max_hdu_count = 1024;

    // Maximum number of P/Q descriptor cells inspected across all rows and
    // variable columns. Fail-closed above this budget.
    std::uint64_t max_heap_cells = 20000000ULL;

    // Enforce SIMPLE as the first primary card and the canonical
    // SIMPLE -> BITPIX -> NAXIS -> NAXIS1..NAXISn order.
    bool enforce_primary_order = true;

    // Reject non-ASCII / control bytes inside 80-byte header cards.
    bool strict_card_ascii = true;

    // Require all bytes between the END card and the end of the 2880-byte
    // header block to be spaces.
    bool strict_end_padding = true;

    // Parse and bounds-check P/Q heap descriptors in BINTABLE HDUs.
    bool scan_heap = true;

    // When false (default), XTENSION values other than IMAGE/TABLE/BINTABLE
    // are rejected. When true they are structurally validated as generic
    // image-like HDUs and skip table/heap checks.
    bool allow_unknown_extensions = false;
};

// A single parsed header card keyword.
struct Keyword {
    std::string name;            // Uppercase, space-trimmed keyword name.
    std::uint32_t card_index = 0; // 0-based 80-byte card slot in the HDU.

    enum class ValueKind {
        Empty,   // Card has no parseable value (blank/comment/END).
        Logical, // T / F
        Integer, // Parsed as signed 64-bit.
        String   // Quoted string content (quotes and doubled quotes resolved).
    };
    ValueKind value_kind = ValueKind::Empty;

    bool logical_value = false;
    std::int64_t integer_value = 0;
    std::string string_value;
    std::string raw_value_field; // Trimmed 70-column value field, for diagnostics.
};

// Parsed TFORMn column description for BINTABLE.
struct ColumnInfo {
    std::uint32_t index = 0;          // 1-based TFORM index.
    std::string tform;                // Original quoted TFORM content.
    char type_code = '\0';            // L B I J K E D C M A X
    std::uint64_t repeat = 1;         // Leading repeat count (fixed columns).
    bool variable_length = false;     // TFORM starts with P or Q.
    char descriptor_kind = '\0';      // 'P' (8-byte descriptor) or 'Q' (16).
    std::uint32_t descriptor_bytes = 0;
    std::uint64_t element_bytes = 0;  // Size of one array element (P/Q data type).
    std::uint64_t row_offset = 0;     // Byte offset of this field within a row.
    std::uint64_t row_width = 0;      // Bytes occupied by this field in a row.
};

// Validated structural view of one HDU.
struct HduInfo {
    std::uint32_t index = 0;

    // "PRIMARY", "IMAGE", "TABLE" (ASCII table) or "BINTABLE".
    std::string kind;

    std::size_t header_offset = 0;       // File offset of first header card.
    std::size_t header_area_bytes = 0;   // 2880-aligned header span.
    std::size_t data_offset = 0;         // File offset of data block.
    std::size_t data_block_bytes = 0;    // 2880-aligned data block span.

    int bitpix = 0;
    std::vector<std::int64_t> naxis;     // NAXIS1..NAXISn values.
    std::int64_t pcount = 0;
    std::int64_t gcount = 1;
    std::int64_t tfields = 0;

    bool has_theap = false;
    std::int64_t theap = 0;
    std::uint64_t heap_base = 0;         // Resolved THEAP or NAXIS1*NAXIS2.

    // Overflow-safe Eq. volume:
    // (|BITPIX|/8) * GCOUNT * (PCOUNT + prod(NAXIS_i)).
    std::uint64_t axis_product = 0;
    std::uint64_t data_bytes = 0;

    std::vector<Keyword> keywords;
    std::vector<ColumnInfo> columns;
    std::uint64_t heap_cells_scanned = 0;
};

// One rejection finding.
struct ValidationError {
    std::uint32_t hdu_index = 0; // HDU index the finding belongs to.
    ErrorCode code = ErrorCode::Ok;
    std::string keyword; // Related keyword, when applicable.
    std::string message;  // Human-readable detail (numbers included).
};

// Result of validating a complete FITS buffer or file.
struct Report {
    bool valid = false;
    std::size_t input_bytes = 0;
    std::vector<HduInfo> hdus;
    std::vector<ValidationError> errors;

    // True iff no rejection was recorded.
    bool ok() const noexcept { return errors.empty(); }

    // First error with the given code, or nullptr.
    const ValidationError* findError(ErrorCode code) const noexcept;

    // First HDU with the given 0-based index, or nullptr.
    const HduInfo* hdu(std::uint32_t index) const noexcept;

    // Multi-line diagnostic report suitable for logs / CLI output.
    std::string describe() const;
};

// Validate an in-memory FITS image. `data` must remain valid for the
// duration of the call. Never throws for malformed FITS content.
Report validate(const std::uint8_t* data, std::size_t size,
                const Options& options = Options{});

// Convenience overload for a byte vector.
Report validate(const std::vector<std::uint8_t>& bytes,
                const Options& options = Options{});

// Read a file with std::ifstream and validate it. File I/O errors are
// reported as ErrorCode::IoError in the returned Report (never thrown).
Report validateFile(const std::string& path,
                    const Options& options = Options{});

} // namespace fitsguard
