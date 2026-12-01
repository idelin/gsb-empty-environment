#include "pdfsec/pdfsec.hpp"

#include "pdfsec_internal.hpp"

#include <cstdio>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

namespace pdfsec {

const char* finding_code_name(FindingCode code) {
  switch (code) {
    case FindingCode::None: return "None";
    case FindingCode::NotPdf: return "NotPdf";
    case FindingCode::TruncatedPdf: return "TruncatedPdf";
    case FindingCode::MissingEofMarker: return "MissingEofMarker";
    case FindingCode::TrailingDataAfterFinalEof:
      return "TrailingDataAfterFinalEof";
    case FindingCode::InternalParseError: return "InternalParseError";
    case FindingCode::StartxrefNotFound: return "StartxrefNotFound";
    case FindingCode::StartxrefNotInteger: return "StartxrefNotInteger";
    case FindingCode::StartxrefOutOfBounds: return "StartxrefOutOfBounds";
    case FindingCode::StartxrefTargetInvalid: return "StartxrefTargetInvalid";
    case FindingCode::XrefKeywordMissing: return "XrefKeywordMissing";
    case FindingCode::XrefEntryMalformed: return "XrefEntryMalformed";
    case FindingCode::XrefStreamInvalid: return "XrefStreamInvalid";
    case FindingCode::TrailerMissingRoot: return "TrailerMissingRoot";
    case FindingCode::PrevOffsetOutOfBounds: return "PrevOffsetOutOfBounds";
    case FindingCode::PrevTargetNotXref: return "PrevTargetNotXref";
    case FindingCode::PrevChainCycle: return "PrevChainCycle";
    case FindingCode::PrevChainDisconnected: return "PrevChainDisconnected";
    case FindingCode::DuplicateByteRangeKey: return "DuplicateByteRangeKey";
    case FindingCode::DuplicateContentsKey: return "DuplicateContentsKey";
    case FindingCode::ByteRangeMissing: return "ByteRangeMissing";
    case FindingCode::ByteRangeNotArray: return "ByteRangeNotArray";
    case FindingCode::ByteRangeLengthNotFour: return "ByteRangeLengthNotFour";
    case FindingCode::ByteRangeValueInvalid: return "ByteRangeValueInvalid";
    case FindingCode::ByteRangeStartNotZero: return "ByteRangeStartNotZero";
    case FindingCode::ByteRangeGapBeforeContents:
      return "ByteRangeGapBeforeContents";
    case FindingCode::ByteRangeGapAfterContents:
      return "ByteRangeGapAfterContents";
    case FindingCode::ByteRangeEndDoesNotReachEof:
      return "ByteRangeEndDoesNotReachEof";
    case FindingCode::ByteRangeEndBeyondRevision:
      return "ByteRangeEndBeyondRevision";
    case FindingCode::ContentsMissing: return "ContentsMissing";
    case FindingCode::ContentsNotHexString: return "ContentsNotHexString";
    case FindingCode::ContentsHexIllegalChar: return "ContentsHexIllegalChar";
    case FindingCode::ContentsHexOddLength: return "ContentsHexOddLength";
    case FindingCode::ContentsEmpty: return "ContentsEmpty";
    case FindingCode::CryptoCallbackFailed: return "CryptoCallbackFailed";
    case FindingCode::CryptoCallbackMissing: return "CryptoCallbackMissing";
    case FindingCode::ShadowRootChanged: return "ShadowRootChanged";
    case FindingCode::ShadowRootUnexpectedKey: return "ShadowRootUnexpectedKey";
    case FindingCode::ShadowPagesOverwritten: return "ShadowPagesOverwritten";
    case FindingCode::ShadowPageChanged: return "ShadowPageChanged";
    case FindingCode::ShadowPageContentsOverwritten:
      return "ShadowPageContentsOverwritten";
    case FindingCode::ShadowResourcesChanged: return "ShadowResourcesChanged";
    case FindingCode::ShadowXObjectOverwritten:
      return "ShadowXObjectOverwritten";
    case FindingCode::ShadowFontOverwritten: return "ShadowFontOverwritten";
    case FindingCode::ShadowAcroFormChanged: return "ShadowAcroFormChanged";
    case FindingCode::ShadowFieldOverwritten: return "ShadowFieldOverwritten";
    case FindingCode::ShadowAnnotIllegalAddition:
      return "ShadowAnnotIllegalAddition";
    case FindingCode::ShadowAnnotOverwritten: return "ShadowAnnotOverwritten";
    case FindingCode::ShadowUnexpectedObjectAddition:
      return "ShadowUnexpectedObjectAddition";
    case FindingCode::ShadowUnexpectedObjectModification:
      return "ShadowUnexpectedObjectModification";
    case FindingCode::ShadowProtectedObjectOverwritten:
      return "ShadowProtectedObjectOverwritten";
  }
  return "Unknown";
}

const char* severity_name(Severity severity) {
  switch (severity) {
    case Severity::Info: return "INFO";
    case Severity::Warning: return "WARN";
    case Severity::Critical: return "CRITICAL";
  }
  return "?";
}

bool Report::has_code(FindingCode code) const {
  return first(code) != nullptr;
}

std::size_t Report::count_code(FindingCode code) const {
  std::size_t count = 0;
  for (const Finding& finding : findings) {
    if (finding.code == code) ++count;
  }
  return count;
}

const Finding* Report::first(FindingCode code) const {
  for (const Finding& finding : findings) {
    if (finding.code == code) return &finding;
  }
  return nullptr;
}

std::string Report::summary() const {
  std::ostringstream out;
  out << "pdfsec report: " << signatures.size() << " signature(s), "
      << revision_count << " revision(s), " << findings.size()
      << " finding(s); structure_ok=" << (structure_ok ? "true" : "false")
      << ", crypto_ok=" << (crypto_ok ? "true" : "false")
      << ", verdict=" << (ok() ? "PASS" : "REJECT");
  for (const Finding& finding : findings) {
    out << "\n  [" << severity_name(finding.severity) << "] "
        << finding_code_name(finding.code);
    if (finding.object_number >= 0) out << " obj=" << finding.object_number;
    if (finding.revision >= 0) out << " rev=" << finding.revision;
    if (!finding.message.empty()) out << ": " << finding.message;
  }
  return out.str();
}

Report verify_pdf(const std::uint8_t* data, std::size_t size,
                  const Options& options) {
  Report report;
  if (data == nullptr || size == 0) {
    detail::add_finding(report, FindingCode::NotPdf, Severity::Critical,
                        "empty PDF input");
    report.structure_ok = false;
    report.crypto_ok = false;
    return report;
  }

  bool header_ok = false;
  const std::size_t header_scan = size < 1024 ? size : 1024;
  for (std::size_t i = 0; i + 5 <= header_scan; ++i) {
    if (data[i] == '%' && data[i + 1] == 'P' && data[i + 2] == 'D' &&
        data[i + 3] == 'F' && data[i + 4] == '-') {
      header_ok = true;
      break;
    }
  }
  if (!header_ok) {
    detail::add_finding(report, FindingCode::NotPdf, Severity::Critical,
                        "no %PDF-x.y header within the first 1024 bytes");
    report.structure_ok = false;
    report.crypto_ok = false;
    return report;
  }

  detail::ParsedPdf pdf;
  pdf.data = data;
  pdf.size = size;

  detail::parse_revisions(pdf);
  detail::scan_objects(pdf);

  report.revision_count = static_cast<int>(pdf.revisions.size());
  report.findings.insert(report.findings.end(), pdf.findings.begin(),
                         pdf.findings.end());

  detail::analyze_signatures(pdf, options, report);
  detail::audit_shadow_attacks(pdf, report.signatures, report);

  bool structural_critical = false;
  bool crypto_failure = false;
  bool crypto_missing = false;
  for (const Finding& finding : report.findings) {
    if (finding.severity != Severity::Critical) continue;
    if (finding.code == FindingCode::CryptoCallbackFailed) {
      crypto_failure = true;
    } else if (finding.code == FindingCode::CryptoCallbackMissing) {
      crypto_missing = true;
    } else {
      structural_critical = true;
    }
  }

  bool checked_sig_all_ok = true;
  for (const SignatureRecord& signature : report.signatures) {
    if (signature.crypto_checked && !signature.crypto_ok) {
      checked_sig_all_ok = false;
    }
  }

  report.structure_ok = !structural_critical;
  report.crypto_ok =
      !crypto_failure && !crypto_missing && checked_sig_all_ok;
  return report;
}

Report verify_pdf_file(const std::string& path, const Options& options) {
  std::ifstream stream(path, std::ios::binary);
  if (!stream) {
    Report report;
    detail::add_finding(report, FindingCode::NotPdf, Severity::Critical,
                        "cannot open PDF file: " + path);
    report.structure_ok = false;
    report.crypto_ok = false;
    return report;
  }
  std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(stream)),
                                  std::istreambuf_iterator<char>());
  if (stream.bad()) {
    Report report;
    detail::add_finding(report, FindingCode::TruncatedPdf, Severity::Critical,
                        "failed while reading PDF file: " + path);
    report.structure_ok = false;
    report.crypto_ok = false;
    return report;
  }
  return verify_pdf(bytes.data(), bytes.size(), options);
}

}  // namespace pdfsec
