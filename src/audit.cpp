#include "mountguard/audit.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <functional>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace mountguard {
namespace {

constexpr std::size_t kNotFound = std::numeric_limits<std::size_t>::max();

struct RuntimeMount {
  MountId mount_id{kNoMount};
  MountId parent_id{kNoMount};
  PeerGroupId peer_group_id{kNoPeerGroup};
  PeerGroupId master_id{kNoPeerGroup};
  std::string mount_point;
  std::string root{"/"};
  std::string filesystem;
  std::uint64_t flags{mount_flags::kNone};
  bool alive{true};
  bool reachable{true};
  bool pending_read_only_remount{false};
  std::uint64_t order{0};
};

struct NamespaceRuntime {
  std::string id;
  bool is_host{false};
  std::vector<RuntimeMount> mounts;
  MountId root_id{kNoMount};
  MountId next_mount_id{1};
  std::vector<std::string> masked_paths;
};

struct PivotRecord {
  std::size_t namespace_index{kNotFound};
  MountId old_root_id{kNoMount};
  std::string old_root_path;
  bool detached{false};
};

struct MountTemplate {
  std::string root{"/"};
  std::string filesystem{"none"};
  std::uint64_t flags{mount_flags::kNone};
  PeerGroupId peer_group_id{kNoPeerGroup};
  PeerGroupId master_id{kNoPeerGroup};
  bool pending_read_only_remount{false};
};

struct PropagationTarget {
  std::size_t namespace_index{kNotFound};
  MountId anchor_mount_id{kNoMount};
  std::string path;
  PropagationReason reason{PropagationReason::kPeerGroup};
};

struct PropagationPlan {
  std::vector<PropagationTarget> targets;
  bool limit_exceeded{false};
};

bool is_live(const RuntimeMount& mount) {
  return mount.alive && mount.reachable;
}

std::string lower_ascii(std::string value) {
  for (char& character : value) {
    const unsigned char byte = static_cast<unsigned char>(character);
    character = static_cast<char>(std::tolower(byte));
  }
  return value;
}

std::string trim_leading_slashes(const std::string& value) {
  std::size_t begin = 0U;
  while (begin < value.size() && value[begin] == '/') {
    ++begin;
  }
  return value.substr(begin);
}

Finding make_finding(Severity severity, FindingCode code,
                     const std::string& namespace_id,
                     const std::string& path, const std::string& detail,
                     const std::string& related_namespace_id = {}) {
  Finding finding;
  finding.severity = severity;
  finding.code = code;
  finding.namespace_id = namespace_id;
  finding.related_namespace_id = related_namespace_id;
  finding.path = path;
  finding.detail = detail;
  return finding;
}

std::string finding_key(const Finding& finding) {
  std::string key = to_string(finding.code);
  key.push_back('\n');
  key.append(finding.namespace_id);
  key.push_back('\n');
  key.append(finding.related_namespace_id);
  key.push_back('\n');
  key.append(finding.path);
  key.push_back('\n');
  key.append(finding.detail);
  return key;
}

PathNormalizerOptions root_path_options(PathNormalizerOptions options) {
  options.cwd = "/";
  return options;
}

Propagation propagation_from_flags(std::uint64_t flags) {
  if (mount_flags::has(flags, mount_flags::kUnbindable)) {
    return Propagation::kUnbindable;
  }
  if (mount_flags::has(flags, mount_flags::kPrivate)) {
    return Propagation::kPrivate;
  }
  if (mount_flags::has(flags, mount_flags::kSlave)) {
    return Propagation::kSlave;
  }
  if (mount_flags::has(flags, mount_flags::kShared)) {
    return Propagation::kShared;
  }
  return Propagation::kUnchanged;
}

}  // namespace

bool AuditReport::has_errors() const noexcept {
  return std::any_of(findings.begin(), findings.end(),
                     [](const Finding& finding) {
                       return is_error(finding.severity);
                     });
}

class AuditEngine::Impl {
 public:
  Impl(std::vector<NamespaceSpec> namespaces, AuditOptions options)
      : options_(std::move(options)),
        normalizer_(options_.paths),
        root_normalizer_(root_path_options(options_.paths)) {
    normalize_sensitive_paths();
    load_namespaces(std::move(namespaces));
    valid_ = !has_errors(diagnostics_);
  }

  bool valid() const noexcept { return valid_; }

  const std::vector<Diagnostic>& diagnostics() const noexcept {
    return diagnostics_;
  }

  bool has_namespace(const std::string& namespace_id) const {
    return namespace_index_.find(namespace_id) != namespace_index_.end();
  }

  OperationResult apply(const MountOperation& operation) {
    const std::size_t findings_begin = findings_.size();
    OperationResult result;

    if (!valid_) {
      reject(result, operation.namespace_id, operation.target,
             "engine contains an invalid namespace snapshot",
             FindingCode::kOperationRejected);
      finish_result(result, findings_begin);
      return result;
    }

    const auto namespace_index = namespace_index_.find(operation.namespace_id);
    if (namespace_index == namespace_index_.end()) {
      reject(result, operation.namespace_id, operation.target,
             "unknown namespace " + operation.namespace_id,
             FindingCode::kOperationRejected);
      finish_result(result, findings_begin);
      return result;
    }

    MountOperation effective = operation;
    if (mount_flags::has(effective.flags, mount_flags::kRecursive)) {
      effective.recursive = true;
    }
    if (effective.kind == OperationKind::kSetPropagation &&
        effective.propagation == Propagation::kUnchanged) {
      effective.propagation = propagation_from_flags(effective.flags);
    }
    if (effective.kind == OperationKind::kMount) {
      if (mount_flags::has(effective.flags, mount_flags::kRemount)) {
        effective.kind = OperationKind::kRemount;
      } else if (mount_flags::has(effective.flags, mount_flags::kBind)) {
        effective.kind = OperationKind::kBind;
      } else if (mount_flags::has(effective.flags, mount_flags::kMove)) {
        effective.kind = OperationKind::kMove;
      }
    }

    switch (effective.kind) {
      case OperationKind::kMount:
        apply_mount(namespace_index->second, effective, result);
        break;
      case OperationKind::kBind:
        apply_bind(namespace_index->second, effective, result);
        break;
      case OperationKind::kRemount:
        apply_remount(namespace_index->second, effective, result);
        break;
      case OperationKind::kUnmount:
        apply_unmount(namespace_index->second, effective, result);
        break;
      case OperationKind::kMove:
        apply_move(namespace_index->second, effective, result);
        break;
      case OperationKind::kSetPropagation:
        apply_set_propagation(namespace_index->second, effective, result);
        break;
      case OperationKind::kPivotRoot:
        apply_pivot_root(namespace_index->second, effective, result);
        break;
    }

    finish_result(result, findings_begin);
    return result;
  }

  AuditReport audit() const {
    std::vector<Finding> all = findings_;
    audit_peer_groups(all);
    audit_master_links(all);
    audit_sensitive_paths(all);
    audit_masks(all);
    audit_read_only_binds(all);
    audit_pivots(all);

    std::set<std::string> seen;
    AuditReport report;
    report.findings.reserve(all.size());
    for (const Finding& finding : all) {
      if (seen.insert(finding_key(finding)).second) {
        report.findings.push_back(finding);
      }
    }
    return report;
  }

  std::vector<MountState> mounts(const std::string& namespace_id) const {
    std::vector<MountState> result;
    const auto namespace_index = namespace_index_.find(namespace_id);
    if (namespace_index == namespace_index_.end() ||
        namespace_index->second >= namespaces_.size()) {
      return result;
    }

    const NamespaceRuntime& ns = namespaces_[namespace_index->second];

    result.reserve(ns.mounts.size());
    for (const RuntimeMount& mount : ns.mounts) {
      if (!mount.alive) {
        continue;
      }
      MountState state;
      state.mount_id = mount.mount_id;
      state.parent_id = mount.parent_id;
      state.peer_group_id = mount.peer_group_id;
      state.master_id = mount.master_id;
      state.namespace_id = ns.id;
      state.mount_point = mount.mount_point;
      state.root = mount.root;
      state.flags = mount.flags;
      state.filesystem = mount.filesystem;
      state.pending_read_only_remount = mount.pending_read_only_remount;
      const MountLookup topmost = topmost_exact(ns, mount.mount_point);
      state.visible =
          mount.reachable && topmost.found() &&
          ns.mounts[topmost.index].mount_id == mount.mount_id;
      result.push_back(std::move(state));
    }
    return result;
  }

 private:
  struct MountLookup {
    std::size_t index{kNotFound};

    bool found() const noexcept { return index != kNotFound; }
  };

  static bool has_errors(const std::vector<Diagnostic>& diagnostics) {
    return std::any_of(diagnostics.begin(), diagnostics.end(),
                       [](const Diagnostic& diagnostic) {
                         return is_error(diagnostic.severity);
                       });
  }

  void add_diagnostic(Diagnostic diagnostic) {
    diagnostics_.push_back(std::move(diagnostic));
  }

  void normalize_sensitive_paths() {
    std::vector<std::string> normalized;
    normalized.reserve(options_.sensitive_paths.size());
    for (const std::string& path : options_.sensitive_paths) {
      const PathNormalization result = normalizer_.normalize(path);
      if (!result.ok) {
        Diagnostic diagnostic;
        diagnostic.severity = Severity::kHigh;
        diagnostic.code = DiagnosticCode::kInvalidMaskedPath;
        diagnostic.path = path;
        diagnostic.message = "invalid sensitive path: " + result.error;
        add_diagnostic(std::move(diagnostic));
        continue;
      }
      normalized.push_back(result.value);
    }
    options_.sensitive_paths = std::move(normalized);
  }

  void load_namespaces(std::vector<NamespaceSpec> namespaces) {
    if (namespaces.empty()) {
      Diagnostic diagnostic;
      diagnostic.severity = Severity::kHigh;
      diagnostic.code = DiagnosticCode::kInvalidNamespace;
      diagnostic.message = "at least one namespace snapshot is required";
      add_diagnostic(std::move(diagnostic));
      return;
    }

    MountTreeBuildOptions tree_options;
    tree_options.paths = options_.paths;

    for (NamespaceSpec& spec : namespaces) {
      if (spec.id.empty()) {
        Diagnostic diagnostic;
        diagnostic.severity = Severity::kHigh;
        diagnostic.code = DiagnosticCode::kInvalidNamespace;
        diagnostic.message = "namespace id is empty";
        add_diagnostic(std::move(diagnostic));
        continue;
      }
      if (namespace_index_.find(spec.id) != namespace_index_.end()) {
        Diagnostic diagnostic;
        diagnostic.severity = Severity::kHigh;
        diagnostic.code = DiagnosticCode::kDuplicateNamespace;
        diagnostic.namespace_id = spec.id;
        diagnostic.message = "duplicate namespace id " + spec.id;
        add_diagnostic(std::move(diagnostic));
        continue;
      }

      MountTreeBuildResult built =
          MountTree::build(std::move(spec.mounts), tree_options);
      for (Diagnostic diagnostic : built.diagnostics) {
        diagnostic.namespace_id = spec.id;
        add_diagnostic(std::move(diagnostic));
      }
      if (!built.tree) {
        continue;
      }

      NamespaceRuntime ns;
      ns.id = spec.id;
      ns.is_host = spec.is_host;
      ns.root_id = built.tree->root_id();

      MountId maximum_id = kNoMount;
      for (const MountEntry& entry : built.tree->entries()) {
        RuntimeMount mount;
        mount.mount_id = entry.mount_id;
        mount.parent_id = entry.parent_id;
        mount.peer_group_id = entry.peer_group_id;
        mount.master_id = entry.master_id;
        mount.mount_point = entry.mount_point;
        mount.root = entry.root;
        mount.filesystem = entry.filesystem;
        mount.flags = entry.flags;
        mount.order = entry.mount_id;
        next_order_ = std::max(next_order_, mount.order);
        ns.mounts.push_back(std::move(mount));
        maximum_id = std::max(maximum_id, entry.mount_id);
      }
      ns.next_mount_id = maximum_id + 1U;

      for (const std::string& masked_path : spec.masked_paths) {
        const PathNormalization normalized = normalizer_.normalize(masked_path);
        if (!normalized.ok) {
          Diagnostic diagnostic;
          diagnostic.severity = Severity::kHigh;
          diagnostic.code = DiagnosticCode::kInvalidMaskedPath;
          diagnostic.namespace_id = spec.id;
          diagnostic.path = masked_path;
          diagnostic.message = "invalid masked path: " + normalized.error;
          add_diagnostic(std::move(diagnostic));
          continue;
        }
        ns.masked_paths.push_back(normalized.value);
      }

      const std::size_t index = namespaces_.size();
      for (const RuntimeMount& mount : ns.mounts) {
        next_peer_group_ = std::max(next_peer_group_, mount.peer_group_id);
        next_peer_group_ = std::max(next_peer_group_, mount.master_id);
      }
      namespace_index_.emplace(ns.id, index);
      namespaces_.push_back(std::move(ns));
    }
    ++next_peer_group_;
  }

  const NamespaceRuntime& ns_at(std::size_t index) const {
    return namespaces_[index];
  }

  NamespaceRuntime& ns_at(std::size_t index) {
    return namespaces_[index];
  }

  MountLookup topmost_exact(const NamespaceRuntime& ns,
                            const std::string& path) const {
    MountLookup result;
    std::uint64_t best_order = 0U;
    for (std::size_t index = 0U; index < ns.mounts.size(); ++index) {
      const RuntimeMount& mount = ns.mounts[index];
      if (!is_visible_mount(ns, index) || mount.mount_point != path) {
        continue;
      }
      if (!result.found() || mount.order > best_order) {
        result.index = index;
        best_order = mount.order;
      }
    }
    return result;
  }

  MountLookup topmost_exact_raw(const NamespaceRuntime& ns,
                                const std::string& path) const {
    MountLookup result;
    std::uint64_t best_order = 0U;
    for (std::size_t index = 0U; index < ns.mounts.size(); ++index) {
      const RuntimeMount& mount = ns.mounts[index];
      if (!is_live(mount) || mount.mount_point != path) {
        continue;
      }
      if (!result.found() || mount.order > best_order) {
        result.index = index;
        best_order = mount.order;
      }
    }
    return result;
  }

  MountLookup covering(const NamespaceRuntime& ns,
                       const std::string& path) const {
    MountLookup result;
    std::size_t best_depth = 0U;
    std::uint64_t best_order = 0U;
    bool have_best = false;
    for (std::size_t index = 0U; index < ns.mounts.size(); ++index) {
      const RuntimeMount& mount = ns.mounts[index];
      if (!is_visible_mount(ns, index) ||
          !path_util::is_prefix(mount.mount_point, path)) {
        continue;
      }
      const std::size_t candidate_depth =
          path_util::depth(mount.mount_point);
      if (!have_best || candidate_depth > best_depth ||
          (candidate_depth == best_depth && mount.order > best_order)) {
        result.index = index;
        best_depth = candidate_depth;
        best_order = mount.order;
        have_best = true;
      }
    }
    return result;
  }

  bool is_shadowed(const NamespaceRuntime& ns,
                   std::size_t mount_index) const {
    const RuntimeMount& mount = ns.mounts[mount_index];
    if (!is_live(mount)) {
      return true;
    }
    for (const RuntimeMount& candidate : ns.mounts) {
      if (!is_live(candidate) ||
          candidate.mount_id == mount.mount_id) {
        continue;
      }
      if (candidate.order > mount.order &&
          path_util::is_prefix(candidate.mount_point, mount.mount_point)) {
        return true;
      }
    }
    return false;
  }

  bool is_visible_mount(const NamespaceRuntime& ns,
                        std::size_t mount_index) const {
    return !is_shadowed(ns, mount_index);
  }

  const RuntimeMount* mount_at(const NamespaceRuntime& ns,
                               MountLookup lookup) const {
    return lookup.found() ? &ns.mounts[lookup.index] : nullptr;
  }

  RuntimeMount* mount_at(NamespaceRuntime& ns, MountLookup lookup) {
    return lookup.found() ? &ns.mounts[lookup.index] : nullptr;
  }

  bool is_unbindable(const RuntimeMount& mount) const {
    return mount_flags::has(mount.flags, mount_flags::kUnbindable);
  }

  std::size_t add_mount(std::size_t namespace_index, const std::string& path,
                        const MountTemplate& mount_template,
                        MountId parent_override = kNoMount) {
    NamespaceRuntime& ns = ns_at(namespace_index);
    RuntimeMount mount;
    mount.mount_id = ns.next_mount_id++;
    mount.mount_point = path;
    mount.root = mount_template.root.empty() ? "/" : mount_template.root;
    mount.filesystem = mount_template.filesystem.empty()
                           ? "none"
                           : mount_template.filesystem;
    mount.flags = mount_template.flags;
    mount.peer_group_id = mount_template.peer_group_id;
    mount.master_id = mount_template.master_id;
    mount.pending_read_only_remount =
        mount_template.pending_read_only_remount;
    mount.order = ++next_order_;

    if (parent_override != kNoMount) {
      mount.parent_id = parent_override;
    } else {
      const MountLookup exact = topmost_exact(ns, path);
      const MountLookup containing = covering(ns, path);
      if (exact.found()) {
        mount.parent_id = ns.mounts[exact.index].mount_id;
      } else if (containing.found()) {
        mount.parent_id = ns.mounts[containing.index].mount_id;
      } else {
        mount.parent_id = ns.root_id;
      }
    }

    ns.mounts.push_back(std::move(mount));
    return ns.mounts.size() - 1U;
  }

  PropagationPlan plan_propagation(
      std::size_t origin_namespace, const RuntimeMount& anchor,
      const std::string& event_path) const {
    PropagationPlan plan;
    if (anchor.peer_group_id == kNoPeerGroup) {
      return plan;
    }

    const std::string relative =
        path_util::relative_to(anchor.mount_point, event_path);
    if (relative.empty()) {
      return plan;
    }

    std::vector<std::pair<std::size_t, MountId>> queue;
    std::set<std::pair<std::size_t, MountId>> visited;
    queue.emplace_back(origin_namespace, anchor.mount_id);
    visited.emplace(origin_namespace, anchor.mount_id);

    std::size_t cursor = 0U;
    while (cursor < queue.size()) {
      const std::pair<std::size_t, MountId> current = queue[cursor];
      ++cursor;
      const NamespaceRuntime& current_ns = ns_at(current.first);
      const auto current_mount = std::find_if(
          current_ns.mounts.begin(), current_ns.mounts.end(),
          [&current](const RuntimeMount& mount) {
            return mount.alive && mount.reachable &&
                   mount.mount_id == current.second;
          });
      if (current_mount == current_ns.mounts.end() ||
          current_mount->peer_group_id == kNoPeerGroup) {
        continue;
      }

      for (std::size_t namespace_index = 0U;
           namespace_index < namespaces_.size(); ++namespace_index) {
        const NamespaceRuntime& candidate_ns = namespaces_[namespace_index];
        for (const RuntimeMount& candidate : candidate_ns.mounts) {
          if (!is_live(candidate)) {
            continue;
          }
          const bool self = namespace_index == current.first &&
                            candidate.mount_id == current.second;
          const bool peer =
              candidate.peer_group_id != kNoPeerGroup &&
              candidate.peer_group_id == current_mount->peer_group_id &&
              !self;
          const bool slave =
              candidate.master_id != kNoPeerGroup &&
              candidate.master_id == current_mount->peer_group_id && !self;
          if (!peer && !slave) {
            continue;
          }

          const auto key = std::make_pair(namespace_index, candidate.mount_id);
          if (!visited.insert(key).second) {
            continue;
          }
          if (plan.targets.size() >= options_.max_propagation_events) {
            plan.limit_exceeded = true;
            return plan;
          }

          PropagationTarget target;
          target.namespace_index = namespace_index;
          target.anchor_mount_id = candidate.mount_id;
          target.path =
              path_util::join(candidate.mount_point,
                              trim_leading_slashes(relative));
          target.reason =
              peer ? PropagationReason::kPeerGroup : PropagationReason::kSlave;
          plan.targets.push_back(std::move(target));
          queue.emplace_back(namespace_index, candidate.mount_id);
        }
      }
    }
    return plan;
  }

  PropagationPlan merge_plans(PropagationPlan first,
                              const PropagationPlan& second) const {
    first.limit_exceeded = first.limit_exceeded || second.limit_exceeded;
    std::set<std::tuple<std::size_t, MountId, std::string>> seen;
    for (const PropagationTarget& target : first.targets) {
      seen.emplace(target.namespace_index, target.anchor_mount_id,
                   target.path);
    }
    for (const PropagationTarget& target : second.targets) {
      if (seen
              .emplace(target.namespace_index, target.anchor_mount_id,
                       target.path)
              .second) {
        first.targets.push_back(target);
      }
    }
    if (first.targets.size() > options_.max_propagation_events) {
      first.targets.resize(options_.max_propagation_events);
      first.limit_exceeded = true;
    }
    return first;
  }

  void record_propagation(std::size_t origin_namespace,
                          const MountOperation& operation,
                          const PropagationPlan& plan,
                          OperationResult& result) {
    if (plan.limit_exceeded) {
      add_finding(make_finding(
          Severity::kHigh, FindingCode::kPropagationLimitExceeded,
          namespaces_[origin_namespace].id, operation.target,
          "mount event propagation exceeded the configured event limit"));
    }

    for (const PropagationTarget& target : plan.targets) {
      PropagationEvent event;
      event.from_namespace_id = namespaces_[origin_namespace].id;
      event.to_namespace_id = namespaces_[target.namespace_index].id;
      event.from_path = operation.target;
      event.to_path = target.path;
      event.reason = target.reason;
      result.propagated.push_back(event);

      if (target.namespace_index == origin_namespace) {
        continue;
      }

      const bool origin_is_host = namespaces_[origin_namespace].is_host;
      const bool target_is_host = namespaces_[target.namespace_index].is_host;
      if (!origin_is_host && target_is_host) {
        add_finding(make_finding(
            Severity::kCritical, FindingCode::kSharedPeerLeak,
            namespaces_[target.namespace_index].id, target.path,
            "container mount event propagated back into the host namespace "
            "through a shared peer group",
            namespaces_[origin_namespace].id));
      } else if (!origin_is_host && !target_is_host) {
        add_finding(make_finding(
            Severity::kCritical, FindingCode::kCrossTenantLeak,
            namespaces_[target.namespace_index].id, target.path,
            "mount event crossed tenant namespaces through propagation",
            namespaces_[origin_namespace].id));
      } else if (origin_is_host && !target_is_host &&
                 options_.flag_host_to_tenant_propagation) {
        add_finding(make_finding(
            Severity::kWarning, FindingCode::kHostToTenantPropagation,
            namespaces_[target.namespace_index].id, target.path,
            "host mount event propagated into a tenant through a slave or "
            "shared relationship",
            namespaces_[origin_namespace].id));
      }
    }
  }

  void add_finding(Finding finding) {
    findings_.push_back(std::move(finding));
  }

  void reject(OperationResult& result, const std::string& namespace_id,
              const std::string& path, const std::string& message,
              FindingCode code = FindingCode::kOperationRejected) {
    result.accepted = false;
    result.error = message;
    add_finding(make_finding(Severity::kHigh, code, namespace_id, path,
                             message));
  }

  void finish_result(OperationResult& result, std::size_t findings_begin) {
    for (std::size_t index = findings_begin; index < findings_.size();
         ++index) {
      result.findings.push_back(findings_[index]);
    }
  }

  bool normalize_operation_path(const MountOperation& operation,
                                const std::string& input,
                                const std::string& label,
                                std::string& normalized,
                                OperationResult& result) {
    const PathNormalization path = normalizer_.normalize(input);
    if (!path.ok) {
      reject(result, operation.namespace_id, input,
             label + ": " + path.error);
      return false;
    }
    normalized = path.value;
    return true;
  }

  void apply_mount_propagation_setting(std::size_t namespace_index,
                                       std::size_t mount_index,
                                       Propagation propagation) {
    NamespaceRuntime& ns = ns_at(namespace_index);
    RuntimeMount& mount = ns.mounts[mount_index];
    mount.flags &= ~mount_flags::kPropagationMask;
    switch (propagation) {
      case Propagation::kUnchanged:
        break;
      case Propagation::kPrivate:
        mount.peer_group_id = kNoPeerGroup;
        mount.master_id = kNoPeerGroup;
        mount.flags |= mount_flags::kPrivate;
        break;
      case Propagation::kShared:
        if (mount.peer_group_id == kNoPeerGroup) {
          mount.peer_group_id = next_peer_group_++;
        }
        mount.flags |= mount_flags::kShared;
        break;
      case Propagation::kSlave:
        if (mount.master_id == kNoPeerGroup &&
            mount.peer_group_id != kNoPeerGroup) {
          mount.master_id = mount.peer_group_id;
        }
        mount.peer_group_id = kNoPeerGroup;
        mount.flags |= mount_flags::kSlave;
        break;
      case Propagation::kUnbindable:
        mount.peer_group_id = kNoPeerGroup;
        mount.master_id = kNoPeerGroup;
        mount.flags |= mount_flags::kUnbindable;
        break;
    }
  }

  void apply_mount(std::size_t namespace_index,
                   const MountOperation& operation, OperationResult& result) {
    std::string target;
    if (!normalize_operation_path(operation, operation.target, "target", target,
                                  result)) {
      return;
    }

    std::string root = "/";
    const PathNormalization root_result = root_normalizer_.normalize(
        operation.root.empty() ? "/" : operation.root);
    if (!root_result.ok) {
      reject(result, operation.namespace_id, operation.root,
             "mount root: " + root_result.error);
      return;
    }
    root = root_result.value;

    NamespaceRuntime& ns = ns_at(namespace_index);
    const MountLookup anchor = covering(ns, target);
    if (!anchor.found()) {
      reject(result, operation.namespace_id, target,
             "mount target has no covering mount");
      return;
    }
    const PropagationPlan plan =
        plan_propagation(namespace_index, ns.mounts[anchor.index], target);

    MountTemplate mount_template;
    mount_template.root = root;
    mount_template.filesystem =
        operation.filesystem.empty() ? "none" : operation.filesystem;
    mount_template.flags =
        operation.flags & (mount_flags::kDataAccessMask |
                           mount_flags::kUnbindable);
    const std::size_t added =
        add_mount(namespace_index, target, mount_template);
    if (operation.propagation != Propagation::kUnchanged) {
      apply_mount_propagation_setting(namespace_index, added,
                                      operation.propagation);
    }

    const MountTemplate propagated_template = mount_template;
    for (const PropagationTarget& propagation_target : plan.targets) {
      add_mount(propagation_target.namespace_index, propagation_target.path,
                propagated_template);
    }
    record_propagation(namespace_index, operation, plan, result);
    result.accepted = true;
  }

  void apply_bind(std::size_t namespace_index,
                  const MountOperation& operation, OperationResult& result) {
    std::string target;
    std::string source;
    if (!normalize_operation_path(operation, operation.target, "target", target,
                                  result) ||
        !normalize_operation_path(operation, operation.source, "source", source,
                                  result)) {
      return;
    }

    const std::string source_namespace_id =
        operation.source_namespace.empty() ? operation.namespace_id
                                           : operation.source_namespace;
    const auto source_namespace = namespace_index_.find(source_namespace_id);
    if (source_namespace == namespace_index_.end()) {
      reject(result, operation.namespace_id, source,
             "unknown source namespace " + source_namespace_id);
      return;
    }

    NamespaceRuntime& destination_ns = ns_at(namespace_index);
    const NamespaceRuntime& source_ns = ns_at(source_namespace->second);
    const MountLookup source_mount = covering(source_ns, source);
    if (!source_mount.found()) {
      reject(result, operation.namespace_id, source,
             "bind source has no covering mount");
      return;
    }
    const RuntimeMount& source_state = source_ns.mounts[source_mount.index];
    if (is_unbindable(source_state)) {
      reject(result, operation.namespace_id, target,
             "cannot bind-clone an unbindable mount", 
             FindingCode::kUnbindableBindDenied);
      return;
    }

    const std::string relative =
        path_util::relative_to(source_state.mount_point, source);
    const std::string clone_root = relative == "/"
                                       ? source_state.root
                                       : path_util::join(
                                             source_state.root,
                                             trim_leading_slashes(relative));
    const bool source_is_read_only =
        mount_flags::is_read_only(source_state.flags);
    const bool requested_read_only =
        mount_flags::is_read_only(operation.flags);
    const bool pending_remount =
        requested_read_only && !source_is_read_only;

    MountTemplate bind_template;
    bind_template.root = clone_root;
    bind_template.filesystem = operation.filesystem.empty()
                                   ? source_state.filesystem
                                   : operation.filesystem;
    bind_template.flags = source_state.flags & mount_flags::kDataAccessMask;
    bind_template.peer_group_id = source_state.peer_group_id;
    bind_template.master_id = source_state.master_id;
    bind_template.pending_read_only_remount = pending_remount;

    const MountLookup anchor = covering(destination_ns, target);
    if (!anchor.found()) {
      reject(result, operation.namespace_id, target,
             "bind target has no covering mount");
      return;
    }
    const PropagationPlan plan = plan_propagation(
        namespace_index, destination_ns.mounts[anchor.index], target);

    const std::size_t added =
        add_mount(namespace_index, target, bind_template);
    if (operation.propagation != Propagation::kUnchanged) {
      apply_mount_propagation_setting(namespace_index, added,
                                      operation.propagation);
    } else if (bind_template.peer_group_id != kNoPeerGroup) {
      ns_at(namespace_index).mounts[added].flags |= mount_flags::kShared;
    }

    if (operation.recursive) {
      clone_bind_subtree(source_namespace->second, source_mount.index,
                         namespace_index, target, bind_template);
    }

    for (const PropagationTarget& propagation_target : plan.targets) {
      add_mount(propagation_target.namespace_index, propagation_target.path,
                bind_template);
      if (operation.recursive) {
        clone_bind_subtree(source_namespace->second, source_mount.index,
                           propagation_target.namespace_index,
                           propagation_target.path, bind_template);
      }
    }
    record_propagation(namespace_index, operation, plan, result);
    result.accepted = true;
  }

  void clone_bind_subtree(std::size_t source_namespace_index,
                          std::size_t source_mount_index,
                          std::size_t destination_namespace_index,
                          const std::string& target,
                          const MountTemplate& top_template) {
    const NamespaceRuntime& source_ns = ns_at(source_namespace_index);
    const RuntimeMount& source_top = source_ns.mounts[source_mount_index];
    const std::string source_prefix = source_top.mount_point;

    std::vector<RuntimeMount> descendants;
    descendants.reserve(source_ns.mounts.size());
    for (const RuntimeMount& mount : source_ns.mounts) {
      if (!is_live(mount) || mount.mount_id == source_top.mount_id ||
          !path_util::is_prefix(source_prefix, mount.mount_point)) {
        continue;
      }
      descendants.push_back(mount);
    }
    std::sort(descendants.begin(), descendants.end(),
              [](const RuntimeMount& left, const RuntimeMount& right) {
                return left.order < right.order;
              });

    for (const RuntimeMount& descendant : descendants) {
      if (is_unbindable(descendant)) {
        continue;
      }
      const std::string relative =
          path_util::lexical_normalize(descendant.mount_point)
              .substr(source_prefix.size());
      MountTemplate child = top_template;
      child.root = descendant.root;
      child.filesystem = descendant.filesystem;
      child.flags = descendant.flags & mount_flags::kDataAccessMask;
      child.peer_group_id = descendant.peer_group_id;
      child.master_id = descendant.master_id;
      child.pending_read_only_remount = false;
      add_mount(destination_namespace_index,
                path_util::join(target, trim_leading_slashes(relative)), child);
    }
  }

  void apply_remount(std::size_t namespace_index,
                     const MountOperation& operation,
                     OperationResult& result) {
    std::string target;
    if (!normalize_operation_path(operation, operation.target, "target", target,
                                  result)) {
      return;
    }
    if (!mount_flags::has(operation.flags, mount_flags::kRemount)) {
      add_finding(make_finding(
          Severity::kHigh, FindingCode::kRemountMissingFlag,
          operation.namespace_id, target,
          "remount operation is missing MS_REMOUNT and therefore cannot "
          "change mount flags"));
      reject(result, operation.namespace_id, target,
             "remount requires MS_REMOUNT");
      return;
    }

    NamespaceRuntime& ns = ns_at(namespace_index);
    const MountLookup target_mount = topmost_exact(ns, target);
    if (!target_mount.found()) {
      reject(result, operation.namespace_id, target,
             "remount target is not a visible mount point");
      return;
    }

    const PropagationPlan plan =
        plan_propagation(namespace_index, ns.mounts[target_mount.index],
                         ns.mounts[target_mount.index].mount_point);
    remount_flags(namespace_index, target_mount.index, operation.flags);

    for (const PropagationTarget& propagation_target : plan.targets) {
      NamespaceRuntime& destination_ns =
          ns_at(propagation_target.namespace_index);
      const MountLookup destination =
          topmost_exact(destination_ns, propagation_target.path);
      if (destination.found()) {
        remount_flags(propagation_target.namespace_index, destination.index,
                      operation.flags);
      }
    }
    record_propagation(namespace_index, operation, plan, result);
    result.accepted = true;
  }

  void remount_flags(std::size_t namespace_index, std::size_t mount_index,
                     std::uint64_t flags) {
    RuntimeMount& mount = ns_at(namespace_index).mounts[mount_index];
    mount.flags =
        (mount.flags & ~mount_flags::kDataAccessMask) |
        (flags & mount_flags::kDataAccessMask);
    if (mount_flags::is_read_only(flags)) {
      mount.pending_read_only_remount = false;
    }
  }

  bool has_live_descendant(const NamespaceRuntime& ns,
                           const RuntimeMount& mount) const {
    for (std::size_t index = 0U; index < ns.mounts.size(); ++index) {
      const RuntimeMount& candidate = ns.mounts[index];
      if (!is_visible_mount(ns, index) ||
          candidate.mount_id == mount.mount_id) {
        continue;
      }
      if (path_util::is_prefix(mount.mount_point, candidate.mount_point)) {
        return true;
      }
    }
    return false;
  }

  void mark_subtree_dead(std::size_t namespace_index, MountId root_id) {
    NamespaceRuntime& ns = ns_at(namespace_index);
    std::set<MountId> descendants;
    descendants.insert(root_id);
    bool changed = true;
    while (changed) {
      changed = false;
      for (const RuntimeMount& mount : ns.mounts) {
        if (descendants.find(mount.mount_id) != descendants.end()) {
          continue;
        }
        if (descendants.find(mount.parent_id) != descendants.end()) {
          descendants.insert(mount.mount_id);
          changed = true;
        }
      }
    }
    for (RuntimeMount& mount : ns.mounts) {
      if (descendants.find(mount.mount_id) != descendants.end()) {
        mount.alive = false;
        mount.reachable = false;
      }
    }
  }

  void apply_unmount(std::size_t namespace_index,
                     const MountOperation& operation,
                     OperationResult& result) {
    std::string target;
    if (!normalize_operation_path(operation, operation.target, "target", target,
                                  result)) {
      return;
    }
    NamespaceRuntime& ns = ns_at(namespace_index);
    const MountLookup exact = topmost_exact(ns, target);
    if (!exact.found()) {
      reject(result, operation.namespace_id, target,
             "unmount target is not a visible mount point");
      return;
    }
    RuntimeMount& removed = ns.mounts[exact.index];
    if (removed.mount_id == ns.root_id) {
      reject(result, operation.namespace_id, target,
             "cannot unmount the namespace root");
      return;
    }
    if (!operation.recursive && !operation.detach &&
        has_live_descendant(ns, removed)) {
      reject(result, operation.namespace_id, target,
             "unmount would detach live child mounts");
      return;
    }

    const std::string removed_path = removed.mount_point;
    const MountId removed_id = removed.mount_id;
    PropagationPlan plan =
        plan_propagation(namespace_index, removed, removed.mount_point);
    const MountLookup parent_anchor = covering(ns, path_util::parent(removed_path));
    if (parent_anchor.found() &&
        ns.mounts[parent_anchor.index].mount_id != removed_id) {
      plan = merge_plans(
          std::move(plan),
          plan_propagation(namespace_index, ns.mounts[parent_anchor.index],
                           removed_path));
    }

    for (const PropagationTarget& propagation_target : plan.targets) {
      NamespaceRuntime& destination_ns =
          ns_at(propagation_target.namespace_index);
      const MountLookup destination =
          topmost_exact(destination_ns, propagation_target.path);
      if (!destination.found()) {
        continue;
      }
      if (propagation_target.namespace_index == namespace_index &&
          destination.index == exact.index) {
        continue;
      }
      if (operation.recursive || operation.detach) {
        mark_subtree_dead(propagation_target.namespace_index,
                          destination_ns.mounts[destination.index].mount_id);
      } else {
        destination_ns.mounts[destination.index].alive = false;
        destination_ns.mounts[destination.index].reachable = false;
      }
    }

    if (operation.recursive || operation.detach) {
      mark_subtree_dead(namespace_index, removed_id);
    } else {
      NamespaceRuntime& current_ns = ns_at(namespace_index);
      current_ns.mounts[exact.index].alive = false;
      current_ns.mounts[exact.index].reachable = false;
    }

    record_propagation(namespace_index, operation, plan, result);
    check_unmasked_paths(namespace_index, removed_path);
    result.accepted = true;
  }

  void apply_move(std::size_t namespace_index,
                  const MountOperation& operation, OperationResult& result) {
    std::string source;
    std::string target;
    if (!normalize_operation_path(operation, operation.source, "source", source,
                                  result) ||
        !normalize_operation_path(operation, operation.target, "target", target,
                                  result)) {
      return;
    }
    NamespaceRuntime& ns = ns_at(namespace_index);
    const MountLookup source_mount = topmost_exact(ns, source);
    if (!source_mount.found()) {
      reject(result, operation.namespace_id, source,
             "move source is not a visible mount point");
      return;
    }
    if (ns.mounts[source_mount.index].mount_id == ns.root_id) {
      reject(result, operation.namespace_id, source,
             "cannot move the namespace root");
      return;
    }
    if (path_util::is_prefix(source, target)) {
      reject(result, operation.namespace_id, target,
             "cannot move a mount below itself");
      return;
    }

    const std::string old_path = ns.mounts[source_mount.index].mount_point;
    const MountLookup parent_anchor = covering(ns, target);
    for (RuntimeMount& mount : ns.mounts) {
      if (!is_live(mount) ||
          !path_util::is_prefix(old_path, mount.mount_point)) {
        continue;
      }
      const std::string suffix =
          mount.mount_point == old_path
              ? std::string()
              : mount.mount_point.substr(old_path.size());
      mount.mount_point =
          suffix.empty() ? target : path_util::join(target, suffix);
    }
    if (parent_anchor.found()) {
      ns.mounts[source_mount.index].parent_id =
          ns.mounts[parent_anchor.index].mount_id;
    }
    result.accepted = true;
  }

  void apply_set_propagation(std::size_t namespace_index,
                             const MountOperation& operation,
                             OperationResult& result) {
    std::string target;
    if (!normalize_operation_path(operation, operation.target, "target", target,
                                  result)) {
      return;
    }
    if (operation.propagation == Propagation::kUnchanged) {
      reject(result, operation.namespace_id, target,
             "set-propagation requires a propagation mode");
      return;
    }

    NamespaceRuntime& ns = ns_at(namespace_index);
    const MountLookup exact = topmost_exact(ns, target);
    if (!exact.found()) {
      reject(result, operation.namespace_id, target,
             "propagation target is not a visible mount point");
      return;
    }

    std::vector<std::size_t> targets;
    for (std::size_t index = 0U; index < ns.mounts.size(); ++index) {
      const RuntimeMount& mount = ns.mounts[index];
      if (!is_live(mount)) {
        continue;
      }
      if (index == exact.index ||
          (operation.recursive &&
           path_util::is_prefix(target, mount.mount_point))) {
        targets.push_back(index);
      }
    }
    for (const std::size_t index : targets) {
      apply_mount_propagation_setting(namespace_index, index,
                                      operation.propagation);
    }
    result.accepted = true;
  }

  void apply_pivot_root(std::size_t namespace_index,
                        const MountOperation& operation,
                        OperationResult& result) {
    std::string new_root_path;
    std::string old_root_path;
    const std::string old_input = operation.source.empty() ? "/" : operation.source;
    if (!normalize_operation_path(operation, operation.target, "new root",
                                  new_root_path, result) ||
        !normalize_operation_path(operation, old_input, "old root",
                                  old_root_path, result)) {
      return;
    }

    NamespaceRuntime& ns = ns_at(namespace_index);
    const MountLookup new_root = topmost_exact(ns, new_root_path);
    const MountLookup old_root = topmost_exact(ns, old_root_path);
    if (!new_root.found()) {
      reject(result, operation.namespace_id, new_root_path,
             "pivot_root new root is not a visible mount point");
      return;
    }
    if (!old_root.found()) {
      reject(result, operation.namespace_id, old_root_path,
             "pivot_root old root is not a visible mount point");
      return;
    }
    if (new_root.index == old_root.index) {
      reject(result, operation.namespace_id, new_root_path,
             "pivot_root old and new root must differ");
      return;
    }

    const std::string new_root_mount_point = new_root_path;
    std::vector<bool> keep(ns.mounts.size(), false);
    for (std::size_t index = 0U; index < ns.mounts.size(); ++index) {
      const RuntimeMount& mount = ns.mounts[index];
      if (mount.alive &&
          path_util::is_prefix(new_root_mount_point, mount.mount_point)) {
        keep[index] = true;
      }
    }

    const MountId new_root_id = ns.mounts[new_root.index].mount_id;
    ns.mounts[new_root.index].parent_id = kNoMount;
    ns.root_id = new_root_id;

    for (std::size_t index = 0U; index < ns.mounts.size(); ++index) {
      if (keep[index]) {
        continue;
      }
      ns.mounts[index].reachable = false;
      if (operation.detach) {
        ns.mounts[index].alive = false;
      }
    }

    PivotRecord record;
    record.namespace_index = namespace_index;
    record.old_root_id = ns.mounts[old_root.index].mount_id;
    record.old_root_path = old_root_path;
    record.detached = operation.detach;
    pivots_.push_back(std::move(record));
    result.accepted = true;
  }

  void check_unmasked_paths(std::size_t namespace_index,
                            const std::string& removed_path) {
    const NamespaceRuntime& ns = ns_at(namespace_index);
    for (const std::string& sensitive : options_.sensitive_paths) {
      if (!path_util::is_prefix(removed_path, sensitive)) {
        continue;
      }
      const MountLookup cover = covering(ns, sensitive);
      if (!cover.found()) {
        continue;
      }
      const RuntimeMount& mount = ns.mounts[cover.index];
      if (is_host_sensitive(sensitive, mount) &&
          !is_protected(sensitive, mount)) {
        add_finding(make_finding(
            Severity::kCritical, FindingCode::kSensitivePathUnmasked, ns.id,
            sensitive,
            "unmount exposed a sensitive host mount that was hidden below " +
                removed_path));
      }
    }

    for (const std::string& mask : ns.masked_paths) {
      if (!path_util::is_prefix(removed_path, mask)) {
        continue;
      }
      const MountLookup exact = topmost_exact(ns, mask);
      if (!exact.found() || !is_mask_mount(mask, ns.mounts[exact.index])) {
        add_finding(make_finding(
            Severity::kHigh, FindingCode::kMaskNotEffective, ns.id, mask,
            "unmount removed a masking mount and the path is no longer "
            "protected"));
      }
    }
  }

  static bool is_host_sensitive(const std::string& path,
                                const RuntimeMount& mount) {
    const std::string filesystem = lower_ascii(mount.filesystem);
    if (path_util::is_prefix("/proc", path)) {
      return filesystem == "proc";
    }
    if (path_util::is_prefix("/sys", path)) {
      return filesystem == "sysfs";
    }
    return filesystem != "tmpfs" && filesystem != "devnull" &&
           filesystem != "null" && filesystem != "overlay" &&
           filesystem != "rootfs";
  }

  static bool is_mask_mount(const std::string& path,
                            const RuntimeMount& mount) {
    if (mount.mount_point != path) {
      return false;
    }
    const std::string filesystem = lower_ascii(mount.filesystem);
    if (filesystem == "devnull" || filesystem == "null" ||
        filesystem == "tmpfs" || mount.root == "/dev/null") {
      return true;
    }
    return mount_flags::is_read_only(mount.flags);
  }

  static bool is_protected(const std::string& path,
                           const RuntimeMount& mount) {
    if (mount.mount_point == path && is_mask_mount(path, mount)) {
      return true;
    }
    return mount_flags::is_read_only(mount.flags) &&
           mount.mount_point != "/";
  }

  void audit_peer_groups(std::vector<Finding>& output) const {
    struct PeerLocation {
      std::size_t namespace_index;
      std::string mount_point;
      std::string root;
    };
    std::map<PeerGroupId, std::vector<PeerLocation>> groups;
    for (std::size_t namespace_index = 0U;
         namespace_index < namespaces_.size(); ++namespace_index) {
      for (const RuntimeMount& mount : namespaces_[namespace_index].mounts) {
        if (!mount.alive || mount.peer_group_id == kNoPeerGroup) {
          continue;
        }
        groups[mount.peer_group_id].push_back(
            PeerLocation{namespace_index, mount.mount_point, mount.root});
      }
    }

    for (const auto& group : groups) {
      std::set<std::size_t> namespaces_in_group;
      std::set<std::string> roots;
      for (const PeerLocation& location : group.second) {
        namespaces_in_group.insert(location.namespace_index);
        roots.insert(location.root);
      }
      if (roots.size() > 1U) {
        output.push_back(make_finding(
            Severity::kWarning, FindingCode::kPeerGroupRootMismatch,
            namespaces_[group.second.front().namespace_index].id,
            group.second.front().mount_point,
            "peer mounts in group " + std::to_string(group.first) +
                " expose different root subpaths"));
      }
      if (!options_.flag_cross_namespace_peer_groups ||
          namespaces_in_group.size() <= 1U) {
        continue;
      }

      const std::size_t report_namespace = *namespaces_in_group.begin();
      output.push_back(make_finding(
          Severity::kCritical,
          FindingCode::kSharedPeerGroupAcrossNamespaces,
          namespaces_[report_namespace].id, group.second.front().mount_point,
          "peer group " + std::to_string(group.first) +
              " spans multiple namespaces and can propagate mount events "
              "across isolation boundaries"));
    }
  }

  void audit_master_links(std::vector<Finding>& output) const {
    std::set<PeerGroupId> existing_peer_groups;
    for (const NamespaceRuntime& ns : namespaces_) {
      for (const RuntimeMount& mount : ns.mounts) {
        if (mount.alive && mount.peer_group_id != kNoPeerGroup) {
          existing_peer_groups.insert(mount.peer_group_id);
        }
      }
    }

    std::map<PeerGroupId, std::set<PeerGroupId>> graph;
    for (const NamespaceRuntime& ns : namespaces_) {
      for (const RuntimeMount& mount : ns.mounts) {
        if (!mount.alive || mount.master_id == kNoPeerGroup) {
          continue;
        }
        if (existing_peer_groups.find(mount.master_id) ==
            existing_peer_groups.end()) {
          output.push_back(make_finding(
              Severity::kWarning, FindingCode::kDanglingMaster, ns.id,
              mount.mount_point,
              "mount references master peer group " +
                  std::to_string(mount.master_id) +
                  " but no such peer group exists"));
        }
        if (mount.peer_group_id != kNoPeerGroup) {
          graph[mount.master_id].insert(mount.peer_group_id);
        }
      }
    }

    std::map<PeerGroupId, int> color;
    std::function<bool(PeerGroupId)> visit = [&](PeerGroupId group) {
      color[group] = 1;
      const auto edges = graph.find(group);
      if (edges != graph.end()) {
        for (const PeerGroupId next : edges->second) {
          if (color[next] == 1) {
            return true;
          }
          if (color[next] == 0 && visit(next)) {
            return true;
          }
        }
      }
      color[group] = 2;
      return false;
    };

    for (const auto& node : graph) {
      if (color[node.first] == 0 && visit(node.first)) {
        output.push_back(make_finding(
            Severity::kCritical, FindingCode::kPropagationCycle,
            namespaces_.front().id, "/",
            "mount propagation master graph contains a cycle"));
        break;
      }
    }
  }

  void audit_sensitive_paths(std::vector<Finding>& output) const {
    if (!options_.audit_sensitive_paths) {
      return;
    }
    for (const NamespaceRuntime& ns : namespaces_) {
      if (ns.is_host) {
        continue;
      }
      for (const std::string& path : options_.sensitive_paths) {
        const MountLookup cover = covering(ns, path);
        if (!cover.found()) {
          continue;
        }
        const RuntimeMount& mount = ns.mounts[cover.index];
        if (is_host_sensitive(path, mount) && !is_protected(path, mount)) {
          output.push_back(make_finding(
              Severity::kHigh, FindingCode::kSensitivePathExposed, ns.id, path,
              "writable " + mount.filesystem + " mount at " +
                  mount.mount_point +
                  " exposes a sensitive host path inside the namespace"));
        }
      }
    }
  }

  void audit_masks(std::vector<Finding>& output) const {
    for (const NamespaceRuntime& ns : namespaces_) {
      for (const std::string& mask_path : ns.masked_paths) {
        const MountLookup exact = topmost_exact_raw(ns, mask_path);
        if (!exact.found()) {
          output.push_back(make_finding(
              Severity::kHigh, FindingCode::kMaskNotEffective, ns.id,
              mask_path,
              "declared masked path has no visible masking mount"));
          continue;
        }
        if (!is_visible_mount(ns, exact.index)) {
          output.push_back(make_finding(
              Severity::kCritical, FindingCode::kMaskShadowed, ns.id,
              mask_path,
              "a later ancestor mount hides the declared mask"));
          continue;
        }

        const RuntimeMount& mask = ns.mounts[exact.index];
        if (!is_mask_mount(mask_path, mask)) {
          output.push_back(make_finding(
              Severity::kHigh, FindingCode::kMaskNotEffective, ns.id,
              mask_path,
              "topmost mount is writable or is not a null/tmpfs mask"));
        }

        for (std::size_t index = 0U; index < ns.mounts.size(); ++index) {
          const RuntimeMount& candidate = ns.mounts[index];
          if (!is_visible_mount(ns, index) ||
              candidate.mount_id == mask.mount_id) {
            continue;
          }
          if (candidate.order > mask.order &&
              candidate.mount_point != mask_path &&
              path_util::is_prefix(candidate.mount_point, mask_path) &&
              !mount_flags::is_read_only(candidate.flags)) {
            output.push_back(make_finding(
                Severity::kCritical, FindingCode::kMaskShadowed, ns.id,
                mask_path,
                "a later writable mount at " + candidate.mount_point +
                    " hides the declared mask"));
          }
          if (candidate.order > mask.order &&
              path_util::is_prefix(mask_path, candidate.mount_point) &&
              !mount_flags::is_read_only(candidate.flags)) {
            const std::string filesystem =
                lower_ascii(candidate.filesystem);
            if (filesystem != "tmpfs" && filesystem != "devnull" &&
                filesystem != "null") {
              output.push_back(make_finding(
                  Severity::kCritical, FindingCode::kMaskBypassedBySubpath,
                  ns.id, candidate.mount_point,
                  "writable submount under a masked directory bypasses the "
                  "read-only mask"));
            }
          }
        }
      }
    }
  }

  void audit_read_only_binds(std::vector<Finding>& output) const {
    if (!options_.require_read_only_remount) {
      return;
    }
    for (const NamespaceRuntime& ns : namespaces_) {
      for (const RuntimeMount& mount : ns.mounts) {
        if (!mount.alive || !mount.pending_read_only_remount) {
          continue;
        }
        output.push_back(make_finding(
            Severity::kHigh, FindingCode::kReadOnlyBindMissingRemount, ns.id,
            mount.mount_point,
            "bind mount requested read-only access but was not followed by "
            "MS_REMOUNT|MS_RDONLY, so the clone remains writable"));
      }
    }
  }

  void audit_pivots(std::vector<Finding>& output) const {
    if (!options_.require_pivot_root_detach) {
      return;
    }
    for (const PivotRecord& pivot : pivots_) {
      if (pivot.detached) {
        continue;
      }
      output.push_back(make_finding(
          Severity::kCritical, FindingCode::kPivotOldRootNotDetached,
          namespaces_[pivot.namespace_index].id, pivot.old_root_path,
          "pivot_root retained the old root mount; an open directory fd can "
          "still reach the host mount tree (use MNT_DETACH)"));
    }
  }

  AuditOptions options_;
  PathNormalizer normalizer_;
  PathNormalizer root_normalizer_;
  std::vector<NamespaceRuntime> namespaces_;
  std::map<std::string, std::size_t> namespace_index_;
  std::vector<Diagnostic> diagnostics_;
  std::vector<Finding> findings_;
  std::vector<PivotRecord> pivots_;
  std::uint64_t next_order_{0};
  PeerGroupId next_peer_group_{1};
  bool valid_{false};
};

AuditEngine::AuditEngine(std::vector<NamespaceSpec> namespaces,
                         AuditOptions options)
    : impl_(std::make_unique<Impl>(std::move(namespaces), std::move(options))) {}

AuditEngine::~AuditEngine() = default;

AuditEngine::AuditEngine(AuditEngine&& other) noexcept = default;

AuditEngine& AuditEngine::operator=(AuditEngine&& other) noexcept = default;

bool AuditEngine::valid() const noexcept {
  return impl_ != nullptr && impl_->valid();
}

const std::vector<Diagnostic>& AuditEngine::diagnostics() const noexcept {
  static const std::vector<Diagnostic> empty;
  return impl_ == nullptr ? empty : impl_->diagnostics();
}

OperationResult AuditEngine::apply(const MountOperation& operation) {
  if (impl_ == nullptr) {
    OperationResult result;
    result.error = "engine has been moved from";
    return result;
  }
  return impl_->apply(operation);
}

AuditReport AuditEngine::audit() const {
  return impl_ == nullptr ? AuditReport{} : impl_->audit();
}

std::vector<MountState> AuditEngine::mounts(
    const std::string& namespace_id) const {
  return impl_ == nullptr ? std::vector<MountState>{}
                          : impl_->mounts(namespace_id);
}

bool AuditEngine::has_namespace(const std::string& namespace_id) const {
  return impl_ != nullptr && impl_->has_namespace(namespace_id);
}

}  // namespace mountguard
