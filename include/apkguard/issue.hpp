#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace apkguard {

// Stable machine-readable issue codes produced by the audit pipeline.
namespace IssueCode {
constexpr const char* kOk = "OK";

// ZIP / EOCD / LFH layer.
constexpr const char* kApkTooSmall = "APK_TOO_SMALL";
constexpr const char* kEocdNotFound = "EOCD_NOT_FOUND";
constexpr const char* kEocdLengthInconsistent = "EOCD_LENGTH_INCONSISTENT";
constexpr const char* kEocdForgedSignatureInComment = "EOCD_FORGED_SIGNATURE_IN_COMMENT";
constexpr const char* kZip64Unsupported = "ZIP64_UNSUPPORTED";
constexpr const char* kCdSignatureInvalid = "CD_SIGNATURE_INVALID";
constexpr const char* kCdTruncated = "CD_TRUNCATED";
constexpr const char* kCdSizeMismatch = "CD_SIZE_MISMATCH";
constexpr const char* kCdEocdGap = "CD_EOCD_LAYOUT_GAP";
constexpr const char* kJanusPrefixBeforeFirstLfh = "JANUS_PREFIX_BEFORE_FIRST_LFH";
constexpr const char* kLfhSignatureInvalid = "LFH_SIGNATURE_INVALID";
constexpr const char* kLfhCdMismatch = "LFH_CD_MISMATCH";
constexpr const char* kZipEntryBounds = "ZIP_ENTRY_BOUNDS_VIOLATION";
constexpr const char* kDuplicateZipEntry = "DUPLICATE_ZIP_ENTRY";
constexpr const char* kDuplicateCriticalZipEntry = "DUPLICATE_CRITICAL_ZIP_ENTRY";

// APK Signing Block layer.
constexpr const char* kSigningBlockMagicMissing = "SIGNING_BLOCK_MAGIC_MISSING";
constexpr const char* kSigningBlockSizeMismatch = "SIGNING_BLOCK_SIZE_MISMATCH";
constexpr const char* kSigningBlockSizeOverflow = "SIGNING_BLOCK_SIZE_OVERFLOW";
constexpr const char* kSigningBlockTruncated = "SIGNING_BLOCK_TRUNCATED";
constexpr const char* kDuplicateSigningBlockId = "DUPLICATE_SIGNING_BLOCK_ID";
constexpr const char* kMalformedV2Block = "MALFORMED_V2_BLOCK";
constexpr const char* kMalformedV3Block = "MALFORMED_V3_BLOCK";
constexpr const char* kDuplicateAttributeId = "DUPLICATE_SIGNER_ATTRIBUTE_ID";

// Digest / signature layer.
constexpr const char* kContentDigestMismatch = "CONTENT_DIGEST_MISMATCH";
constexpr const char* kUnsupportedDigestAlgorithm = "UNSUPPORTED_DIGEST_ALGORITHM";
constexpr const char* kSignatureVerificationFailed = "SIGNATURE_VERIFICATION_FAILED";
constexpr const char* kSignatureCallbackError = "SIGNATURE_CALLBACK_ERROR";

// v3 rotation / SDK policy.
constexpr const char* kV3SdkRangeMismatch = "V3_SDK_RANGE_MISMATCH";
constexpr const char* kV3SdkRangeInvalid = "V3_SDK_RANGE_INVALID";
constexpr const char* kPorMalformed = "PROOF_OF_ROTATION_MALFORMED";
constexpr const char* kPorChainCertMismatch = "PROOF_OF_ROTATION_CERT_MISMATCH";
constexpr const char* kRotationLinkSignatureFailed = "ROTATION_LINK_SIGNATURE_FAILED";
constexpr const char* kSdkCoverageGap = "SDK_COVERAGE_GAP";

// Downgrade / declaration policy.
constexpr const char* kV3DowngradeStripped = "V3_DOWNGRADE_STRIPPED";
constexpr const char* kStrippingProtectionViolation = "STRIPPING_PROTECTION_VIOLATION";
constexpr const char* kDeclaredSchemeBlockMissing = "DECLARED_SCHEME_BLOCK_MISSING";
}  // namespace IssueCode

enum class Severity { kError, kWarning };

struct AuditIssue {
  std::string code;
  std::string message;
  Severity severity = Severity::kError;
  uint64_t offset = 0;
  std::string detail;

  AuditIssue() = default;
  AuditIssue(std::string codeIn, std::string messageIn,
            Severity severityIn = Severity::kError, uint64_t offsetIn = 0,
            std::string detailIn = {})
      : code(std::move(codeIn)),
        message(std::move(messageIn)),
        severity(severityIn),
        offset(offsetIn),
        detail(std::move(detailIn)) {}

  bool isError() const { return severity == Severity::kError; }
};

using IssueList = std::vector<AuditIssue>;

inline bool hasIssueCode(const IssueList& issues, const std::string& code) {
  for (const AuditIssue& issue : issues) {
    if (issue.code == code) return true;
  }
  return false;
}

}  // namespace apkguard
