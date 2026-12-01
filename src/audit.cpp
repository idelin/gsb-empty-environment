#include "apkguard/audit.hpp"

#include "apkguard/sha256.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <exception>
#include <set>
#include <unordered_set>

namespace apkguard {

namespace {

std::string hex8(uint32_t value) {
  static const char kHexDigits[] = "0123456789abcdef";
  std::string result(8, '0');
  for (int i = 0; i < 8; ++i) {
    result[static_cast<size_t>(7 - i)] =
        kHexDigits[(value >> (4 * i)) & 0x0fu];
  }
  return result;
}

std::string toLowerAscii(std::string text) {
  for (char& ch : text) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  return text;
}

bool startsWithIgnoreCase(const std::string& text, const std::string& prefix) {
  if (text.size() < prefix.size()) return false;
  for (size_t i = 0; i < prefix.size(); ++i) {
    char a = static_cast<char>(std::tolower(
        static_cast<unsigned char>(text[i])));
    char b = static_cast<char>(std::tolower(
        static_cast<unsigned char>(prefix[i])));
    if (a != b) return false;
  }
  return true;
}

bool endsWithIgnoreCase(const std::string& text, const std::string& suffix) {
  if (text.size() < suffix.size()) return false;
  const size_t offset = text.size() - suffix.size();
  for (size_t i = 0; i < suffix.size(); ++i) {
    char a = static_cast<char>(std::tolower(
        static_cast<unsigned char>(text[offset + i])));
    char b = static_cast<char>(std::tolower(
        static_cast<unsigned char>(suffix[i])));
    if (a != b) return false;
  }
  return true;
}

void writeLeU32(uint8_t* pointer, uint32_t value) {
  pointer[0] = static_cast<uint8_t>(value & 0xffu);
  pointer[1] = static_cast<uint8_t>((value >> 8) & 0xffu);
  pointer[2] = static_cast<uint8_t>((value >> 16) & 0xffu);
  pointer[3] = static_cast<uint8_t>((value >> 24) & 0xffu);
}

void mergeDeclaredSchemes(std::vector<uint32_t>& destination,
                         const std::vector<uint32_t>& source) {
  for (uint32_t id : source) {
    if (std::find(destination.begin(), destination.end(), id) ==
        destination.end()) {
      destination.push_back(id);
    }
  }
}

bool invokeVerifier(const AuditOptions& options, const VerifyContext& context,
                   IssueList& issues) {
  if (!options.verifier) return false;
  try {
    return options.verifier(context);
  } catch (const std::exception& ex) {
    issues.emplace_back(IssueCode::kSignatureCallbackError,
                        std::string("signature verifier callback threw: ") +
                            ex.what(),
                        Severity::kError);
  } catch (...) {
    issues.emplace_back(IssueCode::kSignatureCallbackError,
                        "signature verifier callback threw an unknown exception",
                        Severity::kError);
  }
  return false;
}

void verifyMainSignerSignatures(const AuditOptions& options,
                                const SchemeBlock& scheme,
                                Signer& signer, IssueList& issues) {
  if (!options.verifier) return;

  const uint8_t* certificatePointer = nullptr;
  size_t certificateSize = 0;
  if (!signer.signedData.certificates.empty()) {
    certificatePointer = signer.signedData.certificates.front().data();
    certificateSize = signer.signedData.certificates.front().size();
  }

  for (const SignatureRecord& record : signer.signatures) {
    VerifyContext context;
    context.target = VerificationTarget::kMainSigner;
    context.algorithmId = record.algorithmId;
    context.signedData = signer.signedData.raw.data();
    context.signedDataSize = signer.signedData.raw.size();
    context.signature = record.signature.data();
    context.signatureSize = record.signature.size();
    context.credential = signer.publicKey.data();
    context.credentialSize = signer.publicKey.size();
    context.certificate = certificatePointer;
    context.certificateSize = certificateSize;

    if (invokeVerifier(options, context, issues)) {
      signer.signatureVerified = true;
      signer.acceptedSignatureAlgorithms.push_back(record.algorithmId);
    }
  }

  if (!signer.signatureVerified &&
      !hasIssueCode(issues, IssueCode::kSignatureCallbackError)) {
    issues.emplace_back(
        IssueCode::kSignatureVerificationFailed,
        std::string(scheme.id == kV3BlockId ? "v3" : "v2") +
            " signer signature was not accepted by the injected verifier",
        Severity::kError);
  }
}

void verifyRotationChain(const AuditOptions& options, const Signer& signer,
                         const SignerAttribute& porAttribute,
                         IssueList& issues) {
  ProofOfRotation por;
  if (!parseProofOfRotation(porAttribute.value, por, issues)) return;

  const std::vector<uint8_t>* mainCertificate = nullptr;
  if (!signer.signedData.certificates.empty()) {
    mainCertificate = &signer.signedData.certificates.front();
  }

  for (size_t levelIndex = 0; levelIndex < por.levels.size(); ++levelIndex) {
    RotationLevel& level = por.levels[levelIndex];

    if (level.certificate.empty()) {
      issues.emplace_back(IssueCode::kPorChainCertMismatch,
                          "POR level " + std::to_string(levelIndex) +
                              " carries an empty certificate",
                          Severity::kError);
      continue;
    }

    if (level.signedDataParsed &&
        !level.signedData.certificates.empty() &&
        level.signedData.certificates.front() != level.certificate) {
      issues.emplace_back(IssueCode::kPorChainCertMismatch,
                          "POR level " + std::to_string(levelIndex) +
                              " embedded certificate does not match the level "
                              "certificate field",
                          Severity::kError);
    }

    if (options.verifier && !level.signature.empty() &&
        !level.signedDataRaw.empty()) {
      const std::vector<uint8_t>* verifyingCredential = &level.certificate;
      if (levelIndex > 0) {
        verifyingCredential = &por.levels[levelIndex - 1].certificate;
      }

      VerifyContext context;
      context.target = VerificationTarget::kRotationLink;
      context.algorithmId = level.signatureAlgorithmId;
      context.signedData = level.signedDataRaw.data();
      context.signedDataSize = level.signedDataRaw.size();
      context.signature = level.signature.data();
      context.signatureSize = level.signature.size();
      context.credential = verifyingCredential->data();
      context.credentialSize = verifyingCredential->size();
      context.certificate = level.certificate.data();
      context.certificateSize = level.certificate.size();

      if (invokeVerifier(options, context, issues)) {
        level.linkVerified = true;
      } else if (!hasIssueCode(issues,
                               IssueCode::kSignatureCallbackError)) {
        issues.emplace_back(
            IssueCode::kRotationLinkSignatureFailed,
            "Proof-of-Rotation link at level " +
                std::to_string(levelIndex) +
                " was not verified by the injected callback",
            Severity::kError);
      }
    }
  }

  if (mainCertificate != nullptr && !por.levels.empty() &&
      por.levels.back().certificate != *mainCertificate) {
    issues.emplace_back(IssueCode::kPorChainCertMismatch,
                        "last Proof-of-Rotation certificate does not match "
                        "the v3 signer certificate (lineage head mismatch)",
                        Severity::kError);
  }

  if (options.checkSdkCoverage) {
    std::vector<SdkInterval> intervals;
    for (const RotationLevel& level : por.levels) {
      if (level.signedDataParsed && level.signedData.hasSdkRange) {
        intervals.push_back({level.signedData.minSdk,
                             level.signedData.maxSdk});
      }
    }

    uint32_t requiredMin = options.sdkCoverageMin;
    uint32_t requiredMax = options.sdkCoverageMax;
    if (requiredMin == 0 && !intervals.empty()) {
      requiredMin = intervals.front().minSdk;
    }
    if (requiredMax == 0 && signer.signedData.hasSdkRange) {
      requiredMax = signer.signedData.maxSdk;
    }
    checkSdkIntervalCoverage(intervals, requiredMin, requiredMax, issues);
  }
}

void runDowngradePolicy(const AuditOptions& options,
                       const AuditReport& report, IssueList& issues) {
  if (!options.enforceDowngradeProtection) return;

  std::set<uint32_t> required;
  for (uint32_t id : report.declaredSchemes) required.insert(id);

  std::set<uint32_t> protectionDeclared;
  for (size_t index : report.signingBlock.v2PairIndices) {
    const SchemeBlock& scheme = report.signingBlock.pairs[index];
    for (const Signer& signer : scheme.signers) {
      const SignerAttribute* protection =
          findAttribute(signer.signedData, kStrippingProtectionAttrId);
      uint32_t highest = 0;
      if (protection != nullptr &&
          decodeStrippingProtection(*protection, highest)) {
        protectionDeclared.insert(highest);
        required.insert(highest);
      }
    }
  }

  for (uint32_t schemeId : required) {
    if (schemeId == 2 && !report.v2Present) {
      issues.emplace_back(IssueCode::kDeclaredSchemeBlockMissing,
                          "declared signature scheme v2 (0x7109871a) block is "
                          "absent from the APK Signing Block",
                          Severity::kError);
    } else if (schemeId == 3 && !report.v3Present) {
      const bool fromBinaryProtection =
          protectionDeclared.count(3) != 0 &&
          report.declaredSchemes.size() == 0;
      issues.emplace_back(
          fromBinaryProtection
              ? IssueCode::kStrippingProtectionViolation
              : IssueCode::kV3DowngradeStripped,
          "the package declares APK signature scheme 3 (X-Android-APK-Signed: "
          "3 and/or stripping-protection attribute 0xbeeff00d=3) but no v3 "
          "block (ID 0xf05368c0) is present; the v3 block has been stripped "
          "to downgrade the package to v2",
          Severity::kError);
    }
  }
}

}  // namespace

bool AuditReport::hasError() const {
  for (const AuditIssue& issue : issues) {
    if (issue.isError()) return true;
  }
  return false;
}

bool AuditReport::hasCode(const std::string& code) const {
  return apkguard::hasIssueCode(issues, code);
}

std::vector<std::string> AuditReport::codes() const {
  std::vector<std::string> result;
  result.reserve(issues.size());
  for (const AuditIssue& issue : issues) result.push_back(issue.code);
  return result;
}

std::vector<uint32_t> parseAndroidApkSignedValue(const std::string& value) {
  std::vector<uint32_t> ids;
  size_t start = 0;
  while (start <= value.size()) {
    size_t comma = value.find(',', start);
    std::string token = value.substr(
        start, comma == std::string::npos ? std::string::npos
                                            : comma - start);
    size_t begin = 0;
    while (begin < token.size() &&
           (token[begin] == ' ' || token[begin] == '\t' ||
            token[begin] == '\r' || token[begin] == '\n')) {
      ++begin;
    }
    size_t end = token.size();
    while (end > begin &&
           (token[end - 1] == ' ' || token[end - 1] == '\t' ||
            token[end - 1] == '\r' || token[end - 1] == '\n')) {
      --end;
    }
    if (end > begin) {
      uint32_t parsed = 0;
      bool digits = true;
      for (size_t i = begin; i < end; ++i) {
        if (token[i] < '0' || token[i] > '9') {
          digits = false;
          break;
        }
        parsed = parsed * 10u + static_cast<uint32_t>(token[i] - '0');
      }
      if (digits &&
          std::find(ids.begin(), ids.end(), parsed) == ids.end()) {
        ids.push_back(parsed);
      }
    }
    if (comma == std::string::npos) break;
    start = comma + 1;
  }
  return ids;
}

std::vector<uint32_t> extractAndroidApkSignedFromSf(const uint8_t* sfBytes,
                                                     size_t sfSize) {
  if (sfBytes == nullptr || sfSize == 0) return {};
  const std::string text(reinterpret_cast<const char*>(sfBytes), sfSize);
  const std::string lower = toLowerAscii(text);
  const std::string marker = "x-android-apk-signed";

  size_t searchFrom = 0;
  while (true) {
    size_t markerPosition = lower.find(marker, searchFrom);
    if (markerPosition == std::string::npos) return {};
    size_t colon = text.find(':', markerPosition + marker.size());
    if (colon == std::string::npos) return {};
    size_t lineEnd = text.find('\n', colon + 1);
    if (lineEnd == std::string::npos) lineEnd = text.size();
    std::string lineValue = text.substr(colon + 1, lineEnd - colon - 1);
    std::vector<uint32_t> ids = parseAndroidApkSignedValue(lineValue);
    if (!ids.empty()) return ids;
    searchFrom = markerPosition + marker.size();
  }
}

bool checkSdkIntervalCoverage(const std::vector<SdkInterval>& intervals,
                              uint32_t requiredMin, uint32_t requiredMax,
                              IssueList& issues) {
  if (intervals.empty()) {
    issues.emplace_back(IssueCode::kSdkCoverageGap,
                        "no minSDK/maxSDK intervals declared in the rotation "
                        "chain or v3 signer",
                        Severity::kError);
    return false;
  }

  std::vector<SdkInterval> sorted = intervals;
  std::sort(sorted.begin(), sorted.end(),
            [](const SdkInterval& a, const SdkInterval& b) {
              if (a.minSdk != b.minSdk) return a.minSdk < b.minSdk;
              return a.maxSdk < b.maxSdk;
            });

  std::vector<SdkInterval> merged;
  uint64_t currentMin = sorted.front().minSdk;
  uint64_t currentMax = sorted.front().maxSdk;
  for (size_t i = 1; i < sorted.size(); ++i) {
    const uint64_t nextMin = sorted[i].minSdk;
    const uint64_t nextMax = sorted[i].maxSdk;
    if (nextMin <= currentMax + 1ULL) {
      currentMax = std::max(currentMax, nextMax);
    } else {
      merged.push_back({static_cast<uint32_t>(currentMin),
                        static_cast<uint32_t>(currentMax)});
      currentMin = nextMin;
      currentMax = nextMax;
    }
  }
  merged.push_back({static_cast<uint32_t>(currentMin),
                    static_cast<uint32_t>(currentMax)});

  const bool coversStart = static_cast<uint64_t>(merged.front().minSdk) <=
                           static_cast<uint64_t>(requiredMin);
  const bool coversEnd = static_cast<uint64_t>(merged.back().maxSdk) >=
                         static_cast<uint64_t>(requiredMax);
  bool hasInternalGap = merged.size() > 1;
  std::string gapDescription;
  for (size_t i = 1; i < merged.size(); ++i) {
    const uint64_t previousEnd = static_cast<uint64_t>(merged[i - 1].maxSdk);
    const uint64_t nextStart = static_cast<uint64_t>(merged[i].minSdk);
    if (nextStart > previousEnd + 1ULL) {
      hasInternalGap = true;
      gapDescription += "missing API levels [" +
                       std::to_string(previousEnd + 1) + "," +
                       std::to_string(nextStart - 1) + "] ";
    }
  }

  if (hasInternalGap || !coversStart || !coversEnd) {
    issues.emplace_back(
        IssueCode::kSdkCoverageGap,
        "v3 rotation-chain SDK intervals do not cover the required API range "
        "without holes",
        Severity::kError, 0,
        "required=[" + std::to_string(requiredMin) + "," +
            std::to_string(requiredMax) + "] merged=" +
            [&merged] {
              std::string description;
              for (const SdkInterval& interval : merged) {
                description += "[" + std::to_string(interval.minSdk) + "," +
                                std::to_string(interval.maxSdk) + "] ";
              }
              return description;
            }());
    if (!gapDescription.empty() && !issues.back().detail.empty()) {
      issues.back().detail += " gaps: " + gapDescription;
    }
    return false;
  }
  return true;
}

AuditReport auditApk(const uint8_t* apk, size_t size,
                     const AuditOptions& options) {
  AuditReport report;

  if (apk == nullptr || size < 4) {
    report.issues.emplace_back(IssueCode::kApkTooSmall,
                               "APK buffer is empty or too small to be a ZIP",
                               Severity::kError, 0);
    report.passed = false;
    return report;
  }

  // Stage 1: strict ZIP / EOCD / CD / LFH integrity.
  parseZipStructure(apk, size, report.zip, report.issues);
  if (report.hasError()) {
    report.passed = false;
    return report;
  }

  // Stage 2: APK Signing Block immediately before the Central Directory.
  parseApkSigningBlock(apk, size, report.zip.cdOffset, report.signingBlock,
                       report.issues);
  report.v2Present = !report.signingBlock.v2PairIndices.empty();
  report.v3Present = !report.signingBlock.v3PairIndices.empty();

  // Stage 3: collect the X-Android-APK-Signed declaration from options and
  // from stored META-INF/*.SF entries.
  mergeDeclaredSchemes(report.declaredSchemes,
                      parseAndroidApkSignedValue(options.xAndroidApkSigned));
  mergeDeclaredSchemes(report.declaredSchemes, options.declaredSchemeIds);
  if (options.parseSfDeclarations) {
    for (const ZipEntryInfo& entry : report.zip.entries) {
      if (!startsWithIgnoreCase(entry.name, "META-INF/") ||
          !endsWithIgnoreCase(entry.name, ".SF")) {
        continue;
      }
      if (entry.compressionMethod != 0 || !entry.lfhPresent) continue;
      if (entry.dataOffset + entry.compressedSize > size) continue;
      const std::vector<uint32_t> fromSf =
          extractAndroidApkSignedFromSf(apk + entry.dataOffset,
                                         entry.compressedSize);
      mergeDeclaredSchemes(report.declaredSchemes, fromSf);
    }
  }

  // Stage 4: recompute the sectioned two-level Merkle digest and compare with
  // every digest record carried by every v2/v3 signer.
  if (report.signingBlock.present) {
    const size_t blockStart = report.signingBlock.startOffset;
    if (blockStart <= UINT32_MAX && report.zip.eocd.offset + 22 <= size) {
      std::vector<uint8_t> eocdSection(
          apk + report.zip.eocd.offset, apk + size);
      writeLeU32(eocdSection.data() + 16, static_cast<uint32_t>(blockStart));

      std::vector<ByteView> sections;
      sections.emplace_back(apk, blockStart);
      sections.emplace_back(apk + report.zip.cdOffset,
                            report.zip.eocd.offset - report.zip.cdOffset);
      sections.emplace_back(eocdSection.data(), eocdSection.size());

      report.contentMerkle = computeContentMerkle(sections);
      report.contentDigestComputed = true;

      for (size_t pairIndex = 0;
           pairIndex < report.signingBlock.pairs.size(); ++pairIndex) {
        const SchemeBlock& scheme = report.signingBlock.pairs[pairIndex];
        if (scheme.id != kV2BlockId && scheme.id != kV3BlockId) continue;
        for (const Signer& signer : scheme.signers) {
          bool digestMatched = false;
          for (const DigestRecord& digestRecord : signer.signedData.digests) {
            if (digestRecord.digest.size() ==
                Sha256::kDigestSize) {
              if (constantTimeEquals(digestRecord.digest.data(),
                                     report.contentMerkle.digest.data(),
                                     Sha256::kDigestSize)) {
                digestMatched = true;
              }
            }
          }
          if (!digestMatched) {
            std::string algorithmList;
            for (const DigestRecord& record : signer.signedData.digests) {
              algorithmList += "0x" + hex8(record.algorithmId) + " ";
            }
            report.issues.emplace_back(
                IssueCode::kContentDigestMismatch,
                std::string(scheme.id == kV3BlockId ? "v3" : "v2") +
                    " signed_data digest does not match the recomputed "
                    "1 MiB chunked Merkle digest",
                Severity::kError, 0,
                "digest algorithms: " + algorithmList +
                    " chunkCount=" +
                    std::to_string(report.contentMerkle.chunkCount));
          }
        }
      }
    } else {
      report.issues.emplace_back(IssueCode::kSigningBlockSizeOverflow,
                                 "signing block start or EOCD layout cannot "
                                 "be represented for digest rewriting",
                                 Severity::kError);
    }
  }

  // Stage 5: callback-injected signature verification and v3 rotation policy.
  report.signatureCheckPerformed = static_cast<bool>(options.verifier);
  if (options.verifier) {
    for (SchemeBlock& scheme : report.signingBlock.pairs) {
      if (scheme.id != kV2BlockId && scheme.id != kV3BlockId) continue;
      for (Signer& signer : scheme.signers) {
        verifyMainSignerSignatures(options, scheme, signer, report.issues);
      }
    }
  }

  if (options.verifyRotationChain) {
    for (const SchemeBlock& scheme : report.signingBlock.pairs) {
      if (scheme.id != kV3BlockId) continue;
      for (const Signer& signer : scheme.signers) {
        const SignerAttribute* porAttribute =
            findAttribute(signer.signedData, kProofOfRotationAttrId);
        if (porAttribute != nullptr) {
          verifyRotationChain(options, signer, *porAttribute,
                              report.issues);
        }
      }
    }
  }

  // Stage 6: anti-downgrade / declaration enforcement.
  runDowngradePolicy(options, report, report.issues);

  report.passed = !report.hasError();
  return report;
}

AuditReport auditApk(const std::vector<uint8_t>& apk,
                     const AuditOptions& options) {
  return auditApk(apk.data(), apk.size(), options);
}

}  // namespace apkguard
