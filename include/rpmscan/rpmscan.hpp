// rpmscan - embeddable static vulnerability detector for RPM v4 packages.
//
// The library is a header-clean, C++17-only implementation with zero third
// party dependencies.  It parses the 96-byte big-endian Lead, the Signature
// and Main Headers (16-byte intro + 16-byte index entries + data region),
// verifies the RPMSIGTAG_SHA256 digest and runs the cross-table integrity
// checks described in the task specification (immutable region anti-smuggling,
// index alignment / overlap / string termination, file-table consistency and
// path-traversal / size accounting).
//
// Typical embedding:
//
//   #include <rpmscan/rpmscan.hpp>
//   auto result = rpmscan::scanRpm(data.data(), data.size());
//   if (!result.accepted) {
//       for (const auto& f : result.findings) { ... }
//   }

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace rpmscan {

// Severity of a single finding.  A scan is accepted only when it contains no
// finding at severity Error or Critical.
enum class Severity : int {
    Info = 0,
    Warning = 1,
    Error = 2,
    Critical = 3,
};

// Stable, machine-readable diagnostic codes.  The numeric values are part of
// the ABI-facing contract used by the CLI JSON output and the fixture
// manifest; append new codes at the end instead of renumbering.
enum class Code : int {
    None = 0,

    // Whole-file / Lead framing.
    FileTooShort = 100,
    LeadMagic = 101,
    LeadVersion = 102,
    LeadType = 103,
    LeadSignatureType = 104,
    LeadNameNul = 105,

    // Header intro / framing.
    HeaderMagic = 200,
    HeaderReserved = 201,
    HeaderTruncated = 202,
    HeaderSpanOverflow = 203,

    // Index entries and data region.
    UnknownTagType = 300,
    NegativeDataOffset = 301,
    DataRangeOutOfBounds = 302,
    CountOverflow = 303,
    MisalignedInteger = 304,
    DataRangeOverlap = 305,
    StringUnterminated = 306,
    StringCountMismatch = 307,
    DuplicateTag = 308,

    // Immutable region (tags 62 / 63).
    RegionTagMissing = 400,
    RegionTrailerOutOfBounds = 401,
    RegionTrailerBadTag = 402,
    RegionTrailerBadType = 403,
    RegionTrailerBadLength = 404,
    RegionTrailerBadOffset = 405,
    RegionRilOutOfRange = 406,
    RegionRilMismatch = 407,

    // Cryptographic integrity.
    Sha256Missing = 500,
    Sha256Malformed = 501,
    Sha256Mismatch = 502,

    // Cross-tag file table.
    FileTableCountMismatch = 600,
    FileModeCountMismatch = 601,
    DirIndexOutOfRange = 602,
    PathTraversal = 603,
    EmptyBasename = 604,
    DuplicatePath = 605,
    PathNotAbsolute = 606,

    // Signature size accounting.
    SignatureSizeMismatch = 700,
    PayloadSizeMismatch = 701,
    FileSizeOverflow = 702,

    // Host / I/O.
    FileReadError = 900,
    InternalError = 901,
};

struct Finding {
    Code code = Code::None;
    Severity severity = Severity::Error;
    // Which logical section produced the finding: "lead", "signature",
    // "main", "file-table" or "io".
    std::string section;
    // Human-facing tag label, e.g. "RPMTAG_HEADERIMMUTABLE(63)".
    std::string tag;
    // Free-form, English, diagnostic message.
    std::string message;
    // Best-effort absolute byte offset inside the scanned image.
    std::uint64_t fileOffset = 0;
};

struct IndexEntryInfo {
    std::uint32_t tag = 0;
    std::uint32_t type = 0;
    std::int32_t offset = 0;
    std::uint32_t count = 0;
};

struct HeaderInfo {
    // "signature" or "main".
    std::string role;
    // Absolute file offset of the 16-byte Header Intro.
    std::size_t introOffset = 0;
    // Absolute file offset of the start of the data region.
    std::size_t dataOffset = 0;
    // Absolute file offset immediately after the data region (unpadded end).
    std::size_t headerEnd = 0;
    std::uint32_t nindex = 0;
    std::uint32_t hsize = 0;
    std::vector<IndexEntryInfo> entries;
};

struct FilePathInfo {
    std::size_t tableIndex = 0;
    std::uint32_t dirIndex = 0;
    std::string dirName;
    std::string baseName;
    // Concatenation dirName + baseName as stored in the package.
    std::string path;
    std::uint64_t size = 0;
    std::uint16_t mode = 0;
};

struct ScanResult {
    // True iff no Error/Critical finding was raised (package is safe to admit).
    bool accepted = false;
    std::vector<Finding> findings;

    std::size_t fileSize = 0;
    std::size_t leadOffset = 0;
    std::size_t signatureOffset = 0;
    std::size_t signatureHeaderEnd = 0;
    // Start of the Main Header after 8-byte padding.
    std::size_t mainOffset = 0;
    std::size_t mainHeaderEnd = 0;
    std::size_t payloadOffset = 0;
    std::size_t payloadSize = 0;

    std::string sha256ExpectedHex;
    std::string sha256ComputedHex;
    bool sha256Verified = false;

    // Parsed headers in order: [0] Signature, [1] Main (when framing OK).
    std::vector<HeaderInfo> headers;
    std::vector<FilePathInfo> files;
    std::uint64_t totalFileSize = 0;
    bool fileSizeOverflow = false;

    bool has(Code code) const;
    const Finding* find(Code code) const;
    std::vector<const Finding*> findAll(Code code) const;

    // Number of findings at severity Error/Critical.
    std::size_t rejectionCount() const;
};

// Scan a contiguous RPM image.  Never throws for malformed input; all
// structural problems are reported as findings.  A null pointer with size 0
// is reported as FileTooShort.
ScanResult scanRpm(const std::uint8_t* data, std::size_t size);
ScanResult scanRpm(const std::vector<std::uint8_t>& bytes);

// Read and scan an RPM file from disk.  I/O failures produce a FileReadError
// finding instead of throwing.
ScanResult scanRpmFile(const std::string& path);

// Built-in FIPS 180-4 SHA-256 (lowercase hex).  Exposed so embedders and the
// sample builder can reuse the same implementation used by the scanner.
std::string sha256Hex(const std::uint8_t* data, std::size_t size);
std::string sha256Hex(const std::vector<std::uint8_t>& data);

// Stable name of a code, e.g. "RegionRilMismatch".
const char* codeName(Code code);
const char* severityName(Severity severity);

// Compact, single-line-safe JSON rendering of a ScanResult.  Strings are
// escaped; the output uses no whitespace beyond the structural formatting.
std::string toJson(const ScanResult& result);

// Library version string, e.g. "1.0.0".
const char* version();

}  // namespace rpmscan
