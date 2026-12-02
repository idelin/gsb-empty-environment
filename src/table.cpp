#include "mvcc/table.hpp"

#include <algorithm>
#include <stdexcept>
#include <unordered_set>
#include <utility>

namespace mvcc {

TupleVersionPtr TupleStore::create_version(std::uint64_t row_id,
                                           TupleHeader header,
                                           std::vector<std::string> values) {
  auto version = std::make_shared<TupleVersion>();
  version->version_id = next_version_id_++;
  version->row_id = row_id;
  version->header = std::move(header);
  version->values = std::move(values);
  versions_.emplace(version->version_id, version);
  row_chains_[row_id].push_back(version->version_id);
  return version;
}

std::uint64_t TupleStore::add_row(std::uint64_t requested_row_id,
                                   TupleHeader header,
                                   std::vector<std::string> values) {
  std::uint64_t row_id = requested_row_id;
  if (row_id == 0) {
    row_id = next_row_id_++;
  } else if (row_chains_.find(row_id) != row_chains_.end()) {
    throw std::invalid_argument("row id already exists");
  } else {
    next_row_id_ = std::max(next_row_id_, row_id + 1);
  }

  create_version(row_id, std::move(header), std::move(values));
  return row_id;
}

TupleVersionPtr TupleStore::version(std::uint64_t version_id) const {
  const auto it = versions_.find(version_id);
  return it == versions_.end() ? nullptr : it->second;
}

TupleVersionPtr TupleStore::row_root(std::uint64_t row_id) const {
  const auto row_it = row_chains_.find(row_id);
  if (row_it == row_chains_.end() || row_it->second.empty()) {
    return nullptr;
  }
  return version(row_it->second.front());
}

std::vector<std::uint64_t> TupleStore::row_ids() const {
  std::vector<std::uint64_t> result;
  result.reserve(row_chains_.size());
  for (const auto& [row_id, chain] : row_chains_) {
    if (!chain.empty()) {
      result.push_back(row_id);
    }
  }
  return result;
}

std::vector<std::uint64_t> TupleStore::chain_version_ids(
    std::uint64_t row_id) const {
  const auto it = row_chains_.find(row_id);
  return it == row_chains_.end() ? std::vector<std::uint64_t>{} : it->second;
}

std::vector<std::uint64_t> TupleStore::all_version_ids() const {
  std::vector<std::uint64_t> result;
  result.reserve(versions_.size());
  for (const auto& [version_id, version] : versions_) {
    result.push_back(version_id);
  }
  std::sort(result.begin(), result.end());
  return result;
}

std::size_t TupleStore::version_count() const { return versions_.size(); }

void TupleStore::link_update(std::uint64_t old_version_id,
                             std::uint64_t new_version_id, bool hot) {
  TupleVersionPtr old_version = version(old_version_id);
  TupleVersionPtr new_version = version(new_version_id);
  if (!old_version || !new_version) {
    throw std::invalid_argument("update chain link references missing version");
  }
  old_version->next_version_id = new_version_id;
  old_version->next = new_version;
  old_version->hot_link = hot;
}

void TupleStore::erase_version(std::uint64_t version_id) {
  const auto version_it = versions_.find(version_id);
  if (version_it == versions_.end()) {
    return;
  }
  const std::uint64_t row_id = version_it->second->row_id;
  versions_.erase(version_it);

  const auto row_it = row_chains_.find(row_id);
  if (row_it == row_chains_.end()) {
    return;
  }
  auto& chain = row_it->second;
  chain.erase(std::remove(chain.begin(), chain.end(), version_id), chain.end());
  if (chain.empty()) {
    row_chains_.erase(row_it);
  }
}

void TupleStore::repair_chain(std::uint64_t row_id) {
  const auto row_it = row_chains_.find(row_id);
  if (row_it == row_chains_.end()) {
    return;
  }
  const std::vector<std::uint64_t>& chain = row_it->second;
  for (std::size_t index = 0; index < chain.size(); ++index) {
    TupleVersionPtr current = version(chain[index]);
    if (!current) {
      continue;
    }
    if (index + 1 == chain.size()) {
      current->next_version_id = 0;
      current->next.reset();
      current->hot_link = false;
      continue;
    }

    const std::uint64_t successor_id = chain[index + 1];
    TupleVersionPtr successor = version(successor_id);
    const bool preserved_hot =
        current->hot_link && current->next_version_id == successor_id;
    current->next_version_id = successor_id;
    current->next = successor;
    current->hot_link = preserved_hot;
  }
}

void TupleStore::repair_all_chains() {
  for (const auto& [row_id, chain] : row_chains_) {
    (void)chain;
    repair_chain(row_id);
  }
}

ChainLookup find_visible_version(const TupleStore& store,
                                 std::uint64_t root_version_id,
                                 const VisibilityContext& context) {
  ChainLookup result;
  std::unordered_set<std::uint64_t> visited;
  std::uint64_t current_id = root_version_id;

  while (current_id != 0) {
    if (!visited.insert(current_id).second) {
      result.trace.cycle_detected = true;
      break;
    }
    result.trace.visited_version_ids.push_back(current_id);

    TupleVersionPtr current = store.version(current_id);
    if (!current) {
      result.trace.broken_link = true;
      break;
    }

    const VisibilityDecision decision =
        evaluate_tuple_mvcc(current->header, context);
    if (decision.visible) {
      result.version = current;
      return result;
    }

    if (decision.reason != VisibilityReason::DeletedByCommittedXmax &&
        decision.reason != VisibilityReason::DeletedBySelfTransaction) {
      return result;
    }

    if (current->hot_link) {
      result.trace.hot_link_source_ids.push_back(current_id);
    }
    current_id = current->next_version_id;
    if (current_id == 0) {
      result.trace.broken_link = true;
      break;
    }
  }

  return result;
}

ChainTrace trace_update_chain(const TupleStore& store,
                              std::uint64_t start_version_id,
                              std::uint64_t max_steps) {
  ChainTrace trace;
  std::unordered_set<std::uint64_t> visited;
  std::uint64_t current_id = start_version_id;
  std::uint64_t steps = 0;

  while (current_id != 0 && steps < max_steps) {
    if (!visited.insert(current_id).second) {
      trace.cycle_detected = true;
      return trace;
    }
    trace.visited_version_ids.push_back(current_id);

    TupleVersionPtr current = store.version(current_id);
    if (!current) {
      trace.broken_link = true;
      return trace;
    }
    if (current->hot_link) {
      trace.hot_link_source_ids.push_back(current_id);
    }
    current_id = current->next_version_id;
    ++steps;
  }

  if (current_id != 0 && steps >= max_steps) {
    trace.broken_link = true;
  }
  return trace;
}

}  // namespace mvcc
