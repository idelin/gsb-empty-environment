#pragma once

#include "apkguard/issue.hpp"
#include "apkguard/merkle.hpp"
#include "apkguard/signing.hpp"
#include "apkguard/zip.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace apkguard {

enum class VerificationTarget {
  kMainSigner,  // signature over a v2/v3 signer's signed_data
  kRotationLink  // Proof-of-Rotation level link signature
};

// Delivered to the caller-injected public-key signature verifier. The library
// parses all binary structures and never implements asymmetric cryptography.
struct VerifyContext {
  VerificationTarget target = VerificationTarget::kMainSigner;
  uint32_t algorithmId = 0;

  const uint8_t* signedData = nullptr;
  size_t signedDataSize = 0;

  const uint8_t* signature = nullptr;
  size_t signatureSize = 0;

  // Main signer: embedded SubjectPublicKeyInfo bytes.
  // Rotation link: previous level certificate bytes (the verifying credential).
  const uint8_t* credential = nullptr;
  size_t credentialSize = 0;

  // Certificate associated with the signature being checked.
  const uint8_t* certificate = nullptr;
  size_t certificateSize = 0;
};

using SignatureVerifier = std::function<bool(const VerifyContext&)>;

struct AuditOptions {
  // Injected public-key verification callback. When empty, signature bytes are
  // structurally parsed but not cryptographically verified.
  SignatureVerifier verifier;

  // Raw value of the JAR .SF "X-Android-APK-Signed" attribute / store gateway
  // declaration, e.g. "3" or "2, 3".
  std::string xAndroidApkSigned;

  // Additional explicit declared scheme IDs (merged with the header value).
  std::vector<uint32_t> declaredSchemeIds;

  // Extract the declaration from stored META-INF/*.SF ZIP entries.
  bool parseSfDeclarations = true;

  // Enforce that declared/protected scheme IDs have matching blocks.
  bool enforceDowngradeProtection = true;

  // Verify Proof-of-Rotation structure, link callbacks and cert continuity.
  bool verifyRotationChain = true;

  // Check gap-free minSDK/maxSDK interval coverage across the lineage.
  bool checkSdkCoverage = true;

  // Required SDK coverage window; 0 derives the window from the v3 signer.
  uint32_t sdkCoverageMin = 0;
  uint32_t sdkCoverageMax = 0;
};

struct AuditReport {
  bool passed = false;
  bool signatureCheckPerformed = false;
  std::vector<AuditIssue> issues;

  ZipStructure zip;
  SigningBlock signingBlock;
  MerkleResult contentMerkle;
  bool contentDigestComputed = false;

  std::vector<uint32_t> declaredSchemes;
  bool v2Present = false;
  bool v3Present = false;

  bool hasError() const;
  bool hasCode(const std::string& code) const;
  std::vector<std::string> codes() const;
};

struct SdkInterval {
  uint32_t minSdk = 0;
  uint32_t maxSdk = 0;
};

// Runs the complete audit pipeline over a raw APK byte buffer.
AuditReport auditApk(const uint8_t* apk, size_t size,
                     const AuditOptions& options = AuditOptions{});
AuditReport auditApk(const std::vector<uint8_t>& apk,
                     const AuditOptions& options = AuditOptions{});

// Parses a comma-separated X-Android-APK-Signed value ("2, 3" -> {2, 3}).
std::vector<uint32_t> parseAndroidApkSignedValue(const std::string& value);

// Extracts declared scheme IDs from the raw bytes of a META-INF/*.SF file.
std::vector<uint32_t> extractAndroidApkSignedFromSf(const uint8_t* sfBytes,
                                                     size_t sfSize);

// Verifies that `intervals` tile [requiredMin, requiredMax] with no integer
// API-level gaps. Appends an SDK_COVERAGE_GAP issue on failure.
bool checkSdkIntervalCoverage(const std::vector<SdkInterval>& intervals,
                              uint32_t requiredMin, uint32_t requiredMax,
                              IssueList& issues);

}  // namespace apkguard
