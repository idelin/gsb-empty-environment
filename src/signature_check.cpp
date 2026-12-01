#include "pdfsec_internal.hpp"

#include <cstdio>
#include <exception>
#include <iomanip>
#include <sstream>
#include <string>

namespace pdfsec::detail {

namespace {

std::string format_hex_byte(std::uint8_t value) {
  std::ostringstream out;
  out << "0x" << std::hex << std::setw(2) << std::setfill('0')
      << static_cast<unsigned int>(value);
  return out.str();
}

int find_signature_field_object(const ParsedPdf& pdf, int signature_object) {
  for (const ObjectRecord& record : pdf.objects) {
    if (!record.has_dict || !record.dict) continue;
    const std::string* ft = record.dict->name_of("FT");
    if (ft == nullptr || *ft != "Sig") continue;
    const PdfRef* value = record.dict->ref_of("V");
    if (value != nullptr && value->number == signature_object) {
      return record.number;
    }
  }
  return -1;
}

}  // namespace

void analyze_signatures(ParsedPdf& pdf, const Options& options,
                        Report& report) {
  for (const ObjectRecord& record : pdf.objects) {
    if (!record.has_dict || !record.dict) continue;

    std::vector<const PdfDictEntry*> br_entries =
        record.dict->find_all("ByteRange");
    if (br_entries.empty()) continue;

    SignatureRecord signature;
    signature.signature_object = record.number;
    signature.revision = record.segment;

    if (record.segment < 0 ||
        record.segment >= static_cast<int>(pdf.revisions.size())) {
      add_finding(report, FindingCode::InternalParseError, Severity::Critical,
                  "signature dictionary object " +
                      std::to_string(record.number) +
                      " is not contained in any parsed revision",
                  record.header_offset, record.number, record.segment);
      report.signatures.push_back(std::move(signature));
      continue;
    }
    const Revision& revision = pdf.revisions[static_cast<std::size_t>(
        record.segment)];
    signature.revision_eof_end = revision.eof.end;

    bool structure_valid = true;

    if (br_entries.size() > 1) {
      add_finding(report, FindingCode::DuplicateByteRangeKey,
                  Severity::Critical,
                  "signature dictionary object " +
                      std::to_string(record.number) + " declares " +
                      std::to_string(br_entries.size()) +
                      " duplicate /ByteRange keys; ambiguous signing range",
                  br_entries.front()->key_offset, record.number,
                  record.segment);
      structure_valid = false;
    }

    std::vector<const PdfDictEntry*> contents_entries =
        record.dict->find_all("Contents");
    if (contents_entries.size() > 1) {
      add_finding(report, FindingCode::DuplicateContentsKey,
                  Severity::Critical,
                  "signature dictionary object " +
                      std::to_string(record.number) + " declares " +
                      std::to_string(contents_entries.size()) +
                      " duplicate /Contents keys",
                  contents_entries.front()->key_offset, record.number,
                  record.segment);
      structure_valid = false;
    }

    const PdfValue* br_value = &br_entries.front()->value;
    if (br_value->type != ValueType::Array || !br_value->array) {
      add_finding(report, FindingCode::ByteRangeNotArray, Severity::Critical,
                  "/ByteRange in object " + std::to_string(record.number) +
                      " is not an array",
                  br_entries.front()->key_offset, record.number,
                  record.segment);
      structure_valid = false;
    } else if (br_value->array->items.size() != 4) {
      add_finding(report, FindingCode::ByteRangeLengthNotFour,
                  Severity::Critical,
                  "/ByteRange in object " + std::to_string(record.number) +
                      " must contain exactly four integers",
                  br_entries.front()->key_offset, record.number,
                  record.segment);
      structure_valid = false;
    } else {
      for (std::size_t i = 0; i < 4; ++i) {
        const PdfValue& item = br_value->array->items[i];
        if (item.type != ValueType::Integer || item.number_overflow) {
          add_finding(report, FindingCode::ByteRangeValueInvalid,
                      Severity::Critical,
                      "/ByteRange element " + std::to_string(i) +
                          " is not a valid integer",
                      br_entries.front()->key_offset, record.number,
                      record.segment);
          structure_valid = false;
          break;
        }
        signature.byte_range[i] = item.integer;
      }
    }

    const PdfValue* contents_value = record.dict->find("Contents");
    if (contents_value == nullptr) {
      add_finding(report, FindingCode::ContentsMissing, Severity::Critical,
                  "signature dictionary object " +
                      std::to_string(record.number) + " has no /Contents",
                  record.header_offset, record.number, record.segment);
      structure_valid = false;
    } else if (contents_value->type != ValueType::String ||
               !contents_value->string.is_hex) {
      add_finding(report, FindingCode::ContentsNotHexString,
                  Severity::Critical,
                  "/Contents of signature object " +
                      std::to_string(record.number) +
                      " must be a hexadecimal string",
                  record.header_offset, record.number, record.segment);
      structure_valid = false;
    } else {
      const PdfString& hex = contents_value->string;
      signature.contents_open_offset = hex.open_offset;
      signature.contents_close_offset = hex.close_offset;
      signature.contents = hex.bytes;

      if (hex.open_offset >= pdf.size || hex.close_offset <= hex.open_offset ||
          hex.close_offset > pdf.size ||
          pdf.data[hex.open_offset] != static_cast<std::uint8_t>('<') ||
          pdf.data[hex.close_offset] != static_cast<std::uint8_t>('>')) {
        add_finding(report, FindingCode::ContentsNotHexString,
                    Severity::Critical,
                    "/Contents hex brackets are not located as expected",
                    hex.open_offset, record.number, record.segment);
        structure_valid = false;
      } else {
        std::size_t hex_digit_count = 0;
        for (std::size_t p = hex.open_offset + 1; p < hex.close_offset;
             ++p) {
          const std::uint8_t c = pdf.data[p];
          if (is_pdf_whitespace(c)) continue;
          if (is_hex_digit(c)) {
            ++hex_digit_count;
            continue;
          }
          add_finding(report, FindingCode::ContentsHexIllegalChar,
                      Severity::Critical,
                      "uncovered non-hex character (byte 0x" +
                          format_hex_byte(c).substr(2) +
                          ") smuggled inside /Contents hex string",
                      p, record.number, record.segment);
          structure_valid = false;
          break;
        }
        if (structure_valid && (hex_digit_count % 2 != 0)) {
          add_finding(report, FindingCode::ContentsHexOddLength,
                      Severity::Critical,
                      "/Contents hex string has an odd number of hex digits",
                      hex.open_offset + 1, record.number, record.segment);
          structure_valid = false;
        }
        if (structure_valid && signature.contents.empty()) {
          add_finding(report, FindingCode::ContentsEmpty, Severity::Critical,
                      "/Contents decodes to an empty signature value",
                      hex.open_offset, record.number, record.segment);
          structure_valid = false;
        }
      }
    }

    if (structure_valid) {
      const std::int64_t off1 = signature.byte_range[0];
      const std::int64_t len1 = signature.byte_range[1];
      const std::int64_t off2 = signature.byte_range[2];
      const std::int64_t len2 = signature.byte_range[3];

      if (off1 < 0 || len1 < 0 || off2 < 0 || len2 < 0) {
        add_finding(report, FindingCode::ByteRangeValueInvalid,
                    Severity::Critical,
                    "/ByteRange contains a negative offset/length",
                    br_entries.front()->key_offset, record.number,
                    record.segment);
        structure_valid = false;
      } else {
        const __int128 range1_end =
            static_cast<__int128>(off1) + static_cast<__int128>(len1);
        const __int128 range2_end =
            static_cast<__int128>(off2) + static_cast<__int128>(len2);
        const __int128 open =
            static_cast<__int128>(signature.contents_open_offset);
        const __int128 close_after =
            static_cast<__int128>(signature.contents_close_offset) + 1;
        const __int128 eof_end =
            static_cast<__int128>(signature.revision_eof_end);

        if (off1 != 0) {
          add_finding(report, FindingCode::ByteRangeStartNotZero,
                      Severity::Critical,
                      "ByteRange first offset is " + std::to_string(off1) +
                          " but must be 0 (signature must cover the file "
                          "prefix)",
                      br_entries.front()->key_offset, record.number,
                      record.segment);
          structure_valid = false;
        }
        if (range1_end != open) {
          add_finding(report, FindingCode::ByteRangeGapBeforeContents,
                      Severity::Critical,
                      "ByteRange segment 1 ends at " +
                          std::to_string(static_cast<long long>(range1_end)) +
                          " but /Contents opening '<' is at " +
                          std::to_string(
                              static_cast<long long>(open)) +
                          "; gap or overlap before Contents (gap injection)",
                      signature.contents_open_offset, record.number,
                      record.segment);
          structure_valid = false;
        }
        if (static_cast<__int128>(off2) != close_after) {
          add_finding(report, FindingCode::ByteRangeGapAfterContents,
                      Severity::Critical,
                      "ByteRange segment 2 starts at " +
                          std::to_string(off2) +
                          " but /Contents closing '>' ends at " +
                          std::to_string(
                              static_cast<long long>(close_after)) +
                          "; gap or overlap after Contents",
                      signature.contents_close_offset, record.number,
                      record.segment);
          structure_valid = false;
        }
        if (range2_end != eof_end) {
          if (range2_end < eof_end) {
            add_finding(report, FindingCode::ByteRangeEndDoesNotReachEof,
                        Severity::Critical,
                        "ByteRange segment 2 ends at " +
                            std::to_string(
                                static_cast<long long>(range2_end)) +
                            " before the revision %%EOF end at " +
                            std::to_string(
                                static_cast<long long>(eof_end)) +
                            "; uncovered tail/truncation",
                        signature.revision_eof_end, record.number,
                        record.segment);
          } else {
            add_finding(report, FindingCode::ByteRangeEndBeyondRevision,
                        Severity::Critical,
                        "ByteRange segment 2 ends at " +
                            std::to_string(
                                static_cast<long long>(range2_end)) +
                            " beyond the revision %%EOF end at " +
                            std::to_string(
                                static_cast<long long>(eof_end)) +
                            "; range bleeds into a later revision",
                        signature.revision_eof_end, record.number,
                        record.segment);
          }
          structure_valid = false;
        }
        if (range1_end > static_cast<__int128>(pdf.size) ||
            range2_end > static_cast<__int128>(pdf.size)) {
          add_finding(report, FindingCode::ByteRangeValueInvalid,
                      Severity::Critical,
                      "ByteRange extends outside the file",
                      br_entries.front()->key_offset, record.number,
                      record.segment);
          structure_valid = false;
        }
      }
    }

    signature.geometry_valid = structure_valid;
    signature.field_object =
        find_signature_field_object(pdf, record.number);

    report.signatures.push_back(signature);
    SignatureRecord& stored = report.signatures.back();

    if (structure_valid && options.crypto) {
      CryptoInput input;
      input.bytes = pdf.data;
      input.size = pdf.size;
      input.signature_object = stored.signature_object;
      input.revision = stored.revision;
      input.byte_range = stored.byte_range;
      input.contents = stored.contents;
      input.segment1_offset = static_cast<std::size_t>(stored.byte_range[0]);
      input.segment1_length = static_cast<std::size_t>(stored.byte_range[1]);
      input.segment2_offset = static_cast<std::size_t>(stored.byte_range[2]);
      input.segment2_length = static_cast<std::size_t>(stored.byte_range[3]);

      std::string callback_error;
      bool callback_ok = false;
      try {
        callback_ok = options.crypto(input, callback_error);
      } catch (const std::exception& ex) {
        callback_error = std::string("crypto callback threw: ") + ex.what();
        callback_ok = false;
      } catch (...) {
        callback_error = "crypto callback threw an unknown exception";
        callback_ok = false;
      }
      stored.crypto_checked = true;
      stored.crypto_ok = callback_ok;
      stored.crypto_message = callback_error;
      if (!callback_ok) {
        add_finding(report, FindingCode::CryptoCallbackFailed,
                    Severity::Critical,
                    "PKCS#7 verification callback rejected signature "
                    "object " + std::to_string(record.number) +
                        (callback_error.empty() ? "" : (": " + callback_error)),
                    record.header_offset, record.number, record.segment);
      }
    } else if (structure_valid && !options.crypto &&
               options.crypto_required) {
      add_finding(report, FindingCode::CryptoCallbackMissing,
                  Severity::Critical,
                  "crypto_required is set but no PKCS#7 callback was "
                  "provided for signature object " +
                      std::to_string(record.number),
                  record.header_offset, record.number, record.segment);
    }
  }
}

}  // namespace pdfsec::detail
