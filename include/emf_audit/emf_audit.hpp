// emf_audit - zero-dependency C++17 static auditor for raw MS-EMF streams.
//
// The library parses an in-memory Enhanced Metafile (MS-EMF) byte stream in
// little-endian order and produces a vulnerability / malformed-structure
// report. It is intended to be embedded in document threat-analysis hosts
// (document sandboxes, office gateways) that inspect EMF records before any
// GDI playback.
//
// The parser is total: malformed or truncated input never escapes as an
// out-of-bounds access or an infinite loop. Every read is bounds checked and
// every offset/size arithmetic is performed in 64-bit with overflow checks.

#ifndef EMF_AUDIT_EMF_AUDIT_HPP
#define EMF_AUDIT_EMF_AUDIT_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace emf_audit {

// ---------------------------------------------------------------------------
// MS-EMF constants (see [MS-EMF] RecordType enumeration and EMR_HEADER).
// ---------------------------------------------------------------------------

namespace emr {
inline constexpr std::uint32_t HEADER = 0x00000001u;          // EMR_HEADER
inline constexpr std::uint32_t POLYPOLYGON = 0x00000008u;     // EMR_POLYPOLYGON
inline constexpr std::uint32_t EOF_RECORD = 0x0000000Eu;      // EMR_EOF
inline constexpr std::uint32_t SELECTOBJECT = 0x00000025u;    // 37
inline constexpr std::uint32_t CREATEPEN = 0x00000026u;        // 38
inline constexpr std::uint32_t CREATEBRUSHINDIRECT = 0x00000027u; // 39
inline constexpr std::uint32_t DELETEOBJECT = 0x00000028u;    // 40
inline constexpr std::uint32_t CREATEPALETTE = 0x00000031u;    // 49
inline constexpr std::uint32_t BITBLT = 0x0000004Cu;           // 76
inline constexpr std::uint32_t SETDIBITSTODEVICE = 0x00000050u; // 80
inline constexpr std::uint32_t STRETCHDIBITS = 0x00000051u;   // 81
inline constexpr std::uint32_t POLYPOLYGON16 = 0x0000005Bu;    // 91
inline constexpr std::uint32_t EXTCREATEFONTINDIRECTW = 0x00000052u; // 82
inline constexpr std::uint32_t CREATEMONOBRUSH = 0x0000005Du;  // 93
inline constexpr std::uint32_t CREATEDIBPATTERNBRUSHPT = 0x0000005Eu; // 94
inline constexpr std::uint32_t EXTCREATEPEN = 0x0000005Fu;     // 95
} // namespace emr

// EMR_HEADER.dSignature for the ASCII string " EMF" read as a little-endian
// DWORD (on-disk bytes: 20 45 4D 46).
inline constexpr std::uint32_t SIGNATURE_EMF = 0x464D4520u;
// EMR_HEADER.nVersion required for EMF interoperability.
inline constexpr std::uint32_t VERSION_EMF = 0x00010000u;
// High bit of EMR_SELECTOBJECT.ihObject marks a stock GDI object.
inline constexpr std::uint32_t STOCK_OBJECT_FLAG = 0x80000000u;
// Size of the fixed (original) EMRHEADER structure, including EMR prefix.
inline constexpr std::uint32_t HEADER_MIN_SIZE = 88u;
// Size of a Win32 BITMAPINFOHEADER.
inline constexpr std::uint32_t BITMAPINFOHEADER_SIZE = 40u;
// sizeof(POINTL) used by EMR_POLYPOLYGON.
inline constexpr std::uint32_t POINTL_SIZE = 8u;
// sizeof(POINTS) (two SHORT) used by EMR_POLYPOLYGON16.
inline constexpr std::uint32_t POINTS_SIZE = 4u;

// ---------------------------------------------------------------------------
// Report model
// ---------------------------------------------------------------------------

enum class Severity : int {
    Info = 0,
    Warning = 1,
    Error = 2,
    Critical = 3,
};

// Stable machine-readable finding codes. Names are returned by
// finding_code_name() and are also embedded in the text/JSON reports.
enum class FindingCode : std::uint32_t {
    Ok = 0,

    // Input / header / stream traversal
    InputEmpty = 1,
    InputTooShort = 2,
    FirstRecordNotHeader = 3,
    BadSignature = 4,
    BadVersion = 5,
    HeaderSizeTooSmall = 6,
    HeaderTruncated = 7,
    HeaderBytesExceedsInput = 8,
    HeaderNHandlesZero = 9,
    RecordSizeTooSmall = 10,
    RecordSizeNotAligned = 11,
    RecordExceedsNBytes = 12,
    TruncatedRecord = 13,
    RecordPayloadTooShort = 14,
    UnterminatedStream = 15,
    RecordCountMismatch = 16,
    EofSizeLastMismatch = 17,
    ConsumedBytesMismatch = 18,
    TrailingInputBytes = 19,
    FileReadError = 20,

    // GDI handle table
    HandleIndexOutOfRange = 30,
    HandleSlotOverwrite = 31,
    HandleUseAfterFree = 32,
    HandleSelectUncreated = 33,
    HandleDeleteUncreated = 34,
    HandleDoubleDelete = 35,

    // DIB / bitmap geometry
    DibRangeOutOfRecord = 40,
    DibHeaderTooSmall = 41,
    DibStrideOverflow = 42,
    DibStrideExceedsBits = 43,
    DibDimensionInvalid = 44,

    // Polygon geometry
    PolyPointCountOverflow = 50,
    PolyDataTruncated = 51,
    PolyCountMismatch = 52,
};

struct Finding {
    FindingCode code = FindingCode::Ok;
    Severity severity = Severity::Error;

    // Byte offset of the offending record within the input stream.
    std::uint64_t record_offset = 0;
    // Record type (EMR_*) of the offending record; 0 for input-level issues.
    std::uint32_t record_type = 0;
    // Zero-based ordinal of the record (EMR_HEADER is ordinal 0).
    std::uint32_t record_index = 0;

    // Optional numeric context (meaning depends on the code).
    std::uint64_t value_a = 0;
    std::uint64_t value_b = 0;

    // Human-readable, self-contained description (English; suitable for logs).
    std::string message;
};

struct AuditStats {
    std::size_t input_size = 0;

    std::uint32_t header_bytes = 0;       // EMR_HEADER.nBytes
    std::uint32_t header_records = 0;    // EMR_HEADER.nRecords
    std::uint16_t header_handles = 0;    // EMR_HEADER.nHandles
    std::uint32_t header_size = 0;        // EMR_HEADER record iSize

    std::size_t records_visited = 0;    // Records parsed (header included)
    bool reached_eof = false;
    std::uint64_t consumed_bytes = 0;   // Offset just past EMR_EOF

    std::size_t objects_created = 0;
    std::size_t select_object_calls = 0;
    std::size_t stock_object_selects = 0;
    std::size_t delete_object_calls = 0;

    std::size_t dib_records_audited = 0;
    std::size_t polygon_records_audited = 0;
};

struct Report {
    std::vector<Finding> findings;
    AuditStats stats;

    // True when no finding of any severity was emitted.
    bool clean() const;

    // True when at least one Error/Critical finding exists (likely exploit
    // primitive or structurally untrustworthy stream).
    bool has_threats() const;

    std::size_t count(FindingCode code) const;

    // Stable short code name, e.g. "HandleUseAfterFree".
    static const char* code_name(FindingCode code);
    static const char* severity_name(Severity severity);

    // Plain-text vulnerability report (one finding per block).
    std::string to_text() const;

    // Minimal, dependency-free JSON report (object with summary + findings).
    std::string to_json() const;
};

// ---------------------------------------------------------------------------
// Entry points
// ---------------------------------------------------------------------------

// Audit a raw EMF byte buffer. `data` must remain valid for the call only.
// Never throws for malformed input (only std::bad_alloc from report storage
// can propagate, as with any STL allocation).
Report audit_emf(const std::uint8_t* data, std::size_t size);

// Convenience overload for a contiguous byte vector.
Report audit_emf(const std::vector<std::uint8_t>& bytes);

// Read a file from disk and audit it. A read failure produces a Report whose
// single finding has code FindingCode::FileReadError.
Report audit_emf_file(const std::string& path);

} // namespace emf_audit

#endif // EMF_AUDIT_EMF_AUDIT_HPP
