#include "heif_guard/heif_guard.hpp"

#include "analyzer.hpp"

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace heif_guard {

bool Report::has(DiagnosticCode code) const {
  return find(code) != nullptr;
}

std::size_t Report::count(DiagnosticCode code) const {
  std::size_t result = 0;
  for (const Diagnostic& diagnostic : diagnostics) {
    if (diagnostic.code == code) {
      ++result;
    }
  }
  return result;
}

const Diagnostic* Report::find(DiagnosticCode code) const {
  for (const Diagnostic& diagnostic : diagnostics) {
    if (diagnostic.code == code) {
      return &diagnostic;
    }
  }
  return nullptr;
}

Report inspect(const std::uint8_t* data, std::size_t size, const Limits& limits) {
  return detail::analyze_buffer(data, size, limits);
}

Report inspect(const std::vector<std::uint8_t>& bytes, const Limits& limits) {
  return detail::analyze_buffer(bytes.empty() ? nullptr : bytes.data(),
                                bytes.size(), limits);
}

Report inspect_file(const std::string& path, const Limits& limits) {
  Report report;
  std::ifstream stream(path, std::ios::binary | std::ios::ate);
  if (!stream.is_open()) {
    Diagnostic diagnostic;
    diagnostic.code = DiagnosticCode::kFileReadError;
    diagnostic.severity = Severity::kError;
    diagnostic.code_text = code_token(DiagnosticCode::kFileReadError);
    diagnostic.message = "cannot open file: " + path;
    diagnostic.location = path;
    report.diagnostics.push_back(std::move(diagnostic));
    report.admissible = false;
    return report;
  }

  const std::streamoff length = stream.tellg();
  if (length < 0) {
    Diagnostic diagnostic;
    diagnostic.code = DiagnosticCode::kFileReadError;
    diagnostic.severity = Severity::kError;
    diagnostic.code_text = code_token(DiagnosticCode::kFileReadError);
    diagnostic.message = "cannot determine file size: " + path;
    diagnostic.location = path;
    report.diagnostics.push_back(std::move(diagnostic));
    report.admissible = false;
    return report;
  }

  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(length));
  if (length > 0) {
    stream.seekg(0, std::ios::beg);
    stream.read(reinterpret_cast<char*>(bytes.data()), length);
    if (!stream) {
      Diagnostic diagnostic;
      diagnostic.code = DiagnosticCode::kFileReadError;
      diagnostic.severity = Severity::kError;
      diagnostic.code_text = code_token(DiagnosticCode::kFileReadError);
      diagnostic.message = "failed to read file contents: " + path;
      diagnostic.location = path;
      report.diagnostics.push_back(std::move(diagnostic));
      report.admissible = false;
      return report;
    }
  }
  return inspect(bytes, limits);
}

const char* severity_token(Severity severity) {
  switch (severity) {
    case Severity::kInfo:
      return "info";
    case Severity::kWarning:
      return "warning";
    case Severity::kError:
      return "error";
    case Severity::kCritical:
      return "critical";
  }
  return "unknown";
}

const char* code_token(DiagnosticCode code) {
  switch (code) {
    case DiagnosticCode::kNone:
      return "HEIF_NONE";
    case DiagnosticCode::kEmptyInput:
      return "HEIF_EMPTY_INPUT";
    case DiagnosticCode::kFileReadError:
      return "HEIF_FILE_READ_ERROR";
    case DiagnosticCode::kTruncatedBoxHeader:
      return "HEIF_TRUNCATED_BOX_HEADER";
    case DiagnosticCode::kBoxSizeTooSmall:
      return "HEIF_BOX_SIZE_TOO_SMALL";
    case DiagnosticCode::kLargeSizeTruncated:
      return "HEIF_LARGE_SIZE_TRUNCATED";
    case DiagnosticCode::kLargeSizeWrap:
      return "HEIF_LARGE_SIZE_WRAP";
    case DiagnosticCode::kBoxEndOverflow:
      return "HEIF_BOX_END_OVERFLOW";
    case DiagnosticCode::kBoxDeclaredEndBeyondFile:
      return "HEIF_BOX_DECLARED_END_BEYOND_FILE";
    case DiagnosticCode::kChildBoxOutOfParent:
      return "HEIF_CHILD_BOX_OUT_OF_PARENT";
    case DiagnosticCode::kBoxCountLimit:
      return "HEIF_BOX_COUNT_LIMIT";
    case DiagnosticCode::kFtypMissing:
      return "HEIF_FTYP_MISSING";
    case DiagnosticCode::kFtypTruncated:
      return "HEIF_FTYP_TRUNCATED";
    case DiagnosticCode::kFtypBrandUnrecognized:
      return "HEIF_FTYP_BRAND_UNRECOGNIZED";
    case DiagnosticCode::kMetaMissing:
      return "HEIF_META_MISSING";
    case DiagnosticCode::kMetaFullBoxTruncated:
      return "HEIF_META_FULLBOX_TRUNCATED";
    case DiagnosticCode::kHdlrMissing:
      return "HEIF_HDLR_MISSING";
    case DiagnosticCode::kHdlrTruncated:
      return "HEIF_HDLR_TRUNCATED";
    case DiagnosticCode::kHdlrHandlerNotPict:
      return "HEIF_HDLR_HANDLER_NOT_PICT";
    case DiagnosticCode::kPitmMissing:
      return "HEIF_PITM_MISSING";
    case DiagnosticCode::kPitmTruncated:
      return "HEIF_PITM_TRUNCATED";
    case DiagnosticCode::kPitmItemNotFound:
      return "HEIF_PITM_ITEM_NOT_FOUND";
    case DiagnosticCode::kIinfMissing:
      return "HEIF_IINF_MISSING";
    case DiagnosticCode::kIinfTruncated:
      return "HEIF_IINF_TRUNCATED";
    case DiagnosticCode::kInfeTruncated:
      return "HEIF_INFE_TRUNCATED";
    case DiagnosticCode::kDuplicateItemId:
      return "HEIF_DUPLICATE_ITEM_ID";
    case DiagnosticCode::kIinfCountMismatch:
      return "HEIF_IINF_COUNT_MISMATCH";
    case DiagnosticCode::kIlocMissing:
      return "HEIF_ILOC_MISSING";
    case DiagnosticCode::kIlocTruncated:
      return "HEIF_ILOC_TRUNCATED";
    case DiagnosticCode::kIlocVersionUnsupported:
      return "HEIF_ILOC_VERSION_UNSUPPORTED";
    case DiagnosticCode::kIlocBadFieldWidth:
      return "HEIF_ILOC_BAD_FIELD_WIDTH";
    case DiagnosticCode::kIlocUnknownConstructionMethod:
      return "HEIF_ILOC_UNKNOWN_CONSTRUCTION_METHOD";
    case DiagnosticCode::kIlocItemIdUnknown:
      return "HEIF_ILOC_ITEM_ID_UNKNOWN";
    case DiagnosticCode::kIdatMissingForIdatMethod:
      return "HEIF_IDAT_MISSING_FOR_IDAT_METHOD";
    case DiagnosticCode::kExtentOverflow:
      return "HEIF_EXTENT_OVERFLOW";
    case DiagnosticCode::kExtentOutOfFile:
      return "HEIF_EXTENT_OUT_OF_FILE";
    case DiagnosticCode::kExtentOutOfIdat:
      return "HEIF_EXTENT_OUT_OF_IDAT";
    case DiagnosticCode::kExtentOverlapsMeta:
      return "HEIF_EXTENT_OVERLAPS_META";
    case DiagnosticCode::kIrefTruncated:
      return "HEIF_IREF_TRUNCATED";
    case DiagnosticCode::kIrefTargetMissing:
      return "HEIF_IREF_TARGET_MISSING";
    case DiagnosticCode::kIrefSourceMissing:
      return "HEIF_IREF_SOURCE_MISSING";
    case DiagnosticCode::kIrefSelfReference:
      return "HEIF_IREF_SELF_REFERENCE";
    case DiagnosticCode::kIrefCycle:
      return "HEIF_IREF_CYCLE";
    case DiagnosticCode::kIrefDepthExceeded:
      return "HEIF_IREF_DEPTH_EXCEEDED";
    case DiagnosticCode::kGridPayloadTruncated:
      return "HEIF_GRID_PAYLOAD_TRUNCATED";
    case DiagnosticCode::kGridTileCountMismatch:
      return "HEIF_GRID_TILE_COUNT_MISMATCH";
    case DiagnosticCode::kGridDimensionsInvalid:
      return "HEIF_GRID_DIMENSIONS_INVALID";
    case DiagnosticCode::kGridPixelBudgetExceeded:
      return "HEIF_GRID_PIXEL_BUDGET_EXCEEDED";
    case DiagnosticCode::kIspeTruncated:
      return "HEIF_ISPE_TRUNCATED";
    case DiagnosticCode::kIspePixelBudgetExceeded:
      return "HEIF_ISPE_PIXEL_BUDGET_EXCEEDED";
    case DiagnosticCode::kIpmaTruncated:
      return "HEIF_IPMA_TRUNCATED";
    case DiagnosticCode::kIpmaPropertyIndexOutOfRange:
      return "HEIF_IPMA_PROPERTY_INDEX_OUT_OF_RANGE";
    case DiagnosticCode::kIpmaItemUnknown:
      return "HEIF_IPMA_ITEM_UNKNOWN";
    case DiagnosticCode::kIprpMissing:
      return "HEIF_IPRP_MISSING";
  }
  return "HEIF_UNKNOWN";
}

const char* code_description(DiagnosticCode code) {
  switch (code) {
    case DiagnosticCode::kNone:
      return "No diagnostic.";
    case DiagnosticCode::kEmptyInput:
      return "Input buffer is empty.";
    case DiagnosticCode::kFileReadError:
      return "Container file could not be read.";
    case DiagnosticCode::kTruncatedBoxHeader:
      return "Fewer than 8 bytes remain for a Box header.";
    case DiagnosticCode::kBoxSizeTooSmall:
      return "Box size is smaller than its header.";
    case DiagnosticCode::kLargeSizeTruncated:
      return "size=1 but the 64-bit largesize field is missing.";
    case DiagnosticCode::kLargeSizeWrap:
      return "Box start plus largesize wraps uint64.";
    case DiagnosticCode::kBoxEndOverflow:
      return "Box start plus size overflows uint64.";
    case DiagnosticCode::kBoxDeclaredEndBeyondFile:
      return "Declared box end lies beyond end of file.";
    case DiagnosticCode::kChildBoxOutOfParent:
      return "Child box extends beyond its parent box.";
    case DiagnosticCode::kBoxCountLimit:
      return "Number of boxes exceeds the detector safety limit.";
    case DiagnosticCode::kFtypMissing:
      return "Required ftyp brand box is absent.";
    case DiagnosticCode::kFtypTruncated:
      return "ftyp box payload is truncated.";
    case DiagnosticCode::kFtypBrandUnrecognized:
      return "ftyp brand is not a known HEIF/AVIF brand.";
    case DiagnosticCode::kMetaMissing:
      return "Required top-level meta box is absent.";
    case DiagnosticCode::kMetaFullBoxTruncated:
      return "meta FullBox version/flags field is truncated.";
    case DiagnosticCode::kHdlrMissing:
      return "meta has no hdlr handler box.";
    case DiagnosticCode::kHdlrTruncated:
      return "hdlr box is truncated.";
    case DiagnosticCode::kHdlrHandlerNotPict:
      return "hdlr handler type is not 'pict'.";
    case DiagnosticCode::kPitmMissing:
      return "meta has no pitm primary item box.";
    case DiagnosticCode::kPitmTruncated:
      return "pitm item ID field is truncated.";
    case DiagnosticCode::kPitmItemNotFound:
      return "pitm primary item ID has no infe entry.";
    case DiagnosticCode::kIinfMissing:
      return "meta has no iinf item information box.";
    case DiagnosticCode::kIinfTruncated:
      return "iinf box is truncated.";
    case DiagnosticCode::kInfeTruncated:
      return "infe item entry is truncated or invalid.";
    case DiagnosticCode::kDuplicateItemId:
      return "Two infe entries declare the same item_id.";
    case DiagnosticCode::kIinfCountMismatch:
      return "iinf entry_count does not match infe children.";
    case DiagnosticCode::kIlocMissing:
      return "meta has no iloc item location table.";
    case DiagnosticCode::kIlocTruncated:
      return "iloc table is truncated.";
    case DiagnosticCode::kIlocVersionUnsupported:
      return "iloc version is not 0, 1 or 2.";
    case DiagnosticCode::kIlocBadFieldWidth:
      return "iloc field width is not one of 0, 4 or 8.";
    case DiagnosticCode::kIlocUnknownConstructionMethod:
      return "iloc construction_method is not 0 or 1.";
    case DiagnosticCode::kIlocItemIdUnknown:
      return "iloc item_id has no infe entry.";
    case DiagnosticCode::kIdatMissingForIdatMethod:
      return "construction_method=1 requires an idat box.";
    case DiagnosticCode::kExtentOverflow:
      return "Extent offset/length arithmetic overflows uint64.";
    case DiagnosticCode::kExtentOutOfFile:
      return "File-offset extent lies outside the file.";
    case DiagnosticCode::kExtentOutOfIdat:
      return "idat-relative extent lies outside idat payload.";
    case DiagnosticCode::kExtentOverlapsMeta:
      return "Extent aliases meta metadata bytes.";
    case DiagnosticCode::kIrefTruncated:
      return "iref reference box is truncated.";
    case DiagnosticCode::kIrefTargetMissing:
      return "iref reference targets an unknown item_id.";
    case DiagnosticCode::kIrefSourceMissing:
      return "iref reference originates from an unknown item_id.";
    case DiagnosticCode::kIrefSelfReference:
      return "Derived item references itself via dimg.";
    case DiagnosticCode::kIrefCycle:
      return "dimg derivation graph contains a cycle.";
    case DiagnosticCode::kIrefDepthExceeded:
      return "Derivation nesting exceeds the safe depth limit.";
    case DiagnosticCode::kGridPayloadTruncated:
      return "Grid descriptor payload is shorter than 12 bytes.";
    case DiagnosticCode::kGridTileCountMismatch:
      return "Grid rows*columns does not match dimg reference count.";
    case DiagnosticCode::kGridDimensionsInvalid:
      return "Grid output width or height is zero.";
    case DiagnosticCode::kGridPixelBudgetExceeded:
      return "Grid output pixel count exceeds the memory budget.";
    case DiagnosticCode::kIspeTruncated:
      return "ispe width/height fields are truncated.";
    case DiagnosticCode::kIspePixelBudgetExceeded:
      return "ispe pixel count exceeds the memory budget.";
    case DiagnosticCode::kIpmaTruncated:
      return "ipma box is truncated.";
    case DiagnosticCode::kIpmaPropertyIndexOutOfRange:
      return "ipma property index has no ipco entry.";
    case DiagnosticCode::kIpmaItemUnknown:
      return "ipma references an unknown item_id.";
    case DiagnosticCode::kIprpMissing:
      return "meta has no iprp property container.";
  }
  return "Unknown diagnostic code.";
}

namespace {

void append_json_escaped(std::ostream& out, const std::string& value) {
  out << '"';
  for (char raw : value) {
    const auto unsigned_char = static_cast<unsigned char>(raw);
    switch (raw) {
      case '"':
        out << "\\\"";
        break;
      case '\\':
        out << "\\\\";
        break;
      case '\b':
        out << "\\b";
        break;
      case '\f':
        out << "\\f";
        break;
      case '\n':
        out << "\\n";
        break;
      case '\r':
        out << "\\r";
        break;
      case '\t':
        out << "\\t";
        break;
      default:
        if (unsigned_char < 0x20) {
          char buffer[8];
          std::snprintf(buffer, sizeof(buffer), "\\u%04x",
                         static_cast<unsigned>(unsigned_char));
          out << buffer;
        } else {
          out.put(raw);
        }
        break;
    }
  }
  out << '"';
}

} // namespace

std::string to_json(const Report& report) {
  std::ostringstream out;
  out << "{\n";
  out << "  \"admissible\": " << (report.admissible ? "true" : "false") << ",\n";
  out << "  \"box_count\": " << report.box_count << ",\n";
  out << "  \"item_count\": " << report.item_count << ",\n";
  out << "  \"diagnostic_count\": " << report.diagnostics.size() << ",\n";
  out << "  \"diagnostics\": [";
  if (report.diagnostics.empty()) {
    out << "]\n";
  } else {
    out << "\n";
    for (std::size_t i = 0; i < report.diagnostics.size(); ++i) {
      const Diagnostic& diagnostic = report.diagnostics[i];
      out << "    {\n";
      out << "      \"code\": ";
      append_json_escaped(out, diagnostic.code_text);
      out << ",\n      \"severity\": \"" << severity_token(diagnostic.severity)
          << "\",\n";
      out << "      \"message\": ";
      append_json_escaped(out, diagnostic.message);
      out << ",\n      \"location\": ";
      append_json_escaped(out, diagnostic.location);
      out << ",\n      \"offset\": " << diagnostic.offset << ",\n";
      out << "      \"length\": " << diagnostic.length << ",\n";
      out << "      \"item_id\": " << diagnostic.item_id << "\n";
      out << "    }" << (i + 1 == report.diagnostics.size() ? "\n" : ",\n");
    }
    out << "  ]\n";
  }
  out << "}\n";
  return out.str();
}

} // namespace heif_guard
