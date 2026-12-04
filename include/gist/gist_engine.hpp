#pragma once

#include "gist/gist_core.hpp"

#include <cstddef>
#include <cstdint>
#include <queue>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace gist {

template <typename OpClass>
class Gist {
 public:
  using Key = typename OpClass::Key;
  using Predicate = typename OpClass::Predicate;
  using Query = typename OpClass::Query;
  using PenaltyValue = typename OpClass::PenaltyValue;
  using DistanceValue = typename OpClass::DistanceValue;
  using EntryType = Entry<Key, Predicate>;

  struct NodeInfo {
    int id;
    bool leaf;
    std::size_t entry_count;
    bool alive;
  };

  struct Stats {
    std::size_t node_count = 0;
    std::size_t alive_node_count = 0;
    std::size_t leaf_node_count = 0;
    std::size_t internal_node_count = 0;
    std::size_t entry_count = 0;
    std::size_t maximum_depth = 0;
  };

  struct ValidationReport {
    bool ok = false;
    std::vector<std::string> errors;
  };

  explicit Gist(std::size_t page_capacity = 8)
      : max_entries_(page_capacity < 2U ? 2U : page_capacity),
        min_entries_((max_entries_ + 1U) / 2U) {
    nodes_.push_back(Node{});
    nodes_.front().leaf = true;
  }

  bool insert(const Key& key) {
    EntryType entry;
    entry.key = key;
    entry.predicate = OpClass::Compress(key);
    entry.child = -1;

    const InsertOutcome outcome = insert_recursive(root_, std::move(entry));
    if (outcome.split_sibling != -1) {
      const int new_root = create_node(false);

      EntryType left_root_entry;
      left_root_entry.predicate = outcome.left_predicate;
      left_root_entry.child = root_;

      EntryType right_root_entry;
      right_root_entry.predicate = outcome.right_predicate;
      right_root_entry.child = outcome.split_sibling;

      Node& root_node = nodes_[static_cast<std::size_t>(new_root)];
      root_node.entries.push_back(std::move(left_root_entry));
      root_node.entries.push_back(std::move(right_root_entry));
      root_ = new_root;
    }

    ++entry_count_;
    return true;
  }

  bool erase(const Key& key) {
    std::vector<PathEdge> path;
    int leaf_id = -1;
    int leaf_index = -1;
    if (!locate_path(root_, key, path, leaf_id, leaf_index)) {
      return false;
    }

    Node& leaf = nodes_[static_cast<std::size_t>(leaf_id)];
    leaf.entries.erase(
        leaf.entries.begin() + static_cast<std::ptrdiff_t>(leaf_index));

    for (std::size_t level = path.size(); level-- > 0;) {
      const PathEdge edge = path[level];
      rebalance_child(edge.parent_id, edge.entry_index, edge.child_id);
    }
    normalize_root();

    --entry_count_;
    return true;
  }

  std::vector<Key> search(const Query& query) const {
    std::vector<Key> result;
    search_recursive(root_, query, result);
    return result;
  }

  std::vector<KnnResult<Key, DistanceValue>> nearest(
      const Query& query, std::size_t k) const {
    std::priority_queue<KnnCandidate, std::vector<KnnCandidate>,
                        KnnCandidateCompare>
        queue;
    queue.push(KnnCandidate{DistanceValue{}, root_, -1, false, Key{}});

    std::vector<KnnResult<Key, DistanceValue>> result;
    result.reserve(k);

    while (!queue.empty() && result.size() < k) {
      const KnnCandidate current = queue.top();
      queue.pop();

      if (current.is_leaf_record) {
        result.push_back(KnnResult<Key, DistanceValue>{current.key,
                                                       current.distance});
        continue;
      }

      const Node& node = nodes_[static_cast<std::size_t>(current.node_id)];
      if (node.leaf) {
        for (int index = 0;
             index < static_cast<int>(node.entries.size()); ++index) {
          const EntryType& entry =
              node.entries[static_cast<std::size_t>(index)];
          const DistanceValue distance =
              OpClass::Distance(entry.predicate, query);
          queue.push(KnnCandidate{distance, current.node_id, index, true,
                                  entry.key});
        }
      } else {
        for (const EntryType& entry : node.entries) {
          const DistanceValue distance =
              OpClass::Distance(entry.predicate, query);
          queue.push(KnnCandidate{distance, entry.child, -1, false, Key{}});
        }
      }
    }

    return result;
  }

  ValidationReport validate() const {
    ValidationReport report;
    std::vector<char> visited(nodes_.size(), 0);
    std::vector<std::pair<int, std::size_t>> stack;
    stack.push_back({root_, 0});

    std::size_t reached_leaf_entries = 0;

    while (!stack.empty()) {
      const auto [node_id, depth] = stack.back();
      stack.pop_back();

      if (node_id < 0 ||
          static_cast<std::size_t>(node_id) >= nodes_.size()) {
        report.errors.push_back("node id is out of range");
        continue;
      }
      if (visited[static_cast<std::size_t>(node_id)] != 0) {
        report.errors.push_back("cycle detected in GiST tree");
        continue;
      }
      visited[static_cast<std::size_t>(node_id)] = 1;

      const Node& node = nodes_[static_cast<std::size_t>(node_id)];
      if (!node.alive) {
        report.errors.push_back("reachable node is dead");
      }
      if (node.entries.size() > max_entries_) {
        report.errors.push_back("page exceeds configured capacity");
      }
      if (node.entries.empty() && node_id != root_) {
        report.errors.push_back("non-root page is empty");
      }

      for (std::size_t index = 0; index < node.entries.size(); ++index) {
        const EntryType& entry = node.entries[index];
        if (node.leaf) {
          if (entry.child != -1) {
            report.errors.push_back("leaf entry has child pointer");
          }
          ++reached_leaf_entries;
          if constexpr (std::is_same_v<Key, Predicate>) {
            if (!(entry.predicate == OpClass::Compress(entry.key))) {
              report.errors.push_back("leaf predicate is not compressed key");
            }
          }
        } else {
          if (entry.child < 0 ||
              static_cast<std::size_t>(entry.child) >= nodes_.size() ||
              !nodes_[static_cast<std::size_t>(entry.child)].alive) {
            report.errors.push_back("internal entry has invalid child");
            continue;
          }
          const Predicate expected = node_predicate(entry.child);
          if (!(entry.predicate == expected)) {
            report.errors.push_back("parent predicate is not the Union of "
                                    "its child page");
          }
          stack.push_back({entry.child, depth + 1});
        }
      }
    }

    for (std::size_t id = 0; id < nodes_.size(); ++id) {
      if (nodes_[id].alive && visited[id] == 0) {
        report.errors.push_back("alive node is unreachable from root");
      }
    }
    if (reached_leaf_entries != entry_count_) {
      report.errors.push_back("leaf entry count disagrees with size()");
    }

    report.ok = report.errors.empty();
    return report;
  }

  Stats stats() const {
    Stats result;
    result.node_count = nodes_.size();
    std::vector<char> visited(nodes_.size(), 0);
    std::vector<std::pair<int, std::size_t>> stack;
    stack.push_back({root_, 0});

    while (!stack.empty()) {
      const auto [node_id, depth] = stack.back();
      stack.pop_back();
      if (node_id < 0 ||
          static_cast<std::size_t>(node_id) >= nodes_.size() ||
          visited[static_cast<std::size_t>(node_id)] != 0) {
        continue;
      }
      visited[static_cast<std::size_t>(node_id)] = 1;
      const Node& node = nodes_[static_cast<std::size_t>(node_id)];
      if (node.alive) ++result.alive_node_count;
      if (node.leaf) ++result.leaf_node_count;
      else ++result.internal_node_count;
      result.entry_count += node.entries.size();
      result.maximum_depth = std::max(result.maximum_depth, depth);

      if (!node.leaf) {
        for (const EntryType& entry : node.entries) {
          if (entry.child >= 0 &&
              static_cast<std::size_t>(entry.child) < nodes_.size()) {
            stack.push_back({entry.child, depth + 1});
          }
        }
      }
    }
    return result;
  }

  std::vector<NodeInfo> debug_nodes() const {
    std::vector<NodeInfo> result;
    result.reserve(nodes_.size());
    for (int id = 0; id < static_cast<int>(nodes_.size()); ++id) {
      const Node& node = nodes_[static_cast<std::size_t>(id)];
      result.push_back({id, node.leaf, node.entries.size(), node.alive});
    }
    return result;
  }

  struct DebugEntry {
    int index;
    Key key;
    Predicate predicate;
    int child;
  };

  struct DebugNode {
    NodeInfo info;
    std::vector<DebugEntry> entries;
  };

  std::vector<DebugNode> debug_dump() const {
    std::vector<DebugNode> result;
    result.reserve(nodes_.size());
    for (int id = 0; id < static_cast<int>(nodes_.size()); ++id) {
      const Node& node = nodes_[static_cast<std::size_t>(id)];
      DebugNode debug_node;
      debug_node.info = {id, node.leaf, node.entries.size(), node.alive};
      debug_node.entries.reserve(node.entries.size());
      for (int index = 0;
           index < static_cast<int>(node.entries.size()); ++index) {
        const EntryType& entry =
            node.entries[static_cast<std::size_t>(index)];
        debug_node.entries.push_back(
            {index, entry.key, entry.predicate, entry.child});
      }
      result.push_back(std::move(debug_node));
    }
    return result;
  }

  std::size_t size() const {
    return entry_count_;
  }

  std::size_t page_capacity() const {
    return max_entries_;
  }

  std::size_t min_entries() const {
    return min_entries_;
  }

  int root_id() const {
    return root_;
  }

 private:
  struct Node {
    bool leaf = true;
    bool alive = true;
    std::vector<EntryType> entries;
  };

  struct InsertOutcome {
    int split_sibling = -1;
    Predicate left_predicate{};
    Predicate right_predicate{};
    bool predicate_changed = false;
  };

  struct PathEdge {
    int parent_id;
    int entry_index;
    int child_id;
  };

  struct KnnCandidate {
    DistanceValue distance{};
    int node_id = -1;
    int entry_index = -1;
    bool is_leaf_record = false;
    Key key{};
  };

  struct KnnCandidateCompare {
    bool operator()(const KnnCandidate& left,
                    const KnnCandidate& right) const {
      if (left.distance != right.distance) {
        return left.distance > right.distance;
      }
      if (left.is_leaf_record != right.is_leaf_record) {
        return left.is_leaf_record ? false : true;
      }
      if (left.node_id != right.node_id) {
        return left.node_id > right.node_id;
      }
      return left.entry_index > right.entry_index;
    }
  };

  std::vector<Node> nodes_;
  int root_ = 0;
  std::size_t entry_count_ = 0;
  std::size_t max_entries_;
  std::size_t min_entries_;

  int create_node(bool leaf) {
    Node node;
    node.leaf = leaf;
    nodes_.push_back(std::move(node));
    return static_cast<int>(nodes_.size() - 1U);
  }

  Predicate node_predicate(int node_id) const {
    std::vector<Predicate> predicates;
    const Node& node = nodes_[static_cast<std::size_t>(node_id)];
    predicates.reserve(node.entries.size());
    for (const EntryType& entry : node.entries) {
      predicates.push_back(entry.predicate);
    }
    return OpClass::Union(predicates);
  }

  int choose_child(int node_id, const Predicate& added_predicate) const {
    const Node& node = nodes_[static_cast<std::size_t>(node_id)];
    int chosen = -1;
    PenaltyValue best_penalty{};
    std::size_t best_child_size = 0;

    for (int index = 0; index < static_cast<int>(node.entries.size()); ++index) {
      const EntryType& entry =
          node.entries[static_cast<std::size_t>(index)];
      const PenaltyValue penalty =
          OpClass::Penalty(entry.predicate, added_predicate);
      const std::size_t child_size =
          nodes_[static_cast<std::size_t>(entry.child)].entries.size();

      if (chosen == -1 || penalty < best_penalty ||
          (penalty == best_penalty && child_size < best_child_size) ||
          (penalty == best_penalty && child_size == best_child_size &&
           index < chosen)) {
        chosen = index;
        best_penalty = penalty;
        best_child_size = child_size;
      }
    }
    return chosen;
  }

  InsertOutcome split_node(int node_id) {
    SplitPlan<Predicate> plan =
        OpClass::PickSplit(nodes_[static_cast<std::size_t>(node_id)].entries);
    const bool node_is_leaf =
        nodes_[static_cast<std::size_t>(node_id)].leaf;
    const int sibling_id = create_node(node_is_leaf);

    std::vector<EntryType> left_entries;
    std::vector<EntryType> right_entries;
    left_entries.reserve(plan.left_indices.size());
    right_entries.reserve(plan.right_indices.size());

    Node& original = nodes_[static_cast<std::size_t>(node_id)];
    Node& sibling = nodes_[static_cast<std::size_t>(sibling_id)];

    for (std::size_t index : plan.left_indices) {
      left_entries.push_back(std::move(original.entries[index]));
    }
    for (std::size_t index : plan.right_indices) {
      right_entries.push_back(std::move(original.entries[index]));
    }

    original.entries = std::move(left_entries);
    sibling.entries = std::move(right_entries);

    InsertOutcome outcome;
    outcome.split_sibling = sibling_id;
    outcome.left_predicate = std::move(plan.left_predicate);
    outcome.right_predicate = std::move(plan.right_predicate);
    outcome.predicate_changed = true;
    return outcome;
  }

  InsertOutcome insert_recursive(int node_id, EntryType entry) {
    Node& node = nodes_[static_cast<std::size_t>(node_id)];
    const Predicate old_aggregate = node_predicate(node_id);

    if (node.leaf) {
      node.entries.push_back(std::move(entry));
      if (node.entries.size() > max_entries_) {
        return split_node(node_id);
      }
      const Predicate new_aggregate = node_predicate(node_id);
      InsertOutcome outcome;
      outcome.predicate_changed = !(new_aggregate == old_aggregate);
      return outcome;
    }

    const int chosen_index = choose_child(node_id, entry.predicate);
    const int child_id =
        node.entries[static_cast<std::size_t>(chosen_index)].child;
    InsertOutcome child_outcome =
        insert_recursive(child_id, std::move(entry));

    Node& parent = nodes_[static_cast<std::size_t>(node_id)];
    if (child_outcome.split_sibling != -1) {
      parent.entries[static_cast<std::size_t>(chosen_index)].predicate =
          std::move(child_outcome.left_predicate);

      EntryType sibling_entry;
      sibling_entry.predicate =
          std::move(child_outcome.right_predicate);
      sibling_entry.child = child_outcome.split_sibling;
      parent.entries.push_back(std::move(sibling_entry));

      if (parent.entries.size() > max_entries_) {
        return split_node(node_id);
      }
    } else if (child_outcome.predicate_changed) {
      parent.entries[static_cast<std::size_t>(chosen_index)].predicate =
          node_predicate(child_id);
    }

    const Predicate new_aggregate = node_predicate(node_id);
    InsertOutcome outcome;
    outcome.predicate_changed = !(new_aggregate == old_aggregate);
    return outcome;
  }

  bool locate_path(int node_id,
                   const Key& key,
                   std::vector<PathEdge>& path,
                   int& leaf_id,
                   int& leaf_index) const {
    const Node& node = nodes_[static_cast<std::size_t>(node_id)];

    if (node.leaf) {
      for (int index = 0;
           index < static_cast<int>(node.entries.size()); ++index) {
        if (node.entries[static_cast<std::size_t>(index)].key == key) {
          leaf_id = node_id;
          leaf_index = index;
          return true;
        }
      }
      return false;
    }

    for (int index = 0;
         index < static_cast<int>(node.entries.size()); ++index) {
      const EntryType& entry =
          node.entries[static_cast<std::size_t>(index)];
      if (!OpClass::ContainsKey(entry.predicate, key)) continue;

      path.push_back(PathEdge{node_id, index, entry.child});
      if (locate_path(entry.child, key, path, leaf_id, leaf_index)) {
        return true;
      }
      path.pop_back();
    }
    return false;
  }

  void rebalance_child(int parent_id, int child_index, int child_id) {
    Node& parent = nodes_[static_cast<std::size_t>(parent_id)];
    Node& child = nodes_[static_cast<std::size_t>(child_id)];
    if (!child.alive) return;

    if (child.entries.size() >= min_entries_) {
      parent.entries[static_cast<std::size_t>(child_index)].predicate =
          node_predicate(child_id);
      return;
    }

    const int parent_size = static_cast<int>(parent.entries.size());
    int sibling_index = -1;
    if (child_index > 0) {
      sibling_index = child_index - 1;
    } else if (child_index + 1 < parent_size) {
      sibling_index = child_index + 1;
    }

    if (sibling_index == -1) {
      parent.leaf = child.leaf;
      parent.entries = std::move(child.entries);
      parent.alive = true;
      child.alive = false;
      child.entries.clear();
      return;
    }

    const int sibling_id =
        parent.entries[static_cast<std::size_t>(sibling_index)].child;
    Node& sibling = nodes_[static_cast<std::size_t>(sibling_id)];

    std::vector<EntryType> combined;
    combined.reserve(child.entries.size() + sibling.entries.size());
    for (EntryType& entry : child.entries) {
      combined.push_back(std::move(entry));
    }
    for (EntryType& entry : sibling.entries) {
      combined.push_back(std::move(entry));
    }

    if (combined.size() <= max_entries_) {
      sibling.entries = std::move(combined);
      child.entries.clear();
      child.alive = false;

      parent.entries[static_cast<std::size_t>(sibling_index)].predicate =
          node_predicate(sibling_id);
      parent.entries.erase(
          parent.entries.begin() + static_cast<std::ptrdiff_t>(child_index));
    } else {
      const SplitPlan<Predicate> plan =
          OpClass::PickSplit(combined);
      std::vector<EntryType> left_entries;
      std::vector<EntryType> right_entries;
      left_entries.reserve(plan.left_indices.size());
      right_entries.reserve(plan.right_indices.size());

      for (std::size_t index : plan.left_indices) {
        left_entries.push_back(std::move(combined[index]));
      }
      for (std::size_t index : plan.right_indices) {
        right_entries.push_back(std::move(combined[index]));
      }

      child.entries = std::move(left_entries);
      sibling.entries = std::move(right_entries);
      parent.entries[static_cast<std::size_t>(child_index)].predicate =
          plan.left_predicate;
      parent.entries[static_cast<std::size_t>(sibling_index)].predicate =
          plan.right_predicate;
    }
  }

  void normalize_root() {
    while (true) {
      Node& root = nodes_[static_cast<std::size_t>(root_)];
      if (!root.alive || root.leaf || root.entries.size() != 1) {
        return;
      }
      const int child_id = root.entries[0].child;
      root.alive = false;
      root.entries.clear();
      root_ = child_id;
    }
  }

  void search_recursive(int node_id,
                        const Query& query,
                        std::vector<Key>& result) const {
    const Node& node = nodes_[static_cast<std::size_t>(node_id)];
    for (const EntryType& entry : node.entries) {
      const SearchStrategy strategy = node.leaf
          ? SearchStrategy::LeafFilter
          : SearchStrategy::InternalFilter;
      if (!OpClass::Consistent(entry.predicate, query,
                               strategy)) {
        continue;
      }
      if (node.leaf) {
        result.push_back(entry.key);
      } else {
        search_recursive(entry.child, query, result);
      }
    }
  }
};

template <typename OpClass>
using GiST = Gist<OpClass>;

}  // namespace gist
