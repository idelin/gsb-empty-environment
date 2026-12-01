// pdfsec - Zero-dependency C++17 PDF structure and incremental-update
// security verification library.
//
// The library parses raw PDF bytes and enforces:
//   * strict parsing of every incremental revision (%%EOF markers,
//     startxref offsets, traditional xref tables and XRef streams,
//     trailer /Prev /Size /Root, /Prev cycle and out-of-bounds checks);
//   * exact /ByteRange geometry for every signature dictionary
//     (offset 0, adjacency to the /Contents hex brackets, exact coverage
//     of the owning revision's %%EOF end, clean hex contents);
//   * anti PDF Shadow Attack differential audit of post-signature
//     incremental updates with a strict additive whitelist
//     (new independent signature fields, DSS, timestamps);
//   * rejection of duplicate security keys such as /ByteRange.
//
// PKCS#7 / CMS cryptographic verification is intentionally delegated to
// the embedding service through CryptoCallback. The library never links
// a cryptography or compression library.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace pdfsec {

enum class FindingCode : int {
  None = 0,

  // Global / lexical
  NotPdf,
  TruncatedPdf,
  MissingEofMarker,
  TrailingDataAfterFinalEof,
  InternalParseError,

  // Revision / xref chain
  StartxrefNotFound,
  StartxrefNotInteger,
  StartxrefOutOfBounds,
  StartxrefTargetInvalid,
  XrefKeywordMissing,
  XrefEntryMalformed,
  XrefStreamInvalid,
  TrailerMissingRoot,
  PrevOffsetOutOfBounds,
  PrevTargetNotXref,
  PrevChainCycle,
  PrevChainDisconnected,

  // Signature dictionary / ByteRange / Contents
  DuplicateByteRangeKey,
  DuplicateContentsKey,
  ByteRangeMissing,
  ByteRangeNotArray,
  ByteRangeLengthNotFour,
  ByteRangeValueInvalid,
  ByteRangeStartNotZero,
  ByteRangeGapBeforeContents,
  ByteRangeGapAfterContents,
  ByteRangeEndDoesNotReachEof,
  ByteRangeEndBeyondRevision,
  ContentsMissing,
  ContentsNotHexString,
  ContentsHexIllegalChar,
  ContentsHexOddLength,
  ContentsEmpty,

  // Crypto callback
  CryptoCallbackFailed,
  CryptoCallbackMissing,

  // Shadow attack differential audit
  ShadowRootChanged,
  ShadowRootUnexpectedKey,
  ShadowPagesOverwritten,
  ShadowPageChanged,
  ShadowPageContentsOverwritten,
  ShadowResourcesChanged,
  ShadowXObjectOverwritten,
  ShadowFontOverwritten,
  ShadowAcroFormChanged,
  ShadowFieldOverwritten,
  ShadowAnnotIllegalAddition,
  ShadowAnnotOverwritten,
  ShadowUnexpectedObjectAddition,
  ShadowUnexpectedObjectModification,
  ShadowProtectedObjectOverwritten
};

enum class Severity : int { Info, Warning, Critical };

struct Finding {
  FindingCode code = FindingCode::None;
  Severity severity = Severity::Critical;
  std::string message;
  std::size_t offset = 0;
  int object_number = -1;
  int revision = -1;
};

// One validated signature (/V) dictionary found in the file.
struct SignatureRecord {
  int signature_object = -1;   // object number of the /ByteRange dictionary
  int field_object = -1;       // object number of the signature field/widget (/FT /Sig, /V)
  int revision = -1;           // 0-based revision index that owns the signature

  std::size_t contents_open_offset = 0;   // offset of the '<' opening /Contents hex
  std::size_t contents_close_offset = 0;  // offset of the '>' closing /Contents hex
  std::size_t revision_eof_end = 0;       // offset immediately after that revision's %%EOF

  std::array<std::int64_t, 4> byte_range{{0, 0, 0, 0}};
  std::vector<std::uint8_t> contents;      // decoded /Contents hex (PKCS#7 CMS)

  bool geometry_valid = false;
  bool crypto_checked = false;
  bool crypto_ok = false;
  std::string crypto_message;
};

// Input handed to the PKCS#7 verification callback. The signed byte ranges
// are exactly the two ByteRange segments inside the original file bytes.
struct CryptoInput {
  const std::uint8_t* bytes = nullptr;
  std::size_t size = 0;
  int signature_object = -1;
  int revision = -1;
  std::array<std::int64_t, 4> byte_range{{0, 0, 0, 0}};
  std::vector<std::uint8_t> contents;

  std::size_t segment1_offset = 0;  // byte_range[0]
  std::size_t segment1_length = 0;  // byte_range[1]
  std::size_t segment2_offset = 0;  // byte_range[2]
  std::size_t segment2_length = 0;  // byte_range[3]
};

using CryptoCallback =
    std::function<bool(const CryptoInput& input, std::string& error_message)>;

struct Options {
  // Optional PKCS#7/CMS verifier. Return true only when the signature
  // cryptographically verifies and the signer/chain policy is acceptable.
  CryptoCallback crypto;

  // When true, a file containing signatures but no crypto callback is a
  // verification failure. Default false: structural verification only.
  bool crypto_required = false;

  // Reject non-whitespace bytes after the final %%EOF marker.
  bool reject_trailing_garbage = true;
};

struct Report {
  bool structure_ok = false;  // no critical structural/audit finding
  bool crypto_ok = false;     // all invoked callbacks succeeded (or none required)

  std::vector<Finding> findings;
  std::vector<SignatureRecord> signatures;
  int revision_count = 0;

  // Overall gate verdict: structure must be sound and crypto must pass.
  bool ok() const { return structure_ok && crypto_ok; }

  bool has_code(FindingCode code) const;
  std::size_t count_code(FindingCode code) const;
  const Finding* first(FindingCode code) const;
  std::string summary() const;
};

// Verify a PDF held in memory. The caller owns `data` for the call.
Report verify_pdf(const std::uint8_t* data, std::size_t size,
                   const Options& options = {});

// Convenience wrapper that reads a PDF file into memory.
Report verify_pdf_file(const std::string& path, const Options& options = {});

const char* finding_code_name(FindingCode code);
const char* severity_name(Severity severity);

}  // namespace pdfsec
