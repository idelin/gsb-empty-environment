#include "surf/surf.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "surf/bit_vector.hpp"

namespace surf {
namespace {

constexpr std::uint32_t kDenseBitsPerNode = 2U * 256U + 1U;
constexpr std::uint32_t kSparseBitsPerLabel = 10U;
constexpr std::uint32_t kSparseBitsPerNode = 1U;

std::uint8_t ByteAt(const std::string& key, std::size_t pos) {
  return static_cast<std::uint8_t>(
      static_cast<unsigned char>(key[pos]));
}

char ByteToChar(std::uint8_t value) {
  return static_cast<char>(static_cast<unsigned char>(value));
}

std::uint64_t Fnv1a64(const std::string& key) {
  std::uint64_t hash = 1469598103934665603ULL;
  for (std::char_traits<char>::char_type ch : key) {
    hash ^= static_cast<std::uint64_t>(
        static_cast<unsigned char>(ch));
    hash *= 1099511628211ULL;
  }
  return hash;
}

// Relation of two byte strings:
//   -2: a < b at a differing byte
//   -1: a is a proper prefix of b
//    0: a == b
//    1: b is a proper prefix of a
//    2: a > b at a differing byte
int Relation(const std::string& a, const std::string& b) {
  const std::size_t common = std::min(a.size(), b.size());
  for (std::size_t i = 0; i < common; ++i) {
    const std::uint8_t ca = ByteAt(a, i);
    const std::uint8_t cb = ByteAt(b, i);
    if (ca < cb) {
      return -2;
    }
    if (ca > cb) {
      return 2;
    }
  }
  if (a.size() < b.size()) {
    return -1;
  }
  if (a.size() > b.size()) {
    return 1;
  }
  return 0;
}

std::uint32_t Lcp(const std::string& a, const std::string& b) {
  const std::size_t common = std::min(a.size(), b.size());
  std::size_t i = 0;
  while (i < common && ByteAt(a, i) == ByteAt(b, i)) {
    ++i;
  }
  return static_cast<std::uint32_t>(i);
}

}  // namespace

struct SuRF::Impl {
  struct BuildNode {
    std::map<std::uint8_t, std::unique_ptr<BuildNode>> children;
    bool key_end = false;
    bool terminal = false;
    std::size_t key_index = 0U;
    std::uint64_t key_count = 0U;
  };

  struct NodeRef {
    bool sparse = false;
    std::uint32_t id = 0U;
  };

  struct EdgeRef {
    std::uint8_t label = 0U;
    bool has_child = false;
    std::uint64_t pos = 0U;
  };

  struct LeafRef {
    std::string path;
    bool has_suffix = false;
    std::uint64_t suffix_index = 0U;
  };

  explicit Impl(std::vector<std::string> keys, Options opts)
      : options(std::move(opts)), keys(std::move(keys)) {
    ValidateOptions();
    ValidateKeys();
    if (options.mode == SuffixMode::kHash) {
      hash_mask = options.hash_suffix_bits == 64U
                      ? ~static_cast<std::uint64_t>(0U)
                      : ((static_cast<std::uint64_t>(1U)
                          << options.hash_suffix_bits) -
                         1U);
    }
    Build();
  }

  void ValidateOptions() const {
    if (options.hash_suffix_bits > 64U) {
      throw std::invalid_argument("hash_suffix_bits must be in [0, 64]");
    }
    if (options.mode == SuffixMode::kReal && options.real_suffix_len == 0U) {
      throw std::invalid_argument("real_suffix_len must be >= 1");
    }
    if (options.sparse_dense_ratio == 0U) {
      throw std::invalid_argument("sparse_dense_ratio must be >= 1");
    }
  }

  void ValidateKeys() const {
    for (std::size_t i = 1; i < keys.size(); ++i) {
      const int relation = Relation(keys[i - 1], keys[i]);
      if (relation != -2 && relation != -1) {
        throw std::invalid_argument(
            "keys must be strictly sorted and duplicate-free");
      }
    }
  }

  void Build() {
    key_count = keys.size();
    std::vector<std::uint32_t> path_lengths;
    path_lengths.resize(keys.size());
    for (std::size_t i = 0; i < keys.size(); ++i) {
      std::uint32_t lcp_prev = 0U;
      std::uint32_t lcp_next = 0U;
      if (i > 0U) {
        lcp_prev = Lcp(keys[i - 1U], keys[i]);
      }
      if (i + 1U < keys.size()) {
        lcp_next = Lcp(keys[i], keys[i + 1U]);
      }
      const std::uint32_t max_lcp = std::max(lcp_prev, lcp_next);
      const std::size_t key_len = keys[i].size();
      if (max_lcp >= key_len) {
        path_lengths[i] = static_cast<std::uint32_t>(key_len);
      } else {
        path_lengths[i] = max_lcp + 1U;
      }
      InsertKey(i, path_lengths[i]);
    }
    ComputeCounts(&root);
    ComputeLevelStats();
    ChooseCutoff();
    EncodeDense();
    EncodeSparse();
    root.children.clear();
    cutoff_sparse_roots.clear();
    cutoff_sparse_roots.shrink_to_fit();
    sparse_nodes.clear();
    sparse_nodes.shrink_to_fit();
    keys.clear();
    keys.shrink_to_fit();
  }

  void InsertKey(std::size_t key_index, std::uint32_t path_len) {
    BuildNode* node = &root;
    const std::string& key = keys[key_index];
    for (std::uint32_t i = 0U; i < path_len; ++i) {
      const std::uint8_t label = ByteAt(key, i);
      auto it = node->children.find(label);
      if (it == node->children.end()) {
        auto child = std::make_unique<BuildNode>();
        BuildNode* raw = child.get();
        node->children.emplace(label, std::move(child));
        node = raw;
      } else {
        node = it->second.get();
      }
    }
    if (node->key_end) {
      throw std::invalid_argument("keys do not have unique shortest prefixes");
    }
    node->key_end = true;
    node->terminal = path_len == key.size();
    node->key_index = key_index;
  }

  std::uint64_t ComputeCounts(BuildNode* node) {
    std::uint64_t count = node->key_end ? 1U : 0U;
    for (auto& entry : node->children) {
      count += ComputeCounts(entry.second.get());
    }
    node->key_count = count;
    return count;
  }

  void ComputeLevelStats() {
    const std::uint32_t max_possible_depth =
        keys.empty() ? 0U : static_cast<std::uint32_t>(keys.back().size());
    level_nodes.assign(static_cast<std::size_t>(max_possible_depth) + 2U, 0U);
    level_internal.assign(level_nodes.size(), 0U);
    level_prefix_internal.assign(level_nodes.size(), 0U);

    std::vector<std::pair<const BuildNode*, std::uint32_t>> queue;
    queue.emplace_back(&root, 0U);
    std::size_t head = 0U;
    max_depth = 0U;
    while (head < queue.size()) {
      const BuildNode* node = queue[head].first;
      const std::uint32_t depth = queue[head].second;
      ++head;
      if (depth >= level_nodes.size()) {
        level_nodes.resize(static_cast<std::size_t>(depth) + 1U, 0U);
        level_internal.resize(level_nodes.size(), 0U);
        level_prefix_internal.resize(level_nodes.size(), 0U);
      }
      ++level_nodes[depth];
      max_depth = std::max(max_depth, depth);
      if (!node->children.empty()) {
        ++level_internal[depth];
        if (node->terminal) {
          ++level_prefix_internal[depth];
        }
        for (const auto& entry : node->children) {
          queue.emplace_back(entry.second.get(), depth + 1U);
        }
      }
    }
  }

  std::uint64_t DenseSize(std::uint32_t cutoff_level) const {
    std::uint64_t dense_nodes = 1U;
    for (std::uint32_t depth = 1U; depth < cutoff_level; ++depth) {
      if (depth >= level_internal.size()) {
        break;
      }
      dense_nodes += level_internal[depth];
    }
    return dense_nodes * kDenseBitsPerNode;
  }

  std::uint64_t SparseSize(std::uint32_t cutoff_level) const {
    std::uint64_t labels = 0U;
    std::uint64_t sparse_nodes = 0U;
    for (std::uint32_t depth = cutoff_level; depth <= max_depth; ++depth) {
      if (depth >= level_internal.size()) {
        continue;
      }
      sparse_nodes += level_internal[depth];
      if (depth < level_nodes.size() - 1U) {
        labels += level_nodes[depth + 1U];
      }
      labels += level_prefix_internal[depth];
    }
    return labels * kSparseBitsPerLabel + sparse_nodes * kSparseBitsPerNode;
  }

  void ChooseCutoff() {
    cutoff_level = 1U;
    const std::uint64_t ratio = options.sparse_dense_ratio;
    for (std::uint32_t level = 1U; level <= max_depth; ++level) {
      const std::uint64_t dense = DenseSize(level);
      const std::uint64_t sparse = SparseSize(level);
      if (dense <= std::numeric_limits<std::uint64_t>::max() / ratio &&
          dense * ratio <= sparse) {
        cutoff_level = level;
      }
    }
    if (cutoff_level > max_depth && max_depth != 0U) {
      cutoff_level = max_depth;
    }
  }

  void AppendSuffix(std::size_t key_index, std::uint32_t path_len) {
    const std::string& key = keys[key_index];
    if (static_cast<std::size_t>(path_len) > key.size()) {
      throw std::logic_error("path length exceeds key length");
    }
    const bool has_remaining = static_cast<std::size_t>(path_len) < key.size();
    leaf_has_remaining.push_back(has_remaining ? 1U : 0U);
    if (options.mode == SuffixMode::kHash) {
      hash_suffixes.push_back(Fnv1a64(key) & hash_mask);
    } else if (options.mode == SuffixMode::kReal) {
      const std::size_t remaining = key.size() - path_len;
      const std::size_t stored =
          std::min(remaining, static_cast<std::size_t>(options.real_suffix_len));
      real_stored_lens.push_back(static_cast<std::uint32_t>(stored));
      real_truncated_flags.push_back(
          remaining > stored ? static_cast<std::uint8_t>(1U)
                             : static_cast<std::uint8_t>(0U));
      for (std::size_t i = 0U; i < stored; ++i) {
        real_suffix_bytes.push_back(ByteAt(key, path_len + i));
      }
      for (std::size_t i = stored;
           i < static_cast<std::size_t>(options.real_suffix_len); ++i) {
        real_suffix_bytes.push_back(0U);
      }
    }
    ++suffix_count;
  }

  void EncodeDense() {
    std::vector<const BuildNode*> dense_nodes;
    std::vector<std::uint32_t> dense_depths;
    dense_nodes.push_back(&root);
    dense_depths.push_back(0U);

    std::vector<const BuildNode*> current;
    current.push_back(&root);
    for (std::uint32_t depth = 0U; depth + 1U < cutoff_level; ++depth) {
      std::vector<const BuildNode*> next;
      for (const BuildNode* node : current) {
        for (const auto& entry : node->children) {
          if (!entry.second->children.empty()) {
            next.push_back(entry.second.get());
          }
        }
      }
      for (const BuildNode* node : next) {
        dense_nodes.push_back(node);
        dense_depths.push_back(depth + 1U);
      }
      current = next;
    }

    dense_nodes_count = static_cast<std::uint32_t>(dense_nodes.size());
    std::map<const BuildNode*, std::uint32_t> dense_ids;
    for (std::size_t i = 0U; i < dense_nodes.size(); ++i) {
      dense_ids.emplace(dense_nodes[i], static_cast<std::uint32_t>(i));
    }

    std::vector<const BuildNode*> cutoff_sparse_nodes;
    for (std::size_t i = 0U; i < dense_nodes.size(); ++i) {
      if (dense_depths[i] + 1U != cutoff_level) {
        continue;
      }
      for (const auto& entry : dense_nodes[i]->children) {
        if (!entry.second->children.empty()) {
          cutoff_sparse_nodes.push_back(entry.second.get());
        }
      }
    }
    std::map<const BuildNode*, std::uint32_t> cutoff_ids;
    for (std::size_t i = 0U; i < cutoff_sparse_nodes.size(); ++i) {
      cutoff_ids.emplace(cutoff_sparse_nodes[i], static_cast<std::uint32_t>(i));
    }

    const std::uint64_t dense_bits =
        static_cast<std::uint64_t>(dense_nodes_count) * 256U;
    d_labels.reset(dense_bits);
    d_has_child.reset(dense_bits);
    d_is_prefix.reset(dense_nodes_count);
    dense_key_counts.assign(dense_nodes_count, 0U);

    std::uint64_t haschild_rank = 0U;
    dense_suffix_count = 0U;
    for (std::uint32_t id = 0U; id < dense_nodes_count; ++id) {
      const BuildNode* node = dense_nodes[static_cast<std::size_t>(id)];
      const std::uint32_t depth = dense_depths[static_cast<std::size_t>(id)];
      if (node->key_count > std::numeric_limits<std::uint32_t>::max()) {
        throw std::overflow_error("too many keys for 32-bit subtree counts");
      }
      dense_key_counts[static_cast<std::size_t>(id)] =
          static_cast<std::uint32_t>(node->key_count);
      if (node->terminal) {
        d_is_prefix.set(id);
      }
      for (const auto& entry : node->children) {
        const std::uint8_t label = entry.first;
        const BuildNode* child = entry.second.get();
        const std::uint64_t pos =
            static_cast<std::uint64_t>(id) * 256U + label;
        d_labels.set(pos);
        if (!child->children.empty()) {
          d_has_child.set(pos);
          ++haschild_rank;
          if (depth + 1U < cutoff_level) {
            const std::uint32_t expected =
                dense_ids.at(child);
            if (static_cast<std::uint64_t>(expected) != haschild_rank) {
              throw std::logic_error("dense child rank mismatch");
            }
          } else {
            const std::uint32_t expected =
                cutoff_ids.at(child);
            const std::uint64_t ordinal =
                haschild_rank - static_cast<std::uint64_t>(dense_nodes_count);
            if (static_cast<std::uint64_t>(expected) != ordinal) {
              throw std::logic_error("dense-to-sparse rank mismatch");
            }
          }
        } else {
          AppendSuffix(child->key_index, depth + 1U);
        }
      }
    }
    dense_suffix_count = static_cast<std::uint64_t>(suffix_count);

    d_labels.build();
    d_has_child.build();
    d_is_prefix.build();

    cutoff_sparse_roots = std::move(cutoff_sparse_nodes);
  }

  void EncodeSparse() {
    sparse_nodes = cutoff_sparse_roots;
    sparse_base = static_cast<std::uint32_t>(sparse_nodes.size());

    s_labels.clear();
    s_has_child = BitVector();
    s_louds = BitVector();
    s_is_prefix = BitVector();
    sparse_key_counts.clear();

    std::size_t level_begin = 0U;
    std::size_t level_end = sparse_nodes.size();
    std::uint32_t depth = cutoff_level;
    while (level_begin < level_end) {
      std::vector<const BuildNode*> next_nodes;
      for (std::size_t index = level_begin; index < level_end; ++index) {
        const BuildNode* node = sparse_nodes[index];
        s_is_prefix.push_back(node->terminal);
        if (node->key_count > std::numeric_limits<std::uint32_t>::max()) {
          throw std::overflow_error("too many keys for 32-bit subtree counts");
        }
        sparse_key_counts.push_back(
            static_cast<std::uint32_t>(node->key_count));

        bool first_label = true;
        if (node->terminal) {
          s_labels.push_back(0xFFU);
          s_has_child.push_back(false);
          s_louds.push_back(true);
          first_label = false;
        }
        for (const auto& entry : node->children) {
          const std::uint8_t label = entry.first;
          const BuildNode* child = entry.second.get();
          s_labels.push_back(label);
          s_has_child.push_back(!child->children.empty());
          s_louds.push_back(first_label);
          first_label = false;
          if (child->children.empty()) {
            AppendSuffix(child->key_index, depth + 1U);
          } else {
            next_nodes.push_back(child);
          }
        }
      }
      for (const BuildNode* node : next_nodes) {
        sparse_nodes.push_back(node);
      }
      level_begin = level_end;
      level_end = sparse_nodes.size();
      ++depth;
    }
    sparse_nodes_count = static_cast<std::uint32_t>(sparse_nodes.size());
    s_has_child.build();
    s_louds.build();
    s_is_prefix.build();
  }

  bool NodeTerminal(const NodeRef& node) const {
    if (node.sparse) {
      return s_is_prefix.get(node.id);
    }
    return d_is_prefix.get(node.id);
  }

  std::uint64_t NodeKeyCount(const NodeRef& node) const {
    if (node.sparse) {
      return static_cast<std::uint64_t>(
          sparse_key_counts[static_cast<std::size_t>(node.id)]);
    }
    return static_cast<std::uint64_t>(
        dense_key_counts[static_cast<std::size_t>(node.id)]);
  }

  bool FindDenseEdge(std::uint32_t node_id, std::uint8_t label,
                     EdgeRef* edge) const {
    const std::uint64_t pos =
        static_cast<std::uint64_t>(node_id) * 256U + label;
    if (!d_labels.get(pos)) {
      return false;
    }
    edge->label = label;
    edge->pos = pos;
    edge->has_child = d_has_child.get(pos);
    return true;
  }

  std::size_t SparseSearchStart(std::uint32_t node_id) const {
    const std::uint64_t start = s_louds.select1(node_id);
    if (start == BitVector::kNoPosition) {
      throw std::logic_error("invalid sparse node id");
    }
    std::size_t pos = static_cast<std::size_t>(start);
    if (s_is_prefix.get(node_id)) {
      ++pos;
    }
    return pos;
  }

  std::size_t SparseEnd(std::uint32_t node_id) const {
    if (node_id + 1U < sparse_nodes_count) {
      const std::uint64_t next = s_louds.select1(node_id + 1U);
      if (next == BitVector::kNoPosition) {
        throw std::logic_error("invalid sparse node boundary");
      }
      return static_cast<std::size_t>(next);
    }
    return s_labels.size();
  }

  bool FindSparseEdge(std::uint32_t node_id, std::uint8_t label,
                      EdgeRef* edge) const {
    std::size_t low = SparseSearchStart(node_id);
    std::size_t high = SparseEnd(node_id);
    while (low < high) {
      const std::size_t mid = low + (high - low) / 2U;
      if (s_labels[mid] < label) {
        low = mid + 1U;
      } else {
        high = mid;
      }
    }
    if (low >= SparseEnd(node_id) || s_labels[low] != label) {
      return false;
    }
    edge->label = label;
    edge->pos = static_cast<std::uint64_t>(low);
    edge->has_child = s_has_child.get(edge->pos);
    return true;
  }

  bool FindEdge(const NodeRef& node, std::uint8_t label, EdgeRef* edge) const {
    if (node.sparse) {
      return FindSparseEdge(node.id, label, edge);
    }
    return FindDenseEdge(node.id, label, edge);
  }

  bool FirstEdge(const NodeRef& node, EdgeRef* edge) const {
    if (node.sparse) {
      const std::size_t start = SparseSearchStart(node.id);
      const std::size_t end = SparseEnd(node.id);
      if (start >= end) {
        return false;
      }
      edge->label = s_labels[start];
      edge->pos = static_cast<std::uint64_t>(start);
      edge->has_child = s_has_child.get(edge->pos);
      return true;
    }
    for (std::uint32_t label = 0U; label < 256U; ++label) {
      if (d_labels.get(static_cast<std::uint64_t>(node.id) * 256U + label)) {
        return FindDenseEdge(
            node.id, static_cast<std::uint8_t>(label), edge);
      }
    }
    return false;
  }

  bool NextEdgeAfter(const NodeRef& node, std::uint8_t label,
                     EdgeRef* edge) const {
    if (node.sparse) {
      std::size_t low = SparseSearchStart(node.id);
      std::size_t high = SparseEnd(node.id);
      while (low < high) {
        const std::size_t mid = low + (high - low) / 2U;
        if (s_labels[mid] <= label) {
          low = mid + 1U;
        } else {
          high = mid;
        }
      }
      if (low >= SparseEnd(node.id)) {
        return false;
      }
      edge->label = s_labels[low];
      edge->pos = static_cast<std::uint64_t>(low);
      edge->has_child = s_has_child.get(edge->pos);
      return true;
    }
    for (std::uint32_t next = static_cast<std::uint32_t>(label) + 1U;
         next < 256U; ++next) {
      const std::uint64_t pos =
          static_cast<std::uint64_t>(node.id) * 256U + next;
      if (d_labels.get(pos)) {
        return FindDenseEdge(
            node.id, static_cast<std::uint8_t>(next), edge);
      }
    }
    return false;
  }

  NodeRef Transition(const NodeRef& node, std::uint32_t depth,
                     const EdgeRef& edge) const {
    if (node.sparse) {
      const std::uint64_t child_id =
          static_cast<std::uint64_t>(sparse_base) +
          s_has_child.rank1(edge.pos);
      if (child_id >= sparse_nodes_count) {
        throw std::logic_error("sparse child id out of range");
      }
      NodeRef child;
      child.sparse = true;
      child.id = static_cast<std::uint32_t>(child_id);
      return child;
    }
    const std::uint64_t rank = d_has_child.rank1(edge.pos + 1U);
    NodeRef child;
    if (depth + 1U < cutoff_level) {
      if (rank >= dense_nodes_count) {
        throw std::logic_error("dense child id out of range");
      }
      child.sparse = false;
      child.id = static_cast<std::uint32_t>(rank);
    } else {
      const std::uint64_t ordinal =
          rank - static_cast<std::uint64_t>(dense_nodes_count);
      if (ordinal >= sparse_nodes_count) {
        throw std::logic_error("dense-to-sparse child id out of range");
      }
      child.sparse = true;
      child.id = static_cast<std::uint32_t>(ordinal);
    }
    return child;
  }

  std::uint64_t DenseLeafSuffixIndex(std::uint64_t pos) const {
    return d_labels.rank1(pos) - d_has_child.rank1(pos);
  }

  std::uint64_t SparseLeafSuffixIndex(std::uint32_t node_id,
                                     std::uint64_t pos) const {
    const std::uint64_t non_internal_before =
        pos - s_has_child.rank1(pos);
    const std::uint64_t sentinels =
        s_is_prefix.rank1(static_cast<std::uint64_t>(node_id) + 1U);
    const std::uint64_t local = non_internal_before - sentinels;
    return dense_suffix_count + local;
  }

  LeafRef MakeLeaf(const NodeRef& node, const EdgeRef& edge,
                   std::string path) const {
    const std::uint64_t index =
        node.sparse ? SparseLeafSuffixIndex(node.id, edge.pos)
                    : DenseLeafSuffixIndex(edge.pos);
    if (index >= suffix_count) {
      throw std::logic_error("suffix index out of range");
    }
    LeafRef leaf;
    leaf.path = std::move(path);
    leaf.has_suffix = true;
    leaf.suffix_index = index;
    return leaf;
  }

  bool LeafHasRemaining(const LeafRef& leaf) const {
    return leaf_has_remaining[static_cast<std::size_t>(leaf.suffix_index)] != 0U;
  }

  std::uint64_t HashSuffix(const LeafRef& leaf) const {
    return hash_suffixes[static_cast<std::size_t>(leaf.suffix_index)];
  }

  std::uint32_t RealStoredLen(const LeafRef& leaf) const {
    return real_stored_lens[static_cast<std::size_t>(leaf.suffix_index)];
  }

  bool RealTruncated(const LeafRef& leaf) const {
    return real_truncated_flags[static_cast<std::size_t>(leaf.suffix_index)] !=
           0U;
  }

  std::size_t RealSuffixOffset(const LeafRef& leaf) const {
    return static_cast<std::size_t>(leaf.suffix_index) *
           static_cast<std::size_t>(options.real_suffix_len);
  }

  std::uint8_t RealSuffixByte(const LeafRef& leaf, std::size_t index) const {
    return real_suffix_bytes[RealSuffixOffset(leaf) + index];
  }

  bool RealSuffixGE(const LeafRef& leaf, const std::string& query,
                    int relation, bool inclusive) const {
    const std::size_t rem_query = query.size() - leaf.path.size();
    const std::uint32_t stored_len = RealStoredLen(leaf);
    const bool truncated = RealTruncated(leaf);
    if (stored_len == 0U && !truncated) {
      if (relation == 0) {
        return inclusive;
      }
      return false;
    }
    if (rem_query == 0U) {
      return true;
    }
    const std::size_t compare_len =
        std::min(static_cast<std::size_t>(stored_len), rem_query);
    for (std::size_t i = 0U; i < compare_len; ++i) {
      const std::uint8_t suffix_byte = RealSuffixByte(leaf, i);
      const std::uint8_t query_byte = ByteAt(query, leaf.path.size() + i);
      if (suffix_byte < query_byte) {
        return false;
      }
      if (suffix_byte > query_byte) {
        return true;
      }
    }
    if (rem_query < static_cast<std::size_t>(stored_len)) {
      return true;
    }
    if (!truncated) {
      if (rem_query > static_cast<std::size_t>(stored_len)) {
        return false;
      }
      return inclusive;
    }
    // The real suffix is saturated; bytes beyond real_suffix_len are unknown.
    return true;
  }

  bool LeafGE(const LeafRef& leaf, const std::string& query,
              bool inclusive) const {
    const int relation = Relation(leaf.path, query);
    if (relation == 2 || relation == 1) {
      return true;
    }
    if (relation == -2) {
      return false;
    }
    if (!leaf.has_suffix) {
      return relation == 0 ? inclusive : false;
    }
    if (options.mode != SuffixMode::kReal) {
      // Base and hash suffixes do not order the unknown key suffix.
      if (!LeafHasRemaining(leaf)) {
        return relation == 0 ? inclusive : (relation == 1);
      }
      return true;
    }
    return RealSuffixGE(leaf, query, relation, inclusive);
  }

  std::optional<LeafRef> LeftmostFromEdge(const NodeRef& parent,
                                          std::uint32_t depth,
                                          std::string path,
                                          const EdgeRef& edge) const {
    path.push_back(ByteToChar(edge.label));
    if (!edge.has_child) {
      return MakeLeaf(parent, edge, std::move(path));
    }
    const NodeRef child = Transition(parent, depth, edge);
    return LeftmostSubtreeAt(child, depth + 1U, std::move(path));
  }

  std::optional<LeafRef> LeftmostSubtreeAt(const NodeRef& node,
                                           std::uint32_t depth,
                                           std::string path) const {
    NodeRef current = node;
    std::uint32_t current_depth = depth;
    while (true) {
      if (NodeTerminal(current)) {
        LeafRef leaf;
        leaf.path = std::move(path);
        leaf.has_suffix = false;
        return leaf;
      }
      EdgeRef edge;
      if (!FirstEdge(current, &edge)) {
        return std::nullopt;
      }
      path.push_back(ByteToChar(edge.label));
      if (!edge.has_child) {
        return MakeLeaf(current, edge, std::move(path));
      }
      current = Transition(current, current_depth, edge);
      ++current_depth;
    }
  }

  std::optional<LeafRef> LeftmostFirstChild(const NodeRef& node,
                                            std::uint32_t depth,
                                            const std::string& path) const {
    EdgeRef edge;
    if (!FirstEdge(node, &edge)) {
      return std::nullopt;
    }
    return LeftmostFromEdge(node, depth, path, edge);
  }

  std::optional<LeafRef> LeftmostAfter(const NodeRef& node,
                                       std::uint32_t depth,
                                       const std::string& path,
                                       std::uint8_t label) const {
    EdgeRef edge;
    if (!NextEdgeAfter(node, label, &edge)) {
      return std::nullopt;
    }
    return LeftmostFromEdge(node, depth, path, edge);
  }

  std::optional<LeafRef> SeekNode(const NodeRef& node, std::uint32_t depth,
                                  const std::string& query, bool inclusive,
                                  const std::string& path) const {
    if (depth == query.size()) {
      if (NodeTerminal(node)) {
        if (inclusive) {
          LeafRef leaf;
          leaf.path = path;
          leaf.has_suffix = false;
          return leaf;
        }
        return LeftmostFirstChild(node, depth, path);
      }
      return LeftmostFirstChild(node, depth, path);
    }

    const std::uint8_t label = ByteAt(query, depth);
    EdgeRef edge;
    if (FindEdge(node, label, &edge)) {
      if (edge.has_child) {
        const NodeRef child = Transition(node, depth, edge);
        std::string child_path = path;
        child_path.push_back(ByteToChar(label));
        auto found = SeekNode(child, depth + 1U, query, inclusive, child_path);
        if (found.has_value()) {
          return found;
        }
      } else {
        std::string leaf_path = path;
        leaf_path.push_back(ByteToChar(label));
        LeafRef leaf = MakeLeaf(node, edge, std::move(leaf_path));
        if (LeafGE(leaf, query, inclusive)) {
          return leaf;
        }
      }
    }
    return LeftmostAfter(node, depth, path, label);
  }

  std::optional<LeafRef> Seek(const std::string& query, bool inclusive) const {
    if (empty()) {
      return std::nullopt;
    }
    NodeRef root_ref;
    root_ref.sparse = false;
    root_ref.id = 0U;
    return SeekNode(root_ref, 0U, query, inclusive, std::string());
  }

  std::string LeaderKey(const LeafRef& leaf) const {
    std::string result = leaf.path;
    if (leaf.has_suffix && options.mode == SuffixMode::kReal) {
      const std::uint32_t stored_len = RealStoredLen(leaf);
      for (std::uint32_t i = 0U; i < stored_len; ++i) {
        result.push_back(ByteToChar(RealSuffixByte(leaf, i)));
      }
    }
    return result;
  }

  bool ExactKeyInRange(const std::string& path, const std::string& lo,
                       bool lo_inclusive, const std::string& hi,
                       bool hi_inclusive) const {
    const int rel_lo = Relation(path, lo);
    const int rel_hi = Relation(path, hi);
    const bool lower_ok =
        rel_lo == 2 || rel_lo == 1 || (rel_lo == 0 && lo_inclusive);
    const bool upper_ok =
        rel_hi == -2 || rel_hi == -1 || (rel_hi == 0 && hi_inclusive);
    return lower_ok && upper_ok;
  }

  bool LeafApproxInRange(const std::string& path, const std::string& lo,
                         bool lo_inclusive, const std::string& hi,
                         bool hi_inclusive) const {
    const int rel_lo = Relation(path, lo);
    const int rel_hi = Relation(path, hi);
    if (rel_lo == -2) {
      return false;
    }
    if (rel_hi == 2 || rel_hi == 1) {
      return false;
    }
    (void)lo_inclusive;
    if (rel_hi == 0 && !hi_inclusive) {
      return false;
    }
    return true;
  }

  std::uint64_t CountSubtree(const NodeRef& node, std::uint32_t depth,
                             const std::string& path, const std::string& lo,
                             bool lo_inclusive, const std::string& hi,
                             bool hi_inclusive) const {
    const int rel_lo = Relation(path, lo);
    const int rel_hi = Relation(path, hi);
    if (rel_lo == -2) {
      return 0U;
    }
    if (rel_hi == 2 || rel_hi == 1) {
      return 0U;
    }
    const bool lower_all =
        rel_lo == 2 || rel_lo == 1 || (rel_lo == 0 && lo_inclusive);
    if (lower_all && rel_hi == -2) {
      return NodeKeyCount(node);
    }
    if (rel_hi == 0) {
      std::uint64_t count = 0U;
      if (NodeTerminal(node) &&
          ExactKeyInRange(path, lo, lo_inclusive, hi, hi_inclusive)) {
        count = 1U;
      }
      return count;
    }

    std::uint64_t count = 0U;
    if (NodeTerminal(node) &&
        ExactKeyInRange(path, lo, lo_inclusive, hi, hi_inclusive)) {
      ++count;
    }

    if (node.sparse) {
      const std::size_t start = SparseSearchStart(node.id);
      const std::size_t end = SparseEnd(node.id);
      for (std::size_t pos = start; pos < end; ++pos) {
        EdgeRef edge;
        edge.label = s_labels[pos];
        edge.pos = static_cast<std::uint64_t>(pos);
        edge.has_child = s_has_child.get(edge.pos);
        std::string child_path = path;
        child_path.push_back(ByteToChar(edge.label));
        if (edge.has_child) {
          const NodeRef child = Transition(node, depth, edge);
          count += CountSubtree(child, depth + 1U, child_path, lo,
                                lo_inclusive, hi, hi_inclusive);
        } else if (LeafApproxInRange(child_path, lo, lo_inclusive, hi,
                                     hi_inclusive)) {
          ++count;
        }
      }
      return count;
    }

    for (std::uint32_t label = 0U; label < 256U; ++label) {
      const std::uint64_t pos =
          static_cast<std::uint64_t>(node.id) * 256U + label;
      if (!d_labels.get(pos)) {
        continue;
      }
      EdgeRef edge;
      edge.label = static_cast<std::uint8_t>(label);
      edge.pos = pos;
      edge.has_child = d_has_child.get(pos);
      std::string child_path = path;
      child_path.push_back(ByteToChar(edge.label));
      if (edge.has_child) {
        const NodeRef child = Transition(node, depth, edge);
        count += CountSubtree(child, depth + 1U, child_path, lo,
                              lo_inclusive, hi, hi_inclusive);
      } else if (LeafApproxInRange(child_path, lo, lo_inclusive, hi,
                                   hi_inclusive)) {
        ++count;
      }
    }
    return count;
  }

  bool empty() const { return key_count == 0U; }

  Options options;
  std::vector<std::string> keys;
  BuildNode root;

  std::uint32_t cutoff_level = 1U;
  std::uint32_t max_depth = 0U;
  std::size_t key_count = 0U;

  std::vector<std::uint64_t> level_nodes;
  std::vector<std::uint64_t> level_internal;
  std::vector<std::uint64_t> level_prefix_internal;

  std::uint64_t hash_mask = 0U;

  BitVector d_labels;
  BitVector d_has_child;
  BitVector d_is_prefix;
  std::uint32_t dense_nodes_count = 0U;
  std::vector<std::uint32_t> dense_key_counts;
  std::uint64_t dense_suffix_count = 0U;
  std::size_t suffix_count = 0U;

  std::vector<const BuildNode*> cutoff_sparse_roots;
  std::vector<const BuildNode*> sparse_nodes;
  std::vector<std::uint8_t> s_labels;
  BitVector s_has_child;
  BitVector s_louds;
  BitVector s_is_prefix;
  std::uint32_t sparse_nodes_count = 0U;
  std::uint32_t sparse_base = 0U;
  std::vector<std::uint32_t> sparse_key_counts;

  std::vector<std::uint8_t> leaf_has_remaining;
  std::vector<std::uint64_t> hash_suffixes;
  std::vector<std::uint32_t> real_stored_lens;
  std::vector<std::uint8_t> real_truncated_flags;
  std::vector<std::uint8_t> real_suffix_bytes;
};

SuRF::SuRF(std::vector<std::string> keys, const Options& options)
    : impl_(std::make_unique<Impl>(std::move(keys), options)) {}

SuRF::~SuRF() = default;

SuRF::SuRF(SuRF&&) noexcept = default;
SuRF& SuRF::operator=(SuRF&&) noexcept = default;

bool SuRF::LookupKey(const std::string& key) const {
  if (impl_->empty()) {
    return false;
  }
  Impl::NodeRef node;
  node.sparse = false;
  node.id = 0U;
  std::uint32_t depth = 0U;
  while (true) {
    if (depth == key.size()) {
      return impl_->NodeTerminal(node);
    }
    const std::uint8_t label = ByteAt(key, depth);
    Impl::EdgeRef edge;
    if (!impl_->FindEdge(node, label, &edge)) {
      return false;
    }
    if (!edge.has_child) {
      const Impl::LeafRef leaf = impl_->MakeLeaf(node, edge, std::string());
      if (impl_->options.mode == SuffixMode::kNone) {
        return true;
      }
      if (impl_->options.mode == SuffixMode::kHash) {
        return (Fnv1a64(key) & impl_->hash_mask) ==
               impl_->HashSuffix(leaf);
      }
      const std::uint32_t stored_len = impl_->RealStoredLen(leaf);
      const bool truncated = impl_->RealTruncated(leaf);
      const std::size_t remainder = key.size() - depth - 1U;
      if (stored_len == 0U && !truncated) {
        return remainder == 0U;
      }
      if (remainder == 0U) {
        return false;
      }
      if (remainder < static_cast<std::size_t>(stored_len)) {
        return false;
      }
      const std::size_t compare_len =
          std::min<std::size_t>(static_cast<std::size_t>(stored_len),
                                remainder);
      for (std::size_t i = 0U; i < compare_len; ++i) {
        const std::uint8_t stored = impl_->RealSuffixByte(leaf, i);
        const std::uint8_t query_byte =
            ByteAt(key, static_cast<std::size_t>(depth) + 1U + i);
        if (stored != query_byte) {
          return false;
        }
      }
      if (!truncated) {
        return remainder == static_cast<std::size_t>(stored_len);
      }
      return remainder > static_cast<std::size_t>(stored_len);
    }
    node = impl_->Transition(node, depth, edge);
    ++depth;
  }
}

bool SuRF::MoveToKeyGreaterThan(const std::string& key, bool inclusive,
                                std::string* result) const {
  auto leaf = impl_->Seek(key, inclusive);
  if (!leaf.has_value()) {
    return false;
  }
  if (result != nullptr) {
    *result = impl_->LeaderKey(*leaf);
  }
  return true;
}

std::optional<std::string> SuRF::MoveToKeyGreaterThan(const std::string& key,
                                                      bool inclusive) const {
  auto leaf = impl_->Seek(key, inclusive);
  if (!leaf.has_value()) {
    return std::nullopt;
  }
  return impl_->LeaderKey(*leaf);
}

bool SuRF::LookupRange(const std::string& lo, bool lo_inclusive,
                       const std::string& hi, bool hi_inclusive) const {
  const int bounds_relation = Relation(lo, hi);
  if (bounds_relation == 2 ||
      (bounds_relation == 0 && !(lo_inclusive && hi_inclusive))) {
    return false;
  }
  auto leaf = impl_->Seek(lo, lo_inclusive);
  if (!leaf.has_value()) {
    return false;
  }
  const std::string leader = impl_->LeaderKey(*leaf);
  const int relation = Relation(leader, hi);
  if (relation == -2 || relation == -1) {
    return true;
  }
  if (relation == 0) {
    return hi_inclusive;
  }
  return false;
}

std::uint64_t SuRF::ApproximateCount(const std::string& lo,
                                     const std::string& hi) const {
  if (Relation(lo, hi) == 2) {
    return 0U;
  }
  if (impl_->empty()) {
    return 0U;
  }
  Impl::NodeRef root_ref;
  root_ref.sparse = false;
  root_ref.id = 0U;
  return impl_->CountSubtree(root_ref, 0U, std::string(), lo, true, hi, true);
}

std::size_t SuRF::size() const { return impl_->key_count; }

bool SuRF::empty() const { return impl_->empty(); }

std::uint32_t SuRF::cutoffLevel() const { return impl_->cutoff_level; }

std::uint32_t SuRF::maxDepth() const { return impl_->max_depth; }

std::uint32_t SuRF::sparseDenseRatio() const {
  return impl_->options.sparse_dense_ratio;
}

const Options& SuRF::options() const { return impl_->options; }

std::size_t SuRF::memoryUsage() const {
  const auto& impl = *impl_;
  std::size_t bytes = 0U;
  bytes += impl.d_labels.words().size() * sizeof(std::uint64_t);
  bytes += impl.d_has_child.words().size() * sizeof(std::uint64_t);
  bytes += impl.d_is_prefix.words().size() * sizeof(std::uint64_t);
  bytes += impl.s_has_child.words().size() * sizeof(std::uint64_t);
  bytes += impl.s_louds.words().size() * sizeof(std::uint64_t);
  bytes += impl.s_is_prefix.words().size() * sizeof(std::uint64_t);
  bytes += impl.s_labels.size() * sizeof(std::uint8_t);
  bytes += impl.dense_key_counts.size() * sizeof(std::uint32_t);
  bytes += impl.sparse_key_counts.size() * sizeof(std::uint32_t);
  bytes += impl.leaf_has_remaining.size() * sizeof(std::uint8_t);
  bytes += impl.hash_suffixes.size() * sizeof(std::uint64_t);
  bytes += impl.real_stored_lens.size() * sizeof(std::uint32_t);
  bytes += impl.real_truncated_flags.size() * sizeof(std::uint8_t);
  bytes += impl.real_suffix_bytes.size() * sizeof(std::uint8_t);
  return bytes;
}

}  // namespace surf
