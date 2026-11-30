#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "mountguard/mount_tree.hpp"
#include "mountguard/path.hpp"
#include "mountguard/types.hpp"

namespace mountguard {

struct NamespaceSpec {
  std::string id;
  bool is_host{false};
  std::vector<MountEntry> mounts;
  std::vector<std::string> masked_paths;
};

struct AuditOptions {
  PathNormalizerOptions paths;
  std::vector<std::string> sensitive_paths{"/proc/sysrq-trigger",
                                           "/proc/kcore", "/proc/keys", "/sys"};
  bool flag_cross_namespace_peer_groups{true};
  bool flag_host_to_tenant_propagation{true};
  bool audit_sensitive_paths{true};
  bool require_read_only_remount{true};
  bool require_pivot_root_detach{true};
  std::size_t max_propagation_events{1024};
};

enum class OperationKind {
  kMount,
  kBind,
  kRemount,
  kUnmount,
  kMove,
  kSetPropagation,
  kPivotRoot,
};

enum class Propagation {
  kUnchanged,
  kPrivate,
  kShared,
  kSlave,
  kUnbindable,
};

struct MountOperation {
  OperationKind kind{OperationKind::kMount};
  std::string namespace_id;
  std::string target;
  std::string source;
  std::string source_namespace;
  std::string filesystem;
  std::string root{"/"};
  std::uint64_t flags{mount_flags::kNone};
  Propagation propagation{Propagation::kUnchanged};
  bool recursive{false};
  bool detach{false};
};

enum class PropagationReason {
  kPeerGroup,
  kSlave,
};

struct PropagationEvent {
  std::string from_namespace_id;
  std::string to_namespace_id;
  std::string from_path;
  std::string to_path;
  PropagationReason reason{PropagationReason::kPeerGroup};
};

struct OperationResult {
  bool accepted{false};
  std::string error;
  std::vector<PropagationEvent> propagated;
  std::vector<Finding> findings;
};

struct AuditReport {
  std::vector<Finding> findings;

  bool clean() const noexcept { return findings.empty(); }
  bool has_errors() const noexcept;
};

struct MountState {
  MountId mount_id{kNoMount};
  MountId parent_id{kNoMount};
  PeerGroupId peer_group_id{kNoPeerGroup};
  PeerGroupId master_id{kNoPeerGroup};
  std::string namespace_id;
  std::string mount_point;
  std::string root;
  std::string filesystem;
  std::uint64_t flags{mount_flags::kNone};
  bool visible{false};
  bool pending_read_only_remount{false};
};

class AuditEngine {
 public:
  explicit AuditEngine(std::vector<NamespaceSpec> namespaces,
                       AuditOptions options = {});
  ~AuditEngine();

  AuditEngine(AuditEngine&& other) noexcept;
  AuditEngine& operator=(AuditEngine&& other) noexcept;
  AuditEngine(const AuditEngine&) = delete;
  AuditEngine& operator=(const AuditEngine&) = delete;

  bool valid() const noexcept;
  const std::vector<Diagnostic>& diagnostics() const noexcept;

  OperationResult apply(const MountOperation& operation);
  AuditReport audit() const;

  std::vector<MountState> mounts(const std::string& namespace_id) const;
  bool has_namespace(const std::string& namespace_id) const;

 private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace mountguard
