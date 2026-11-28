#ifndef ART_OLC_ART_HPP
#define ART_OLC_ART_HPP

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace art {

class Node;

namespace detail {

constexpr std::uint64_t kLockBit = 1ULL;
constexpr std::uint64_t kObsoleteBit = 2ULL;
constexpr std::uint64_t kVersionIncrement = 4ULL;

enum class NodeKind : std::uint8_t {
  kLeaf = 0,
  kNode4 = 1,
  kNode16 = 2,
  kNode48 = 3,
  kNode256 = 4
};

struct ChildEntry {
  std::uint8_t key = 0;
  Node* child = nullptr;
};

inline int compare_bytes(std::string_view lhs, std::string_view rhs) noexcept {
  const std::size_t common = std::min(lhs.size(), rhs.size());
  for (std::size_t index = 0; index < common; ++index) {
    const auto left = static_cast<unsigned char>(lhs[index]);
    const auto right = static_cast<unsigned char>(rhs[index]);
    if (left != right) {
      return left < right ? -1 : 1;
    }
  }
  if (lhs.size() == rhs.size()) {
    return 0;
  }
  return lhs.size() < rhs.size() ? -1 : 1;
}

inline std::size_t common_prefix_length(std::string_view lhs,
                                        std::size_t lhs_from,
                                        std::string_view rhs,
                                        std::size_t rhs_from,
                                        std::size_t limit) noexcept {
  std::size_t matched = 0;
  while (matched < limit && lhs_from + matched < lhs.size() &&
         rhs_from + matched < rhs.size() &&
         lhs[lhs_from + matched] == rhs[rhs_from + matched]) {
    ++matched;
  }
  return matched;
}

inline bool is_leaf_kind(NodeKind kind) noexcept {
  return kind == NodeKind::kLeaf;
}

inline NodeKind kind_for_count(std::size_t count) noexcept {
  if (count <= 4U) {
    return NodeKind::kNode4;
  }
  if (count <= 16U) {
    return NodeKind::kNode16;
  }
  if (count <= 48U) {
    return NodeKind::kNode48;
  }
  return NodeKind::kNode256;
}

inline std::size_t capacity_for_kind(NodeKind kind) noexcept {
  switch (kind) {
    case NodeKind::kNode4:
      return 4U;
    case NodeKind::kNode16:
      return 16U;
    case NodeKind::kNode48:
      return 48U;
    case NodeKind::kNode256:
      return 256U;
    case NodeKind::kLeaf:
      return 0U;
  }
  return 0U;
}

inline void sort_entries(std::vector<ChildEntry>& entries) {
  std::sort(entries.begin(), entries.end(),
            [](const ChildEntry& lhs, const ChildEntry& rhs) {
              return lhs.key < rhs.key;
            });
}

inline std::size_t find_entry(const std::vector<ChildEntry>& entries,
                              std::uint8_t key) noexcept {
  for (std::size_t index = 0; index < entries.size(); ++index) {
    if (entries[index].key == key) {
      return index;
    }
  }
  return entries.size();
}

inline void add_entry(std::vector<ChildEntry>& entries, std::uint8_t key,
                      Node* child) {
  entries.push_back(ChildEntry{key, child});
  sort_entries(entries);
}

inline void replace_entry(std::vector<ChildEntry>& entries, std::uint8_t key,
                          Node* child) {
  const std::size_t position = find_entry(entries, key);
  if (position == entries.size()) {
    add_entry(entries, key, child);
    return;
  }
  entries[position].child = child;
}

inline void remove_entry(std::vector<ChildEntry>& entries,
                         std::uint8_t key) {
  const std::size_t position = find_entry(entries, key);
  if (position != entries.size()) {
    entries.erase(entries.begin() + static_cast<std::ptrdiff_t>(position));
  }
}

}  // namespace detail

struct Child {
  std::uint8_t key = 0;
  class Node* child = nullptr;
};

class Node {
 public:
  Node(detail::NodeKind kind, std::string prefix)
      : version_(detail::kVersionIncrement),
        kind_(kind),
        prefix_(std::move(prefix)) {}

  virtual ~Node() = default;

  Node(const Node&) = delete;
  Node& operator=(const Node&) = delete;

  detail::NodeKind kind() const noexcept { return kind_; }
  bool is_leaf() const noexcept { return detail::is_leaf_kind(kind_); }
  const std::string& prefix() const noexcept { return prefix_; }
  std::atomic<std::uint64_t>& version() noexcept { return version_; }
  const std::atomic<std::uint64_t>& version() const noexcept {
    return version_;
  }

 private:
  alignas(64) std::atomic<std::uint64_t> version_;
  const detail::NodeKind kind_;
  const std::string prefix_;
};

class InnerNode : public Node {
 public:
  InnerNode(detail::NodeKind kind, std::string prefix, Node* terminal)
      : Node(kind, std::move(prefix)), terminal_(terminal) {}

  ~InnerNode() override = default;

  Node* terminal() const noexcept { return terminal_; }
  virtual std::uint16_t child_count() const noexcept = 0;
  virtual std::uint8_t child_key(std::uint16_t index) const noexcept = 0;
  virtual Node* child_at(std::uint16_t index) const noexcept = 0;
  virtual Node* find_child(std::uint8_t key) const noexcept = 0;
  virtual bool validate_links() const noexcept = 0;

 private:
  Node* const terminal_;
};

template <typename Value>
class Leaf final : public Node {
 public:
  Leaf(std::string key, Value value)
      : Node(detail::NodeKind::kLeaf, std::string()),
        key_(std::move(key)),
        value_(std::move(value)) {}

  ~Leaf() override = default;

  const std::string& key() const noexcept { return key_; }
  const Value& value() const noexcept { return value_; }

 private:
  const std::string key_;
  const Value value_;
};

class Node4 final : public InnerNode {
 public:
  Node4(std::string prefix, Node* terminal,
        const std::vector<detail::ChildEntry>& entries)
      : InnerNode(detail::NodeKind::kNode4, std::move(prefix), terminal),
        keys_(),
        children_(),
        count_(0) {
    assign(entries);
  }

  ~Node4() override = default;

  std::uint16_t child_count() const noexcept override { return count_; }

  std::uint8_t child_key(std::uint16_t index) const noexcept override {
    return keys_[index];
  }

  Node* child_at(std::uint16_t index) const noexcept override {
    return children_[index];
  }

  Node* find_child(std::uint8_t key) const noexcept override {
    for (std::uint16_t index = 0; index < count_; ++index) {
      if (keys_[index] == key) {
        return children_[index];
      }
    }
    return nullptr;
  }

  bool validate_links() const noexcept override {
    if (count_ > keys_.size()) {
      return false;
    }
    for (std::uint16_t index = 0; index < count_; ++index) {
      if (children_[index] == nullptr) {
        return false;
      }
      if (index != 0U && keys_[index - 1U] >= keys_[index]) {
        return false;
      }
    }
    return true;
  }

 private:
  void assign(const std::vector<detail::ChildEntry>& entries) {
    if (entries.size() > keys_.size()) {
      throw std::length_error("Node4 capacity exceeded");
    }
    for (std::size_t index = 0; index < entries.size(); ++index) {
      keys_[index] = entries[index].key;
      children_[index] = entries[index].child;
    }
    count_ = static_cast<std::uint16_t>(entries.size());
  }

  std::array<std::uint8_t, 4> keys_;
  std::array<Node*, 4> children_;
  std::uint16_t count_;
};

class Node16 final : public InnerNode {
 public:
  Node16(std::string prefix, Node* terminal,
         const std::vector<detail::ChildEntry>& entries)
      : InnerNode(detail::NodeKind::kNode16, std::move(prefix), terminal),
        keys_(),
        children_(),
        count_(0) {
    assign(entries);
  }

  ~Node16() override = default;

  std::uint16_t child_count() const noexcept override { return count_; }

  std::uint8_t child_key(std::uint16_t index) const noexcept override {
    return keys_[index];
  }

  Node* child_at(std::uint16_t index) const noexcept override {
    return children_[index];
  }

  Node* find_child(std::uint8_t key) const noexcept override {
    std::uint16_t low = 0;
    std::uint16_t high = count_;
    while (low < high) {
      const std::uint16_t middle =
          static_cast<std::uint16_t>(low + (high - low) / 2U);
      if (keys_[middle] == key) {
        return children_[middle];
      }
      if (keys_[middle] < key) {
        low = static_cast<std::uint16_t>(middle + 1U);
      } else {
        high = middle;
      }
    }
    return nullptr;
  }

  bool validate_links() const noexcept override {
    if (count_ > keys_.size()) {
      return false;
    }
    for (std::uint16_t index = 0; index < count_; ++index) {
      if (children_[index] == nullptr) {
        return false;
      }
      if (index != 0U && keys_[index - 1U] >= keys_[index]) {
        return false;
      }
    }
    return true;
  }

 private:
  void assign(const std::vector<detail::ChildEntry>& entries) {
    if (entries.size() > keys_.size()) {
      throw std::length_error("Node16 capacity exceeded");
    }
    for (std::size_t index = 0; index < entries.size(); ++index) {
      keys_[index] = entries[index].key;
      children_[index] = entries[index].child;
    }
    count_ = static_cast<std::uint16_t>(entries.size());
  }

  std::array<std::uint8_t, 16> keys_;
  std::array<Node*, 16> children_;
  std::uint16_t count_;
};

class Node48 final : public InnerNode {
 public:
  Node48(std::string prefix, Node* terminal,
         const std::vector<detail::ChildEntry>& entries)
      : InnerNode(detail::NodeKind::kNode48, std::move(prefix), terminal),
        keys_(),
        children_(),
        index_(),
        count_(0) {
    assign(entries);
  }

  ~Node48() override = default;

  std::uint16_t child_count() const noexcept override { return count_; }

  std::uint8_t child_key(std::uint16_t index) const noexcept override {
    return keys_[index];
  }

  Node* child_at(std::uint16_t index) const noexcept override {
    return children_[index];
  }

  Node* find_child(std::uint8_t key) const noexcept override {
    const std::uint8_t slot = index_[key];
    if (slot == kEmptySlot) {
      return nullptr;
    }
    return children_[slot];
  }

  bool validate_links() const noexcept override {
    if (count_ > keys_.size()) {
      return false;
    }
    for (std::uint16_t index = 0; index < count_; ++index) {
      const std::uint8_t key = keys_[index];
      if (children_[index] == nullptr || index_[key] != index) {
        return false;
      }
      if (index != 0U && keys_[index - 1U] >= key) {
        return false;
      }
    }
    for (std::size_t key = 0; key < index_.size(); ++key) {
      const std::uint8_t slot = index_[key];
      if (slot != kEmptySlot &&
          (slot >= count_ ||
           keys_[slot] != static_cast<std::uint8_t>(key))) {
        return false;
      }
    }
    return true;
  }

 private:
  static constexpr std::uint8_t kEmptySlot = 0xFFU;

  void assign(const std::vector<detail::ChildEntry>& entries) {
    if (entries.size() > keys_.size()) {
      throw std::length_error("Node48 capacity exceeded");
    }
    index_.fill(kEmptySlot);
    for (std::size_t index = 0; index < entries.size(); ++index) {
      const auto slot = static_cast<std::uint8_t>(index);
      const std::uint8_t key = entries[index].key;
      keys_[index] = key;
      children_[index] = entries[index].child;
      index_[key] = slot;
    }
    count_ = static_cast<std::uint16_t>(entries.size());
  }

  std::array<std::uint8_t, 48> keys_;
  std::array<Node*, 48> children_;
  std::array<std::uint8_t, 256> index_;
  std::uint16_t count_;
};

class Node256 final : public InnerNode {
 public:
  Node256(std::string prefix, Node* terminal,
          const std::vector<detail::ChildEntry>& entries)
      : InnerNode(detail::NodeKind::kNode256, std::move(prefix), terminal),
        keys_(),
        children_(),
        count_(0) {
    assign(entries);
  }

  ~Node256() override = default;

  std::uint16_t child_count() const noexcept override { return count_; }

  std::uint8_t child_key(std::uint16_t index) const noexcept override {
    return keys_[index];
  }

  Node* child_at(std::uint16_t index) const noexcept override {
    return children_[keys_[index]];
  }

  Node* find_child(std::uint8_t key) const noexcept override {
    return children_[key];
  }

  bool validate_links() const noexcept override {
    if (count_ > children_.size()) {
      return false;
    }
    std::size_t present = 0U;
    for (std::size_t key = 0; key < children_.size(); ++key) {
      if (children_[key] != nullptr) {
        ++present;
      }
    }
    if (present != count_) {
      return false;
    }
    for (std::uint16_t index = 0; index < count_; ++index) {
      if (children_[keys_[index]] == nullptr) {
        return false;
      }
      if (index != 0U && keys_[index - 1U] >= keys_[index]) {
        return false;
      }
    }
    return true;
  }

 private:
  void assign(const std::vector<detail::ChildEntry>& entries) {
    if (entries.size() > children_.size()) {
      throw std::length_error("Node256 capacity exceeded");
    }
    keys_.fill(0U);
    children_.fill(nullptr);
    for (std::size_t index = 0; index < entries.size(); ++index) {
      const std::uint8_t key = entries[index].key;
      keys_[index] = key;
      children_[key] = entries[index].child;
    }
    count_ = static_cast<std::uint16_t>(entries.size());
  }

  std::array<std::uint8_t, 256> keys_;
  std::array<Node*, 256> children_;
  std::uint16_t count_;
};

class InnerNodeView {
 public:
  static std::vector<detail::ChildEntry> entries(const InnerNode* node) {
    std::vector<detail::ChildEntry> result;
    const std::uint16_t count = node->child_count();
    result.reserve(count);
    for (std::uint16_t index = 0; index < count; ++index) {
      result.push_back(
          detail::ChildEntry{node->child_key(index), node->child_at(index)});
    }
    return result;
  }
};

inline InnerNode* make_inner(detail::NodeKind kind, std::string prefix,
                            Node* terminal,
                            const std::vector<detail::ChildEntry>& entries) {
  switch (kind) {
    case detail::NodeKind::kNode4:
      return new Node4(std::move(prefix), terminal, entries);
    case detail::NodeKind::kNode16:
      return new Node16(std::move(prefix), terminal, entries);
    case detail::NodeKind::kNode48:
      return new Node48(std::move(prefix), terminal, entries);
    case detail::NodeKind::kNode256:
      return new Node256(std::move(prefix), terminal, entries);
    case detail::NodeKind::kLeaf:
      break;
  }
  throw std::logic_error("leaf kind is not an inner node");
}

inline InnerNode* make_inner_for_entries(
    std::string prefix, Node* terminal,
    const std::vector<detail::ChildEntry>& entries) {
  return make_inner(detail::kind_for_count(entries.size()), std::move(prefix),
                    terminal, entries);
}

inline void unlock_node(Node* node, bool obsolete) noexcept {
  const std::uint64_t current =
      node->version().load(std::memory_order_relaxed);
  std::uint64_t next =
      (current & ~(detail::kLockBit | detail::kObsoleteBit)) +
      detail::kVersionIncrement;
  if (obsolete) {
    next |= detail::kObsoleteBit;
  }
  node->version().store(next, std::memory_order_release);
}

class EpochManager {
 public:
  static constexpr std::size_t kMaxSlots = 1024U;

  class Guard {
   public:
    Guard() : slot_(thread_slot()) { EpochManager::instance().enter(slot_); }
    ~Guard() { EpochManager::instance().leave(slot_); }

    Guard(const Guard&) = delete;
    Guard& operator=(const Guard&) = delete;

   private:
    std::size_t slot_;
  };

  static EpochManager& instance() {
    static EpochManager* manager = new EpochManager();
    return *manager;
  }

  void retire_nodes(const std::vector<Node*>& nodes) {
    if (nodes.empty()) {
      return;
    }

    const std::uint64_t epoch = epoch_.load(std::memory_order_seq_cst);
    bool should_reclaim = false;
    {
      std::lock_guard<std::mutex> lock(retire_mutex_);
      for (Node* node : nodes) {
        retired_.push_back(Retired{epoch, node});
      }
      if (retired_.size() >= kReclaimThreshold) {
        should_reclaim = true;
      }
    }
    if (should_reclaim) {
      reclaim();
    }
  }

  void reclaim_now() { reclaim(); }

 private:
  struct Retired {
    std::uint64_t epoch;
    Node* node;
  };

  struct ThreadSlot {
    std::size_t slot = kMaxSlots;

    ~ThreadSlot() {
      if (slot != kMaxSlots) {
        EpochManager::instance().release_slot(slot);
      }
    }
  };

  static constexpr std::size_t kReclaimThreshold = 256U;

  EpochManager() : epoch_(1U), slots_(), used_() {
    for (auto& slot : slots_) {
      slot.store(0U, std::memory_order_relaxed);
    }
  }

  static std::size_t thread_slot() {
    static thread_local ThreadSlot state;
    if (state.slot == kMaxSlots) {
      state.slot = instance().acquire_slot();
    }
    return state.slot;
  }

  std::size_t acquire_slot() {
    std::lock_guard<std::mutex> lock(slot_mutex_);
    for (std::size_t index = 0; index < used_.size(); ++index) {
      if (!used_[index]) {
        used_[index] = true;
        return index;
      }
    }
    throw std::runtime_error("OLC ART EBR thread slot exhaustion");
  }

  void release_slot(std::size_t slot) noexcept {
    slots_[slot].store(0U, std::memory_order_release);
    std::lock_guard<std::mutex> lock(slot_mutex_);
    used_[slot] = false;
  }

  void enter(std::size_t slot) noexcept {
    for (;;) {
      const std::uint64_t current = epoch_.load(std::memory_order_seq_cst);
      slots_[slot].store(current, std::memory_order_seq_cst);
      if (epoch_.load(std::memory_order_seq_cst) == current) {
        return;
      }
    }
  }

  void leave(std::size_t slot) noexcept {
    slots_[slot].store(0U, std::memory_order_seq_cst);
  }

  void reclaim() {
    std::vector<Retired> free_now;
    {
      std::lock_guard<std::mutex> lock(retire_mutex_);
      if (retired_.empty()) {
        return;
      }

      const std::uint64_t new_epoch =
          epoch_.fetch_add(1U, std::memory_order_seq_cst) + 1U;

      std::uint64_t oldest_reader = new_epoch;
      bool has_reader = false;
      for (auto& slot : slots_) {
        const std::uint64_t value = slot.load(std::memory_order_seq_cst);
        if (value != 0U) {
          if (!has_reader || value < oldest_reader) {
            oldest_reader = value;
          }
          has_reader = true;
        }
      }

      std::vector<Retired> keep;
      keep.reserve(retired_.size());
      free_now.reserve(retired_.size());
      for (const Retired& retired : retired_) {
        if (!has_reader || retired.epoch < oldest_reader) {
          free_now.push_back(retired);
        } else {
          keep.push_back(retired);
        }
      }
      retired_.swap(keep);
    }

    for (const Retired& retired : free_now) {
      delete retired.node;
    }
  }

  std::atomic<std::uint64_t> epoch_;
  std::array<std::atomic<std::uint64_t>, kMaxSlots> slots_;
  std::array<bool, kMaxSlots> used_;
  std::mutex slot_mutex_;
  std::mutex retire_mutex_;
  std::vector<Retired> retired_;
};

inline bool try_lock_node(Node* node) {
  for (;;) {
    std::uint64_t current = node->version().load(std::memory_order_acquire);
    if ((current & detail::kObsoleteBit) != 0U) {
      return false;
    }
    if ((current & detail::kLockBit) != 0U) {
      std::this_thread::yield();
      continue;
    }
    const std::uint64_t desired = current | detail::kLockBit;
    if (node->version().compare_exchange_weak(
            current, desired, std::memory_order_acq_rel,
            std::memory_order_acquire)) {
      return true;
    }
  }
}

inline Node* try_lock_root(std::atomic<Node*>& root) {
  for (;;) {
    Node* candidate = root.load(std::memory_order_acquire);
    if (candidate == nullptr) {
      return nullptr;
    }
    if (!try_lock_node(candidate)) {
      std::this_thread::yield();
      continue;
    }
    if (root.load(std::memory_order_acquire) == candidate) {
      return candidate;
    }
    unlock_node(candidate, false);
  }
}

struct DebugStatistics {
  std::size_t leaves = 0;
  std::size_t node4 = 0;
  std::size_t node16 = 0;
  std::size_t node48 = 0;
  std::size_t node256 = 0;
  std::size_t keys = 0;
  bool valid = false;
};

template <typename Value>
class AdaptiveRadixTree {
 public:
  using value_type = Value;
  using key_type = std::string;
  using pair_type = std::pair<std::string, Value>;

  AdaptiveRadixTree() : root_(new Node4(std::string(), nullptr, {})), size_(0) {}

  ~AdaptiveRadixTree() {
    Node* root = root_.load(std::memory_order_acquire);
    destroy_subtree(root);
    EpochManager::instance().reclaim_now();
  }

  AdaptiveRadixTree(const AdaptiveRadixTree&) = delete;
  AdaptiveRadixTree& operator=(const AdaptiveRadixTree&) = delete;
  AdaptiveRadixTree(AdaptiveRadixTree&&) = delete;
  AdaptiveRadixTree& operator=(AdaptiveRadixTree&&) = delete;

  bool Insert(std::string_view key, Value value) {
    return insert_impl(key, std::move(value));
  }

  bool Insert(const void* key, std::size_t key_size, Value value) {
    if (key == nullptr && key_size != 0U) {
      throw std::invalid_argument("null key with non-zero size");
    }
    const char* bytes =
        key_size == 0U ? "" : static_cast<const char*>(key);
    return insert_impl(std::string_view(bytes, key_size), std::move(value));
  }

  bool Put(std::string_view key, Value value) {
    return Insert(key, std::move(value));
  }

  bool Put(const void* key, std::size_t key_size, Value value) {
    return Insert(key, key_size, std::move(value));
  }

  bool Upsert(std::string_view key, Value value) {
    static_cast<void>(Insert(key, std::move(value)));
    return true;
  }

  bool Upsert(const void* key, std::size_t key_size, Value value) {
    static_cast<void>(Insert(key, key_size, std::move(value)));
    return true;
  }

  bool Update(std::string_view key, const Value& value) {
    EpochManager::Guard guard;
    for (;;) {
      Node* root = try_lock_root(root_);
      if (root == nullptr) {
        std::this_thread::yield();
        continue;
      }

      WriteSession session;
      session.attach(root);
      bool updated = false;
      Node* new_root =
          update_node(root, key, value, 0U, updated, session);
      if (session.aborted()) {
        continue;
      }
      if (!updated) {
        return false;
      }
      session.commit(root_, new_root);
      return true;
    }
  }

  bool Update(const void* key, std::size_t key_size, const Value& value) {
    if (key == nullptr && key_size != 0U) {
      throw std::invalid_argument("null key with non-zero size");
    }
    const char* bytes =
        key_size == 0U ? "" : static_cast<const char*>(key);
    return Update(std::string_view(bytes, key_size), value);
  }

  bool Get(std::string_view key, Value* value) const {
    return get_impl(key, [value](const Value& found) {
      if (value != nullptr) {
        *value = found;
      }
    });
  }

  bool Get(const void* key, std::size_t key_size, Value* value) const {
    if (key == nullptr && key_size != 0U) {
      throw std::invalid_argument("null key with non-zero size");
    }
    const char* bytes =
        key_size == 0U ? "" : static_cast<const char*>(key);
    return Get(std::string_view(bytes, key_size), value);
  }

  bool Get(std::string_view key, Value& value) const {
    return Get(key, &value);
  }

  bool Get(const void* key, std::size_t key_size, Value& value) const {
    return Get(key, key_size, &value);
  }

  std::optional<Value> Get(std::string_view key) const {
    std::optional<Value> result;
    static_cast<void>(get_impl(key, [&result](const Value& found) {
      result.emplace(found);
    }));
    return result;
  }

  std::optional<Value> Get(const void* key, std::size_t key_size) const {
    if (key == nullptr && key_size != 0U) {
      throw std::invalid_argument("null key with non-zero size");
    }
    const char* bytes =
        key_size == 0U ? "" : static_cast<const char*>(key);
    return Get(std::string_view(bytes, key_size));
  }

  bool Find(std::string_view key, Value* value) const {
    return Get(key, value);
  }

  bool Find(const void* key, std::size_t key_size, Value* value) const {
    return Get(key, key_size, value);
  }

  bool Contains(std::string_view key) const { return Get(key, nullptr); }

  bool Contains(const void* key, std::size_t key_size) const {
    return Get(key, key_size, nullptr);
  }

  bool Erase(std::string_view key) {
    EpochManager::Guard guard;
    for (;;) {
      Node* root = try_lock_root(root_);
      if (root == nullptr) {
        std::this_thread::yield();
        continue;
      }

      WriteSession session;
      session.attach(root);
      bool erased = false;
      Node* new_root = erase_node(root, key, 0U, erased, session);
      if (session.aborted()) {
        continue;
      }
      if (!erased) {
        return false;
      }
      if (new_root == nullptr) {
        new_root = new Node4(std::string(), nullptr, {});
      }
      session.commit(root_, new_root);
      size_.fetch_sub(1U, std::memory_order_acq_rel);
      return true;
    }
  }

  bool Erase(const void* key, std::size_t key_size) {
    if (key == nullptr && key_size != 0U) {
      throw std::invalid_argument("null key with non-zero size");
    }
    const char* bytes =
        key_size == 0U ? "" : static_cast<const char*>(key);
    return Erase(std::string_view(bytes, key_size));
  }

  bool Remove(std::string_view key) { return Erase(key); }

  bool Remove(const void* key, std::size_t key_size) {
    return Erase(key, key_size);
  }

  bool Delete(std::string_view key) { return Erase(key); }

  bool Delete(const void* key, std::size_t key_size) {
    return Erase(key, key_size);
  }

  template <typename Callback>
  bool Scan(std::string_view start, std::string_view end,
            Callback&& callback) const {
    const bool bounded_end = !end.empty();
    return scan_impl(start, end, bounded_end, true, true,
                     std::forward<Callback>(callback));
  }

  template <typename Callback>
  bool ScanInclusive(std::string_view start, std::string_view end,
                     Callback&& callback) const {
    const bool bounded_end = !end.empty();
    return scan_impl(start, end, bounded_end, true, true,
                     std::forward<Callback>(callback));
  }

  template <typename Callback>
  bool ScanExclusive(std::string_view start, std::string_view end,
                     Callback&& callback) const {
    const bool bounded_end = !end.empty();
    return scan_impl(start, end, bounded_end, false, true,
                     std::forward<Callback>(callback));
  }

  template <typename Callback>
  bool ForEach(Callback&& callback) const {
    return scan_impl(std::string_view(), std::string_view(), false, true,
                     false,
                     std::forward<Callback>(callback));
  }

  template <typename Callback>
  bool ScanPrefix(std::string_view prefix, Callback&& callback) const {
    const std::optional<std::string> upper = prefix_upper_bound(prefix);
    if (upper.has_value()) {
      return scan_impl(prefix, *upper, true, false, true,
                       std::forward<Callback>(callback));
    }
    return scan_impl(prefix, std::string_view(), false, false, true,
                     std::forward<Callback>(callback));
  }

  template <typename Callback>
  bool ScanBounded(std::string_view start,
                   std::optional<std::string_view> end, bool inclusive_end,
                   Callback&& callback) const {
    if (!end.has_value()) {
      return scan_impl(start, std::string_view(), false, inclusive_end, true,
                       std::forward<Callback>(callback));
    }
    return scan_impl(start, *end, true, inclusive_end, true,
                     std::forward<Callback>(callback));
  }

  std::vector<pair_type> Scan(std::string_view start = std::string_view(),
                              std::string_view end = std::string_view()) const {
    std::vector<pair_type> result;
    Scan(start, end, [&result](const std::string& key, const Value& value) {
      result.emplace_back(key, value);
      return true;
    });
    return result;
  }

  std::vector<pair_type> ScanInclusive(
      std::string_view start, std::string_view end) const {
    std::vector<pair_type> result;
    ScanInclusive(start, end,
                  [&result](const std::string& key, const Value& value) {
                    result.emplace_back(key, value);
                    return true;
                  });
    return result;
  }

  std::vector<pair_type> ScanExclusive(
      std::string_view start, std::string_view end) const {
    std::vector<pair_type> result;
    ScanExclusive(start, end,
                  [&result](const std::string& key, const Value& value) {
                    result.emplace_back(key, value);
                    return true;
                  });
    return result;
  }

  std::vector<pair_type> ScanPrefix(std::string_view prefix) const {
    std::vector<pair_type> result;
    ScanPrefix(prefix,
               [&result](const std::string& key, const Value& value) {
                 result.emplace_back(key, value);
                 return true;
               });
    return result;
  }

  std::vector<pair_type> ScanBounded(
      std::string_view start, std::optional<std::string_view> end,
      bool inclusive_end = true) const {
    std::vector<pair_type> result;
    ScanBounded(start, end, inclusive_end,
                [&result](const std::string& key, const Value& value) {
                  result.emplace_back(key, value);
                  return true;
                });
    return result;
  }

  std::size_t Size() const noexcept {
    return size_.load(std::memory_order_acquire);
  }

  std::size_t size() const noexcept { return Size(); }

  bool Empty() const noexcept { return Size() == 0U; }

  bool empty() const noexcept { return Empty(); }

  bool insert(std::string_view key, Value value) {
    return Insert(key, std::move(value));
  }

  bool erase(std::string_view key) { return Erase(key); }

  bool remove(std::string_view key) { return Erase(key); }

  bool contains(std::string_view key) const { return Contains(key); }

  std::optional<Value> get(std::string_view key) const { return Get(key); }

  std::size_t count() const noexcept { return Size(); }

  void Clear() {
    EpochManager::Guard guard;
    for (;;) {
      Node* root = try_lock_root(root_);
      if (root == nullptr) {
        std::this_thread::yield();
        continue;
      }

      std::vector<Node*> old_nodes;
      collect_subtree(root, old_nodes);
      Node* empty_root = new Node4(std::string(), nullptr, {});
      size_.store(0U, std::memory_order_release);
      root_.store(empty_root, std::memory_order_release);

      unlock_node(root, true);
      for (Node* node : old_nodes) {
        if (node == root) {
          continue;
        }
        if (try_lock_node(node)) {
          unlock_node(node, true);
        }
      }
      EpochManager::instance().retire_nodes(old_nodes);
      return;
    }
  }

  void clear() { Clear(); }

  detail::NodeKind RootKind() const {
    EpochManager::Guard guard;
    for (;;) {
      Node* root = root_.load(std::memory_order_acquire);
      if (root == nullptr) {
        return detail::NodeKind::kNode4;
      }
      const std::uint64_t before =
          root->version().load(std::memory_order_acquire);
      if ((before & (detail::kLockBit | detail::kObsoleteBit)) != 0U) {
        std::this_thread::yield();
        continue;
      }
      const detail::NodeKind kind = root->kind();
      const std::uint64_t after =
          root->version().load(std::memory_order_acquire);
      if (after == before &&
          (after & (detail::kLockBit | detail::kObsoleteBit)) == 0U) {
        return kind;
      }
    }
  }

  DebugStatistics DebugStats() const {
    EpochManager::Guard guard;
    DebugStatistics stats;
    Node* root = root_.load(std::memory_order_acquire);
    std::string path;
    stats.valid = validate_node(root, path, stats);
    stats.keys = Size();
    stats.valid = stats.valid && stats.leaves == stats.keys;
    return stats;
  }

  bool Validate() const { return DebugStats().valid; }

 private:
  struct Range {
    std::string_view start;
    std::string_view end;
    bool bounded_end = false;
    bool inclusive_end = true;
    bool bounded_start = true;
  };

  class WriteSession {
   public:
    WriteSession() = default;

    ~WriteSession() {
      if (!committed_) {
        for (Node* node : locked_) {
          unlock_node(node, false);
        }
      }
    }

    WriteSession(const WriteSession&) = delete;
    WriteSession& operator=(const WriteSession&) = delete;

    void attach(Node* node) { locked_.push_back(node); }

    bool lock_child(Node* node) {
      if (!try_lock_node(node)) {
        aborted_ = true;
        return false;
      }
      locked_.push_back(node);
      return true;
    }

    bool aborted() const noexcept { return aborted_; }

    void commit(std::atomic<Node*>& root, Node* new_root) {
      root.store(new_root, std::memory_order_release);
      for (Node* node : locked_) {
        unlock_node(node, true);
      }
      committed_ = true;
      EpochManager::instance().retire_nodes(locked_);
    }

   private:
    std::vector<Node*> locked_;
    bool aborted_ = false;
    bool committed_ = false;
  };

  template <typename OnFound>
  bool get_impl(std::string_view key, OnFound&& on_found) const {
    EpochManager::Guard guard;
    for (;;) {
      Node* node = root_.load(std::memory_order_acquire);
      std::size_t depth = 0;
      bool restart = false;

      while (node != nullptr) {
        const std::uint64_t before =
            node->version().load(std::memory_order_acquire);
        if ((before & (detail::kLockBit | detail::kObsoleteBit)) != 0U) {
          restart = true;
          break;
        }

        if (node->is_leaf()) {
          const auto* leaf = static_cast<const Leaf<Value>*>(node);
          const bool match = leaf->key() == key;
          const std::uint64_t after =
              node->version().load(std::memory_order_acquire);
          if (after != before ||
              (after & (detail::kLockBit | detail::kObsoleteBit)) != 0U) {
            restart = true;
            break;
          }
          if (!match) {
            return false;
          }
          on_found(leaf->value());
          return true;
        }

        const auto* inner = static_cast<const InnerNode*>(node);
        const std::string_view prefix = inner->prefix();
        const std::size_t available =
            depth < key.size() ? key.size() - depth : 0U;
        const std::size_t limit = std::min(available, prefix.size());
        const std::size_t matched =
            detail::common_prefix_length(key, depth, prefix, 0U, limit);

        if (matched != prefix.size()) {
          const std::uint64_t after =
              node->version().load(std::memory_order_acquire);
          if (after != before ||
              (after & (detail::kLockBit | detail::kObsoleteBit)) != 0U) {
            restart = true;
            break;
          }
          return false;
        }

        const std::size_t next_depth = depth + prefix.size();
        if (next_depth == key.size()) {
          Node* terminal = inner->terminal();
          const std::uint64_t after =
              node->version().load(std::memory_order_acquire);
          if (after != before ||
              (after & (detail::kLockBit | detail::kObsoleteBit)) != 0U) {
            restart = true;
            break;
          }
          if (terminal == nullptr) {
            return false;
          }
          node = terminal;
          depth = next_depth;
          continue;
        }

        const auto edge =
            static_cast<std::uint8_t>(
                static_cast<unsigned char>(key[next_depth]));
        Node* child = inner->find_child(edge);
        const std::uint64_t after =
            node->version().load(std::memory_order_acquire);
        if (after != before ||
            (after & (detail::kLockBit | detail::kObsoleteBit)) != 0U) {
          restart = true;
          break;
        }
        if (child == nullptr) {
          return false;
        }
        node = child;
        depth = next_depth + 1U;
      }

      if (!restart) {
        return false;
      }
      std::this_thread::yield();
    }
  }

  bool insert_impl(std::string_view key_view, Value value) {
    const std::string key(key_view);
    EpochManager::Guard guard;
    for (;;) {
      Node* root = try_lock_root(root_);
      if (root == nullptr) {
        std::this_thread::yield();
        continue;
      }

      WriteSession session;
      session.attach(root);
      bool inserted = false;
      Node* new_root = insert_node(root, key, value, 0U, inserted, session);
      if (session.aborted()) {
        continue;
      }
      session.commit(root_, new_root);
      if (inserted) {
        size_.fetch_add(1U, std::memory_order_acq_rel);
      }
      return inserted;
    }
  }

  Node* insert_node(Node* node, const std::string& key, const Value& value,
                    std::size_t depth, bool& inserted,
                    WriteSession& session) {
    if (node->is_leaf()) {
      auto* old_leaf = static_cast<Leaf<Value>*>(node);
      if (old_leaf->key() == key) {
        inserted = false;
        return new Leaf<Value>(key, value);
      }

      inserted = true;
      std::string_view old_key = old_leaf->key();
      const std::size_t remaining =
          depth < key.size() ? key.size() - depth : 0U;
      const std::size_t limit =
          std::min(remaining, old_key.size() - depth);
      const std::size_t matched =
          detail::common_prefix_length(key, depth, old_key, depth, limit);
      const std::size_t split_at = depth + matched;
      const std::string prefix = key.substr(depth, matched);
      auto* old_copy = new Leaf<Value>(old_leaf->key(), old_leaf->value());

      std::vector<detail::ChildEntry> children;
      if (split_at == key.size()) {
        auto* new_leaf = new Leaf<Value>(key, value);
        const auto edge = static_cast<std::uint8_t>(
            static_cast<unsigned char>(old_key[split_at]));
        children.push_back(detail::ChildEntry{edge, old_copy});
        return make_inner(detail::NodeKind::kNode4, prefix, new_leaf,
                          children);
      }

      auto* new_leaf = new Leaf<Value>(key, value);
      const auto new_edge = static_cast<std::uint8_t>(
          static_cast<unsigned char>(key[split_at]));
      if (split_at == old_key.size()) {
        children.push_back(detail::ChildEntry{new_edge, new_leaf});
        return make_inner(detail::NodeKind::kNode4, prefix, old_copy,
                          children);
      }

      const auto old_edge = static_cast<std::uint8_t>(
          static_cast<unsigned char>(old_key[split_at]));
      children.push_back(detail::ChildEntry{old_edge, old_copy});
      children.push_back(detail::ChildEntry{new_edge, new_leaf});
      detail::sort_entries(children);
      return make_inner(detail::NodeKind::kNode4, prefix, nullptr, children);
    }

    auto* inner = static_cast<InnerNode*>(node);
    const std::string& prefix = inner->prefix();
    const std::size_t available =
        depth < key.size() ? key.size() - depth : 0U;
    const std::size_t limit = std::min(available, prefix.size());
    const std::size_t matched = detail::common_prefix_length(
        key, depth, prefix, 0U, limit);

    if (matched != prefix.size()) {
      inserted = true;
      const std::string parent_prefix = key.substr(depth, matched);
      const std::string old_suffix = prefix.substr(matched + 1U);
      std::vector<detail::ChildEntry> old_children =
          InnerNodeView::entries(inner);
      Node* old_branch =
          make_inner(inner->kind(), old_suffix, inner->terminal(),
                     old_children);

      std::vector<detail::ChildEntry> parent_children;
      const auto old_edge = static_cast<std::uint8_t>(
          static_cast<unsigned char>(prefix[matched]));
      parent_children.push_back(detail::ChildEntry{old_edge, old_branch});

      const std::size_t split_at = depth + matched;
      if (split_at == key.size()) {
        auto* new_leaf = new Leaf<Value>(key, value);
        detail::sort_entries(parent_children);
        return make_inner(detail::NodeKind::kNode4, parent_prefix, new_leaf,
                          parent_children);
      }

      auto* new_leaf = new Leaf<Value>(key, value);
      const auto new_edge = static_cast<std::uint8_t>(
          static_cast<unsigned char>(key[split_at]));
      parent_children.push_back(detail::ChildEntry{new_edge, new_leaf});
      detail::sort_entries(parent_children);
      return make_inner(detail::NodeKind::kNode4, parent_prefix, nullptr,
                        parent_children);
    }

    const std::size_t next_depth = depth + prefix.size();
    std::vector<detail::ChildEntry> entries = InnerNodeView::entries(inner);
    if (next_depth == key.size()) {
      if (inner->terminal() != nullptr) {
        if (!session.lock_child(inner->terminal())) {
          return node;
        }
        inserted = false;
        auto* new_terminal = new Leaf<Value>(key, value);
        return make_inner_for_entries(prefix, new_terminal, entries);
      }
      inserted = true;
      auto* new_terminal = new Leaf<Value>(key, value);
      return make_inner_for_entries(prefix, new_terminal, entries);
    }

    const auto edge = static_cast<std::uint8_t>(
        static_cast<unsigned char>(key[next_depth]));
    Node* child = inner->find_child(edge);
    if (child == nullptr) {
      inserted = true;
      auto* new_leaf = new Leaf<Value>(key, value);
      detail::add_entry(entries, edge, new_leaf);
      return make_inner_for_entries(prefix, inner->terminal(), entries);
    }

    if (!session.lock_child(child)) {
      return node;
    }
    inserted = false;
    Node* new_child =
        insert_node(child, key, value, next_depth + 1U, inserted, session);
    if (session.aborted()) {
      return node;
    }
    detail::replace_entry(entries, edge, new_child);
    return make_inner_for_entries(prefix, inner->terminal(), entries);
  }

  Node* update_node(Node* node, std::string_view key, const Value& value,
                    std::size_t depth, bool& updated,
                    WriteSession& session) {
    if (node->is_leaf()) {
      auto* leaf = static_cast<Leaf<Value>*>(node);
      if (leaf->key() != key) {
        return node;
      }
      updated = true;
      return new Leaf<Value>(leaf->key(), value);
    }

    auto* inner = static_cast<InnerNode*>(node);
    const std::string& prefix = inner->prefix();
    const std::size_t available =
        depth < key.size() ? key.size() - depth : 0U;
    if (available < prefix.size()) {
      return node;
    }
    if (detail::common_prefix_length(key, depth, prefix, 0U, prefix.size()) !=
        prefix.size()) {
      return node;
    }

    const std::size_t next_depth = depth + prefix.size();
    std::vector<detail::ChildEntry> entries = InnerNodeView::entries(inner);
    if (next_depth == key.size()) {
      Node* terminal = inner->terminal();
      if (terminal == nullptr) {
        return node;
      }
      if (!session.lock_child(terminal)) {
        return node;
      }
      if (static_cast<Leaf<Value>*>(terminal)->key() != key) {
        return node;
      }
      updated = true;
      auto* replacement = new Leaf<Value>(std::string(key), value);
      return make_inner_for_entries(prefix, replacement, entries);
    }

    const auto edge = static_cast<std::uint8_t>(
        static_cast<unsigned char>(key[next_depth]));
    Node* child = inner->find_child(edge);
    if (child == nullptr) {
      return node;
    }
    if (!session.lock_child(child)) {
      return node;
    }
    updated = false;
    Node* new_child = update_node(child, key, value, next_depth + 1U, updated,
                                  session);
    if (session.aborted() || !updated) {
      return node;
    }
    detail::replace_entry(entries, edge, new_child);
    return make_inner_for_entries(prefix, inner->terminal(), entries);
  }

  Node* erase_node(Node* node, std::string_view key, std::size_t depth,
                   bool& erased, WriteSession& session) {
    if (node->is_leaf()) {
      auto* leaf = static_cast<Leaf<Value>*>(node);
      if (leaf->key() != key) {
        return node;
      }
      erased = true;
      return nullptr;
    }

    auto* inner = static_cast<InnerNode*>(node);
    const std::string& prefix = inner->prefix();
    const std::size_t available =
        depth < key.size() ? key.size() - depth : 0U;
    if (available < prefix.size()) {
      return node;
    }
    if (detail::common_prefix_length(key, depth, prefix, 0U, prefix.size()) !=
        prefix.size()) {
      return node;
    }

    const std::size_t next_depth = depth + prefix.size();
    std::vector<detail::ChildEntry> entries = InnerNodeView::entries(inner);
    if (next_depth == key.size()) {
      Node* terminal = inner->terminal();
      if (terminal == nullptr) {
        return node;
      }
      if (!session.lock_child(terminal)) {
        return node;
      }
      if (static_cast<Leaf<Value>*>(terminal)->key() != key) {
        return node;
      }
      erased = true;
      return cleanup_inner(inner, entries, nullptr, session);
    }

    const auto edge = static_cast<std::uint8_t>(
        static_cast<unsigned char>(key[next_depth]));
    Node* child = inner->find_child(edge);
    if (child == nullptr) {
      return node;
    }
    if (!session.lock_child(child)) {
      return node;
    }

    erased = false;
    Node* new_child =
        erase_node(child, key, next_depth + 1U, erased, session);
    if (session.aborted() || !erased) {
      return node;
    }

    if (new_child == nullptr) {
      detail::remove_entry(entries, edge);
    } else {
      detail::replace_entry(entries, edge, new_child);
    }
    return cleanup_inner(inner, entries, inner->terminal(), session);
  }

  Node* cleanup_inner(InnerNode* node,
                      std::vector<detail::ChildEntry>& entries,
                      Node* terminal, WriteSession& session) {
    if (entries.empty()) {
      if (terminal != nullptr) {
        return terminal;
      }
      return nullptr;
    }

    if (entries.size() == 1U && terminal == nullptr) {
      const detail::ChildEntry only = entries.front();
      Node* child = only.child;
      if (child->is_leaf()) {
        return child;
      }

      if (!session.lock_child(child)) {
        return node;
      }
      auto* child_inner = static_cast<InnerNode*>(child);
      std::vector<detail::ChildEntry> child_entries =
          InnerNodeView::entries(child_inner);
      std::string merged_prefix = node->prefix();
      merged_prefix.push_back(static_cast<char>(only.key));
      merged_prefix += child_inner->prefix();
      return make_inner_for_entries(std::move(merged_prefix),
                                    child_inner->terminal(), child_entries);
    }

    return make_inner_for_entries(node->prefix(), terminal, entries);
  }

  template <typename Callback>
  static bool invoke_callback(Callback& callback, const std::string& key,
                              const Value& value) {
    using Result = std::invoke_result_t<Callback&, const std::string&,
                                        const Value&>;
    if constexpr (std::is_void_v<Result>) {
      callback(key, value);
      return true;
    } else {
      return static_cast<bool>(callback(key, value));
    }
  }

  static std::optional<std::string> prefix_upper_bound(
      std::string_view prefix) {
    if (prefix.empty()) {
      return std::nullopt;
    }
    std::string upper(prefix);
    for (std::size_t index = upper.size(); index > 0U; --index) {
      const auto byte =
          static_cast<unsigned char>(upper[index - 1U]);
      if (byte != 0xFFU) {
        upper[index - 1U] =
            static_cast<char>(static_cast<unsigned char>(byte + 1U));
        upper.resize(index);
        return upper;
      }
    }
    return std::nullopt;
  }

  template <typename Callback>
  bool scan_node(Node* node, const Range& range, bool validate,
                 std::string& last, bool& have_last, bool& restart,
                 bool& stopped, Callback& callback) const {
    if (node == nullptr || restart || stopped) {
      return !stopped;
    }

    std::uint64_t before = 0U;
    if (validate) {
      before = node->version().load(std::memory_order_acquire);
      if ((before & (detail::kLockBit | detail::kObsoleteBit)) != 0U) {
        restart = true;
        return true;
      }
    }

    if (node->is_leaf()) {
      const auto* leaf = static_cast<const Leaf<Value>*>(node);
      const std::string& key = leaf->key();
      bool eligible = true;
      if (range.bounded_start &&
          detail::compare_bytes(key, range.start) < 0) {
        eligible = false;
      }
      if (eligible && range.bounded_end) {
        const int comparison = detail::compare_bytes(key, range.end);
        if (range.inclusive_end ? comparison > 0 : comparison >= 0) {
          eligible = false;
        }
      }
      if (eligible && have_last &&
          detail::compare_bytes(key, last) <= 0) {
        eligible = false;
      }

      if (validate) {
        const std::uint64_t after =
            node->version().load(std::memory_order_acquire);
        if (after != before ||
            (after & (detail::kLockBit | detail::kObsoleteBit)) != 0U) {
          restart = true;
          return true;
        }
      }

      if (eligible) {
        if (!invoke_callback(callback, key, leaf->value())) {
          stopped = true;
          return false;
        }
        last = key;
        have_last = true;
      }
      return true;
    }

    const auto* inner = static_cast<const InnerNode*>(node);
    Node* terminal = inner->terminal();
    if (terminal != nullptr) {
      static_cast<void>(scan_node(terminal, range, validate, last, have_last,
                                  restart, stopped, callback));
      if (restart || stopped) {
        return !stopped;
      }
    }

    const std::uint16_t count = inner->child_count();
    for (std::uint16_t index = 0; index < count; ++index) {
      Node* child = inner->child_at(index);
      static_cast<void>(scan_node(child, range, validate, last, have_last,
                                  restart, stopped, callback));
      if (restart || stopped) {
        return !stopped;
      }
    }
    return !stopped;
  }

  template <typename Callback>
  bool scan_impl(std::string_view start, std::string_view end,
                 bool bounded_end, bool inclusive_end, bool bounded_start,
                 Callback&& callback) const {
    Range range;
    range.start = start;
    range.end = end;
    range.bounded_end = bounded_end;
    range.inclusive_end = inclusive_end;
    range.bounded_start = bounded_start;

    using CallbackType = std::decay_t<Callback>;
    CallbackType&& visitor = std::forward<Callback>(callback);
    EpochManager::Guard guard;
    std::string last;
    bool have_last = false;
    std::size_t conflicts = 0;

    for (;;) {
      Node* root = root_.load(std::memory_order_acquire);
      if (root == nullptr) {
        return true;
      }

      bool validate = conflicts < 8U;
      bool restart = false;
      bool stopped = false;
      if (validate) {
        const std::uint64_t root_version =
            root->version().load(std::memory_order_acquire);
        if ((root_version &
             (detail::kLockBit | detail::kObsoleteBit)) != 0U) {
          restart = true;
        }
      }

      if (!restart) {
        static_cast<void>(scan_node(root, range, validate, last, have_last,
                                    restart, stopped, visitor));
      }

      if (stopped) {
        return false;
      }
      if (!restart) {
        return true;
      }
      ++conflicts;
      std::this_thread::yield();
    }
  }

  static void destroy_subtree(Node* node) {
    if (node == nullptr) {
      return;
    }
    if (node->is_leaf()) {
      delete node;
      return;
    }
    auto* inner = static_cast<InnerNode*>(node);
    Node* terminal = inner->terminal();
    if (terminal != nullptr) {
      destroy_subtree(terminal);
    }
    const std::uint16_t count = inner->child_count();
    for (std::uint16_t index = 0; index < count; ++index) {
      destroy_subtree(inner->child_at(index));
    }
    delete inner;
  }

  static void collect_subtree(Node* node, std::vector<Node*>& nodes) {
    if (node == nullptr) {
      return;
    }
    nodes.push_back(node);
    if (node->is_leaf()) {
      return;
    }
    auto* inner = static_cast<InnerNode*>(node);
    Node* terminal = inner->terminal();
    if (terminal != nullptr) {
      collect_subtree(terminal, nodes);
    }
    const std::uint16_t count = inner->child_count();
    for (std::uint16_t index = 0; index < count; ++index) {
      collect_subtree(inner->child_at(index), nodes);
    }
  }

  static bool validate_node(const Node* node, std::string& path,
                            DebugStatistics& stats) {
    if (node == nullptr) {
      return true;
    }
    const std::uint64_t version =
        node->version().load(std::memory_order_acquire);
    if ((version & (detail::kLockBit | detail::kObsoleteBit)) != 0U) {
      return false;
    }

    if (node->is_leaf()) {
      const auto* leaf = static_cast<const Leaf<Value>*>(node);
      ++stats.leaves;
      if (leaf->key().size() < path.size() ||
          leaf->key().compare(0U, path.size(), path) != 0) {
        return false;
      }
      return true;
    }

    const auto* inner = static_cast<const InnerNode*>(node);
    if (!inner->validate_links()) {
      return false;
    }
    switch (inner->kind()) {
      case detail::NodeKind::kNode4:
        ++stats.node4;
        break;
      case detail::NodeKind::kNode16:
        ++stats.node16;
        break;
      case detail::NodeKind::kNode48:
        ++stats.node48;
        break;
      case detail::NodeKind::kNode256:
        ++stats.node256;
        break;
      case detail::NodeKind::kLeaf:
        return false;
    }

    const std::size_t previous_size = path.size();
    path += inner->prefix();
    Node* terminal = inner->terminal();
    if (terminal != nullptr) {
      if (!terminal->is_leaf()) {
        path.resize(previous_size);
        return false;
      }
      const auto* leaf = static_cast<const Leaf<Value>*>(terminal);
      if (leaf->key() != path) {
        path.resize(previous_size);
        return false;
      }
      if (!validate_node(terminal, path, stats)) {
        path.resize(previous_size);
        return false;
      }
    }

    const std::uint16_t count = inner->child_count();
    for (std::uint16_t index = 0; index < count; ++index) {
      const std::uint8_t edge = inner->child_key(index);
      path.push_back(static_cast<char>(edge));
      if (!validate_node(inner->child_at(index), path, stats)) {
        path.resize(previous_size);
        return false;
      }
      path.pop_back();
    }
    path.resize(previous_size);
    return true;
  }

  std::atomic<Node*> root_;
  std::atomic<std::size_t> size_;
};

}  // namespace art

namespace olc_art = art;
namespace concurrent_art = art;

namespace art {

template <typename Value = std::string>
using ART = AdaptiveRadixTree<Value>;

template <typename Value = std::string>
using ConcurrentART = AdaptiveRadixTree<Value>;

template <typename Value = std::string>
using OlcArt = AdaptiveRadixTree<Value>;

template <typename Value = std::string>
using AdaptiveRadixTreeOlc = AdaptiveRadixTree<Value>;

}  // namespace art

using art::ART;
using art::AdaptiveRadixTreeOlc;
using art::ConcurrentART;
using art::OlcArt;

#endif  // ART_OLC_ART_HPP
