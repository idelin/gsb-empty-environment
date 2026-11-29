#include "usns_audit/id_resolver.hpp"

#include <cstdint>
#include <string>

#include "usns_audit/map_validator.hpp"

namespace usns_audit {

IdResolver::IdResolver(std::vector<NamespaceConfig> namespaces)
    : namespaces_(std::move(namespaces)) {}

const NamespaceConfig* IdResolver::find(
    const std::string& id) const noexcept {
  for (const NamespaceConfig& ns : namespaces_) {
    if (ns.id == id) {
      return &ns;
    }
  }
  return nullptr;
}

std::vector<IdInterval> IdResolver::project_up(
    const NamespaceConfig& ns,
    IdKind kind,
    std::uint64_t start,
    std::uint64_t length) const {
  std::vector<IdInterval> projected;
  if (length == 0) {
    return projected;
  }

  if (ns.is_root || ns.parent_id.empty()) {
    projected.push_back(IdInterval{start, length});
    return projected;
  }

  const NamespaceConfig* parent = find(ns.parent_id);
  if (parent == nullptr) {
    return projected;
  }

  const std::optional<std::vector<MapEntry>>& own_map =
      kind == IdKind::Uid ? ns.uid_map : ns.gid_map;
  if (!own_map.has_value()) {
    return projected;
  }

  const std::uint64_t end = start + length;
  for (const MapEntry& entry : own_map.value()) {
    const std::uint64_t entry_inside =
        static_cast<std::uint64_t>(entry.inside_id);
    const std::uint64_t entry_outside =
        static_cast<std::uint64_t>(entry.outside_id);
    const std::uint64_t entry_length =
        static_cast<std::uint64_t>(entry.length);
    if (entry_length == 0) {
      continue;
    }
    const std::uint64_t overlap_start =
        entry_inside > start ? entry_inside : start;
    const std::uint64_t entry_end = entry_inside + entry_length;
    const std::uint64_t overlap_end = entry_end < end ? entry_end : end;
    if (overlap_start >= overlap_end) {
      continue;
    }

    const std::uint64_t offset = overlap_start - entry_inside;
    const std::uint64_t parent_start = entry_outside + offset;
    const std::uint64_t parent_length = overlap_end - overlap_start;
    std::vector<IdInterval> above =
        project_up(*parent, kind, parent_start, parent_length);
    projected.insert(projected.end(), above.begin(), above.end());
  }

  return merge_intervals(projected);
}

std::vector<IdInterval> IdResolver::resolve_to_host(
    const std::string& ns_id, IdKind kind) const {
  const NamespaceConfig* ns = find(ns_id);
  if (ns == nullptr) {
    return {};
  }

  const std::optional<std::vector<MapEntry>>& map =
      kind == IdKind::Uid ? ns->uid_map : ns->gid_map;
  if (!map.has_value()) {
    return {};
  }

  std::vector<IdInterval> seed;
  for (const MapEntry& entry : map.value()) {
    seed.push_back(
        IdInterval{static_cast<std::uint64_t>(entry.inside_id),
                   static_cast<std::uint64_t>(entry.length)});
  }
  seed = merge_intervals(seed);

  std::vector<IdInterval> host_intervals;
  for (const IdInterval& interval : seed) {
    std::vector<IdInterval> part =
        project_up(*ns, kind, interval.start, interval.length);
    host_intervals.insert(host_intervals.end(), part.begin(), part.end());
  }
  return merge_intervals(host_intervals);
}

}  // namespace usns_audit
