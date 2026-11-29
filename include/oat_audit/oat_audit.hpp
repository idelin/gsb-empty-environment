#ifndef OAT_AUDIT_OAT_AUDIT_HPP_
#define OAT_AUDIT_OAT_AUDIT_HPP_

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace oat_audit {

// Stable categories for callers that need to make policy decisions. New
// categories may be added at the end, so callers should retain a default path.
enum class ErrorCode {
  kInvalidElfHeader,
  kInvalidElfLayout,
  kMissingElfSymbol,
  kInvalidElfSymbol,
  kInvalidSectionPermissions,
  kInvalidSymbolOrder,
  kInvalidOatHeader,
  kUnsupportedOatVersion,
  kOatChecksumMismatch,
  kInvalidInstructionSet,
  kInvalidDexFileCount,
  kInvalidOatDexFilesOffset,
  kInvalidExecutableOffset,
  kInvalidKeyValueStore,
  kDuplicateKey,
  kRejectedCompilerFilter,
  kInvalidDexLocation,
  kInvalidDexRange,
  kOverlappingDexFiles,
  kInvalidDexHeader,
  kDexAdler32Mismatch,
  kDexSha1Mismatch,
  kInvalidClassOffsets,
  kInvalidClassStatus,
  kInvalidClassType,
  kInvalidClassBitmap,
  kInvalidCodeOffset,
  kInvalidCodeAlignment,
  kClassRangeOverlap,
  kIoError,
};

const char* ErrorCodeName(ErrorCode code) noexcept;

struct AuditIssue {
  ErrorCode code;
  std::uint64_t file_offset;
  std::string detail;
};

struct AuditPolicy {
  // OAT compiler filters that may assert a verified/initialized class. The
  // secure default deliberately excludes assume-verified and profile variants.
  std::vector<std::string> allowed_compiler_filters{"verify", "speed"};
  // Reject classes whose status is earlier than kVerified. This prevents a
  // crafted OAT from claiming verified execution without the runtime check.
  bool require_verified_classes = true;
  // Keep hashes enabled by default. Disabling them is useful only when an
  // embedding caller has already authenticated the complete byte buffer.
  bool validate_dex_hashes = true;
};

struct AuditReport {
  std::vector<AuditIssue> issues;

  // Populated as far as parsing progressed. Declared values come from the OAT
  // header; checked values count records actually traversed.
  std::uint32_t declared_dex_file_count = 0;
  std::uint32_t checked_dex_files = 0;
  std::uint32_t checked_oat_classes = 0;
  std::uint32_t checked_compiled_methods = 0;

  [[nodiscard]] bool ok() const noexcept { return issues.empty(); }
  explicit operator bool() const noexcept { return ok(); }
};

// Computes the RFC 1950 Adler-32 value. The implementation is deliberately
// local so the library has no OpenSSL/zlib dependency.
[[nodiscard]] std::uint32_t Adler32(const std::uint8_t* data,
                                    std::size_t size) noexcept;

struct Sha1Digest {
  std::array<std::uint8_t, 20> bytes{};

  [[nodiscard]] std::string Hex() const;
};

[[nodiscard]] Sha1Digest Sha1(const std::uint8_t* data,
                              std::size_t size) noexcept;

// Audits an in-memory ELF64 little-endian .oat/.odex image. The input is not
// retained. All offsets in AuditIssue are relative to the supplied buffer.
[[nodiscard]] AuditReport AuditOat(
    const std::uint8_t* data, std::size_t size,
    const AuditPolicy& policy = AuditPolicy{});

[[nodiscard]] AuditReport AuditOat(
    const std::vector<std::uint8_t>& image,
    const AuditPolicy& policy = AuditPolicy{});

// Convenience wrapper for embedding callers. It reads the file before invoking
// the same byte-oriented audit path.
[[nodiscard]] AuditReport AuditOatFile(
    const std::string& path, const AuditPolicy& policy = AuditPolicy{});

}  // namespace oat_audit

#endif  // OAT_AUDIT_OAT_AUDIT_HPP_
