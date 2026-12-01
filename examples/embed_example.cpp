// Minimal downstream embedding example: reads a raw APK and runs the
// apkguard audit pipeline. Production integrations inject a real
// SignatureVerifier (RSA/ECDSA/...) via AuditOptions::verifier.
//
// Build (from the repository root, after `cmake --build build`):
//   clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude \
//       examples/embed_example.cpp build/libapkguard.a -o embed_example

#include "apkguard/apkguard.hpp"

#include <cstdint>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

std::vector<uint8_t> readFile(const std::string& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) return {};
  std::vector<uint8_t> buffer;
  constexpr size_t kChunkSize = 1 << 20;
  std::vector<char> chunk(kChunkSize);
  while (input) {
    input.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
    const std::streamsize count = input.gcount();
    if (count > 0) {
      buffer.insert(buffer.end(),
                    reinterpret_cast<const uint8_t*>(chunk.data()),
                    reinterpret_cast<const uint8_t*>(chunk.data()) + count);
    }
  }
  return buffer;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::cerr << "usage: embed_example <apk-path> [declared-schemes]\n";
    return 2;
  }

  const std::vector<uint8_t> apk = readFile(argv[1]);
  if (apk.empty()) {
    std::cerr << "failed to read APK: " << argv[1] << '\n';
    return 2;
  }

  apkguard::AuditOptions options;
  if (argc >= 3) options.xAndroidApkSigned = argv[2];
  // options.verifier = [](const apkguard::VerifyContext& ctx) {
  //     return MyPlatformPublicKeyVerifier(ctx);
  // };

  const apkguard::AuditReport report = apkguard::auditApk(apk, options);
  std::cout << (report.passed ? "AUDIT PASS" : "AUDIT REJECT") << '\n';
  for (const apkguard::AuditIssue& issue : report.issues) {
    std::cout << "  " << issue.code << ": " << issue.message << '\n';
  }
  return report.passed ? 0 : 1;
}
