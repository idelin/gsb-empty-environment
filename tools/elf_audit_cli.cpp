// Command-line front-end for gsb::elfaudit. Exit codes:
//   0 = ALLOW, 2 = WARN (hardening posture gap), 1 = DENY / read failure,
//   3 = usage error.

#include "gsb/elf_audit.hpp"

#include <cstdio>
#include <string>
#include <vector>

using gsb::elfaudit::AuditOptions;
using gsb::elfaudit::AuditReport;
using gsb::elfaudit::Verdict;
using gsb::elfaudit::auditFile;
using gsb::elfaudit::ruleCode;
using gsb::elfaudit::severityName;
using gsb::elfaudit::toJson;

namespace {

void printUsage(const char* program) {
  std::printf(
      "Usage: %s <elf-file> [options]\n"
      "  --json                      Emit machine-readable JSON report\n"
      "  --privileged                SUID/high-risk service profile\n"
      "  --strict                    Treat RELRO/PIE gaps as blocking\n"
      "  --allowed-interp <path>     Add an accepted PT_INTERP path\n"
      "  --allowed-audit <module>    Add an accepted DT_AUDIT module\n"
      "  -h, --help                  Show this help\n",
      program);
}

const char* typeName(std::uint16_t type) {
  switch (type) {
    case 1:
      return "REL";
    case 2:
      return "EXEC";
    case 3:
      return "DYN";
    case 4:
      return "CORE";
    default:
      return "UNKNOWN";
  }
}

int exitCodeFor(const AuditReport& report) {
  if (!report.parseOk || report.verdict == Verdict::Deny) {
    return 1;
  }
  if (report.verdict == Verdict::Warn) {
    return 2;
  }
  return 0;
}

void printHuman(const std::string& path, const AuditReport& report) {
  const auto& elf = report.elf;
  std::printf("GSB ELF Audit v%s\n", gsb::elfaudit::kLibraryVersion);
  std::printf("Target : %s\n", path.c_str());
  std::printf("Verdict: %s  (%s)\n", gsb::elfaudit::verdictName(report.verdict),
              report.summary().c_str());
  if (!report.parseOk) {
    std::printf("Parse  : FAILED - %s\n", report.parseError.c_str());
  }
  std::printf(
      "ELF    : class=ELF64 encoding=%s type=%s(%u) machine=%u PIE=%s "
      "FullRELRO=%s (RELRO=%s BIND_NOW=%s FLAGS_NOW=%s FLAGS1_NOW=%s)\n",
      elf.encoding == 2 ? "big" : "little", typeName(elf.type),
      static_cast<unsigned>(elf.type), static_cast<unsigned>(elf.machine),
      elf.isPie ? "yes" : "no", elf.fullRelro ? "yes" : "no",
      elf.hasGnuRelro ? "yes" : "no", elf.hasBindNowTag ? "yes" : "no",
      elf.hasFlagsBindNow ? "yes" : "no", elf.hasFlags1Now ? "yes" : "no");
  if (elf.interpreterPresent) {
    std::printf("Interp : %s\n", elf.interpreter.c_str());
  }
  if (!elf.needed.empty()) {
    std::printf("Needed :");
    for (const std::string& needed : elf.needed) {
      std::printf(" %s", needed.c_str());
    }
    std::printf("\n");
  }
  if (!elf.soname.empty()) {
    std::printf("Soname : %s\n", elf.soname.c_str());
  }
  if (!elf.rpath.empty()) {
    std::printf("RPath  :");
    for (const std::string& value : elf.rpath) {
      std::printf(" [%s]", value.c_str());
    }
    std::printf("\n");
  }
  if (!elf.runpath.empty()) {
    std::printf("RunPath:");
    for (const std::string& value : elf.runpath) {
      std::printf(" [%s]", value.c_str());
    }
    std::printf("\n");
  }
  if (!elf.audit.empty() || !elf.deaudit.empty()) {
    std::printf("Audit  :");
    for (const std::string& value : elf.audit) {
      std::printf(" DT_AUDIT[%s]", value.c_str());
    }
    for (const std::string& value : elf.deaudit) {
      std::printf(" DT_DEPAUDIT[%s]", value.c_str());
    }
    std::printf("\n");
  }
  if (!elf.criticalBindings.empty()) {
    std::printf("Version bindings (critical symbols):\n");
    for (const auto& binding : elf.criticalBindings) {
      std::printf("  - %-20s versym=%u index=%u %s%s\n",
                  binding.symbol.c_str(),
                  static_cast<unsigned>(binding.versym),
                  static_cast<unsigned>(binding.versionIndex),
                  binding.bound ? "-> " : "-> UNBOUND",
                  binding.versionName.c_str());
    }
  }

  if (report.findings.empty()) {
    std::printf("Findings: none\n");
    return;
  }
  std::printf("Findings:\n");
  for (const auto& finding : report.findings) {
    std::printf("  [%-8s] %-34s %s\n", severityName(finding.severity),
                ruleCode(finding.rule), finding.message.c_str());
    if (!finding.target.empty()) {
      std::printf("           target: %s\n", finding.target.c_str());
    }
  }
}

}  // namespace

int main(int argc, char** argv) {
  std::string path;
  bool jsonOutput = false;
  AuditOptions options;

  for (int i = 1; i < argc; ++i) {
    const std::string argument = argv[i];
    if (argument == "-h" || argument == "--help") {
      printUsage(argv[0]);
      return 0;
    } else if (argument == "--json") {
      jsonOutput = true;
    } else if (argument == "--privileged") {
      options.privileged = true;
    } else if (argument == "--strict") {
      options.denyOnHardeningGap = true;
    } else if (argument == "--allowed-interp") {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "error: %s requires a path argument\n",
                     argument.c_str());
        printUsage(argv[0]);
        return 3;
      }
      options.allowedInterpreters.push_back(argv[++i]);
    } else if (argument == "--allowed-audit") {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "error: %s requires a module argument\n",
                     argument.c_str());
        printUsage(argv[0]);
        return 3;
      }
      options.allowedAuditModules.push_back(argv[++i]);
    } else if (!argument.empty() && argument[0] == '-') {
      std::fprintf(stderr, "error: unknown option '%s'\n", argument.c_str());
      printUsage(argv[0]);
      return 3;
    } else if (path.empty()) {
      path = argument;
    } else {
      std::fprintf(stderr, "error: unexpected extra argument '%s'\n",
                   argument.c_str());
      return 3;
    }
  }

  if (path.empty()) {
    printUsage(argv[0]);
    return 3;
  }

  const AuditReport report = auditFile(path, options);
  if (jsonOutput) {
    std::printf("%s", toJson(report).c_str());
  } else {
    printHuman(path, report);
  }
  return exitCodeFor(report);
}
