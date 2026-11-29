#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace usns_audit {

inline constexpr std::uint32_t MAX_MAP_ENTRIES = 340;
inline constexpr std::uint32_t INVALID_UID = 0xFFFFFFFFu;
inline constexpr std::uint32_t INVALID_GID = 0xFFFFFFFFu;
inline constexpr unsigned MAX_NS_DEPTH = 32;

enum class IdKind { Uid, Gid };

enum class SetgroupsMode {
  Unspecified,
  Deny,
  Allow,
};

struct MapEntry {
  std::uint32_t inside_id = 0;
  std::uint32_t outside_id = 0;
  std::uint32_t length = 0;
};

struct IdInterval {
  std::uint64_t start = 0;
  std::uint64_t length = 0;

  std::uint64_t end_exclusive() const noexcept { return start + length; }
};

enum class AuditCode {
  Ok,
  SyntaxError,
  EmptyMap,
  TooManyEntries,
  ZeroLength,
  InsideWrapAround,
  OutsideWrapAround,
  InvalidIdCovered,
  InsideOverlap,
  OutsideOverlap,
  DuplicateNamespaceId,
  NoRoot,
  MultipleRoots,
  DanglingParent,
  ParentCycle,
  DepthExceeded,
  ParentCoverageViolation,
  SetgroupsRequired,
  UnprivilegedGidRestriction,
  ProtectedHostIdLeak,
  TenantPoolViolation,
  CrossTenantOverlap,
};

const char* audit_code_name(AuditCode code) noexcept;

struct AuditIssue {
  AuditCode code = AuditCode::Ok;
  std::string namespace_id;
  IdKind id_kind = IdKind::Uid;
  std::string detail;
  std::uint64_t interval_start = 0;
  std::uint64_t interval_length = 0;
  std::string tenant_a;
  std::string tenant_b;
};

struct AuditResult {
  std::vector<AuditIssue> issues;

  bool ok() const noexcept { return issues.empty(); }
  bool has_code(AuditCode code) const noexcept;
};

struct NamespaceConfig {
  std::string id;
  std::string parent_id;
  bool is_root = false;
  bool has_cap_setgid = true;
  SetgroupsMode setgroups = SetgroupsMode::Unspecified;
  std::uint32_t creator_egid = 0;

  std::optional<std::vector<MapEntry>> uid_map;
  std::optional<std::vector<MapEntry>> gid_map;

  std::string tenant_group;
};

struct IdRange {
  std::uint64_t start = 0;
  std::uint64_t length = 0;

  std::uint64_t end_exclusive() const noexcept { return start + length; }
};

struct TenantPool {
  std::string tenant_group;
  std::vector<IdRange> uid_ranges;
  std::vector<IdRange> gid_ranges;
};

struct SecurityPolicy {
  std::vector<IdRange> protected_uid_ranges;
  std::vector<IdRange> protected_gid_ranges;
  std::vector<TenantPool> tenant_pools;
};

}  // namespace usns_audit
