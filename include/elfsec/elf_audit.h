// SPDX-License-Identifier: MIT
//
// elfsec - static security auditor for ELF64 shared objects and PIE
// executables. The library performs three gate checks before an object is
// allowed to load:
//
//   1. ELF64 program-header / PT_DYNAMIC parsing with strict 64-bit
//      overflow-safe bounds validation and an exact VA -> file-offset map.
//   2. DT_RELR compact relative-relocation bitmap decoding, rejecting
//      leaderless bitmaps, 64-bit wraparound, targets landing in non-writable
//      or executable segments and duplicate relocation targets.
//   3. DT_RPATH / DT_RUNPATH hijack-path auditing and PT_GNU_RELRO
//      coverage-gap auditing for .dynamic, .init_array, .fini_array and (in
//      Full RELRO mode) .got / .got.plt.
//
// The implementation has no third-party dependencies and is safe to embed in
// a loader-side supply chain gate.

#ifndef ELFSEC_ELF_AUDIT_H
#define ELFSEC_ELF_AUDIT_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace elfsec {

// Severity of an audit finding.
enum class Severity {
  kWarning,
  kError,
};

// Stable machine-readable finding codes.
enum class FindingCode {
  // Structural / bounds failures.
  kElfTruncated,
  kElfBadMagic,
  kElfBadClass,
  kElfBadData,
  kElfBadVersion,
  kElfBadHeader,
  kElfProgramHeadersOutOfRange,
  kElfSegmentOverflow,
  kElfSegmentOutOfRange,
  kElfDynamicMissing,
  kElfDynamicOverflow,
  kElfDynamicTruncated,
  kElfStrtabMissing,
  kElfStrtabUnmapped,
  kElfStrtabOverflow,
  kElfStringUnterminated,
  kElfRegionUnmapped,
  kFileOpenFailed,

  // DT_RELR failures.
  kRelrMissingCompanion,
  kRelrEntrySize,
  kRelrSizeAlignment,
  kRelrTableUnmapped,
  kRelrLeaderBitmap,
  kRelrUnalignedBase,
  kRelrWrap,
  kRelrTargetNonWritable,
  kRelrTargetExecutable,
  kRelrDuplicateTarget,

  // DT_RPATH / DT_RUNPATH failures.
  kPathEmpty,
  kPathRelative,
  kPathParentTraversal,
  kPathTempDirectory,
  kRpathPresent,

  // PT_GNU_RELRO coverage failures.
  kRelroMissing,
  kRelroGapDynamic,
  kRelroGapInitArray,
  kRelroGapFiniArray,
  kRelroGapGot,
  kRelroGapGotPlt,
};

// A single audit finding. All virtual addresses / file offsets are absolute
// (un-relocated, as encoded in the object) and byte sizes. When a field is
// not meaningful for a code it is left zero / empty.
struct Finding {
  FindingCode code;
  Severity severity;
  std::string message;
  uint64_t va = 0;
  uint64_t file_offset = 0;
  uint64_t size = 0;
};

struct AuditOptions {
  // When true, mere presence of DT_RPATH is rejected (error) instead of being
  // reported as a warning. DT_RUNPATH is always preferred over DT_RPATH.
  bool disallow_rpath = false;
};

struct AuditReport {
  // True when no error-severity finding was produced.
  bool ok = true;
  bool has_error = false;
  bool has_warning = false;
  bool full_relro = false;
  std::vector<Finding> findings;

  // Convenience accessor: returns the first finding with the given code.
  const Finding* find(FindingCode code) const;
};

// Audit an in-memory ELF image. Never throws on malformed input.
AuditReport audit_elf(const uint8_t* data, std::size_t size,
                      const AuditOptions& options = {});

// Audit a file on disk. Reads the whole file into memory and delegates to
// audit_elf(). A read/open failure yields a kFileOpenFailed error.
AuditReport audit_file(const std::string& path,
                       const AuditOptions& options = {});

}  // namespace elfsec

#endif  // ELFSEC_ELF_AUDIT_H
