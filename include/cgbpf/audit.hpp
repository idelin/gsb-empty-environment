// SPDX-License-Identifier: MIT
//
// cgbpf::Auditor — static, dependency-free verification of Cgroup v2 BPF
// program attachment chains for multi-tenant container hierarchies.
//
// The auditor models the Linux kernel cgroup BPF semantics implemented in
// kernel/bpf/cgroup.c (attachment flag compatibility, compute_effective_progs
// inheritance, BPF_CGROUP_MAX_PROGS cap and the AND-style multi-program run
// model) without ever touching a live kernel.

#ifndef CGBPF_AUDIT_HPP
#define CGBPF_AUDIT_HPP

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace cgbpf {

// Attachment flags mirrored verbatim from include/uapi/linux/bpf.h.
constexpr uint32_t BPF_F_ALLOW_NONE = 0x00U;
constexpr uint32_t BPF_F_ALLOW_OVERRIDE = 0x01U;
constexpr uint32_t BPF_F_ALLOW_MULTI = 0x02U;

// Kernel hard cap from include/linux/bpf-cgroup.h.
constexpr uint32_t BPF_CGROUP_MAX_PROGS = 64U;

// Default maximum permitted hierarchy depth (edges from the single root).
constexpr uint32_t DEFAULT_MAX_DEPTH = 64U;

// Device permission bits used by BPF_CGROUP_DEVICE programs (BPF_DEVM_*).
constexpr uint32_t DEV_PERM_READ = 0x01U;
constexpr uint32_t DEV_PERM_WRITE = 0x02U;
constexpr uint32_t DEV_PERM_MKNOD = 0x04U;

// The three cgroup attach points covered by this auditor.
enum class AttachType : std::uint8_t {
  INET_INGRESS = 0,
  INET_EGRESS = 1,
  DEVICE = 2
};

constexpr std::size_t kAttachTypeCount = 3U;

// Tenant isolation role marker carried by every cgroup node. Privileged
// nodes (host / infrastructure layers) never participate in leaf audits.
enum class NodeRole : std::uint8_t {
  HOST_ROOT = 0,
  TENANT_PARENT = 1,
  CONTAINER_LEAF = 2
};

// Stable identifiers for every violation class understood by the auditor.
enum class AuditCode : std::uint16_t {
  OK = 0,
  EMPTY_TREE,
  DUPLICATE_CGROUP_ID,
  ORPHAN_NODE,
  MULTIPLE_ROOTS,
  CYCLE_DETECTED,
  TREE_DEPTH_EXCEEDED,
  INVALID_FLAG_COMBINATION,
  NONE_MODE_MULTIPLE_PROGS,
  DUPLICATE_PROG_ID,
  ANCESTOR_NONE_CONFLICT,
  INCOMPATIBLE_DESCENDANT_FLAG,
  EFFECTIVE_PROG_LIMIT_EXCEEDED,
  MANDATORY_PROG_OVERRIDDEN,
  DEVICE_CGROUP_ESCAPE,
  NET_POLICY_BYPASS,
  INVALID_RULE_FORMAT,
  MISSING_PROGRAM_RULES
};

enum class DeviceType : std::uint8_t { CHAR = 0, BLOCK = 1 };

// A single BPF_CGROUP_DEVICE allow/deny rule. A wildcarded major/minor
// (kAnyDeviceNumber) matches any value. Rules are evaluated first-match in
// declared order, mirroring BPF_PROG_TYPE_CGROUP_DEVICE programs.
constexpr std::int32_t kAnyDeviceNumber = -1;

struct DeviceRule {
  DeviceType type = DeviceType::CHAR;
  std::int32_t major = kAnyDeviceNumber;
  std::int32_t minor = kAnyDeviceNumber;
  // Bitmask of DEV_PERM_* bits this rule applies to; any overlapping bit
  // is considered a match for the requested access.
  std::uint32_t access_mask = 0U;
  bool allow = false;
};

// Static summary of one BPF_CGROUP_DEVICE program.
struct DeviceProgramRules {
  std::uint32_t prog_id = 0U;
  std::vector<DeviceRule> rules;
  // Return value when no explicit rule matches: true == allow (1).
  bool default_allow = false;
};

// A single first-match INET ingress/egress rule. kAnyPort (-1) matches
// every transport port; the CIDR is supplied in dotted-quad/prefix text.
constexpr std::int32_t kAnyPort = -1;

struct NetRule {
  std::string cidr;  // e.g. "169.254.169.254/32"
  std::int32_t port = kAnyPort;
  bool allow = false;
};

// Static summary of one BPF_CGROUP_INET_INGRESS/EGRESS program.
struct NetProgramRules {
  std::uint32_t prog_id = 0U;
  std::vector<NetRule> rules;
  bool default_allow = false;
};

// One program attached to a cgroup attach point.
struct AttachedProg {
  std::uint32_t prog_id = 0U;
  std::uint32_t attach_flags = BPF_F_ALLOW_NONE;
};

// All programs attached to a single node for one attach type. An empty
// `programs` vector means nothing is attached at this node (flags ignored).
struct MountPoint {
  std::uint32_t attach_flags = BPF_F_ALLOW_NONE;
  std::vector<AttachedProg> programs;
};

// A Cgroup v2 hierarchy node. The root uses parent_id == cgroup_id.
struct CgroupNode {
  std::uint32_t cgroup_id = 0U;
  std::uint32_t parent_id = 0U;
  std::string path;
  NodeRole role = NodeRole::CONTAINER_LEAF;
  bool privileged = false;
  std::array<MountPoint, kAttachTypeCount> mount_points{};
};

// A host device that unprivileged containers must never be able to access.
struct SensitiveDevice {
  DeviceType type = DeviceType::CHAR;
  std::int32_t major = kAnyDeviceNumber;
  std::int32_t minor = kAnyDeviceNumber;
  std::uint32_t access_mask = DEV_PERM_READ | DEV_PERM_WRITE | DEV_PERM_MKNOD;
};

// A network destination that every unprivileged container leaf must block.
struct SensitiveDestination {
  std::string cidr;
  std::int32_t port = kAnyPort;
};

// Caller-supplied security baseline and policy summary inputs.
struct AuditConfig {
  // Mandatory host programs that must remain effective at every
  // unprivileged leaf, regardless of descendant attachment flags.
  std::vector<std::uint32_t> mandatory_prog_ids;
  std::vector<SensitiveDevice> sensitive_devices;
  std::vector<SensitiveDestination> sensitive_destinations;
  std::vector<DeviceProgramRules> device_programs;
  std::vector<NetProgramRules> net_programs;
  std::uint32_t max_depth = DEFAULT_MAX_DEPTH;
};

// One concrete violation located during an audit.
struct AuditFinding {
  AuditCode code = AuditCode::OK;
  std::uint32_t cgroup_id = 0U;
  AttachType attach_type = AttachType::DEVICE;
  std::uint32_t prog_id = 0U;
  std::string detail;
};

struct AuditResult {
  bool ok() const { return findings.empty(); }
  std::vector<AuditFinding> findings;
  // Fully resolved effective execution sequences per node and attach type,
  // in kernel inheritance order (root programs first, deepest last).
  std::vector<std::array<std::vector<std::uint32_t>, kAttachTypeCount>>
      effective;
  // cgroup_id indexed identically to AuditResult::effective / input order.
  std::vector<std::uint32_t> effective_node_ids;
};

class Auditor {
 public:
  Auditor() = default;

  // Runs every verification phase. Never throws on malformed input; all
  // problems are reported as AuditFinding entries. The returned result also
  // carries the computed effective chains for successful trees.
  AuditResult audit(const std::vector<CgroupNode>& nodes,
                    const AuditConfig& config) const;

  static const char* code_name(AuditCode code) noexcept;

 private:
  struct Topology;
};

}  // namespace cgbpf

#endif  // CGBPF_AUDIT_HPP
