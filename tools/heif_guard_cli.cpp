// Command-line front-end for the heif_guard detection library.
//
// Usage:
//   heif-guard <file.heif> [--json] [--max-pixels N] [--max-depth N]
//
// Exit codes:
//   0  container is admissible (no Error/Critical diagnostics)
//   1  container was analysed and rejected (vulnerability diagnostics found)
//   2  usage / file I/O error

#include "heif_guard/heif_guard.hpp"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>

namespace {

void print_usage(std::ostream& out, const char* program) {
  out << "Usage: " << program
      << " <file> [--json] [--max-pixels=N] [--max-depth=N]\n"
      << "  --json             emit structured JSON diagnostics\n"
      << "  --max-pixels=N     override pixel-count safety budget\n"
      << "  --max-depth=N      override max derivation nesting depth\n"
      << "  -h, --help         show this help\n";
}

bool parse_u64(const std::string& text, std::uint64_t& value) {
  if (text.empty()) {
    return false;
  }
  char* end = nullptr;
  const unsigned long long parsed = std::strtoull(text.c_str(), &end, 10);
  if (end == text.c_str() || *end != '\0') {
    return false;
  }
  value = static_cast<std::uint64_t>(parsed);
  return true;
}

} // namespace

int main(int argc, char** argv) {
  std::string path;
  bool as_json = false;
  heif_guard::Limits limits;

  for (int i = 1; i < argc; ++i) {
    const std::string argument = argv[i];
    if (argument == "-h" || argument == "--help") {
      print_usage(std::cout, argv[0]);
      return 0;
    }
    if (argument == "--json") {
      as_json = true;
    } else if (argument.rfind("--max-pixels=", 0) == 0) {
      std::uint64_t value = 0;
      if (!parse_u64(argument.substr(std::string("--max-pixels=").size()),
                     value)) {
        std::cerr << "error: invalid --max-pixels value\n";
        return 2;
      }
      limits.max_pixels_per_image = value;
    } else if (argument.rfind("--max-depth=", 0) == 0) {
      std::uint64_t value = 0;
      if (!parse_u64(argument.substr(std::string("--max-depth=").size()),
                     value)) {
        std::cerr << "error: invalid --max-depth value\n";
        return 2;
      }
      limits.max_derivation_depth = static_cast<std::uint32_t>(value);
    } else if (!argument.empty() && argument[0] == '-') {
      std::cerr << "error: unknown option '" << argument << "'\n";
      print_usage(std::cerr, argv[0]);
      return 2;
    } else if (path.empty()) {
      path = argument;
    } else {
      std::cerr << "error: unexpected extra argument '" << argument << "'\n";
      return 2;
    }
  }

  if (path.empty()) {
    print_usage(std::cerr, argv[0]);
    return 2;
  }

  const heif_guard::Report report = heif_guard::inspect_file(path, limits);
  if (!report.diagnostics.empty() &&
      report.diagnostics[0].code == heif_guard::DiagnosticCode::kFileReadError) {
    std::cerr << "error: " << report.diagnostics[0].message << "\n";
    return 2;
  }

  if (as_json) {
    std::cout << heif_guard::to_json(report);
  } else {
    std::cout << (report.admissible ? "ADMIT" : "REJECT") << " " << path
              << " (" << report.diagnostics.size()
              << " diagnostic(s), " << report.box_count << " box(es), "
              << report.item_count << " item(s))\n";
    for (const heif_guard::Diagnostic& diagnostic : report.diagnostics) {
      std::cout << "  [" << heif_guard::severity_token(diagnostic.severity)
                << "] " << diagnostic.code_text << " @ "
                << diagnostic.location;
      if (diagnostic.offset != 0) {
        std::cout << " (offset=" << diagnostic.offset << ")";
      }
      std::cout << "\n      " << diagnostic.message << "\n";
    }
  }

  return report.admissible ? 0 : 1;
}
