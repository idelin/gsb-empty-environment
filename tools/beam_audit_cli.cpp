#include "beam_audit/beam_audit.hpp"

#include <iostream>
#include <string>

int main(int argc, char** argv) {
  bool disasm = false;
  std::string path;
  for (int i = 1; i < argc; ++i) {
    const std::string argument = argv[i];
    if (argument == "--disasm") {
      disasm = true;
    } else if (argument == "--help" || argument == "-h") {
      std::cerr << "Usage: beam_audit_cli [--disasm] <module.beam>\n";
      return 0;
    } else if (path.empty()) {
      path = argument;
    } else {
      std::cerr << "Unexpected argument: " << argument << '\n';
      return 2;
    }
  }
  if (path.empty()) {
    std::cerr << "Usage: beam_audit_cli [--disasm] <module.beam>\n";
    return 2;
  }

  beam_audit::AuditOptions options;
  const beam_audit::AuditReport report = beam_audit::audit_file(path, options);
  if (disasm) {
    std::cout << beam_audit::render_disassembly(report);
    std::cout << '\n';
  }
  std::cout << beam_audit::render_report_text(report);
  return report.clean() ? 0 : 1;
}
