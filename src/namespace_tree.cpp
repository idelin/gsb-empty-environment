#include "usns_audit/namespace_tree.hpp"

#include <algorithm>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "usns_audit/map_validator.hpp"

namespace usns_audit {

namespace {

const std::vector<MapEntry>* select_map(const NamespaceConfig& ns,
                                        IdKind kind) {
  if (kind == IdKind::Uid) {
    return ns.uid_map.has_value() ? &ns.uid_map.value() : nullptr;
  }
  return ns.gid_map.has_value() ? &ns.gid_map.value() : nullptr;
}

std::vector<IdInterval> parent_inside_union(const NamespaceConfig& parent,
                                            IdKind kind) {
  const std::vector<MapEntry>* entries = select_map(parent, kind);
  if (entries == nullptr) {
    return {};
  }
  std::vector<IdInterval> intervals;
  intervals.reserve(entries->size());
  for (const MapEntry& entry : *entries) {
    intervals.push_back(
        IdInterval{static_cast<std::uint64_t>(entry.inside_id),
                   static_cast<std::uint64_t>(entry.length)});
  }
  return merge_intervals(intervals);
}

void check_parent_coverage(const NamespaceConfig& child,
                           const NamespaceConfig& parent,
                           IdKind kind,
                           AuditResult& result) {
  const std::vector<MapEntry>* entries = select_map(child, kind);
  if (entries == nullptr) {
    return;
  }
  const std::vector<IdInterval> covered =
      parent_inside_union(parent, kind);

  for (const MapEntry& entry : *entries) {
    if (entry.length == 0) {
      continue;
    }
    const std::uint64_t outside_end =
        static_cast<std::uint64_t>(entry.outside_id) +
        static_cast<std::uint64_t>(entry.length);
    if (outside_end > 0x100000000ULL) {
      continue;
    }
    if (!is_fully_covered(static_cast<std::uint64_t>(entry.outside_id),
                          static_cast<std::uint64_t>(entry.length),
                          covered)) {
      AuditIssue issue;
      issue.code = AuditCode::ParentCoverageViolation;
      issue.namespace_id = child.id;
      issue.id_kind = kind;
      issue.interval_start = static_cast<std::uint64_t>(entry.outside_id);
      issue.interval_length = static_cast<std::uint64_t>(entry.length);
      issue.detail = "outside range is not fully mapped by parent inside ids";
      result.issues.push_back(issue);
    }
  }
}

void check_setgroups_policy(const NamespaceConfig& ns, AuditResult& result) {
  if (ns.has_cap_setgid || !ns.gid_map.has_value()) {
    return;
  }

  if (ns.setgroups != SetgroupsMode::Deny) {
    AuditIssue issue;
    issue.code = AuditCode::SetgroupsRequired;
    issue.namespace_id = ns.id;
    issue.id_kind = IdKind::Gid;
    issue.detail =
        "unprivileged gid_map requires /proc/self/setgroups to be "
        "written with \"deny\" first (CVE-2014-8989 class)";
    result.issues.push_back(issue);
  }

  for (const MapEntry& entry : ns.gid_map.value()) {
    if (entry.inside_id != ns.creator_egid ||
        entry.outside_id != ns.creator_egid || entry.length != 1) {
      AuditIssue issue;
      issue.code = AuditCode::UnprivilegedGidRestriction;
      issue.namespace_id = ns.id;
      issue.id_kind = IdKind::Gid;
      issue.interval_start = static_cast<std::uint64_t>(entry.inside_id);
      issue.interval_length = static_cast<std::uint64_t>(entry.length);
      issue.detail =
          "unprivileged gid_map may only map the creator's own "
          "effective GID onto itself";
      result.issues.push_back(issue);
    }
  }
}

}  // namespace

AuditResult validate_namespace_tree(
    const std::vector<NamespaceConfig>& nss) {
  AuditResult result;

  std::unordered_map<std::string, std::size_t> index;
  index.reserve(nss.size() * 2);
  for (std::size_t i = 0; i < nss.size(); ++i) {
    if (!index.emplace(nss[i].id, i).second) {
      AuditIssue issue;
      issue.code = AuditCode::DuplicateNamespaceId;
      issue.namespace_id = nss[i].id;
      issue.detail = "namespace id is not unique";
      result.issues.push_back(issue);
    }
  }

  std::vector<std::size_t> roots;
  for (std::size_t i = 0; i < nss.size(); ++i) {
    if (nss[i].is_root || nss[i].parent_id.empty()) {
      roots.push_back(i);
    }
  }
  if (roots.empty()) {
    AuditIssue issue;
    issue.code = AuditCode::NoRoot;
    issue.detail = "snapshot must contain an init_user_ns root";
    result.issues.push_back(issue);
    return result;
  }
  if (roots.size() > 1) {
    for (std::size_t root_index : roots) {
      AuditIssue issue;
      issue.code = AuditCode::MultipleRoots;
      issue.namespace_id = nss[root_index].id;
      issue.detail = "exactly one init_user_ns root is allowed";
      result.issues.push_back(issue);
    }
    return result;
  }

  for (std::size_t i = 0; i < nss.size(); ++i) {
    const NamespaceConfig& ns = nss[i];
    if (ns.is_root || ns.parent_id.empty()) {
      continue;
    }
    const auto found = index.find(ns.parent_id);
    if (found == index.end()) {
      AuditIssue issue;
      issue.code = AuditCode::DanglingParent;
      issue.namespace_id = ns.id;
      issue.detail = "parent namespace id does not exist: " + ns.parent_id;
      result.issues.push_back(issue);
    }
  }
  if (result.has_code(AuditCode::DanglingParent)) {
    return result;
  }

  const std::size_t root_index = roots.front();

  std::vector<unsigned> depth(nss.size(), 0);
  std::vector<int> state(nss.size(), 0);

  for (std::size_t start = 0; start < nss.size(); ++start) {
    std::vector<std::size_t> chain;
    std::size_t cursor = start;
    while (true) {
      if (state[cursor] == 2) {
        break;
      }
      if (state[cursor] == 1) {
        AuditIssue issue;
        issue.code = AuditCode::ParentCycle;
        issue.namespace_id = nss[cursor].id;
        issue.detail = "parent reference chain forms a cycle";
        result.issues.push_back(issue);
        return result;
      }
      state[cursor] = 1;
      chain.push_back(cursor);
      const NamespaceConfig& current = nss[cursor];
      if (current.is_root || current.parent_id.empty()) {
        break;
      }
      cursor = index.find(current.parent_id)->second;
    }

    const bool tail_already_done = state[cursor] == 2;
    unsigned base_depth = tail_already_done ? depth[cursor] : 0;
    for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
      const std::size_t node = *it;
      if (tail_already_done && node == cursor) {
        break;
      }
      if (nss[node].is_root || nss[node].parent_id.empty()) {
        depth[node] = 0;
        base_depth = 0;
      } else {
        base_depth = base_depth + 1;
        depth[node] = base_depth;
      }
      state[node] = 2;
    }
  }

  for (std::size_t i = 0; i < nss.size(); ++i) {
    if (depth[i] > MAX_NS_DEPTH) {
      AuditIssue issue;
      issue.code = AuditCode::DepthExceeded;
      issue.namespace_id = nss[i].id;
      issue.detail =
          "namespace nesting exceeds the kernel limit of 32 levels";
      result.issues.push_back(issue);
    }
  }
  if (result.has_code(AuditCode::DepthExceeded)) {
    return result;
  }

  for (std::size_t i = 0; i < nss.size(); ++i) {
    const NamespaceConfig& ns = nss[i];
    if (i == root_index) {
      continue;
    }
    const auto parent = index.find(ns.parent_id);
    if (parent == index.end()) {
      continue;
    }
    const NamespaceConfig& parent_ns = nss[parent->second];
    check_parent_coverage(ns, parent_ns, IdKind::Uid, result);
    check_parent_coverage(ns, parent_ns, IdKind::Gid, result);
    check_setgroups_policy(ns, result);
  }

  return result;
}

}  // namespace usns_audit
