#ifndef LANDLOCK_SIM_TREE_HPP
#define LANDLOCK_SIM_TREE_HPP

#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "landlock_sim/result.hpp"

namespace landlock_sim {

using NodeId = std::size_t;
inline constexpr NodeId kInvalidNode = static_cast<NodeId>(-1);

enum class NodeKind {
  kDirectory,
  kRegularFile,
  kSymlink,
  kCharDevice,
  kBlockDevice,
  kSocket,
  kFifo,
};

std::string to_string(NodeKind kind) noexcept;
bool is_directory(NodeKind kind) noexcept;

struct Node {
  NodeId id = kInvalidNode;
  NodeId parent = kInvalidNode;
  NodeKind kind = NodeKind::kDirectory;
  std::string name;
  std::map<std::string, NodeId> children;
  std::string symlink_target;
  std::optional<NodeId> mount_target;
};

enum class ResolveMode {
  kFollowFinalSymlink,
  kNoFollowFinalSymlink,
};

struct ResolveOptions {
  ResolveMode final_symlink = ResolveMode::kFollowFinalSymlink;
  std::size_t max_symlink_hops = 40;
};

struct ResolvedPath {
  std::string requested;
  NodeId node = kInvalidNode;
  NodeId parent = kInvalidNode;
  std::vector<NodeId> access_chain;
  std::vector<NodeId> view_chain;
  std::string canonical_path;
  bool followed_symlink = false;
  bool crossed_mount = false;
};

struct MountView {
  NodeId mount_point = kInvalidNode;
  NodeId target = kInvalidNode;
  std::string path;
};

struct ParentPath {
  std::string parent;
  std::string name;
};

std::optional<ParentPath> split_parent_path(std::string_view path) noexcept;
std::string join_path(std::string_view parent, std::string_view name);
bool is_path_within(std::string_view path, std::string_view root) noexcept;

class FsTree {
 public:
  FsTree();

  NodeId root_id() const noexcept { return root_; }

  Result<NodeId> ensure_directory(std::string_view path);
  Result<NodeId> add_directory(std::string_view path);
  Result<NodeId> add_regular_file(std::string_view path);
  Result<NodeId> add_symlink(std::string_view path, std::string target);
  Result<NodeId> add_char_device(std::string_view path);
  Result<NodeId> add_block_device(std::string_view path);
  Result<NodeId> add_socket(std::string_view path);
  Result<NodeId> add_fifo(std::string_view path);
  Result<NodeId> add_mount(std::string_view path, std::string_view target_path);

  Result<ResolvedPath> resolve(
      std::string_view path,
      ResolveOptions options = ResolveOptions{}) const;

  const Node* find_node(NodeId id) const noexcept;
  const Node& node(NodeId id) const;
  std::vector<NodeId> children(NodeId id) const;
  std::vector<NodeId> subtree(NodeId id) const;
  std::vector<NodeId> access_chain(NodeId id) const;

  bool contains(NodeId ancestor, NodeId node) const noexcept;
  bool is_ancestor(NodeId ancestor, NodeId node) const noexcept;

  std::string path_of(NodeId id) const;
  std::string relative_path(NodeId ancestor, NodeId node) const;
  std::vector<MountView> mounts() const;
  std::vector<std::string> enumerate_paths() const;

  std::size_t node_count() const noexcept { return nodes_.size(); }

 private:
  struct Frame {
    NodeId node = kInvalidNode;
  };

  NodeId create_node(NodeId parent, std::string name, NodeKind kind);
  Result<NodeId> add_node(std::string_view path, NodeKind kind);
  Result<NodeId> validate_new_leaf(std::string_view path,
                                   ParentPath* parts,
                                   NodeId* parent) const;
  std::vector<Node> nodes_;
  NodeId root_ = kInvalidNode;
};

}  // namespace landlock_sim

#endif  // LANDLOCK_SIM_TREE_HPP
