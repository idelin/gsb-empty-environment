#ifndef MACHO_AUDIT_MACHO_AUDIT_H
#define MACHO_AUDIT_MACHO_AUDIT_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace macho_audit {

// Mach-O CPU types supported by the auditor (see <mach/machine.h>).
constexpr uint32_t CPU_ARCH_ABI64 = 0x01000000u;
constexpr uint32_t CPU_TYPE_X86_64 = 0x01000007u;
constexpr uint32_t CPU_TYPE_ARM64 = 0x0100000cu;

// Severity of an audit finding. Errors invalidate the binary for admission;
// warnings allow admission but must be recorded by the security pipeline.
enum class Severity {
  Error,
  Warning,
};

// A single cross-consistency finding. `code` is a stable machine-readable
// identifier, `message` is a human readable explanation and `location`
// carries the offending virtual address / file offset when available.
struct Finding {
  Severity severity{Severity::Error};
  std::string code;
  std::string message;
  uint64_t location{0};
};

// Tunable audit policy. Defaults follow the Mach-O specification and the
// strict security-admission posture described in the engine requirements.
struct Options {
  // Reject ULEB128 encodings that use more than 10 bytes or non-minimal
  // (overlong) representations.
  bool strict_uleb128 = true;
  // Require LC_MAIN entryoff to resolve to a declared function boundary.
  bool entry_must_be_function_start = true;
  // Scan executable sections for suspicious uncovered non-padding bytes.
  bool detect_hidden_gaps = true;
  // Minimum run length of uncovered, non-padding bytes that is reported as
  // a hidden code cave / shadow function.
  uint32_t hidden_gap_threshold = 16;
};

// Parsed representation of a Mach-O segment_64 command.
struct SegmentInfo {
  std::string name;
  uint64_t vmaddr{0};
  uint64_t vmsize{0};
  uint64_t fileoff{0};
  uint64_t filesize{0};
  uint32_t maxprot{0};
  uint32_t initprot{0};
};

// Parsed representation of a section_64 inside a segment.
struct SectionInfo {
  std::string segment_name;
  std::string name;
  uint64_t addr{0};
  uint64_t size{0};
  uint32_t offset{0};
  uint32_t flags{0};
  bool executable{false};
};

// A data_in_code_entry (8 bytes on disk).
struct DataInCodeEntry {
  uint32_t offset{0};
  uint16_t length{0};
  uint16_t kind{0};
};

// Full audit report. `ok()` is true only when no error-severity finding was
// raised; warnings (for example an encrypted, not-yet-decrypted binary) do
// not by themselves fail admission.
struct Report {
  uint32_t cpu_type{0};
  uint32_t file_type{0};
  std::vector<SegmentInfo> segments;
  std::vector<SectionInfo> sections;
  std::vector<SectionInfo> executable_sections;
  std::vector<uint64_t> function_starts;
  std::vector<DataInCodeEntry> data_in_code;
  bool has_main{false};
  uint64_t entry_vmaddr{0};
  bool has_encryption{false};
  uint32_t cryptid{0};
  std::vector<Finding> findings;

  bool ok() const;
  bool has_error() const;
  bool has_code(std::string_view code) const;
  const Finding* find(std::string_view code) const;
  std::vector<const Finding*> findings_with_code(std::string_view code) const;
};

// Audit a 64-bit Mach-O image held in memory. Never throws on malformed
// input; structural problems are reported as findings.
Report audit(const uint8_t* data, std::size_t size, const Options& options = {});

// Convenience overload for std::vector buffers.
Report audit(const std::vector<uint8_t>& data, const Options& options = {});

// Load a file from disk and audit it. A read failure is reported as an
// IO_ERROR finding on an otherwise empty report.
Report audit_file(const std::string& path, const Options& options = {});

} // namespace macho_audit

#endif // MACHO_AUDIT_MACHO_AUDIT_H
