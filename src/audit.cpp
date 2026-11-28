#include "landlock_sim/audit.hpp"

#include <algorithm>
#include <optional>
#include <set>
#include <sstream>
#include <utility>

namespace landlock_sim {
namespace {

std::vector<FsAccess> access_bits(AccessMask mask) {
  std::vector<FsAccess> result;
  for (std::uint8_t bit_index = 0u; bit_index < 15u; ++bit_index) {
    const AccessMask bit = 1u << bit_index;
    if ((mask & bit) != 0u) {
      result.push_back(static_cast<FsAccess>(bit));
    }
  }
  return result;
}

std::optional<Operation> operation_for_access(FsAccess access,
                                              NodeKind kind) {
  const bool directory = kind == NodeKind::kDirectory;
  switch (access) {
    case FsAccess::kReadFile:
      return directory ? std::nullopt : std::optional<Operation>(Operation::kReadFile);
    case FsAccess::kWriteFile:
      return directory ? std::nullopt
                       : std::optional<Operation>(Operation::kWriteFile);
    case FsAccess::kExecute:
      return directory ? std::nullopt
                       : std::optional<Operation>(Operation::kExecute);
    case FsAccess::kReadDir:
      return directory ? std::optional<Operation>(Operation::kReadDir)
                       : std::nullopt;
    case FsAccess::kRemoveFile:
      return directory ? std::nullopt
                       : std::optional<Operation>(Operation::kRemoveFile);
    case FsAccess::kRemoveDir:
      return directory ? std::optional<Operation>(Operation::kRemoveDir)
                       : std::nullopt;
    case FsAccess::kTruncate:
      return directory ? std::nullopt
                       : std::optional<Operation>(Operation::kTruncate);
    case FsAccess::kMakeChar:
    case FsAccess::kMakeDir:
    case FsAccess::kMakeReg:
    case FsAccess::kMakeSock:
    case FsAccess::kMakeFifo:
    case FsAccess::kMakeBlock:
    case FsAccess::kMakeSym:
    case FsAccess::kRefer:
      return std::nullopt;
  }
  return std::nullopt;
}

std::string weak_layer_detail(const Decision& decision, FsAccess access,
                              std::vector<std::size_t>* weak_layers) {
  std::ostringstream output;
  bool any = false;
  for (const LayerDecision& layer : decision.layers) {
    bool mentioned = false;
    for (const SiteCheck& site : layer.sites) {
      if ((site.requested & mask_of(access)) == 0u) {
        continue;
      }
      if ((site.default_allowed & mask_of(access)) != 0u) {
        output << "layer " << layer.index << " does not handle "
               << to_string(access) << " (default allow)";
        mentioned = true;
        any = true;
        break;
      }
      if ((site.explicitly_granted & mask_of(access)) != 0u) {
        output << "layer " << layer.index << " explicitly grants "
               << to_string(access) << " at " << site.path;
        mentioned = true;
        any = true;
        break;
      }
    }
    if (mentioned) {
      if (std::find(weak_layers->begin(), weak_layers->end(), layer.index) ==
          weak_layers->end()) {
        weak_layers->push_back(layer.index);
      }
      output << "; ";
    }
  }
  if (!any) {
    output << "no governing layer explicitly blocks the operation";
    for (const LayerDecision& layer : decision.layers) {
      weak_layers->push_back(layer.index);
    }
  } else {
    const std::string text = output.str();
    if (!text.empty() && text.size() >= 2u) {
      // Drop the trailing separator without changing layer accounting.
      return text.substr(0, text.size() - 2u);
    }
  }
  return output.str();
}

std::string rename_layer_detail(const Decision& decision,
                                std::vector<std::size_t>* weak_layers) {
  std::ostringstream output;
  for (const LayerDecision& layer : decision.layers) {
    bool permits_refer = false;
    bool default_refer = false;
    for (const SiteCheck& site : layer.sites) {
      if ((site.requested & kAccessRefer) == 0u) {
        continue;
      }
      if ((site.default_allowed & kAccessRefer) != 0u) {
        default_refer = true;
      }
      if ((site.explicitly_granted & kAccessRefer) != 0u) {
        permits_refer = true;
      }
    }
    if (permits_refer || default_refer || layer.sites.empty()) {
      weak_layers->push_back(layer.index);
    }
    output << "layer " << layer.index << " ("
           << landlock_sim::to_string(layer.abi) << ") ";
    if (default_refer) {
      output << "does not enforce REFER and permits the reparenting";
    } else if (permits_refer) {
      output << "explicitly grants REFER and accepts the destination "
                "permission set";
    } else {
      output << "does not deny the cross-directory operation";
    }
    if (layer.escalation_gain != 0u) {
      output << ", escalation gain " << to_string(layer.escalation_gain);
    }
    output << "; ";
  }
  return output.str();
}

void append_unique(std::set<std::string>* keys,
                   std::vector<AuditViolation>* violations,
                   const std::string& assertion_id, IsolationKind kind,
                   const std::string& key, AuditViolation violation) {
  if (keys->find(key) != keys->end()) {
    return;
  }
  keys->insert(key);
  violation.assertion_id = assertion_id;
  violation.kind = kind;
  violations->push_back(std::move(violation));
}

std::vector<std::string> aliases_to_node(const FsTree& tree, NodeId target) {
  std::vector<std::string> result;
  for (const std::string& path : tree.enumerate_paths()) {
    const Result<ResolvedPath> resolved = tree.resolve(path);
    if (resolved && resolved.value().node == target) {
      result.push_back(path);
    }
  }
  return result;
}

void audit_path_assertion(const FsTree& tree, const Domain& domain,
                          const IsolationAssertion& assertion,
                          std::set<std::string>* keys,
                          std::vector<AuditViolation>* violations) {
  const Result<ResolvedPath> target = tree.resolve(assertion.path);
  if (!target) {
    return;
  }
  const std::vector<std::string> aliases =
      aliases_to_node(tree, target.value().node);
  for (const FsAccess access : access_bits(assertion.forbidden_access)) {
    const bool removal = access == FsAccess::kRemoveFile ||
                         access == FsAccess::kRemoveDir;
    NodeKind target_kind = tree.node(target.value().node).kind;
    if (removal) {
      ResolveOptions nofollow_options;
      nofollow_options.final_symlink = ResolveMode::kNoFollowFinalSymlink;
      const Result<ResolvedPath> nofollow =
          tree.resolve(assertion.path, nofollow_options);
      if (!nofollow) {
        continue;
      }
      target_kind = tree.node(nofollow.value().node).kind;
    }
    const std::optional<Operation> operation =
        operation_for_access(access, target_kind);
    if (!operation.has_value()) {
      continue;
    }
    const std::vector<std::string> candidate_paths =
        removal ? std::vector<std::string>{assertion.path} : aliases;
    for (const std::string& candidate : candidate_paths) {
      OperationRequest request;
      request.operation = operation.value();
      request.source = candidate;
      const Result<Decision> checked = domain.check(tree, request);
      if (!checked || !checked.value().allowed) {
        continue;
      }
      const Decision& decision = checked.value();
      std::vector<std::size_t> weak_layers;
      const std::string detail =
          weak_layer_detail(decision, access, &weak_layers);
      AuditViolation violation;
      violation.operation = to_string(operation.value());
      violation.requested_path = candidate;
      const Result<ResolvedPath> resolved_candidate = tree.resolve(candidate);
      violation.resolved_path = resolved_candidate
                                    ? resolved_candidate.value().canonical_path
                                    : decision.source;
      violation.weak_layers = weak_layers;
      violation.detail = detail;
      const std::string key =
          assertion.id + "|" + violation.operation + "|" + candidate;
      append_unique(keys, violations, assertion.id, assertion.kind, key,
                    std::move(violation));
    }
  }
}

void audit_escape_assertion(const FsTree& tree, const Domain& domain,
                            const IsolationAssertion& assertion,
                            std::set<std::string>* keys,
                            std::vector<AuditViolation>* violations) {
  const Result<ResolvedPath> root = tree.resolve(assertion.path);
  if (!root) {
    return;
  }
  const NodeId root_node = root.value().node;
  const std::vector<NodeId> subtree_nodes = tree.subtree(root_node);
  const std::set<std::size_t> subtree(subtree_nodes.begin(),
                                      subtree_nodes.end());
  for (const std::string& candidate : tree.enumerate_paths()) {
    if (!is_path_within(candidate, assertion.path)) {
      continue;
    }
    const Result<ResolvedPath> followed = tree.resolve(candidate);
    if (!followed) {
      continue;
    }
    const NodeKind resolved_kind = tree.node(followed.value().node).kind;
    for (const FsAccess access : access_bits(assertion.forbidden_access)) {
      const std::optional<Operation> operation =
          operation_for_access(access, resolved_kind);
      if (!operation.has_value()) {
        continue;
      }
      NodeId escape_boundary = followed.value().node;
      if (is_remove_operation(operation.value())) {
        ResolveOptions nofollow_options;
        nofollow_options.final_symlink = ResolveMode::kNoFollowFinalSymlink;
        const Result<ResolvedPath> nofollow =
            tree.resolve(candidate, nofollow_options);
        if (!nofollow) {
          continue;
        }
        escape_boundary = nofollow.value().parent;
      }
      if (subtree.find(escape_boundary) != subtree.end()) {
        continue;
      }
      OperationRequest request;
      request.operation = operation.value();
      request.source = candidate;
      const Result<Decision> checked = domain.check(tree, request);
      if (!checked || !checked.value().allowed) {
        continue;
      }
      const Decision& decision = checked.value();
      std::vector<std::size_t> weak_layers;
      const std::string detail =
          weak_layer_detail(decision, access, &weak_layers);
      AuditViolation violation;
      violation.operation = to_string(operation.value());
      violation.requested_path = candidate;
      violation.resolved_path = followed.value().canonical_path;
      violation.weak_layers = weak_layers;
      violation.detail = "escapes " + assertion.path + " to " +
                         violation.resolved_path + "; " + detail;
      const std::string key =
          assertion.id + "|" + violation.operation + "|" + candidate;
      append_unique(keys, violations, assertion.id, assertion.kind, key,
                    std::move(violation));
    }
  }
}

void audit_reparent_assertion(const FsTree& tree, const Domain& domain,
                              const IsolationAssertion& assertion,
                              bool link_operation,
                              std::set<std::string>* keys,
                              std::vector<AuditViolation>* violations) {
  const Result<ResolvedPath> source_root = tree.resolve(assertion.path);
  const Result<ResolvedPath> destination_root =
      tree.resolve(assertion.destination_root);
  if (!source_root || !destination_root) {
    return;
  }
  const NodeId source_root_node = source_root.value().node;
  const NodeId destination_root_node = destination_root.value().node;
  if (tree.node(destination_root_node).kind != NodeKind::kDirectory ||
      tree.node(source_root_node).kind != NodeKind::kDirectory) {
    return;
  }

  std::vector<NodeId> destinations;
  for (const NodeId candidate : tree.subtree(destination_root_node)) {
    if (tree.node(candidate).kind == NodeKind::kDirectory) {
      destinations.push_back(candidate);
    }
  }

  for (const NodeId source : tree.subtree(source_root_node)) {
    const Node& source_node = tree.node(source);
    if (source_node.mount_target.has_value()) {
      continue;
    }
    if (link_operation && source_node.kind == NodeKind::kDirectory) {
      continue;
    }
    const std::string source_path = tree.path_of(source);
    for (const NodeId destination : destinations) {
      if (source_node.parent == destination) {
        continue;
      }
      if (tree.node(source).kind == NodeKind::kDirectory &&
          tree.contains(source, destination)) {
        continue;
      }
      const std::string destination_path =
          join_path(tree.path_of(destination), source_node.name);
      OperationRequest request;
      request.operation =
          link_operation ? Operation::kLink : Operation::kRename;
      request.source = source_path;
      request.destination = destination_path;
      const Result<Decision> checked = domain.check(tree, request);
      if (!checked || !checked.value().allowed) {
        continue;
      }
      const Decision& decision = checked.value();
      std::vector<std::size_t> weak_layers;
      const std::string detail = rename_layer_detail(decision, &weak_layers);
      AuditViolation violation;
      violation.operation = to_string(request.operation);
      violation.requested_path = source_path;
      violation.resolved_path = destination_path;
      violation.weak_layers = weak_layers;
      violation.detail = detail;
      const std::string key = assertion.id + "|" + violation.operation + "|" +
                              source_path + "|" + destination_path;
      append_unique(keys, violations, assertion.id, assertion.kind, key,
                    std::move(violation));
    }
  }
}

}  // namespace

std::string to_string(IsolationKind kind) noexcept {
  switch (kind) {
    case IsolationKind::kDenyPathAccess:
      return "deny-path-access";
    case IsolationKind::kDenyEscape:
      return "deny-escape";
    case IsolationKind::kDenyRenameGain:
      return "deny-rename-gain";
    case IsolationKind::kDenyLinkGain:
      return "deny-link-gain";
  }
  return "unknown-assertion";
}

std::string AuditReport::to_string() const {
  std::ostringstream output;
  if (violations.empty()) {
    output << "clean: no isolation assertion was violated";
    return output.str();
  }
  output << violations.size() << " isolation violation(s)";
  for (const AuditViolation& violation : violations) {
    output << "\n[" << violation.assertion_id << "] "
           << landlock_sim::to_string(violation.kind) << ": "
           << violation.operation;
    if (!violation.requested_path.empty()) {
      output << " " << violation.requested_path;
    }
    if (!violation.resolved_path.empty() &&
        violation.resolved_path != violation.requested_path) {
      output << " -> " << violation.resolved_path;
    }
    output << "\n  weak layers:";
    if (violation.weak_layers.empty()) {
      output << " <none>";
    } else {
      for (const std::size_t layer : violation.weak_layers) {
        output << " " << layer;
      }
    }
    output << "\n  " << violation.detail;
  }
  return output.str();
}

AuditReport audit(const FsTree& tree, const Domain& domain,
                  const std::vector<IsolationAssertion>& assertions) {
  AuditReport report;
  std::set<std::string> keys;
  for (const IsolationAssertion& assertion : assertions) {
    switch (assertion.kind) {
      case IsolationKind::kDenyPathAccess:
        audit_path_assertion(tree, domain, assertion, &keys,
                             &report.violations);
        break;
      case IsolationKind::kDenyEscape:
        audit_escape_assertion(tree, domain, assertion, &keys,
                               &report.violations);
        break;
      case IsolationKind::kDenyRenameGain:
        audit_reparent_assertion(tree, domain, assertion, false, &keys,
                                 &report.violations);
        break;
      case IsolationKind::kDenyLinkGain:
        audit_reparent_assertion(tree, domain, assertion, true, &keys,
                                 &report.violations);
        break;
    }
  }
  return report;
}

}  // namespace landlock_sim
