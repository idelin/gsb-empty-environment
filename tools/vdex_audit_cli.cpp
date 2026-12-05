// vdex_audit 命令行前端：对单个 .vdex 文件运行静态漏洞检测并打印结构化报告。
// 退出码：0 = 安全通过；1 = 检出漏洞；2 = 用法/IO 错误。

#include "vdex_audit/vdex_audit.hpp"

#include <cstdlib>
#include <iostream>
#include <string>

using namespace vdex_audit;

namespace {

void print_usage(std::ostream& out, const char* program) {
  out << "Usage: " << program << " <file.vdex> [--cap-bytes N]\n"
      << "\n"
      << "Audit an Android ART VDEX container (versions 021/027) for\n"
      << "header/section tampering, integer overflow, overlap, duplicate\n"
      << "kinds, DEX slice out-of-bounds and verifier-deps preallocation\n"
      << "bombs. Prints structured codes and error offsets.\n"
      << "\n"
      << "Options:\n"
      << "  --cap-bytes N   absolute cap for declared verifier_deps size\n"
      << "  -h, --help      show this help\n"
      << "\n"
      << "Exit codes: 0 safe, 1 findings detected, 2 usage/read error.\n";
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    print_usage(std::cerr, argv[0]);
    return 2;
  }

  std::string path;
  Options options;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "-h" || arg == "--help") {
      print_usage(std::cout, argv[0]);
      return 0;
    }
    if (arg == "--cap-bytes") {
      if (i + 1 >= argc) {
        std::cerr << "error: --cap-bytes requires a value\n";
        return 2;
      }
      char* end = nullptr;
      const unsigned long long value = std::strtoull(argv[++i], &end, 10);
      if (end == argv[i] || *end != '\0') {
        std::cerr << "error: invalid --cap-bytes value: " << argv[i] << "\n";
        return 2;
      }
      options.max_declared_verifier_deps = static_cast<uint64_t>(value);
      continue;
    }
    if (!path.empty()) {
      std::cerr << "error: unexpected extra argument: " << arg << "\n";
      return 2;
    }
    path = arg;
  }

  if (path.empty()) {
    print_usage(std::cerr, argv[0]);
    return 2;
  }

  const Report report = auditFile(path, options);
  std::cout << formatReport(report);

  for (const Finding& finding : report.findings) {
    if (finding.code == VulnCode::ReadFailed) return 2;
  }
  return report.safe ? 0 : 1;
}
