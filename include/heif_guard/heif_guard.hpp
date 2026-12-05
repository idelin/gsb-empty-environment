// heif_guard: static pre-decode detector for ISO BMFF (HEIF/AVIF) containers.
//
// C++17, standard library only. The library never decodes image payloads and
// never trusts a size/count field without bounds checking, so a malformed or
// adversarial container cannot make the parser read out of bounds, allocate
// attacker-sized buffers, or recurse indefinitely.

#ifndef HEIF_GUARD_HEIF_GUARD_HPP
#define HEIF_GUARD_HEIF_GUARD_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace heif_guard {

// Stable diagnostic identifiers. The numeric values are part of the ABI of
// this header and must not be renumbered.
enum class DiagnosticCode : std::uint32_t {
  kNone = 0,

  kEmptyInput = 1,
  kFileReadError = 2,

  // (1) Box framing / structural invariants.
  kTruncatedBoxHeader = 100,   // fewer than 8 bytes available for a box header
  kBoxSizeTooSmall = 101,       // size < 8, or largesize < 16
  kLargeSizeTruncated = 102,   // size == 1 but the 8-byte largesize is missing
  kLargeSizeWrap = 103,         // start + largesize wraps the 64-bit counter
  kBoxEndOverflow = 104,        // start + declared size overflows uint64
  kBoxDeclaredEndBeyondFile = 105,
  kChildBoxOutOfParent = 106,   // child box escapes its parent box range
  kBoxCountLimit = 107,         // parser box budget exhausted

  // File-level brand / required top-level boxes.
  kFtypMissing = 200,
  kFtypTruncated = 201,
  kFtypBrandUnrecognized = 202, // warning only
  kMetaMissing = 210,
  kMetaFullBoxTruncated = 211,
  kHdlrMissing = 220,
  kHdlrTruncated = 221,
  kHdlrHandlerNotPict = 222,
  kPitmMissing = 230,
  kPitmTruncated = 231,
  kPitmItemNotFound = 232,      // primary item id has no infe entry
  kIinfMissing = 240,
  kIinfTruncated = 241,
  kInfeTruncated = 242,
  kDuplicateItemId = 243,
  kIinfCountMismatch = 244,     // warning only

  // (2) Item Location Table.
  kIlocMissing = 300,
  kIlocTruncated = 301,
  kIlocVersionUnsupported = 302,
  kIlocBadFieldWidth = 303,     // offset/length/base/index width not in {0,4,8}
  kIlocUnknownConstructionMethod = 304,
  kIlocItemIdUnknown = 305,     // iloc item id has no infe entry
  kIdatMissingForIdatMethod = 306,
  kExtentOverflow = 310,        // base + offset + length wraps uint64
  kExtentOutOfFile = 311,       // method 0 extent escapes the file
  kExtentOutOfIdat = 312,       // method 1 extent escapes idat payload
  kExtentOverlapsMeta = 313,    // extent lands inside meta metadata region

  // (3) Item references / derivation graph.
  kIrefTruncated = 400,
  kIrefTargetMissing = 401,     // dimg/thmb/auxl points at unknown item id
  kIrefSourceMissing = 402,
  kIrefSelfReference = 410,     // derived item references itself
  kIrefCycle = 411,             // derivation graph contains a directed cycle
  kIrefDepthExceeded = 412,     // derivation nesting past the safe cap

  // (4) Grid descriptors and pixel budgets.
  kGridPayloadTruncated = 500,
  kGridTileCountMismatch = 501, // rows*columns != number of dimg references
  kGridDimensionsInvalid = 502,
  kGridPixelBudgetExceeded = 503, // grid output_width*output_height too large
  kIspeTruncated = 510,
  kIspePixelBudgetExceeded = 511, // ispe width*height too large

  // (5) Item property association / primary item.
  kIpmaTruncated = 600,
  kIpmaPropertyIndexOutOfRange = 601, // ipma index has no ipco entry
  kIpmaItemUnknown = 602,             // warning only
  kIprpMissing = 603,                // warning only
};

enum class Severity : std::uint8_t {
  kInfo = 0,
  kWarning = 1, // recorded but does not by itself reject the container
  kError = 2,    // any Error/Critical makes the report non-admissible
  kCritical = 3,
};

struct Diagnostic {
  DiagnosticCode code = DiagnosticCode::kNone;
  Severity severity = Severity::kError;
  std::string code_text; // stable machine token, e.g. "HEIF_GRID_TILE_COUNT_MISMATCH"
  std::string message;   // human-readable, self-contained description
  std::string location;  // box path / table coordinate, e.g. "/meta/iloc[0]#item=10/extent=0"
  std::uint64_t offset = 0; // absolute file offset most relevant to the fault
  std::uint64_t length = 0;  // relevant byte span, when known
  std::uint32_t item_id = 0; // structured item coordinate, when applicable
};

// Safety limits for the admission policy. Defaults are conservative for a
// gateway that will hand accepted containers to a transcoding cluster.
struct Limits {
  // Maximum declared pixel count (width * height) for one image/grid.
  // 40 MP is far above any normal HEIF/AVIF still and bounds RGBA buffer
  // allocation to roughly 160 MiB at 4 bytes/pixel.
  std::uint64_t max_pixels_per_image = 40'000'000ULL;

  // Maximum allowed dimg derivation chain length (grid/iovl/iden nesting).
  std::uint32_t max_derivation_depth = 8;

  // Hard cap on number of parsed boxes, protecting the detector itself from
  // box-spam inputs.
  std::size_t max_boxes = 65'536;

  // When true (default), an ftyp brand outside the known HEIF/AVIF family is
  // reported as a warning. The required brands mif1/heic/avif etc. are always
  // accepted silently.
  bool warn_on_unknown_brand = true;
};

struct Report {
  std::vector<Diagnostic> diagnostics;
  std::size_t box_count = 0;
  std::size_t item_count = 0;
  bool admissible = false; // true iff no diagnostic has severity Error/Critical

  bool has(DiagnosticCode code) const;
  std::size_t count(DiagnosticCode code) const;
  const Diagnostic* find(DiagnosticCode code) const;
};

// Analyse a contiguous in-memory container. Never throws for malformed input;
// allocation failure is not expected for the bounded structures used here.
Report inspect(const std::uint8_t* data, std::size_t size,
               const Limits& limits = Limits{});
Report inspect(const std::vector<std::uint8_t>& bytes,
               const Limits& limits = Limits{});

// Convenience wrapper that reads a whole file. A read failure yields a
// Report containing kFileReadError.
Report inspect_file(const std::string& path, const Limits& limits = Limits{});

// Structured JSON rendering of a report (stable key order, escaped strings).
std::string to_json(const Report& report);

// Stable machine token and short English description for a code.
const char* code_token(DiagnosticCode code);
const char* code_description(DiagnosticCode code);
const char* severity_token(Severity severity);

} // namespace heif_guard

#endif // HEIF_GUARD_HEIF_GUARD_HPP
