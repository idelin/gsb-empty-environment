#include "mountguard/mount_tree.hpp"

#include <algorithm>
#include <cstddef>
#include <map>
#include <utility>
#include <vector>

namespace mountguard {
namespace {

Diagnostic make_diagnostic(DiagnosticCode code, const std::string& message,
                           MountId mount_id = kNoMount,
                           const std::string& path = {}) {
  Diagnostic diagnostic;
  diagnostic.severity = Severity::kHigh;
  diagnostic.code = code;
  diagnostic.mount_id = mount_id;
  diagnostic.path = path;
  diagnostic.message = message;
  return diagnostic;
}

bool has_errors(const std::vector<Diagnostic>& diagnostics) {
  return std::any_of(diagnostics.begin(), diagnostics.end(),
                     [](const Diagnostic& diagnostic) {
                       return is_error(diagnostic.severity);
                     });
}

}  // namespace

MountTreeBuildResult MountTree::build(std::vector<MountEntry> entries,
                                      MountTreeBuildOptions options) {
  MountTreeBuildResult result;
  if (entries.empty()) {
    result.diagnostics.push_back(
        make_diagnostic(DiagnosticCode::kEmptySnapshot,
                        "mount snapshot does not contain a root mount"));
    return result;
  }

  const PathNormalizer normalizer(options.paths);
  PathNormalizerOptions root_path_options = options.paths;
  root_path_options.cwd = "/";
  const PathNormalizer root_normalizer(root_path_options);
  for (MountEntry& entry : entries) {
    if (entry.mount_id == kNoMount) {
      result.diagnostics.push_back(make_diagnostic(
          DiagnosticCode::kInvalidMountId,
          "mount_id 0 is reserved for the absence of a mount", entry.mount_id,
          entry.mount_point));
    }

    const PathNormalization mount_point = normalizer.normalize(entry.mount_point);
    if (!mount_point.ok) {
      result.diagnostics.push_back(make_diagnostic(
          DiagnosticCode::kInvalidMountPoint,
          "invalid mount point: " + mount_point.error, entry.mount_id,
          entry.mount_point));
    } else {
      entry.mount_point = mount_point.value;
    }

    const std::string root_input = entry.root.empty() ? "/" : entry.root;
    const PathNormalization root = root_normalizer.normalize(root_input);
    if (!root.ok) {
      result.diagnostics.push_back(make_diagnostic(
          DiagnosticCode::kInvalidRootPath,
          "invalid mount root: " + root.error, entry.mount_id, root_input));
    } else {
      entry.root = root.value;
    }
  }

  std::map<MountId, std::size_t> index_by_id;
  for (std::size_t index = 0U; index < entries.size(); ++index) {
    const MountEntry& entry = entries[index];
    if (entry.mount_id == kNoMount) {
      continue;
    }
    const auto inserted = index_by_id.emplace(entry.mount_id, index);
    if (!inserted.second) {
      result.diagnostics.push_back(make_diagnostic(
          DiagnosticCode::kDuplicateMountId,
          "duplicate mount_id " + std::to_string(entry.mount_id), entry.mount_id,
          entry.mount_point));
    }
  }

  std::vector<bool> parent_missing(entries.size(), false);
  std::map<MountId, std::vector<MountId>> children;
  std::vector<std::size_t> roots;

  for (std::size_t index = 0U; index < entries.size(); ++index) {
    const MountEntry& entry = entries[index];
    if (entry.parent_id == kNoMount) {
      roots.push_back(index);
      continue;
    }
    const auto parent_index = index_by_id.find(entry.parent_id);
    if (parent_index == index_by_id.end() || entry.parent_id == entry.mount_id) {
      parent_missing[index] = true;
      result.diagnostics.push_back(make_diagnostic(
          DiagnosticCode::kMissingParent,
          "mount " + std::to_string(entry.mount_id) + " references missing or "
          "invalid parent " + std::to_string(entry.parent_id),
          entry.mount_id, entry.mount_point));
      continue;
    }
    const MountEntry& parent_entry = entries[parent_index->second];
    if (!path_util::is_prefix(parent_entry.mount_point, entry.mount_point)) {
      result.diagnostics.push_back(make_diagnostic(
          DiagnosticCode::kMountPointOutsideParent,
          "mount point " + entry.mount_point + " is outside parent mount " +
              parent_entry.mount_point,
          entry.mount_id, entry.mount_point));
    }
    children[entry.parent_id].push_back(entry.mount_id);
  }

  for (auto& child_list : children) {
    std::sort(child_list.second.begin(), child_list.second.end());
  }

  if (roots.empty()) {
    result.diagnostics.push_back(make_diagnostic(
        DiagnosticCode::kMissingRoot,
        "mount snapshot has no mount with parent_id 0"));
  } else if (roots.size() > 1U && !options.allow_multiple_roots) {
    result.diagnostics.push_back(make_diagnostic(
        DiagnosticCode::kMultipleRoots,
        "mount snapshot has multiple root mounts"));
  }

  std::vector<int> color(entries.size(), 0);
  for (std::size_t start = 0U; start < entries.size(); ++start) {
    if (color[start] != 0) {
      continue;
    }
    std::vector<std::size_t> walk;
    std::size_t current = start;
    bool ended_at_root = false;
    while (current < entries.size() && color[current] == 0) {
      color[current] = 1;
      walk.push_back(current);
      const MountId parent_id = entries[current].parent_id;
      if (parent_id == kNoMount) {
        ended_at_root = true;
        break;
      }
      const auto parent_index = index_by_id.find(parent_id);
      if (parent_index == index_by_id.end()) {
        ended_at_root = true;
        break;
      }
      current = parent_index->second;
    }
    const bool cycle =
        !ended_at_root && current < entries.size() && color[current] == 1;
    if (cycle) {
      result.diagnostics.push_back(make_diagnostic(
          DiagnosticCode::kMountCycle,
          "mount parent chain contains a cycle at mount " +
              std::to_string(entries[current].mount_id),
          entries[current].mount_id, entries[current].mount_point));
    }
    for (const std::size_t index : walk) {
      color[index] = 2;
    }
  }

  std::vector<bool> reachable(entries.size(), false);
  std::vector<std::size_t> stack;
  const std::size_t root_count =
      options.allow_multiple_roots ? roots.size() : std::min<std::size_t>(1U, roots.size());
  for (std::size_t root_index = 0U; root_index < root_count; ++root_index) {
    stack.push_back(roots[root_index]);
  }
  while (!stack.empty()) {
    const std::size_t index = stack.back();
    stack.pop_back();
    if (reachable[index]) {
      continue;
    }
    reachable[index] = true;
    const MountId mount_id = entries[index].mount_id;
    const auto child_list = children.find(mount_id);
    if (child_list == children.end()) {
      continue;
    }
    for (const MountId child_id : child_list->second) {
      const auto child_index = index_by_id.find(child_id);
      if (child_index != index_by_id.end()) {
        stack.push_back(child_index->second);
      }
    }
  }

  for (std::size_t index = 0U; index < entries.size(); ++index) {
    if (!reachable[index]) {
      result.diagnostics.push_back(make_diagnostic(
          DiagnosticCode::kOrphanMount,
          "mount " + std::to_string(entries[index].mount_id) +
              " is not reachable from the namespace root",
          entries[index].mount_id, entries[index].mount_point));
    }
  }

  if (has_errors(result.diagnostics)) {
    return result;
  }

  const MountId root_id = entries[roots.front()].mount_id;
  result.tree.reset(
      new MountTree(std::move(entries), root_id, std::move(children)));
  return result;
}

MountTree::MountTree(std::vector<MountEntry> entries, MountId root_id,
                     std::map<MountId, std::vector<MountId>> children)
    : entries_(std::move(entries)),
      root_id_(root_id),
      children_(std::move(children)) {}

const MountEntry* MountTree::find(MountId mount_id) const noexcept {
  for (const MountEntry& entry : entries_) {
    if (entry.mount_id == mount_id) {
      return &entry;
    }
  }
  return nullptr;
}

std::vector<MountId> MountTree::child_ids(MountId mount_id) const {
  const auto found = children_.find(mount_id);
  return found == children_.end() ? std::vector<MountId>{} : found->second;
}

bool MountTree::is_ancestor(MountId ancestor, MountId descendant) const {
  if (ancestor == kNoMount || descendant == kNoMount) {
    return false;
  }
  MountId current = descendant;
  const std::size_t limit = entries_.size() + 1U;
  for (std::size_t steps = 0U; steps < limit; ++steps) {
    if (current == ancestor) {
      return true;
    }
    const MountEntry* entry = find(current);
    if (entry == nullptr || entry->parent_id == kNoMount) {
      return false;
    }
    current = entry->parent_id;
  }
  return false;
}

MountId MountTree::topmost_at(const std::string& mount_point) const {
  const std::string normalized =
      path_util::lexical_normalize(mount_point);
  MountId result = kNoMount;
  for (const MountEntry& entry : entries_) {
    if (entry.mount_point == normalized &&
        (result == kNoMount || entry.mount_id > result)) {
      result = entry.mount_id;
    }
  }
  return result;
}

}  // namespace mountguard
