// apkguard unit tests: spec vectors, compliant v2/v3 digest verification,
// Janus prefix injection, duplicate classes.dex smuggling, v3 stripping
// downgrade, forged EOCD comments, rotation chain/SDK gaps and codec errors.

#include "apk_builder.hpp"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;
std::string g_currentTest;

void checkFailed(const char* file, int line, const char* expression) {
  ++g_failures;
  std::fprintf(stderr, "  CHECK failed in %s (%s:%d): %s\n",
               g_currentTest.c_str(), file, line, expression);
}

#define CHECK(condition)                                                    \
  do {                                                                      \
    ++g_checks;                                                             \
    if (!(condition)) checkFailed(__FILE__, __LINE__, #condition);          \
  } while (0)

#define CHECK_EQ(actual, expected)                                          \
  do {                                                                      \
    ++g_checks;                                                             \
    if (static_cast<decltype(expected)>(actual) != (expected)) {            \
      checkFailed(__FILE__, __LINE__, #actual " == " #expected);           \
    }                                                                       \
  } while (0)

using namespace apkguard;
using namespace apkguard_test;

std::vector<uint8_t> patternBytes(size_t length, uint8_t seed = 0) {
  std::vector<uint8_t> result(length);
  for (size_t i = 0; i < length; ++i) {
    result[i] = static_cast<uint8_t>((i * 131u + static_cast<unsigned>(seed) * 17u) & 0xffu);
  }
  return result;
}

std::vector<uint8_t> dexLike(size_t length) {
  std::vector<uint8_t> result = textBytes("dex\n035\0");
  result.resize(length, static_cast<uint8_t>('A'));
  for (size_t i = 8; i < length; ++i) {
    result[i] = static_cast<uint8_t>((i * 37u + 11u) & 0xffu);
  }
  return result;
}

std::vector<EntrySpec> sampleEntries() {
  return {
      makeEntry("AndroidManifest.xml",
                textBytes("<manifest package=\"com.example.storeapp\" "
                          "android:versionCode=\"1\"/>")),
      makeEntry("classes.dex", dexLike(4096)),
      makeEntry("classes2.dex", dexLike(2048)),
      makeEntry("resources.arsc", patternBytes(1024, 1)),
      makeEntry("res/raw/asset.bin", patternBytes(8192, 2)),
  };
}

AuditOptions mockOptions(const std::string& declaredHeader = {}) {
  AuditOptions options;
  options.verifier = mockSignatureVerifier;
  options.xAndroidApkSigned = declaredHeader;
  return options;
}

void printIssues(const AuditReport& report) {
  for (const AuditIssue& issue : report.issues) {
    std::fprintf(stderr, "    issue [%s] %s (offset=%llu)%s%s\n",
                 issue.code.c_str(), issue.message.c_str(),
                 static_cast<unsigned long long>(issue.offset),
                 issue.detail.empty() ? "" : " detail: ",
                 issue.detail.c_str());
  }
}

BuildConfig validV2Config() {
  BuildConfig config;
  config.entries = sampleEntries();
  config.includeV2 = true;
  config.includeV3 = false;
  config.strippingProtectionInV2 = false;
  return config;
}

BuildConfig validV3RotationConfig() {
  BuildConfig config;
  config.entries = sampleEntries();
  config.includeV2 = true;
  config.includeV3 = true;
  config.strippingProtectionInV2 = true;
  config.sfDeclaration = "2, 3";
  RotationSpec rotation;
  rotation.keys = {makeMockKey("LINEAGE-OLD-1"),
                   makeMockKey("LINEAGE-OLD-2"),
                   makeMockKey("LINEAGE-CURRENT")};
  rotation.sdkRanges = {{24, 27}, {28, 30}, {28, 34}};
  config.rotation = rotation;
  config.v3Key = rotation.keys.back();
  config.v3MinSdk = 24;
  config.v3MaxSdk = 34;
  return config;
}

BuildConfig duplicateClassesConfig() {
  BuildConfig config;
  config.entries = {
      makeEntry("AndroidManifest.xml", textBytes("<manifest/>")),
      makeEntry("classes.dex", dexLike(256)),
      makeEntry("classes.dex", dexLike(512)),
  };
  config.includeV2 = true;
  config.includeV3 = false;
  config.strippingProtectionInV2 = false;
  return config;
}

BuildConfig fakeEocdCommentConfig() {
  BuildConfig config = validV2Config();
  std::vector<uint8_t> comment =
      textBytes("store-audit-comment: the real EOCD is earlier; ");
  const uint8_t forgedEocd[4] = {0x50, 0x4b, 0x05, 0x06};
  comment.insert(comment.end(), forgedEocd, forgedEocd + 4);
  comment.insert(comment.end(), 40, 0x00);
  config.eocdComment = std::move(comment);
  return config;
}

BuildConfig sdkGapConfig() {
  BuildConfig config = validV3RotationConfig();
  config.rotation.sdkRanges = {{24, 26}, {29, 30}, {31, 34}};
  return config;
}

void testHashAndCrcVectors() {
  const std::string empty;
  CHECK_EQ(Sha256::toHex(Sha256::hash(
               reinterpret_cast<const uint8_t*>(empty.data()), 0)),
           std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
  const std::string abc = "abc";
  CHECK_EQ(Sha256::toHex(Sha256::hash(
               reinterpret_cast<const uint8_t*>(abc.data()), abc.size())),
           std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
  const std::string digits = "123456789";
  CHECK_EQ(Crc32::compute(reinterpret_cast<const uint8_t*>(digits.data()),
                          digits.size()),
           0xcbf43926u);
}

void testMerkleChunkingAndReference() {
  std::vector<uint8_t> section1(kMerkleChunkSize, 0x11);
  std::vector<uint8_t> section3(kMerkleChunkSize + 1, 0x22);
  std::vector<uint8_t> section4(22, 0x33);

  const MerkleResult result = computeContentMerkle(
      {ByteView(section1), ByteView(section3), ByteView(section4)});
  CHECK_EQ(result.chunkCount, 4u);
  const auto reference =
      referenceContentMerkle(section1, section3, section4);
  CHECK(constantTimeEquals(result.digest.data(), reference.data(),
                           Sha256::kDigestSize));

  std::vector<uint8_t> small1(10, 0x01);
  std::vector<uint8_t> small3(20, 0x02);
  std::vector<uint8_t> small4(22, 0x03);
  const MerkleResult small = computeContentMerkle(
      {ByteView(small1), ByteView(small3), ByteView(small4)});
  CHECK_EQ(small.chunkCount, 3u);
  const auto smallReference =
      referenceContentMerkle(small1, small3, small4);
  CHECK(constantTimeEquals(small.digest.data(), smallReference.data(),
                           Sha256::kDigestSize));

  // Empty sections still contribute no chunks but the top-level construction
  // remains well defined (chunk count zero).
  const MerkleResult empty = computeContentMerkle(
      {ByteView(), ByteView(), ByteView()});
  CHECK_EQ(empty.chunkCount, 0u);
}

void testCompliantV2DigestVerification() {
  const BuiltApk built = buildApk(validV2Config());
  const AuditReport report = auditApk(built.bytes, mockOptions("2"));
  if (!report.passed) printIssues(report);
  CHECK(report.passed);
  CHECK(report.v2Present);
  CHECK(!report.v3Present);
  CHECK(report.contentDigestComputed);
  CHECK(report.signatureCheckPerformed);
  CHECK(!report.hasCode(IssueCode::kContentDigestMismatch));
  CHECK(!report.hasCode(IssueCode::kSignatureVerificationFailed));
  CHECK_EQ(report.signingBlock.v2PairIndices.size(), 1u);
  const Signer& signer =
      report.signingBlock.pairs[report.signingBlock.v2PairIndices[0]]
          .signers.front();
  CHECK(signer.signatureVerified);
  CHECK_EQ(signer.acceptedSignatureAlgorithms.size(), 1u);
  CHECK_EQ(signer.signedData.digests.size(), 1u);
  CHECK_EQ(signer.signedData.digests.front().digest.size(),
           Sha256::kDigestSize);
}

void testCompliantV3WithRotationChain() {
  const BuiltApk built = buildApk(validV3RotationConfig());
  const AuditReport report = auditApk(built.bytes, mockOptions());
  if (!report.passed) printIssues(report);
  CHECK(report.passed);
  CHECK(report.v2Present);
  CHECK(report.v3Present);
  CHECK(!report.hasCode(IssueCode::kContentDigestMismatch));
  CHECK(!report.hasCode(IssueCode::kSignatureVerificationFailed));
  CHECK(!report.hasCode(IssueCode::kRotationLinkSignatureFailed));
  CHECK(!report.hasCode(IssueCode::kSdkCoverageGap));
  CHECK(std::find(report.declaredSchemes.begin(),
                  report.declaredSchemes.end(), 3u) !=
        report.declaredSchemes.end());

  CHECK_EQ(report.signingBlock.v3PairIndices.size(), 1u);
  const SchemeBlock& v3Block =
      report.signingBlock.pairs[report.signingBlock.v3PairIndices[0]];
  CHECK_EQ(v3Block.signers.size(), 1u);
  const Signer& v3Signer = v3Block.signers.front();
  CHECK(v3Signer.signatureVerified);
  CHECK(v3Signer.hasOuterSdkRange);
  CHECK_EQ(v3Signer.outerMinSdk, 24u);
  CHECK_EQ(v3Signer.outerMaxSdk, 34u);
  CHECK_EQ(v3Signer.signedData.minSdk, 24u);
  CHECK_EQ(v3Signer.signedData.maxSdk, 34u);

  const SignerAttribute* porAttribute =
      findAttribute(v3Signer.signedData, kProofOfRotationAttrId);
  CHECK(porAttribute != nullptr);
  ProofOfRotation por;
  IssueList porIssues;
  CHECK(parseProofOfRotation(porAttribute->value, por, porIssues));
  if (!porIssues.empty()) {
    for (const AuditIssue& issue : porIssues) {
      std::fprintf(stderr, "    POR issue %s: %s\n", issue.code.c_str(),
                   issue.message.c_str());
    }
  }
  CHECK_EQ(por.levels.size(), 3u);
  CHECK_EQ(por.levels[0].signedData.minSdk, 24u);
  CHECK_EQ(por.levels[0].signedData.maxSdk, 27u);
  CHECK_EQ(por.levels[1].signedData.minSdk, 28u);
  CHECK_EQ(por.levels[1].signedData.maxSdk, 30u);
  CHECK(por.levels.back().certificate ==
        v3Signer.signedData.certificates.front());
}

void testMultiChunkApkDigest() {
  BuildConfig config;
  config.entries = {makeEntry(
      "assets/big.bin", patternBytes(2u * 1024u * 1024u + 777u))};
  config.includeV2 = true;
  config.includeV3 = false;
  config.strippingProtectionInV2 = false;

  const BuiltApk built = buildApk(config);
  CHECK(built.bytes.size() > 2u * 1024u * 1024u);
  const AuditReport report = auditApk(built.bytes, mockOptions("2"));
  if (!report.passed) printIssues(report);
  CHECK(report.passed);
  CHECK_EQ(report.contentMerkle.chunkCount, built.chunkCountForDigest);
  CHECK_EQ(report.contentMerkle.chunkCount, 5u);
}

void testJanusPrefixDexInjection() {
  const BuiltApk good = buildApk(validV3RotationConfig());
  const AuditReport control = auditApk(good.bytes, mockOptions());
  CHECK(control.passed);

  const std::vector<uint8_t> attacked = prependDexPrefix(good.bytes, 128);
  const AuditReport report = auditApk(attacked, mockOptions());
  if (report.passed) {
    std::fprintf(stderr, "    Janus attack was NOT detected\n");
  } else {
    printIssues(report);
  }
  CHECK(!report.passed);
  CHECK(report.hasCode(IssueCode::kJanusPrefixBeforeFirstLfh));
  bool reportsActualPrefixOffset = false;
  for (const AuditIssue& issue : report.issues) {
    if (issue.code == IssueCode::kJanusPrefixBeforeFirstLfh &&
        issue.detail.find("128") != std::string::npos) {
      reportsActualPrefixOffset = true;
    }
  }
  CHECK(reportsActualPrefixOffset);
}

void testDuplicateClassesDexSmuggling() {
  const BuiltApk built = buildApk(duplicateClassesConfig());
  const AuditReport report = auditApk(built.bytes, mockOptions());
  if (report.passed) {
    std::fprintf(stderr, "    duplicate classes.dex was NOT detected\n");
  } else {
    printIssues(report);
  }
  CHECK(!report.passed);
  CHECK(report.hasCode(IssueCode::kDuplicateCriticalZipEntry));

  BuildConfig generic;
  generic.entries = {makeEntry("lib/arm64-v8a/libx.so", patternBytes(64)),
                     makeEntry("lib/arm64-v8a/libx.so", patternBytes(128))};
  generic.includeV2 = true;
  generic.includeV3 = false;
  generic.strippingProtectionInV2 = false;
  const BuiltApk genericBuilt = buildApk(generic);
  const AuditReport genericReport =
      auditApk(genericBuilt.bytes, mockOptions());
  CHECK(!genericReport.passed);
  CHECK(genericReport.hasCode(IssueCode::kDuplicateZipEntry));
}

void testForgedEocdCommentIntercepted() {
  const BuiltApk forged = buildApk(fakeEocdCommentConfig());
  const AuditReport report = auditApk(forged.bytes, mockOptions("2"));
  if (report.passed) {
    std::fprintf(stderr, "    forged EOCD comment was NOT intercepted\n");
  } else {
    printIssues(report);
  }
  CHECK(!report.passed);
  CHECK(report.hasCode(IssueCode::kEocdForgedSignatureInComment));

  const BuiltApk clean = buildApk(validV2Config());
  const AuditReport cleanReport = auditApk(clean.bytes, mockOptions("2"));
  CHECK(cleanReport.passed);
}

void testV3StrippingDowngrade() {
  const BuiltApk built = buildApk(validV3RotationConfig());
  const std::vector<uint8_t> stripped = stripV3Pair(built.bytes);
  CHECK(!stripped.empty());
  CHECK(stripped.size() < built.bytes.size());

  // Case A: pipeline declares X-Android-APK-Signed: 3 (plus the stored .SF
  // carrying "2, 3"); the v3 block has been physically removed.
  const AuditReport reportA = auditApk(stripped, mockOptions("3"));
  if (reportA.passed) {
    std::fprintf(stderr, "    stripped v3 downgrade was NOT detected (A)\n");
  } else {
    printIssues(reportA);
  }
  CHECK(!reportA.passed);
  CHECK(reportA.hasCode(IssueCode::kV3DowngradeStripped));
  CHECK(!reportA.v3Present);
  CHECK(reportA.v2Present);
  CHECK(!reportA.hasCode(IssueCode::kContentDigestMismatch));
  CHECK(!reportA.hasCode(IssueCode::kSignatureVerificationFailed));

  // Case B: no external declaration and no .SF parsing; the binary
  // stripping-protection attribute 0xbeeff00d=3 inside the v2 block must
  // independently expose the downgrade.
  AuditOptions optionsB;
  optionsB.verifier = mockSignatureVerifier;
  optionsB.parseSfDeclarations = false;
  const AuditReport reportB = auditApk(stripped, optionsB);
  if (reportB.passed) {
    std::fprintf(stderr,
                 "    stripping-protection downgrade was NOT detected (B)\n");
  } else {
    printIssues(reportB);
  }
  CHECK(!reportB.passed);
  CHECK(reportB.hasCode(IssueCode::kStrippingProtectionViolation));

  // Control: the intact v2+v3 package with the same declaration passes.
  const AuditReport control = auditApk(built.bytes, mockOptions("3"));
  if (!control.passed) printIssues(control);
  CHECK(control.passed);
}

void testDeclaredScheme3WithoutV3Block() {
  const BuiltApk v2Only = buildApk(validV2Config());
  const AuditReport report = auditApk(v2Only.bytes, mockOptions("3"));
  CHECK(!report.passed);
  CHECK(report.hasCode(IssueCode::kV3DowngradeStripped));
}

void testRotationSdkCoverageGap() {
  const BuiltApk built = buildApk(sdkGapConfig());
  const AuditReport report = auditApk(built.bytes, mockOptions());
  if (report.passed) {
    std::fprintf(stderr, "    SDK coverage gap was NOT detected\n");
  } else {
    printIssues(report);
  }
  CHECK(!report.passed);
  CHECK(report.hasCode(IssueCode::kSdkCoverageGap));
}

void testRotationLinkSignatureTamper() {
  BuildConfig config = validV3RotationConfig();
  config.rotation.corruptLinkSignature = true;
  const BuiltApk built = buildApk(config);
  const AuditReport report = auditApk(built.bytes, mockOptions());
  if (report.passed) {
    std::fprintf(stderr, "    rotation link tamper was NOT detected\n");
  } else {
    printIssues(report);
  }
  CHECK(!report.passed);
  CHECK(report.hasCode(IssueCode::kRotationLinkSignatureFailed));
  CHECK(!report.hasCode(IssueCode::kContentDigestMismatch));
}

void testMainSignatureTamper() {
  BuildConfig config = validV3RotationConfig();
  config.corruptMainSignature = true;
  const BuiltApk built = buildApk(config);
  const AuditReport report = auditApk(built.bytes, mockOptions());
  if (report.passed) {
    std::fprintf(stderr, "    main signature tamper was NOT detected\n");
  } else {
    printIssues(report);
  }
  CHECK(!report.passed);
  CHECK(report.hasCode(IssueCode::kSignatureVerificationFailed));
  CHECK(!report.hasCode(IssueCode::kContentDigestMismatch));
}

void testSigningBlockSizeOverflow() {
  const BuiltApk built = buildApk(validV2Config());
  std::vector<uint8_t> mutated = built.bytes;
  IssueList issues;
  EocdRecord eocd;
  CHECK(locateEocd(mutated.data(), mutated.size(), eocd, issues));
  const size_t trailerSizeOffset = eocd.cdOffset - kSigningBlockFooterSize;
  writeLeU64Local(mutated.data() + trailerSizeOffset, UINT64_MAX);

  const AuditReport report = auditApk(mutated, mockOptions("2"));
  if (!report.hasCode(IssueCode::kSigningBlockSizeOverflow)) {
    printIssues(report);
  }
  CHECK(report.hasCode(IssueCode::kSigningBlockSizeOverflow));
}

void testDuplicateUnknownSigningBlockId() {
  BuildConfig config = validV2Config();
  config.addDuplicateUnknownBlock = true;
  const BuiltApk built = buildApk(config);
  const AuditReport report = auditApk(built.bytes, mockOptions("2"));
  if (report.passed) {
    std::fprintf(stderr, "    duplicate block id was NOT detected\n");
  } else {
    printIssues(report);
  }
  CHECK(!report.passed);
  CHECK(report.hasCode(IssueCode::kDuplicateSigningBlockId));
}

void testLfhCdMismatchDetected() {
  const BuiltApk built = buildApk(validV2Config());
  std::vector<uint8_t> mutated = built.bytes;
  IssueList issues;
  EocdRecord eocd;
  CHECK(locateEocd(mutated.data(), mutated.size(), eocd, issues));
  // First CD record's compression method field sits at record offset + 10.
  mutated[eocd.cdOffset + 10] ^= 0x01u;

  const AuditReport report = auditApk(mutated, mockOptions("2"));
  if (!report.hasCode(IssueCode::kLfhCdMismatch)) printIssues(report);
  CHECK(!report.passed);
  CHECK(report.hasCode(IssueCode::kLfhCdMismatch));
}

void testSfHeaderParsing() {
  const std::vector<uint32_t> ids = parseAndroidApkSignedValue("2, 3");
  CHECK_EQ(ids.size(), 2u);
  CHECK_EQ(ids[0], 2u);
  CHECK_EQ(ids[1], 3u);
  const std::vector<uint32_t> onlyThree = parseAndroidApkSignedValue(" 3 ");
  CHECK_EQ(onlyThree.size(), 1u);
  CHECK_EQ(onlyThree[0], 3u);

  const std::string sf =
      "Signature-Version: 1.0\r\n"
      "X-Android-APK-Signed: 2, 3\r\n"
      "SHA-256-Digest: abc=\r\n\r\n";
  const std::vector<uint32_t> fromSf =
      extractAndroidApkSignedFromSf(reinterpret_cast<const uint8_t*>(sf.data()),
                                     sf.size());
  CHECK_EQ(fromSf.size(), 2u);
  CHECK_EQ(fromSf[0], 2u);
  CHECK_EQ(fromSf[1], 3u);
}

void writeFixture(const std::string& path, const std::vector<uint8_t>& bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  CHECK(out.is_open());
  if (out.is_open()) {
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
  }
}

void dumpFixtures(const std::string& directory) {
  writeFixture(directory + "/valid_v2.apk",
               buildApk(validV2Config()).bytes);
  writeFixture(directory + "/valid_v3_rotation.apk",
               buildApk(validV3RotationConfig()).bytes);
  writeFixture(directory + "/janus_prefix.apk",
               prependDexPrefix(buildApk(validV3RotationConfig()).bytes, 128));
  writeFixture(directory + "/duplicate_classes_dex.apk",
               buildApk(duplicateClassesConfig()).bytes);
  writeFixture(directory + "/fake_eocd_comment.apk",
               buildApk(fakeEocdCommentConfig()).bytes);
  writeFixture(directory + "/stripped_v3.apk",
               stripV3Pair(buildApk(validV3RotationConfig()).bytes));
  writeFixture(directory + "/sdk_gap.apk", buildApk(sdkGapConfig()).bytes);
  writeFixture(directory + "/rotation_bad_link.apk",
               buildApk([&] {
                 BuildConfig config = validV3RotationConfig();
                 config.rotation.corruptLinkSignature = true;
                 return config;
               }()).bytes);
  std::fprintf(stdout, "dumped fixtures to %s\n", directory.c_str());
}

using TestFunction = void (*)();

struct TestCase {
  const char* name;
  TestFunction function;
};

}  // namespace

int main(int argc, char** argv) {
  std::string dumpDirectory;
  for (int i = 1; i < argc; ++i) {
    const std::string argument = argv[i];
    if (argument == "--dump" && i + 1 < argc) {
      dumpDirectory = argv[++i];
    }
  }

  const std::vector<TestCase> tests = {
      {"hash_and_crc_known_answers", testHashAndCrcVectors},
      {"merkle_chunking_and_reference", testMerkleChunkingAndReference},
      {"compliant_v2_digest_verification", testCompliantV2DigestVerification},
      {"compliant_v3_rotation_chain", testCompliantV3WithRotationChain},
      {"multi_chunk_merkle_apk", testMultiChunkApkDigest},
      {"janus_prefix_dex_injection", testJanusPrefixDexInjection},
      {"duplicate_classes_dex_smuggling", testDuplicateClassesDexSmuggling},
      {"forged_eocd_comment_intercepted", testForgedEocdCommentIntercepted},
      {"v3_stripping_downgrade", testV3StrippingDowngrade},
      {"declared_scheme3_without_v3", testDeclaredScheme3WithoutV3Block},
      {"rotation_sdk_coverage_gap", testRotationSdkCoverageGap},
      {"rotation_link_signature_tamper", testRotationLinkSignatureTamper},
      {"main_signature_tamper", testMainSignatureTamper},
      {"signing_block_size_overflow", testSigningBlockSizeOverflow},
      {"duplicate_unknown_signing_block_id",
       testDuplicateUnknownSigningBlockId},
      {"lfh_cd_mismatch_detected", testLfhCdMismatchDetected},
      {"sf_header_parsing", testSfHeaderParsing},
  };

  int failedTests = 0;
  for (const TestCase& test : tests) {
    g_currentTest = test.name;
    const int failuresBefore = g_failures;
    std::printf("[ RUN  ] %s\n", test.name);
    test.function();
    const int newFailures = g_failures - failuresBefore;
    if (newFailures == 0) {
      std::printf("[ PASS ] %s\n", test.name);
    } else {
      ++failedTests;
      std::printf("[ FAIL ] %s (%d check failures)\n", test.name,
                  newFailures);
    }
  }

  if (!dumpDirectory.empty()) dumpFixtures(dumpDirectory);

  std::printf("\n%s: %d checks, %d check failures, %d/%zu test cases failed\n",
              g_failures == 0 ? "ALL TESTS PASSED" : "TESTS FAILED",
              g_checks, g_failures, failedTests, tests.size());
  return g_failures == 0 ? 0 : 1;
}
