#include "landlock_sim/tree.hpp"

#include <algorithm>
#include <set>
#include <sstream>
#include <utility>

namespace landlock_sim {
namespace {

std::vector<std::string> split_components(std::string_view path) {
  std::vector<std::string> result;
  std::size_t begin = 0;
  while (begin < path.size()) {
    std::size_t end = path.find('/', begin);
    if (end == std::string_view::npos) {
      end = path.size();
    }
    if (end > begin) {
      result.emplace_back(path.substr(begin, end - begin));
    }
    begin = end + 1;
  }
  return result;
}

bool is_absolute(std::string_view path) noexcept {
  return !path.empty() && path.front() == '/';
}

}  // namespace

std::string to_string(NodeKind kind) noexcept {
  switch (kind) {
    case NodeKind::kDirectory:
      return "directory";
    case NodeKind::kRegularFile:
      return "regular-file";
    case NodeKind::kSymlink:
      return "symlink";
    case NodeKind::kCharDevice:
      return "char-device";
    case NodeKind::kBlockDevice:
      return "block-device";
    case NodeKind::kSocket:
      return "socket";
    case NodeKind::kFifo:
      return "fifo";
  }
  return "unknown";
}

bool is_directory(NodeKind kind) noexcept { return kind == NodeKind::kDirectory; }

std::optional<ParentPath> split_parent_path(std::string_view path) noexcept {
  if (path.empty() || path == "/") {
    return std::nullopt;
  }
  std::string normalized(path);
  while (!normalized.empty() && normalized.back() == '/') {
    normalized.pop_back();
  }
  if (normalized.empty() || normalized == "/") {
    return std::nullopt;
  }
  const std::size_t slash = normalized.find_last_of('/');
  if (slash == std::string::npos) {
    return ParentPath{"/", normalized};
  }
  const std::string name = normalized.substr(slash + 1);
  if (name.empty()) {
    return std::nullopt;
  }
  if (slash == 0) {
    return ParentPath{"/", name};
  }
  return ParentPath{normalized.substr(0, slash), name};
}

std::string join_path(std::string_view parent, std::string_view name) {
  if (parent.empty() || parent == "/") {
    return "/" + std::string(name);
  }
  return std::string(parent) + "/" + std::string(name);
}

bool is_path_within(std::string_view path, std::string_view root) noexcept {
  while (root.size() > 1u && root.back() == '/') {
    root.remove_suffix(1);
  }
  if (root.empty() || root == "/") {
    return !path.empty() && path.front() == '/';
  }
  if (path.size() < root.size() || path.substr(0, root.size()) != root) {
    return false;
  }
  return path.size() == root.size() || path[root.size()] == '/';
}

FsTree::FsTree() {
  root_ = create_node(kInvalidNode, "", NodeKind::kDirectory);
}

NodeId FsTree::create_node(NodeId parent, std::string name, NodeKind kind) {
  const NodeId id = nodes_.size();
  Node node;
  node.id = id;
  node.parent = parent;
  node.kind = kind;
  node.name = std::move(name);
  nodes_.push_back(std::move(node));
  if (parent != kInvalidNode) {
    nodes_[parent].children.emplace(nodes_[id].name, id);
  }
  return id;
}

const Node* FsTree::find_node(NodeId id) const noexcept {
  if (id >= nodes_.size()) {
    return nullptr;
  }
  return &nodes_[id];
}

const Node& FsTree::node(NodeId id) const {
  static const Node kInvalidNodeValue{};
  if (id >= nodes_.size()) {
    return kInvalidNodeValue;
  }
  return nodes_[id];
}

std::vector<NodeId> FsTree::children(NodeId id) const {
  std::vector<NodeId> result;
  const Node* value = find_node(id);
  if (value == nullptr) {
    return result;
  }
  result.reserve(value->children.size());
  for (const auto& entry : value->children) {
    result.push_back(entry.second);
  }
  return result;
}

std::vector<NodeId> FsTree::subtree(NodeId id) const {
  std::vector<NodeId> result;
  if (find_node(id) == nullptr) {
    return result;
  }
  result.push_back(id);
  for (const NodeId child : children(id)) {
    const std::vector<NodeId> child_nodes = subtree(child);
    result.insert(result.end(), child_nodes.begin(), child_nodes.end());
  }
  return result;
}

std::vector<NodeId> FsTree::access_chain(NodeId id) const {
  std::vector<NodeId> result;
  NodeId current = id;
  while (current != kInvalidNode && current < nodes_.size()) {
    result.push_back(current);
    current = nodes_[current].parent;
  }
  return result;
}

bool FsTree::contains(NodeId ancestor, NodeId candidate) const noexcept {
  NodeId current = candidate;
  while (current != kInvalidNode && current < nodes_.size()) {
    if (current == ancestor) {
      return true;
    }
    current = nodes_[current].parent;
  }
  return false;
}

bool FsTree::is_ancestor(NodeId ancestor, NodeId candidate) const noexcept {
  return ancestor != candidate && contains(ancestor, candidate);
}

std::string FsTree::path_of(NodeId id) const {
  if (id == kInvalidNode || id >= nodes_.size()) {
    return "<invalid-path>";
  }
  if (id == root_) {
    return "/";
  }
  std::vector<NodeId> chain;
  NodeId current = id;
  while (current != kInvalidNode && current < nodes_.size()) {
    chain.push_back(current);
    if (current == root_) {
      break;
    }
    current = nodes_[current].parent;
  }
  if (chain.empty() || chain.back() != root_) {
    return "<detached-path>";
  }
  std::string result;
  for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
    if (*it == root_) {
      continue;
    }
    result.push_back('/');
    result += nodes_[*it].name;
  }
  if (result.empty()) {
    return "/";
  }
  return result;
}

std::string FsTree::relative_path(NodeId ancestor, NodeId id) const {
  if (!contains(ancestor, id)) {
    return "<not-descendant>";
  }
  std::vector<NodeId> chain;
  NodeId current = id;
  while (current != kInvalidNode && current < nodes_.size()) {
    if (current == ancestor) {
      break;
    }
    chain.push_back(current);
    current = nodes_[current].parent;
  }
  std::string result;
  for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
    if (!result.empty()) {
      result.push_back('/');
    }
    result += nodes_[*it].name;
  }
  return result;
}

std::vector<MountView> FsTree::mounts() const {
  std::vector<MountView> result;
  for (const Node& value : nodes_) {
    if (value.mount_target.has_value()) {
      result.push_back(MountView{value.id, *value.mount_target, path_of(value.id)});
    }
  }
  return result;
}

std::vector<std::string> FsTree::enumerate_paths() const {
  std::set<std::string> paths;
  std::vector<std::string> pending;
  const auto add_path = [&paths, &pending](std::string path) {
    if (paths.insert(path).second) {
      pending.push_back(std::move(path));
    }
  };
  for (const Node& value : nodes_) {
    add_path(path_of(value.id));
  }

  constexpr std::size_t kMaxEnumeratedPaths = 4096u;
  std::size_t cursor = 0;
  while (cursor < pending.size() && paths.size() < kMaxEnumeratedPaths) {
    const std::string current = pending[cursor];
    ++cursor;
    const Result<ResolvedPath> resolved = resolve(current);
    if (!resolved || nodes_[resolved.value().node].kind != NodeKind::kDirectory) {
      continue;
    }
    for (const NodeId target_node : subtree(resolved.value().node)) {
      const std::string relative =
          relative_path(resolved.value().node, target_node);
      if (!relative.empty()) {
        add_path(join_path(current, relative));
      }
    }
  }
  return std::vector<std::string>(paths.begin(), paths.end());
}

Result<ResolvedPath> FsTree::resolve(std::string_view path,
                                     ResolveOptions options) const {
  if (path.empty()) {
    return Error{ErrorCode::kInvalidArgument, "empty path"};
  }
  std::vector<std::string> pending = split_components(path);
  std::vector<Frame> frames;
  frames.push_back(Frame{root_});
  // Relative paths are interpreted from the virtual filesystem root.

  std::size_t index = 0;
  std::size_t symlink_hops = 0;
  bool followed_symlink = false;
  bool crossed_mount = false;

  while (index < pending.size()) {
    const std::string component = pending[index];
    if (component.empty() || component == ".") {
      ++index;
      continue;
    }
    if (component == "..") {
      if (frames.size() > 1) {
        frames.pop_back();
      }
      ++index;
      continue;
    }

    const NodeId current = frames.back().node;
    const Node* current_node = find_node(current);
    if (current_node == nullptr || current_node->kind != NodeKind::kDirectory) {
      return Error{ErrorCode::kNotDirectory,
                   "component parent is not a directory: " +
                       std::string(path)};
    }
    const auto child_entry = current_node->children.find(component);
    if (child_entry == current_node->children.end()) {
      return Error{ErrorCode::kPathNotFound,
                   "path component not found: " + component};
    }
    const NodeId child = child_entry->second;
    const Node& child_node = nodes_[child];
    const bool final_component = index + 1 == pending.size();

    if (child_node.kind == NodeKind::kSymlink &&
        !(final_component &&
          options.final_symlink == ResolveMode::kNoFollowFinalSymlink)) {
      ++symlink_hops;
      if (symlink_hops > options.max_symlink_hops) {
        return Error{ErrorCode::kSymlinkLoop,
                     "too many symlink expansions while resolving " +
                         std::string(path)};
      }
      if (child_node.symlink_target.empty()) {
        return Error{ErrorCode::kInvalidArgument, "empty symlink target"};
      }
      std::vector<std::string> target_components =
          split_components(child_node.symlink_target);
      std::vector<std::string> remaining;
      remaining.reserve(pending.size() - index - 1);
      for (std::size_t rest = index + 1; rest < pending.size(); ++rest) {
        remaining.push_back(pending[rest]);
      }
      pending = std::move(target_components);
      pending.insert(pending.end(), remaining.begin(), remaining.end());
      index = 0;
      if (is_absolute(child_node.symlink_target)) {
        frames.clear();
        frames.push_back(Frame{root_});
      }
      followed_symlink = true;
      continue;
    }

    if (child_node.mount_target.has_value()) {
      frames.push_back(Frame{child});
      frames.push_back(Frame{*child_node.mount_target});
      crossed_mount = true;
      ++index;
      continue;
    }

    frames.push_back(Frame{child});
    ++index;
  }

  ResolvedPath result;
  result.requested = std::string(path);
  result.node = frames.back().node;
  result.parent = nodes_[result.node].parent;
  result.access_chain = access_chain(result.node);
  result.view_chain.reserve(frames.size());
  for (const Frame& frame : frames) {
    result.view_chain.push_back(frame.node);
  }
  result.canonical_path = path_of(result.node);
  result.followed_symlink = followed_symlink;
  result.crossed_mount = crossed_mount;
  return result;
}

Result<NodeId> FsTree::validate_new_leaf(std::string_view path,
                                         ParentPath* parts,
                                         NodeId* parent) const {
  const std::optional<ParentPath> split = split_parent_path(path);
  if (!split.has_value()) {
    return Error{ErrorCode::kInvalidArgument,
                 "a leaf path below the root is required: " + std::string(path)};
  }
  const Result<ResolvedPath> resolved = resolve(split->parent);
  if (!resolved) {
    return resolved.error();
  }
  const Node* parent_node = find_node(resolved.value().node);
  if (parent_node == nullptr || parent_node->kind != NodeKind::kDirectory) {
    return Error{ErrorCode::kNotDirectory,
                 "parent is not a directory: " + split->parent};
  }
  if (parent_node->children.find(split->name) != parent_node->children.end()) {
    return Error{ErrorCode::kAlreadyExists,
                 "path already exists: " + std::string(path)};
  }
  *parts = *split;
  *parent = resolved.value().node;
  return resolved.value().node;
}

Result<NodeId> FsTree::add_node(std::string_view path, NodeKind kind) {
  ParentPath parts;
  NodeId parent = kInvalidNode;
  const Result<NodeId> validated = validate_new_leaf(path, &parts, &parent);
  if (!validated) {
    return validated.error();
  }
  return create_node(parent, parts.name, kind);
}

Result<NodeId> FsTree::ensure_directory(std::string_view path) {
  if (path.empty()) {
    return Error{ErrorCode::kInvalidArgument, "empty path"};
  }
  if (path == "/") {
    return root_;
  }
  std::vector<std::string> components = split_components(path);
  NodeId current = root_;
  for (const std::string& component : components) {
    if (component == ".") {
      continue;
    }
    if (component == "..") {
      if (current != root_) {
        current = nodes_[current].parent;
      }
      continue;
    }
    Node& directory = nodes_[current];
    if (directory.kind != NodeKind::kDirectory) {
      return Error{ErrorCode::kNotDirectory,
                   "cannot create a directory below a non-directory"};
    }
    const auto existing = directory.children.find(component);
    if (existing == directory.children.end()) {
      current = create_node(current, component, NodeKind::kDirectory);
      continue;
    }
    const NodeId child = existing->second;
    if (nodes_[child].kind != NodeKind::kDirectory) {
      return Error{ErrorCode::kNotDirectory,
                   "path component is not a directory: " + component};
    }
    current = child;
  }
  return current;
}

Result<NodeId> FsTree::add_directory(std::string_view path) {
  return add_node(path, NodeKind::kDirectory);
}

Result<NodeId> FsTree::add_regular_file(std::string_view path) {
  return add_node(path, NodeKind::kRegularFile);
}

Result<NodeId> FsTree::add_symlink(std::string_view path, std::string target) {
  if (target.empty()) {
    return Error{ErrorCode::kInvalidArgument, "empty symlink target"};
  }
  const Result<NodeId> id = add_node(path, NodeKind::kSymlink);
  if (!id) {
    return id.error();
  }
  nodes_[id.value()].symlink_target = std::move(target);
  return id;
}

Result<NodeId> FsTree::add_char_device(std::string_view path) {
  return add_node(path, NodeKind::kCharDevice);
}

Result<NodeId> FsTree::add_block_device(std::string_view path) {
  return add_node(path, NodeKind::kBlockDevice);
}

Result<NodeId> FsTree::add_socket(std::string_view path) {
  return add_node(path, NodeKind::kSocket);
}

Result<NodeId> FsTree::add_fifo(std::string_view path) {
  return add_node(path, NodeKind::kFifo);
}

Result<NodeId> FsTree::add_mount(std::string_view path,
                                 std::string_view target_path) {
  const std::optional<ParentPath> split = split_parent_path(path);
  if (!split.has_value()) {
    return Error{ErrorCode::kInvalidMount,
                 "a mount point below the root is required"};
  }
  Result<ResolvedPath> parent_path = resolve(split->parent);
  if (!parent_path) {
    return parent_path.error();
  }
  const Node* parent_node = find_node(parent_path.value().node);
  if (parent_node == nullptr || parent_node->kind != NodeKind::kDirectory) {
    return Error{ErrorCode::kInvalidMount, "mount parent is not a directory"};
  }

  const Result<ResolvedPath> target = resolve(target_path);
  if (!target) {
    return target.error();
  }
  const Node* target_node = find_node(target.value().node);
  if (target_node == nullptr || target_node->kind != NodeKind::kDirectory) {
    return Error{ErrorCode::kInvalidMount,
                 "mount target must be a directory"};
  }

  NodeId mount_point = kInvalidNode;
  const auto existing = parent_node->children.find(split->name);
  if (existing == parent_node->children.end()) {
    mount_point = create_node(parent_path.value().node, split->name,
                              NodeKind::kDirectory);
  } else {
    mount_point = existing->second;
    if (nodes_[mount_point].kind != NodeKind::kDirectory) {
      return Error{ErrorCode::kInvalidMount,
                   "mount point must be a directory"};
    }
    if (nodes_[mount_point].mount_target.has_value()) {
      return Error{ErrorCode::kInvalidMount,
                   "mount point is already mounted"};
    }
  }

  if (contains(target.value().node, mount_point)) {
    return Error{ErrorCode::kInvalidMount,
                 "mount would introduce a topology cycle"};
  }
  nodes_[mount_point].mount_target = target.value().node;
  return mount_point;
}

}  // namespace landlock_sim
