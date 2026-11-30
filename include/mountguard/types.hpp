#pragma once

#include <cstdint>
#include <string>

namespace mountguard {

using MountId = std::uint64_t;
using PeerGroupId = std::uint64_t;

inline constexpr MountId kNoMount = 0;
inline constexpr PeerGroupId kNoPeerGroup = 0;

namespace mount_flags {

inline constexpr std::uint64_t kNone = 0;

inline constexpr std::uint64_t kReadOnly = 1ULL << 0;
inline constexpr std::uint64_t kNosuid = 1ULL << 1;
inline constexpr std::uint64_t kNodev = 1ULL << 2;
inline constexpr std::uint64_t kNoexec = 1ULL << 3;
inline constexpr std::uint64_t kRemount = 1ULL << 5;
inline constexpr std::uint64_t kBind = 1ULL << 12;
inline constexpr std::uint64_t kMove = 1ULL << 13;
inline constexpr std::uint64_t kRecursive = 1ULL << 14;
inline constexpr std::uint64_t kUnbindable = 1ULL << 17;
inline constexpr std::uint64_t kPrivate = 1ULL << 18;
inline constexpr std::uint64_t kSlave = 1ULL << 19;
inline constexpr std::uint64_t kShared = 1ULL << 20;

inline constexpr std::uint64_t kPropagationMask =
    kUnbindable | kPrivate | kSlave | kShared;

inline constexpr std::uint64_t kDataAccessMask =
    kReadOnly | kNosuid | kNodev | kNoexec;

inline constexpr std::uint64_t kOperationMask =
    kRemount | kBind | kMove | kRecursive;

inline constexpr bool has(std::uint64_t value, std::uint64_t mask) noexcept {
  return (value & mask) != 0;
}

inline constexpr bool is_read_only(std::uint64_t value) noexcept {
  return has(value, kReadOnly);
}

}  // namespace mount_flags

enum class Severity {
  kInfo,
  kWarning,
  kHigh,
  kCritical,
};

const char* to_string(Severity severity) noexcept;

enum class DiagnosticCode {
  kEmptySnapshot,
  kDuplicateMountId,
  kInvalidMountId,
  kMissingParent,
  kMountPointOutsideParent,
  kMountCycle,
  kMissingRoot,
  kMultipleRoots,
  kOrphanMount,
  kInvalidMountPoint,
  kInvalidRootPath,
  kInvalidNamespace,
  kDuplicateNamespace,
  kInvalidMaskedPath,
};

const char* to_string(DiagnosticCode code) noexcept;

struct Diagnostic {
  Severity severity{Severity::kHigh};
  DiagnosticCode code{DiagnosticCode::kInvalidMountPoint};
  std::string namespace_id;
  MountId mount_id{kNoMount};
  std::string path;
  std::string message;
};

enum class FindingCode {
  kOperationRejected,
  kUnbindableBindDenied,
  kSharedPeerLeak,
  kCrossTenantLeak,
  kHostToTenantPropagation,
  kSharedPeerGroupAcrossNamespaces,
  kPeerGroupRootMismatch,
  kDanglingMaster,
  kPropagationCycle,
  kPropagationLimitExceeded,
  kReadOnlyBindMissingRemount,
  kRemountMissingFlag,
  kSensitivePathExposed,
  kSensitivePathUnmasked,
  kMaskNotEffective,
  kMaskShadowed,
  kMaskBypassedBySubpath,
  kPivotOldRootNotDetached,
};

const char* to_string(FindingCode code) noexcept;

struct Finding {
  Severity severity{Severity::kHigh};
  FindingCode code{FindingCode::kOperationRejected};
  std::string namespace_id;
  std::string related_namespace_id;
  std::string path;
  std::string detail;
};

inline bool is_error(Severity severity) noexcept {
  return severity == Severity::kHigh || severity == Severity::kCritical;
}

}  // namespace mountguard
