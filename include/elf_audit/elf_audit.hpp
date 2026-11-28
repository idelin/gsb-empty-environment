#ifndef ELF_AUDIT_ELF_AUDIT_HPP
#define ELF_AUDIT_ELF_AUDIT_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace elf_audit {

enum class ErrorCode : std::uint32_t {
  kFileTooSmall = 1,
  kBadElfMagic,
  kUnsupportedElfClass,
  kUnsupportedElfEncoding,
  kUnsupportedElfVersion,
  kUnsupportedElfType,
  kTruncatedProgramHeaderTable,
  kBadProgramHeader,
  kNoLoadSegments,
  kLoadSegmentOutOfBounds,
  kLoadSegmentOverlap,
  kNoDynamicSegment,
  kDuplicateDynamicSegment,
  kBadDynamicSegment,
  kUnterminatedDynamicSegment,
  kDuplicateDynamicTag,
  kMissingDynamicTag,
  kBadSymbolEntrySize,
  kUnmappedAddress,
  kTableNotReadOnly,
  kSymbolCountUnavailable,
  kSymbolCountMismatch,
  kBadSectionHeaderTable,
  kBadSymbolTable,
  kStringOutOfBounds,
  kStringNotTerminated,
  kBadSysvHashTable,
  kSysvChainOutOfBounds,
  kSysvChainCycle,
  kSysvHashMismatch,
  kBadGnuHashHeader,
  kBadBloomSize,
  kBadBloomShift,
  kBadGnuBucket,
  kBadGnuBucketOrder,
  kBadGnuChain,
  kBloomMismatch,
  kGnuHashMismatch,
  kGnuCoverage,
  kHiddenExportBeforeSymoffset,
  kHashViewMismatch,
  kBadVersionSymbolTable
};

[[nodiscard]] const char* error_code_name(ErrorCode code) noexcept;

struct Diagnostic {
  ErrorCode code{ErrorCode::kFileTooSmall};
  std::uint64_t offset{0};
  std::string message;
};

struct AuditOptions {
  bool require_gnu_hash{true};
  bool require_sysv_hash{false};
  bool require_authoritative_symbol_count{true};
};

struct AuditReport {
  bool ok{false};
  std::vector<Diagnostic> diagnostics;
  std::uint64_t symbol_count{0};
  std::uint32_t gnu_symoffset{0};
  std::uint32_t gnu_bucket_count{0};
  std::uint32_t sysv_bucket_count{0};
  bool has_sysv_hash{false};
  bool has_versym{false};
  bool symbol_count_inferred{false};
  std::vector<std::string> gnu_lookup_exports;
  std::vector<std::string> sysv_lookup_exports;

  [[nodiscard]] bool has_error(ErrorCode code) const noexcept {
    for (const Diagnostic& diagnostic : diagnostics) {
      if (diagnostic.code == code) {
        return true;
      }
    }
    return false;
  }
};

// Audits an in-memory ELF64 little-endian image. The data is borrowed only for
// the duration of the call; all strings in the report are copied.
[[nodiscard]] AuditReport audit_elf64(const std::uint8_t* data,
                                      std::size_t size,
                                      const AuditOptions& options = {});

[[nodiscard]] inline AuditReport audit_elf64(
    const std::vector<std::uint8_t>& image,
    const AuditOptions& options = {}) {
  return audit_elf64(image.data(), image.size(), options);
}

}  // namespace elf_audit

#endif  // ELF_AUDIT_ELF_AUDIT_HPP
