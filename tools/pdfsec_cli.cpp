#include "pdfsec/pdfsec.hpp"

#include <cstdio>
#include <string>

namespace {

void print_usage(const char* program) {
  std::printf(
      "pdfsec-cli - PDF structure & incremental-update security verifier\n"
      "\n"
      "Usage:\n"
      "  %s verify <pdf-file> [--require-crypto]\n"
      "\n"
      "Performs zero-dependency structural verification (revision/xref\n"
      "chain, ByteRange geometry, Contents hygiene, Shadow Attack diff\n"
      "audit). PKCS#7 verification is provided by the embedding service via\n"
      "the pdfsec::CryptoCallback API; this CLI reports structural verdicts.\n",
      program);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    print_usage(argv[0]);
    return 2;
  }
  const std::string command = argv[1];
  if (command == "--help" || command == "-h" || command == "help") {
    print_usage(argv[0]);
    return 0;
  }
  if (command != "verify" || argc < 3) {
    std::fprintf(stderr, "Unknown command or missing file argument.\n");
    print_usage(argv[0]);
    return 2;
  }

  pdfsec::Options options;
  for (int i = 3; i < argc; ++i) {
    if (std::string(argv[i]) == "--require-crypto") {
      options.crypto_required = true;
    } else {
      std::fprintf(stderr, "Unknown option: %s\n", argv[i]);
      return 2;
    }
  }

  const pdfsec::Report report =
      pdfsec::verify_pdf_file(argv[2], options);
  std::printf("%s\n", report.summary().c_str());
  for (const pdfsec::SignatureRecord& signature : report.signatures) {
    const char* crypto_state =
        !signature.crypto_checked
            ? "not-checked"
            : (signature.crypto_ok ? "ok" : "FAILED");
    std::printf("  signature obj=%d field=%d revision=%d geometry=%s "
                "crypto=%s\n",
                signature.signature_object, signature.field_object,
                signature.revision,
                signature.geometry_valid ? "valid" : "INVALID",
                crypto_state);
  }
  return report.ok() ? 0 : 1;
}
