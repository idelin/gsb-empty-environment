#include "landlock_sim/rules.hpp"

#include <algorithm>
#include <array>
#include <optional>
#include <sstream>
#include <utility>

namespace landlock_sim {
namespace {

struct InternalSite {
  CheckSite site = CheckSite::kObject;
  std::string path;
  std::vector<NodeId> chain;
  AccessMask requested = 0u;
};

struct PreparedOperation {
  std::string operation;
  std::string source;
  std::string destination;
  std::vector<InternalSite> sites;
  bool reparenting = false;
  NodeId moved_root = kInvalidNode;
  NodeId source_parent = kInvalidNode;
  NodeId destination_parent = kInvalidNode;
};

AccessMask make_right_for(NodeKind kind) noexcept {
  switch (kind) {
    case NodeKind::kDirectory:
      return kAccessMakeDir;
    case NodeKind::kRegularFile:
      return kAccessMakeReg;
    case NodeKind::kSymlink:
      return kAccessMakeSym;
    case NodeKind::kCharDevice:
      return kAccessMakeChar;
    case NodeKind::kBlockDevice:
      return kAccessMakeBlock;
    case NodeKind::kSocket:
      return kAccessMakeSock;
    case NodeKind::kFifo:
      return kAccessMakeFifo;
  }
  return 0u;
}

AccessMask remove_right_for(NodeKind kind) noexcept {
  return kind == NodeKind::kDirectory ? kAccessRemoveDir : kAccessRemoveFile;
}

std::vector<NodeId> destination_chain(const FsTree& tree, NodeId node,
                                      NodeId moved_root,
                                      NodeId destination_parent) {
  std::vector<NodeId> result;
  NodeId current = node;
  while (current != kInvalidNode && current < tree.node_count()) {
    result.push_back(current);
    if (current == moved_root) {
      break;
    }
    current = tree.node(current).parent;
  }
  const std::vector<NodeId> parent_chain = tree.access_chain(destination_parent);
  result.insert(result.end(), parent_chain.begin(), parent_chain.end());
  return result;
}

std::string site_reason(const SiteCheck& site, bool handled) {
  std::ostringstream output;
  output << to_string(site.site) << " " << site.path << ": ";
  if (site.denied != 0u) {
    output << "denied " << to_string(site.denied);
    return output.str();
  }
  if (site.default_allowed != 0u) {
    output << "default-allowed " << to_string(site.default_allowed);
    if (site.explicitly_granted != 0u) {
      output << ", explicit " << to_string(site.explicitly_granted);
    }
    return output.str();
  }
  if (!handled && site.requested != 0u) {
    output << "not-handled/default-allowed " << to_string(site.requested);
  } else {
    output << "explicitly-granted " << to_string(site.explicitly_granted);
  }
  return output.str();
}

Result<PreparedOperation> prepare_operation(const FsTree& tree,
                                            const OperationRequest& request) {
  PreparedOperation prepared;
  prepared.operation = to_string(request.operation);
  prepared.source = request.source;
  prepared.destination = request.destination;

  if (request.source.empty()) {
    return Error{ErrorCode::kInvalidArgument, "source path is empty"};
  }

  switch (request.operation) {
    case Operation::kReadFile:
    case Operation::kWriteFile:
    case Operation::kExecute:
    case Operation::kReadDir:
    case Operation::kTruncate: {
      ResolveOptions options;
      options.final_symlink = request.follow_final_symlink
                                  ? ResolveMode::kFollowFinalSymlink
                                  : ResolveMode::kNoFollowFinalSymlink;
      const Result<ResolvedPath> resolved = tree.resolve(request.source, options);
      if (!resolved) {
        return resolved.error();
      }
      const NodeKind kind = tree.node(resolved.value().node).kind;
      AccessMask access = 0u;
      switch (request.operation) {
        case Operation::kReadFile:
          access = kAccessReadFile;
          if (kind == NodeKind::kDirectory) {
            return Error{ErrorCode::kWrongNodeKind, "read_file target is a directory"};
          }
          break;
        case Operation::kWriteFile:
          access = kAccessWriteFile;
          if (kind == NodeKind::kDirectory) {
            return Error{ErrorCode::kWrongNodeKind,
                         "write_file target is a directory"};
          }
          break;
        case Operation::kExecute:
          access = kAccessExecute;
          if (kind == NodeKind::kDirectory) {
            return Error{ErrorCode::kWrongNodeKind,
                         "execute target is a directory"};
          }
          break;
        case Operation::kReadDir:
          access = kAccessReadDir;
          if (kind != NodeKind::kDirectory) {
            return Error{ErrorCode::kWrongNodeKind,
                         "read_dir target is not a directory"};
          }
          break;
        case Operation::kTruncate:
          access = kAccessTruncate;
          if (kind == NodeKind::kDirectory) {
            return Error{ErrorCode::kWrongNodeKind,
                         "truncate target is a directory"};
          }
          break;
        default:
          break;
      }
      prepared.sites.push_back(InternalSite{
          CheckSite::kObject, resolved.value().requested,
          tree.access_chain(resolved.value().node), access});
      return prepared;
    }
    case Operation::kRemoveFile:
    case Operation::kRemoveDir: {
      const std::optional<ParentPath> split =
          split_parent_path(request.source);
      if (!split.has_value()) {
        return Error{ErrorCode::kInvalidArgument,
                     "remove target must be a leaf path"};
      }
      ResolveOptions options;
      options.final_symlink = ResolveMode::kNoFollowFinalSymlink;
      const Result<ResolvedPath> resolved = tree.resolve(request.source, options);
      if (!resolved) {
        return resolved.error();
      }
      const NodeKind kind = tree.node(resolved.value().node).kind;
      if (request.operation == Operation::kRemoveDir &&
          kind != NodeKind::kDirectory) {
        return Error{ErrorCode::kWrongNodeKind,
                     "remove_dir target is not a directory"};
      }
      if (request.operation == Operation::kRemoveFile &&
          kind == NodeKind::kDirectory) {
        return Error{ErrorCode::kWrongNodeKind,
                     "remove_file target is a directory"};
      }
      prepared.sites.push_back(InternalSite{
          CheckSite::kSourceParent,
          tree.path_of(resolved.value().parent),
          tree.access_chain(resolved.value().parent),
          remove_right_for(kind)});
      return prepared;
    }
    case Operation::kMakeChar:
    case Operation::kMakeDir:
    case Operation::kMakeReg:
    case Operation::kMakeSock:
    case Operation::kMakeFifo:
    case Operation::kMakeBlock:
    case Operation::kMakeSym: {
      const std::optional<ParentPath> split =
          split_parent_path(request.source);
      if (!split.has_value()) {
        return Error{ErrorCode::kInvalidArgument,
                     "creation target must be a leaf path"};
      }
      const Result<ResolvedPath> resolved = tree.resolve(split->parent);
      if (!resolved) {
        return resolved.error();
      }
      const Node& parent_node = tree.node(resolved.value().node);
      if (parent_node.kind != NodeKind::kDirectory) {
        return Error{ErrorCode::kNotDirectory,
                     "creation parent is not a directory"};
      }
      if (parent_node.children.find(split->name) != parent_node.children.end()) {
        return Error{ErrorCode::kAlreadyExists,
                     "creation target already exists: " + request.source};
      }
      AccessMask access = 0u;
      switch (request.operation) {
        case Operation::kMakeChar:
          access = kAccessMakeChar;
          break;
        case Operation::kMakeDir:
          access = kAccessMakeDir;
          break;
        case Operation::kMakeReg:
          access = kAccessMakeReg;
          break;
        case Operation::kMakeSock:
          access = kAccessMakeSock;
          break;
        case Operation::kMakeFifo:
          access = kAccessMakeFifo;
          break;
        case Operation::kMakeBlock:
          access = kAccessMakeBlock;
          break;
        case Operation::kMakeSym:
          access = kAccessMakeSym;
          break;
        default:
          break;
      }
      prepared.sites.push_back(InternalSite{
          CheckSite::kDestinationParent, resolved.value().requested,
          tree.access_chain(resolved.value().node), access});
      return prepared;
    }
    case Operation::kRename:
    case Operation::kLink: {
      if (request.destination.empty()) {
        return Error{ErrorCode::kInvalidArgument,
                     "destination path is empty"};
      }
      const std::optional<ParentPath> source_split =
          split_parent_path(request.source);
      const std::optional<ParentPath> destination_split =
          split_parent_path(request.destination);
      if (!source_split.has_value() || !destination_split.has_value()) {
        return Error{ErrorCode::kInvalidArgument,
                     "rename/link paths must be leaf paths"};
      }
      const Result<ResolvedPath> source_parent =
          tree.resolve(source_split->parent);
      if (!source_parent) {
        return source_parent.error();
      }
      const Result<ResolvedPath> destination_parent =
          tree.resolve(destination_split->parent);
      if (!destination_parent) {
        return destination_parent.error();
      }
      if (tree.node(source_parent.value().node).kind != NodeKind::kDirectory ||
          tree.node(destination_parent.value().node).kind !=
              NodeKind::kDirectory) {
        return Error{ErrorCode::kNotDirectory,
                     "rename/link parents must be directories"};
      }
      const auto source_entry =
          tree.node(source_parent.value().node).children.find(source_split->name);
      if (source_entry ==
          tree.node(source_parent.value().node).children.end()) {
        return Error{ErrorCode::kPathNotFound,
                     "rename/link source does not exist: " + request.source};
      }
      const NodeId source_node = source_entry->second;
      const Node& source_value = tree.node(source_node);
      if (request.operation == Operation::kLink &&
          source_value.kind == NodeKind::kDirectory) {
        return Error{ErrorCode::kWrongNodeKind,
                     "hard-linking a directory is not permitted"};
      }
      if (source_value.mount_target.has_value()) {
        return Error{ErrorCode::kInvalidOperation,
                     "cannot rename or link a mount point"};
      }
      if (source_value.kind == NodeKind::kDirectory &&
          tree.contains(source_node, destination_parent.value().node)) {
        return Error{ErrorCode::kInvalidOperation,
                     "cannot move a directory into its own subtree"};
      }

      const NodeId source_parent_id = source_parent.value().node;
      const NodeId destination_parent_id = destination_parent.value().node;
      prepared.source_parent = source_parent_id;
      prepared.destination_parent = destination_parent_id;
      prepared.moved_root = source_node;
      prepared.destination =
          join_path(tree.path_of(destination_parent_id), source_split->name);
      prepared.reparenting = source_parent_id != destination_parent_id;

      const AccessMask remove_right = remove_right_for(source_value.kind);
      const AccessMask make_right = make_right_for(source_value.kind);
      if (prepared.reparenting) {
        prepared.sites.push_back(InternalSite{
            CheckSite::kSourceParent,
            tree.path_of(source_parent_id),
            tree.access_chain(source_parent_id),
            remove_right | kAccessRefer});
        prepared.sites.push_back(InternalSite{
            CheckSite::kDestinationParent,
            tree.path_of(destination_parent_id),
            tree.access_chain(destination_parent_id),
            make_right | kAccessRefer});
      } else {
        prepared.sites.push_back(InternalSite{
            CheckSite::kSourceParent,
            tree.path_of(source_parent_id),
            tree.access_chain(source_parent_id),
            remove_right | make_right});
      }
      return prepared;
    }
  }
  return Error{ErrorCode::kInvalidOperation, "unknown operation"};
}

}  // namespace

std::string to_string(Operation operation) noexcept {
  switch (operation) {
    case Operation::kReadFile:
      return "read_file";
    case Operation::kWriteFile:
      return "write_file";
    case Operation::kExecute:
      return "execute";
    case Operation::kReadDir:
      return "read_dir";
    case Operation::kTruncate:
      return "truncate";
    case Operation::kRemoveFile:
      return "remove_file";
    case Operation::kRemoveDir:
      return "remove_dir";
    case Operation::kMakeChar:
      return "make_char";
    case Operation::kMakeDir:
      return "make_dir";
    case Operation::kMakeReg:
      return "make_reg";
    case Operation::kMakeSock:
      return "make_sock";
    case Operation::kMakeFifo:
      return "make_fifo";
    case Operation::kMakeBlock:
      return "make_block";
    case Operation::kMakeSym:
      return "make_sym";
    case Operation::kRename:
      return "rename";
    case Operation::kLink:
      return "link";
  }
  return "unknown";
}

bool is_make_operation(Operation operation) noexcept {
  return operation == Operation::kMakeChar ||
         operation == Operation::kMakeDir ||
         operation == Operation::kMakeReg ||
         operation == Operation::kMakeSock ||
         operation == Operation::kMakeFifo ||
         operation == Operation::kMakeBlock ||
         operation == Operation::kMakeSym;
}

bool is_remove_operation(Operation operation) noexcept {
  return operation == Operation::kRemoveFile ||
         operation == Operation::kRemoveDir;
}

std::string to_string(CheckSite site) noexcept {
  switch (site) {
    case CheckSite::kObject:
      return "object";
    case CheckSite::kSourceParent:
      return "source-parent";
    case CheckSite::kDestinationParent:
      return "destination-parent";
  }
  return "unknown-site";
}

Result<Layer> Layer::create(const FsTree& tree, const LayerSpec& spec) {
  if (!is_valid_abi(spec.abi)) {
    return Error{ErrorCode::kInvalidAbi, "unsupported Landlock ABI version"};
  }
  const AccessMask supported = abi_supported_access(spec.abi);
  if ((spec.handled_access_fs & ~supported) != 0u) {
    return Error{ErrorCode::kUnsupportedAccess,
                 "handled_access_fs contains rights unavailable in " +
                     to_string(spec.abi) + ": " +
                     to_string(spec.handled_access_fs & ~supported)};
  }

  Layer layer;
  layer.abi_ = spec.abi;
  layer.handled_access_fs_ = spec.handled_access_fs;
  for (const PathRule& rule : spec.rules) {
    if (tree.find_node(rule.node) == nullptr) {
      return Error{ErrorCode::kUnknownNode,
                   "rule references an unknown inode"};
    }
    const AccessMask unsupported = rule.allowed_access & ~supported;
    if (unsupported != 0u) {
      return Error{ErrorCode::kUnsupportedAccess,
                   "rule uses rights unavailable in " + to_string(spec.abi) +
                       ": " + to_string(unsupported)};
    }
    const AccessMask not_handled =
        rule.allowed_access & ~spec.handled_access_fs;
    if (not_handled != 0u) {
      return Error{ErrorCode::kAccessNotHandled,
                   "rule allowed_access is not a subset of the layer's "
                   "handled_access_fs: " +
                       to_string(not_handled)};
    }
    const Node& node = tree.node(rule.node);
    if (node.kind != NodeKind::kDirectory) {
      const AccessMask directory_only =
          rule.allowed_access & directory_only_access();
      if (directory_only != 0u) {
        return Error{ErrorCode::kDirectoryOnlyAccessOnFile,
                     "directory-only rights granted on a " +
                         to_string(node.kind) + ": " +
                         to_string(directory_only)};
      }
    }
    layer.grants_[rule.node] |= rule.allowed_access;
  }
  return layer;
}

AccessMask Layer::rules_on_chain(
    const std::vector<NodeId>& chain) const noexcept {
  AccessMask result = 0u;
  for (const NodeId node : chain) {
    const auto entry = grants_.find(node);
    if (entry != grants_.end()) {
      result |= entry->second;
    }
  }
  return result;
}

AccessMask Layer::effective_mask_on_chain(
    const std::vector<NodeId>& chain) const noexcept {
  const AccessMask explicit_rules = rules_on_chain(chain);
  AccessMask result = 0u;
  for (std::uint8_t bit_index = 0u; bit_index < 15u; ++bit_index) {
    const AccessMask bit = 1u << bit_index;
    const FsAccess access = static_cast<FsAccess>(bit);
    if (access == FsAccess::kRefer) {
      if (!enforces_refer()) {
        result |= bit;
      } else if (can_grant_refer() && has(explicit_rules, access)) {
        result |= bit;
      }
      continue;
    }
    if (!has(handled_access_fs_, access) || has(explicit_rules, access)) {
      result |= bit;
    }
  }
  return result;
}

bool LayerDecision::passed() const noexcept {
  if (escalation_gain != 0u) {
    return false;
  }
  for (const SiteCheck& site : sites) {
    if (!site.passed()) {
      return false;
    }
  }
  return true;
}

AccessMask LayerDecision::denied_access() const noexcept {
  AccessMask result = escalation_gain;
  for (const SiteCheck& site : sites) {
    result |= site.denied;
  }
  return result;
}

bool LayerDecision::handled_bit(FsAccess access) const noexcept {
  if (access == FsAccess::kRefer) {
    return handled_access_fs != 0u;
  }
  return has(handled_access_fs, access);
}

bool Decision::has_failed_layer() const noexcept {
  return std::any_of(layers.begin(), layers.end(),
                     [](const LayerDecision& layer) {
                       return !layer.passed();
                     });
}

std::optional<std::size_t> Decision::first_failed_layer() const noexcept {
  for (const LayerDecision& layer : layers) {
    if (!layer.passed()) {
      return layer.index;
    }
  }
  return std::nullopt;
}

std::vector<std::size_t> Decision::permissive_layers_for(
    AccessMask access) const {
  std::vector<std::size_t> result;
  if (access == 0u) {
    for (const LayerDecision& layer : layers) {
      if (layer.passed()) {
        result.push_back(layer.index);
      }
    }
    return result;
  }
  for (const LayerDecision& layer : layers) {
    AccessMask permitted = 0u;
    for (const SiteCheck& site : layer.sites) {
      permitted |= (site.default_allowed | site.explicitly_granted) & access;
    }
    if ((permitted & access) == access) {
      result.push_back(layer.index);
    }
  }
  return result;
}

std::string Decision::to_string() const {
  std::ostringstream output;
  output << operation;
  if (!source.empty()) {
    output << " " << source;
  }
  if (!destination.empty()) {
    output << " -> " << destination;
  }
  output << (allowed ? ": ALLOWED" : ": DENIED");
  for (const LayerDecision& layer : layers) {
    output << "\n  layer " << layer.index << " ("
           << landlock_sim::to_string(layer.abi)
           << "): " << (layer.passed() ? "pass" : "FAIL");
    for (const SiteCheck& site : layer.sites) {
      output << "\n    " << site_reason(site, layer.handled_access_fs != 0u);
    }
    if (layer.escalation_gain != 0u) {
      output << "\n    reparenting gain "
             << landlock_sim::to_string(layer.escalation_gain)
             << " (" << layer.escalation_detail << ")";
    }
  }
  return output.str();
}

Result<Domain> Domain::create_root(const FsTree& tree, const LayerSpec& spec) {
  Result<Layer> layer = Layer::create(tree, spec);
  if (!layer) {
    return layer.error();
  }
  std::vector<Layer> layers;
  layers.push_back(std::move(layer.value()));
  return Domain(std::move(layers));
}

Result<Domain> Domain::nest(const FsTree& tree, const LayerSpec& spec) const {
  constexpr std::size_t kMaxLandlockLayers = 16u;
  if (layers_.size() >= kMaxLandlockLayers) {
    return Error{ErrorCode::kTooManyLayers,
                 "Landlock domains support at most 16 stacked layers"};
  }
  Result<Layer> layer = Layer::create(tree, spec);
  if (!layer) {
    return layer.error();
  }
  std::vector<Layer> layers = layers_;
  layers.push_back(std::move(layer.value()));
  return Domain(std::move(layers));
}

Result<Decision> Domain::check(const FsTree& tree,
                               const OperationRequest& request) const {
  Result<PreparedOperation> prepared = prepare_operation(tree, request);
  if (!prepared) {
    return prepared.error();
  }
  const PreparedOperation& operation = prepared.value();
  Decision decision;
  decision.operation = operation.operation;
  decision.source = operation.source;
  decision.destination = operation.destination;

  for (std::size_t index = 0; index < layers_.size(); ++index) {
    const Layer& layer = layers_[index];
    LayerDecision layer_decision;
    layer_decision.index = index;
    layer_decision.abi = layer.abi();
    layer_decision.handled_access_fs = layer.handled_access_fs();

    for (const InternalSite& site : operation.sites) {
      SiteCheck site_check;
      site_check.site = site.site;
      site_check.path = site.path;
      site_check.requested = site.requested;
      const AccessMask rules = layer.rules_on_chain(site.chain);
      for (std::uint8_t bit_index = 0u; bit_index < 15u; ++bit_index) {
        const AccessMask bit = 1u << bit_index;
        if ((site.requested & bit) == 0u) {
          continue;
        }
        const FsAccess access = static_cast<FsAccess>(bit);
        bool restricted = false;
        bool grantable = false;
        if (access == FsAccess::kRefer) {
          restricted = layer.enforces_refer();
          grantable = layer.can_grant_refer() && has(rules, access);
        } else {
          restricted = has(layer.handled_access_fs(), access);
          grantable = has(rules, access);
        }
        if (!restricted) {
          site_check.default_allowed |= bit;
        } else if (grantable) {
          site_check.explicitly_granted |= bit;
        } else {
          site_check.denied |= bit;
        }
      }
      layer_decision.sites.push_back(std::move(site_check));
    }

    if (operation.reparenting) {
      for (const NodeId moved_node : tree.subtree(operation.moved_root)) {
        const std::vector<NodeId> source_chain = tree.access_chain(moved_node);
        const std::vector<NodeId> destination_path_chain = destination_chain(
            tree, moved_node, operation.moved_root,
            operation.destination_parent);
        const AccessMask source_mask =
            layer.effective_mask_on_chain(source_chain);
        const AccessMask destination_mask =
            layer.effective_mask_on_chain(destination_path_chain);
        const AccessMask gain = destination_mask & ~source_mask;
        if (gain != 0u) {
          layer_decision.escalation_gain |= gain;
          if (layer_decision.escalation_detail.empty()) {
            layer_decision.escalation_detail =
                "destination grants new access on inode " +
                std::to_string(moved_node) + " (" +
                tree.path_of(moved_node) + ")";
          }
        }
      }
    }
    decision.layers.push_back(std::move(layer_decision));
  }

  decision.allowed = !decision.has_failed_layer();
  return decision;
}

Result<Decision> Domain::check_path(const FsTree& tree, std::string_view path,
                                    AccessMask access,
                                    ResolveMode final_symlink) const {
  if (access == 0u) {
    return Error{ErrorCode::kInvalidArgument, "empty access mask"};
  }
  std::vector<Operation> operations;
  if (has(access, FsAccess::kReadFile)) {
    operations.push_back(Operation::kReadFile);
  }
  if (has(access, FsAccess::kWriteFile)) {
    operations.push_back(Operation::kWriteFile);
  }
  if (has(access, FsAccess::kExecute)) {
    operations.push_back(Operation::kExecute);
  }
  if (has(access, FsAccess::kReadDir)) {
    operations.push_back(Operation::kReadDir);
  }
  if (has(access, FsAccess::kTruncate)) {
    operations.push_back(Operation::kTruncate);
  }
  if (has(access, FsAccess::kRemoveFile)) {
    operations.push_back(Operation::kRemoveFile);
  }
  if (has(access, FsAccess::kRemoveDir)) {
    operations.push_back(Operation::kRemoveDir);
  }
  if (operations.size() != 1u) {
    return Error{ErrorCode::kInvalidOperation,
                 "check_path requires exactly one path-level access right"};
  }
  OperationRequest request;
  request.operation = operations.front();
  request.source = std::string(path);
  request.follow_final_symlink =
      final_symlink == ResolveMode::kFollowFinalSymlink;
  return check(tree, request);
}

}  // namespace landlock_sim
