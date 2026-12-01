// apk-audit: command-line front-end for the apkguard audit library.
//
// Real store pipelines embed apkguard::auditApk() and inject their own
// SignatureVerifier (RSA/ECDSA/... via the platform crypto stack). This CLI
// performs the same structural/digest/policy audit and, with --mock-verify,
// installs the deterministic SHA-256 test callback used by the unit-test
// fixtures (signature == SHA-256(signed_data || embedded credential)).

#include "apkguard/apkguard.hpp"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace apkguard;

std::vector<uint8_t> readFile(const std::string& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) return {};
  std::vector<uint8_t> buffer;
  constexpr size_t kReadChunk = 1 << 20;
  std::vector<char> chunk(kReadChunk);
  while (input) {
    input.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
    const std::streamsize count = input.gcount();
    if (count > 0) {
      buffer.insert(buffer.end(),
                    reinterpret_cast<uint8_t*>(chunk.data()),
                    reinterpret_cast<uint8_t*>(chunk.data()) + count);
    }
  }
  return buffer;
}

// Demo callback matching tests/apk_builder.hpp's mock signing convention.
bool demoMockVerifier(const VerifyContext& context) {
  if (context.signatureSize != Sha256::kDigestSize) return false;
  Sha256 hasher;
  hasher.update(context.signedData, context.signedDataSize);
  hasher.update(context.credential, context.credentialSize);
  const auto expected = hasher.digest();
  return constantTimeEquals(expected.data(), context.signature,
                            Sha256::kDigestSize);
}

std::string joinCodes(const std::vector<AuditIssue>& issues) {
  std::ostringstream stream;
  for (size_t i = 0; i < issues.size(); ++i) {
    if (i != 0) stream << ',';
    stream << issues[i].code;
  }
  return stream.str();
}

void printReport(const AuditReport& report) {
  std::cout << "== apkguard APK audit ==\n";
  std::cout << "verdict: " << (report.passed ? "PASS" : "REJECT") << '\n';
  std::cout << "file_size: " << report.zip.fileSize << '\n';
  if (report.zip.eocdLocated) {
    std::cout << "eocd_offset: " << report.zip.eocd.offset << '\n';
    std::cout << "cd_offset: " << report.zip.cdOffset << '\n';
    std::cout << "cd_entries: " << report.zip.entries.size() << '\n';
    std::cout << "starts_with_lfh_at_zero: "
              << (report.zip.startsWithLocalFileHeader ? "yes" : "no")
              << '\n';
  }
  if (report.signingBlock.present) {
    std::cout << "signing_block_start: " << report.signingBlock.startOffset
              << '\n';
    std::cout << "signing_block_end: " << report.signingBlock.endOffset << '\n';
    std::cout << "block_size_field: " << report.signingBlock.leadingSize
              << '\n';
    std::cout << "top_level_pairs:";
    for (const SchemeBlock& pair : report.signingBlock.pairs) {
      char idBuffer[16];
      std::snprintf(idBuffer, sizeof(idBuffer), " 0x%08x", pair.id);
      std::cout << idBuffer << "(signers=" << pair.signers.size() << ')';
    }
    std::cout << '\n';
    std::cout << "v2_present: " << (report.v2Present ? "yes" : "no") << '\n';
    std::cout << "v3_present: " << (report.v3Present ? "yes" : "no") << '\n';
  } else {
    std::cout << "signing_block: absent or invalid\n";
  }
  std::cout << "declared_schemes:";
  for (uint32_t id : report.declaredSchemes) std::cout << ' ' << id;
  std::cout << '\n';
  if (report.contentDigestComputed) {
    std::cout << "merkle_chunk_count: " << report.contentMerkle.chunkCount
              << '\n';
    std::cout << "merkle_digest_sha256: "
              << Sha256::toHex(report.contentMerkle.digest) << '\n';
  }
  std::cout << "signature_callback: "
            << (report.signatureCheckPerformed ? "invoked" : "not set")
            << '\n';

  for (size_t pairIndex = 0;
       pairIndex < report.signingBlock.pairs.size(); ++pairIndex) {
    const SchemeBlock& pair = report.signingBlock.pairs[pairIndex];
    if (pair.id != kV2BlockId && pair.id != kV3BlockId) continue;
    const char* schemeName = pair.id == kV2BlockId ? "v2" : "v3";
    for (size_t signerIndex = 0; signerIndex < pair.signers.size();
         ++signerIndex) {
      const Signer& signer = pair.signers[signerIndex];
      std::cout << "signer " << schemeName << '#' << signerIndex
                << " signature_verified="
                << (signer.signatureVerified ? "yes" : "no") << '\n';
      for (const DigestRecord& digest : signer.signedData.digests) {
        std::cout << "  digest alg=0x";
        char algorithmBuffer[16];
        std::snprintf(algorithmBuffer, sizeof(algorithmBuffer), "%08x",
                      digest.algorithmId);
        std::cout << algorithmBuffer << " len=" << digest.digest.size()
                  << '\n';
      }
    }
  }

  if (report.issues.empty()) {
    std::cout << "issues: none\n";
  } else {
    std::cout << "issues (" << report.issues.size() << "):\n";
    for (const AuditIssue& issue : report.issues) {
      std::cout << "  [" << (issue.severity == Severity::kError ? "ERROR"
                                                            : "WARN")
                << "] " << issue.code << " @offset=" << issue.offset << " "
                << issue.message;
      if (!issue.detail.empty()) std::cout << " | " << issue.detail;
      std::cout << '\n';
    }
    std::cout << "issue_codes: " << joinCodes(report.issues) << '\n';
  }
}

void printUsage(const char* program) {
  std::cerr << "Usage: " << program
            << " <apk-file> [--declared \"2,3\"] [--no-sf] "
               "[--mock-verify] [--codes]\n";
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    printUsage(argv[0]);
    return 2;
  }

  std::string path;
  std::string declared;
  bool parseSf = true;
  bool mockVerify = false;
  bool codesOnly = false;

  for (int i = 1; i < argc; ++i) {
    const std::string argument = argv[i];
    if (argument == "--declared" && i + 1 < argc) {
      declared = argv[++i];
    } else if (argument == "--no-sf") {
      parseSf = false;
    } else if (argument == "--mock-verify") {
      mockVerify = true;
    } else if (argument == "--codes") {
      codesOnly = true;
    } else if (argument == "--help" || argument == "-h") {
      printUsage(argv[0]);
      return 0;
    } else if (!argument.empty() && argument[0] == '-') {
      std::cerr << "unknown option: " << argument << '\n';
      printUsage(argv[0]);
      return 2;
    } else {
      path = argument;
    }
  }

  if (path.empty()) {
    printUsage(argv[0]);
    return 2;
  }

  std::vector<uint8_t> apk = readFile(path);
  if (apk.empty()) {
    std::cerr << "failed to read APK bytes from: " << path << '\n';
    return 2;
  }

  AuditOptions options;
  options.xAndroidApkSigned = declared;
  options.parseSfDeclarations = parseSf;
  if (mockVerify) options.verifier = demoMockVerifier;

  const AuditReport report = auditApk(apk, options);

  if (codesOnly) {
    for (const AuditIssue& issue : report.issues) {
      std::cout << issue.code << '\n';
    }
  } else {
    printReport(report);
  }

  return report.passed ? 0 : 1;
}
