// SPDX-License-Identifier: Apache-2.0
//
// gsb::elfaudit - zero-dependency C++17 ELF64 dynamic-linking security auditor.
//
// The library parses a raw ELF64 image directly from memory (no libelf, no
// system headers, no filesystem access required by the core audit) and reports
// dynamic-linking hijack surface, memory-hardening (Full RELRO / PIE) posture
// and symbol-version binding integrity. It is intended to be embedded in an
// artifact scanning / admission gateway.
//
// All parsing goes through bounds-checked reads: every offset and size is
// validated against the image length with overflow-checked arithmetic, so a
// malformed or adversarial image can never trigger an out-of-bounds access.

#ifndef GSB_ELF_AUDIT_HPP
#define GSB_ELF_AUDIT_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace gsb::elfaudit {

constexpr const char* kLibraryName = "gsb-elf-audit";
constexpr const char* kLibraryVersion = "1.0.0";

// Risk rating of a single finding. Severity describes impact; `blocking`
// (carried on Finding) decides whether the admission verdict is DENY.
enum class Severity : std::uint8_t {
  Info = 0,
  Low = 1,
  Medium = 2,
  High = 3,
  Critical = 4
};

// Three-state gate verdict.
enum class Verdict : std::uint8_t {
  Allow = 0,  // no actionable finding
  Warn = 1,   // hardening / posture gap, non-blocking under current policy
  Deny = 2    // hijack / corruption / unauthorized binding -> reject
};

// Stable, machine-readable rule identifiers. The matching string code is
// returned by ruleCode() and embedded in JSON output.
enum class Rule : std::uint16_t {
  None = 0,

  // Structural parsing / bounds failures.
  IdentTruncated,
  MagicMismatch,
  NotElf64,
  InvalidEncoding,
  InvalidElfVersion,
  ElfHeaderInvalid,
  ProgramHeaderTableOutOfBounds,
  ProgramHeaderEntryOutOfBounds,
  SectionHeaderTableOutOfBounds,
  SectionHeaderEntryOutOfBounds,
  SectionNameTableOutOfBounds,
  DynamicTableOutOfBounds,
  DynamicEntryTruncated,
  DynamicTerminatorMissing,
  DynamicPointerOutOfBounds,
  DynstrOutOfBounds,
  DynsymOutOfBounds,
  StringOffsetOutOfBounds,

  // RPATH / RUNPATH hijack surface.
  RpathEmptySegment,
  RpathRelativePath,
  RpathWorldWritableDirectory,
  RpathParentTraversal,

  // PT_INTERP and DT_AUDIT / DT_DEPAUDIT.
  InterpreterUnsafePath,
  InterpreterNotAllowed,
  AuditModuleUnauthorized,
  AuditModuleUnsafePath,

  // Memory hardening.
  RelroSegmentMissing,
  BindNowMissing,
  RelroCoverageGap,
  PieNotEnabled,

  // Symbol versioning.
  VersymTableOutOfBounds,
  VerneedChainCorrupt,
  VersionIndexOutOfRange,
  KeySymbolUnversioned,

  // File ingestion.
  FileReadError
};

struct ProgramHeader {
  std::uint32_t type = 0;
  std::uint32_t flags = 0;
  std::uint64_t offset = 0;
  std::uint64_t vaddr = 0;
  std::uint64_t paddr = 0;
  std::uint64_t filesz = 0;
  std::uint64_t memsz = 0;
  std::uint64_t align = 0;
};

struct SectionInfo {
  std::string name;
  std::uint32_t nameOffset = 0;
  std::uint32_t type = 0;
  std::uint64_t flags = 0;
  std::uint64_t addr = 0;
  std::uint64_t offset = 0;
  std::uint64_t size = 0;
  std::uint32_t link = 0;
  std::uint32_t info = 0;
  std::uint64_t addralign = 0;
  std::uint64_t entsize = 0;
};

struct DynamicEntry {
  std::int64_t tag = 0;
  std::uint64_t value = 0;
};

struct SymbolVersionBinding {
  std::string symbol;
  std::uint16_t versym = 0;      // raw Elf64_Half from .gnu.version
  std::uint16_t versionIndex = 0; // versym & 0x7fff
  std::string versionName;        // resolved from .gnu.version_r (empty if none)
  bool bound = false;             // index >= 2 and present in Verneed table
};

// Structured extraction of the security-relevant ELF64 surface.
struct ElfInfo {
  std::uint8_t elfClass = 0;        // 2 = ELFCLASS64
  std::uint8_t encoding = 0;        // 1 = little-endian, 2 = big-endian
  std::uint16_t type = 0;           // e_type (2 EXEC, 3 DYN/PIE, ...)
  std::uint16_t machine = 0;        // e_machine (62 = x86-64, 183 = aarch64)
  std::uint32_t version = 0;
  std::uint64_t entry = 0;
  std::uint64_t phoff = 0;
  std::uint16_t phentsize = 0;
  std::uint16_t phnum = 0;
  std::uint64_t shoff = 0;
  std::uint16_t shentsize = 0;
  std::uint16_t shnum = 0;
  std::uint16_t shstrndx = 0;

  bool isPie = false;               // e_type == ET_DYN
  bool dynamicPresent = false;

  std::vector<ProgramHeader> programHeaders;
  std::vector<SectionInfo> sections;
  std::vector<DynamicEntry> dynamic;

  std::string interpreter;          // PT_INTERP path
  bool interpreterPresent = false;

  bool hasGnuRelro = false;         // PT_GNU_RELRO present
  std::uint64_t relroVaddr = 0;
  std::uint64_t relroFilesz = 0;
  std::uint64_t relroOffset = 0;

  bool hasBindNowTag = false;       // DT_BIND_NOW (24)
  bool hasFlagsBindNow = false;     // DT_FLAGS / DF_BIND_NOW (0x8)
  bool hasFlags1Now = false;       // DT_FLAGS_1 / DF_1_NOW (0x1)
  bool fullRelro = false;           // RELRO segment AND any NOW marker

  std::vector<std::string> rpath;   // raw DT_RPATH value(s), ':' separated
  std::vector<std::string> runpath; // raw DT_RUNPATH value(s)
  std::vector<std::string> needed;  // DT_NEEDED
  std::string soname;               // DT_SONAME
  std::vector<std::string> audit;   // DT_AUDIT raw value(s)
  std::vector<std::string> deaudit; // DT_DEPAUDIT raw value(s)

  std::uint64_t initArrayAddr = 0;
  std::uint64_t initArraySize = 0;
  bool hasInitArray = false;

  bool hasVersym = false;
  bool hasVerneed = false;
  std::vector<SymbolVersionBinding> criticalBindings;
};

struct Finding {
  Rule rule = Rule::None;
  Severity severity = Severity::Info;
  bool blocking = false;
  std::string code;                 // stable machine code, e.g. GSB_ELF_RPATH_RELATIVE
  std::string message;              // human-readable explanation
  std::string target;               // offending path / symbol / section
  std::uint64_t offset = 0;        // best-effort file offset
};

struct AuditOptions {
  // Set for SUID/SGID binaries or high-risk production services. Enables the
  // strict hardening profile: RELRO/PIE gaps become admission-blocking and the
  // path policy is applied with zero tolerance.
  bool privileged = false;

  // When false (default), hardening gaps (missing/partial RELRO, coverage
  // gaps, non-PIE) are reported as High/Medium alerts and yield Verdict::Warn;
  // when true they yield Verdict::Deny. `privileged` implies this.
  bool denyOnHardeningGap = false;

  // Exact PT_INTERP paths accepted without further heuristic. The built-in
  // loader-name + trusted-prefix heuristic still admits standard distro loaders
  // (glibc/musl) even when not listed here.
  std::vector<std::string> allowedInterpreters = {
      "/lib64/ld-linux-x86-64.so.2",
      "/lib/ld-linux-x86-64.so.2",
      "/usr/lib64/ld-linux-x86-64.so.2",
      "/usr/lib/ld-linux-x86-64.so.2",
      "/lib64/ld-linux-aarch64.so.1",
      "/lib/ld-linux-aarch64.so.1",
      "/usr/lib64/ld-linux-aarch64.so.1",
      "/usr/lib/ld-linux-aarch64.so.1",
      "/lib/ld-musl-x86_64.so.1",
      "/lib/ld-musl-aarch64.so.1",
      "/lib/ld-linux.so.2"};

  // Explicit allow-list for DT_AUDIT / DT_DEPAUDIT modules. Empty (default)
  // means zero-trust: every audit module is unauthorized.
  std::vector<std::string> allowedAuditModules;

  // Security-critical imported symbols that must carry a real version binding.
  std::vector<std::string> criticalSymbols = {
      "EVP_DigestVerify", "getpwnam", "pam_authenticate"};

  // Globally writable / untrusted directory prefixes forbidden in
  // DT_RPATH / DT_RUNPATH and interpreter / audit paths.
  std::vector<std::string> worldWritableDirs = {
      "/tmp", "/var/tmp", "/dev/shm"};
};

struct AuditReport {
  bool parseOk = false;
  std::string parseError;
  ElfInfo elf;
  std::vector<Finding> findings;
  Verdict verdict = Verdict::Allow;

  bool has(Rule rule) const;
  const Finding* find(Rule rule) const;
  std::size_t count(Severity severity) const;

  bool allowed() const { return verdict == Verdict::Allow; }
  bool warned() const { return verdict == Verdict::Warn; }
  bool denied() const { return verdict == Verdict::Deny; }

  // One-line human summary, e.g. "DENY: 3 finding(s)".
  std::string summary() const;
};

// Audit an ELF64 image held in memory. Never throws for malformed input;
// structural failure is reported via parseOk == false and Verdict::Deny.
AuditReport auditBytes(const std::uint8_t* data, std::size_t size,
                       const AuditOptions& options = AuditOptions{});

// Read and audit an ELF64 file from disk. A read/IO failure produces a
// report with parseOk == false and Rule::FileReadError.
AuditReport auditFile(const std::string& path,
                      const AuditOptions& options = AuditOptions{});

// Machine-readable JSON rendering of a report (no external JSON dependency).
std::string toJson(const AuditReport& report);

const char* severityName(Severity severity);
const char* verdictName(Verdict verdict);
const char* ruleCode(Rule rule);

}  // namespace gsb::elfaudit

#endif  // GSB_ELF_AUDIT_HPP
