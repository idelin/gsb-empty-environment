// ljbc-scan command line frontend for the ljbcscan library.

#include "ljbcscan/ljbc_scan.hpp"

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>

namespace {

void print_usage(std::ostream& out, const char* program) {
  out << "Usage: " << program << " [options] <bytecode-file>\n"
      << "\n"
      << "Static LuaJIT 2.x bytecode vulnerability scanner.\n"
      << "\n"
      << "Options:\n"
      << "  --json              emit a structured JSON report\n"
      << "  --text              emit human readable alerts (default)\n"
      << "  --max-depth N       maximum KGC_CHILD nesting depth (default 256)\n"
      << "  --max-protos N      maximum prototype count (default 100000)\n"
      << "  --allow-noncanonical accept non-minimal ULEB128 encodings\n"
      << "  --version           print library version\n"
      << "  -h, --help          show this help\n"
      << "\n"
      << "Exit status: 0 = no error-severity alerts; 1 = alerts found or\n"
      << "scan rejected the payload; 2 = usage / file I/O error.\n";
}

} // namespace

int main(int argc, char** argv) {
  using namespace ljbcscan;

  ScanOptions options;
  bool json_output = false;
  std::string path;

  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    auto need_value = [&](const char* name) -> const char* {
      if (i + 1 >= argc) {
        std::cerr << "ljbc-scan: option " << name << " requires a value\n";
        return nullptr;
      }
      return argv[++i];
    };

    if (arg == "-h" || arg == "--help") {
      print_usage(std::cout, argv[0]);
      return 0;
    }
    if (arg == "--version") {
      std::cout << "ljbc-scan 1.0.0 (LuaJIT 2.x bytecode static scanner)\n";
      return 0;
    }
    if (arg == "--json") {
      json_output = true;
    } else if (arg == "--text") {
      json_output = false;
    } else if (arg == "--max-depth") {
      const char* value = need_value("--max-depth");
      if (value == nullptr) return 2;
      options.max_proto_depth = static_cast<uint32_t>(
          std::strtoul(value, nullptr, 10));
      if (options.max_proto_depth == 0) {
        std::cerr << "ljbc-scan: --max-depth must be > 0\n";
        return 2;
      }
    } else if (arg == "--max-protos") {
      const char* value = need_value("--max-protos");
      if (value == nullptr) return 2;
      options.max_proto_count = std::strtoull(value, nullptr, 10);
    } else if (arg == "--allow-noncanonical") {
      options.strict_canonical_uleb = false;
    } else if (arg.rfind("--", 0) == 0) {
      std::cerr << "ljbc-scan: unknown option " << arg << "\n";
      print_usage(std::cerr, argv[0]);
      return 2;
    } else if (path.empty()) {
      path = arg;
    } else {
      std::cerr << "ljbc-scan: unexpected extra argument " << arg << "\n";
      return 2;
    }
  }

  if (path.empty()) {
    print_usage(std::cerr, argv[0]);
    return 2;
  }

  FileScanResult result = scan_file(path, options);
  if (!result.ok) {
    std::cerr << "ljbc-scan: " << result.io_error << '\n';
    return 2;
  }

  const ScanReport& report = result.report;
  if (json_output) {
    std::cout << report.toJson() << '\n';
  } else {
    std::cout << report.toText();
    std::cout << "scanned " << path << ": "
              << (report.has_errors() ? "VULNERABLE/REJECTED" : "clean")
              << " (" << report.protos.size() << " prototype(s), max depth "
              << report.max_depth_reached << ")\n";
  }
  return report.has_errors() ? 1 : 0;
}
