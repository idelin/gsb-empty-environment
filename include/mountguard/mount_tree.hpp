#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "mountguard/path.hpp"
#include "mountguard/types.hpp"

namespace mountguard {

struct MountEntry {
  MountId mount_id{kNoMount};
  MountId parent_id{kNoMount};
  PeerGroupId peer_group_id{kNoPeerGroup};
  PeerGroupId master_id{kNoPeerGroup};
  std::string mount_point{"/"};
  std::string root{"/"};
  std::uint64_t flags{mount_flags::kNone};
  std::string filesystem;
};

struct MountTreeBuildOptions {
  PathNormalizerOptions paths;
  bool allow_multiple_roots{false};
};

class MountTree;

struct MountTreeBuildResult {
  std::unique_ptr<MountTree> tree;
  std::vector<Diagnostic> diagnostics;

  bool ok() const noexcept { return tree != nullptr; }
};

class MountTree {
 public:
  static MountTreeBuildResult build(std::vector<MountEntry> entries,
                                    MountTreeBuildOptions options = {});

  const std::vector<MountEntry>& entries() const noexcept { return entries_; }
  const MountEntry* find(MountId mount_id) const noexcept;
  MountId root_id() const noexcept { return root_id_; }
  std::vector<MountId> child_ids(MountId mount_id) const;
  bool is_ancestor(MountId ancestor, MountId descendant) const;
  MountId topmost_at(const std::string& mount_point) const;

 private:
  MountTree(std::vector<MountEntry> entries, MountId root_id,
            std::map<MountId, std::vector<MountId>> children);

  std::vector<MountEntry> entries_;
  MountId root_id_{kNoMount};
  std::map<MountId, std::vector<MountId>> children_;
};

}  // namespace mountguard
