#ifndef MASSTREE_MASSTREE_HPP
#define MASSTREE_MASSTREE_HPP

#include <array>
#include <atomic>
#include <cstdlib>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace masstree {

inline constexpr std::uint64_t kFlagSplitting = 1ULL << 0;
inline constexpr std::uint64_t kFlagInserting = 1ULL << 1;
inline constexpr std::uint64_t kFlagDeleted = 1ULL << 2;
inline constexpr std::uint64_t kFlagVInsert = 1ULL << 3;
inline constexpr std::uint64_t kFlagVSplit = 1ULL << 4;
inline constexpr std::uint64_t kBusyMask = kFlagSplitting | kFlagInserting;
inline constexpr std::uint64_t kVersionStep = 1ULL << 8;
inline constexpr std::uint64_t kConflictVersion = ~std::uint64_t{0};

class SpinLock {
public:
    SpinLock() noexcept = default;
    SpinLock(const SpinLock&) = delete;
    SpinLock& operator=(const SpinLock&) = delete;

    void lock() noexcept {
        std::uint32_t spins = 0;
        while (word_.exchange(1U, std::memory_order_acquire) != 0U) {
            if ((spins++ & 31U) == 31U) {
                std::this_thread::yield();
            } else {
#if defined(__x86_64__) || defined(__i386__)
                __builtin_ia32_pause();
#else
                std::this_thread::yield();
#endif
            }
        }
    }

    bool try_lock() noexcept {
        return word_.exchange(1U, std::memory_order_acquire) == 0U;
    }

    void unlock() noexcept {
        word_.store(0U, std::memory_order_release);
    }

private:
    std::atomic<std::uint32_t> word_{0};
};

class SpinGuard {
public:
    explicit SpinGuard(SpinLock& lock) : lock_(lock) {
        lock_.lock();
    }

    ~SpinGuard() {
        lock_.unlock();
    }

    SpinGuard(const SpinGuard&) = delete;
    SpinGuard& operator=(const SpinGuard&) = delete;

private:
    SpinLock& lock_;
};

inline void optimistic_pause() noexcept {
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#else
    std::this_thread::yield();
#endif
}

struct SegmentKey {
    std::uint64_t ikey = 0;
    std::uint8_t len = 0;
    bool more = false;

    bool operator==(const SegmentKey& other) const noexcept {
        return ikey == other.ikey && len == other.len;
    }

    bool operator<(const SegmentKey& other) const noexcept {
        if (ikey != other.ikey) {
            return ikey < other.ikey;
        }
        return len < other.len;
    }
};

inline SegmentKey make_segment(std::string_view key) noexcept {
    const std::size_t count = key.size() < 8U ? key.size() : 8U;
    std::uint64_t ikey = 0;
    for (std::size_t i = 0; i < count; ++i) {
        ikey = (ikey << 8) | static_cast<std::uint64_t>(static_cast<unsigned char>(key[i]));
    }
    if (count > 0U) {
        ikey <<= (8U - static_cast<unsigned>(count)) * 8U;
    }
    return SegmentKey{ikey, static_cast<std::uint8_t>(count), key.size() > 8U};
}

inline std::string segment_bytes(const SegmentKey& segment) {
    std::string result;
    result.reserve(segment.len);
    for (std::uint8_t i = 0; i < segment.len; ++i) {
        const unsigned shift = 56U - static_cast<unsigned>(i) * 8U;
        const unsigned char byte =
            static_cast<unsigned char>((segment.ikey >> shift) & 0xFFULL);
        result.push_back(static_cast<char>(byte));
    }
    return result;
}

class NodeBase {
public:
    enum class Kind : std::uint8_t {
        Interior,
        Border
    };

    std::atomic<std::uint64_t> version{kVersionStep};
    SpinLock spin;
    std::atomic<NodeBase*> prev{nullptr};
    std::atomic<NodeBase*> next{nullptr};
    const Kind kind;

    explicit NodeBase(Kind node_kind) : kind(node_kind) {}
    virtual ~NodeBase() = default;
    NodeBase(const NodeBase&) = delete;
    NodeBase& operator=(const NodeBase&) = delete;

    bool is_interior() const noexcept {
        return kind == Kind::Interior;
    }

    bool is_border() const noexcept {
        return kind == Kind::Border;
    }
};

inline std::uint64_t read_version(const NodeBase& node) noexcept {
    const std::uint64_t version = node.version.load(std::memory_order_acquire);
    if ((version & kBusyMask) != 0U) {
        return kConflictVersion;
    }
    return version;
}

inline bool version_matches(const NodeBase& node, std::uint64_t expected) noexcept {
    return expected != kConflictVersion &&
           node.version.load(std::memory_order_acquire) == expected;
}

inline void begin_mutation(NodeBase& node, std::uint64_t busy_flag) noexcept {
    const std::uint64_t version = node.version.load(std::memory_order_relaxed);
    node.version.store((version | busy_flag) & ~(kFlagVInsert | kFlagVSplit),
                       std::memory_order_release);
}

inline void commit_mutation(NodeBase& node, std::uint64_t event_flag,
                            bool mark_deleted) noexcept {
    const std::uint64_t version = node.version.load(std::memory_order_relaxed);
    std::uint64_t next = version + kVersionStep;
    next &= ~(kBusyMask | kFlagVInsert | kFlagVSplit);
    next |= event_flag;
    if (mark_deleted || (version & kFlagDeleted) != 0U) {
        next |= kFlagDeleted;
    }
    node.version.store(next, std::memory_order_release);
}

inline void commit_deletion(NodeBase& node) noexcept {
    const std::uint64_t version = node.version.load(std::memory_order_relaxed);
    std::uint64_t next = version + kVersionStep;
    next &= ~(kBusyMask | kFlagVInsert | kFlagVSplit);
    next |= kFlagDeleted;
    node.version.store(next, std::memory_order_release);
}

struct LayerState {
    std::atomic<NodeBase*> root{nullptr};
};

template <class Value>
struct Entry {
    SegmentKey segment;
    std::string suffix;
    std::shared_ptr<Value> value;
    bool has_prefix = false;
    std::shared_ptr<Value> prefix_value;
    std::shared_ptr<LayerState> layer;
};

template <class Value>
class BorderNode : public NodeBase {
public:
    static constexpr unsigned kSlotCount = 16;

    struct Slot {
        std::shared_ptr<Entry<Value>> entry;
    };

    std::atomic<std::uint64_t> permutation{0};
    std::atomic<std::uint8_t> logical_size{0};
    std::uint32_t used_mask = 0;
    std::array<Slot, kSlotCount> slots{};

    BorderNode() : NodeBase(Kind::Border) {}

    unsigned size() const noexcept {
        return static_cast<unsigned>(logical_size.load(std::memory_order_acquire));
    }

    std::uint64_t permutation_word() const noexcept {
        return permutation.load(std::memory_order_acquire);
    }

    unsigned physical_at(unsigned rank) const noexcept {
        const unsigned shift = 4U * rank;
        return static_cast<unsigned>((permutation_word() >> shift) & 0xFULL);
    }

    std::shared_ptr<Entry<Value>> entry_at_physical(unsigned physical) const {
        return std::atomic_load_explicit(&slots[physical].entry,
                                         std::memory_order_acquire);
    }

    std::shared_ptr<Entry<Value>> entry_at_rank(unsigned rank) const {
        return entry_at_physical(physical_at(rank));
    }

    int find_chunk_rank(const SegmentKey& target) const {
        const unsigned count = size();
        for (unsigned rank = 0; rank < count; ++rank) {
            const auto entry = entry_at_rank(rank);
            if (entry && entry->segment.ikey == target.ikey &&
                entry->segment.len == target.len) {
                return static_cast<int>(rank);
            }
        }
        return -1;
    }

    unsigned insertion_position(const SegmentKey& target) const {
        const unsigned count = size();
        unsigned rank = 0;
        while (rank < count) {
            const auto entry = entry_at_rank(rank);
            if (!entry || target < entry->segment) {
                break;
            }
            ++rank;
        }
        return rank;
    }

    void permutation_insert(unsigned position, unsigned physical) noexcept {
        std::uint64_t word = permutation.load(std::memory_order_relaxed);
        const unsigned shift = 4U * position;
        const std::uint64_t low_mask =
            shift == 0U ? 0ULL : ((1ULL << shift) - 1ULL);
        const std::uint64_t moved = (word & ~low_mask) << 4;
        word = (word & low_mask) | moved |
               (static_cast<std::uint64_t>(physical) << shift);
        permutation.store(word, std::memory_order_release);
    }

    void permutation_erase(unsigned rank, unsigned current_size) noexcept {
        std::uint64_t word = permutation.load(std::memory_order_relaxed);
        const unsigned shift = 4U * rank;
        if (rank + 1U < current_size) {
            const std::uint64_t low_mask =
                shift == 0U ? 0ULL : ((1ULL << shift) - 1ULL);
            const std::uint64_t above = word >> (4U * (rank + 1U));
            word = (word & low_mask) | (above << shift);
        } else {
            word = shift == 0U ? 0ULL : (word & ((1ULL << shift) - 1ULL));
        }
        permutation.store(word, std::memory_order_release);
    }
};

template <class Value>
class InteriorNode : public NodeBase {
public:
    static constexpr unsigned kMaxKeys = 15;
    static constexpr unsigned kKeyCapacity = 16;

    std::atomic<std::uint8_t> key_count{0};
    std::array<std::atomic<std::uint64_t>, kKeyCapacity> key_ikey{};
    std::array<std::atomic<std::uint8_t>, kKeyCapacity> key_len{};
    std::array<std::atomic<bool>, kKeyCapacity> key_more{};
    std::array<std::atomic<NodeBase*>, kKeyCapacity + 1U> children{};

    InteriorNode() : NodeBase(Kind::Interior) {
        for (unsigned index = 0; index < kKeyCapacity; ++index) {
            key_ikey[index].store(0, std::memory_order_relaxed);
            key_len[index].store(0, std::memory_order_relaxed);
            key_more[index].store(false, std::memory_order_relaxed);
        }
        for (unsigned index = 0; index <= kKeyCapacity; ++index) {
            children[index].store(nullptr, std::memory_order_relaxed);
        }
    }

    unsigned count() const noexcept {
        return static_cast<unsigned>(key_count.load(std::memory_order_acquire));
    }

    SegmentKey key_at(unsigned index) const noexcept {
        return SegmentKey{
            key_ikey[index].load(std::memory_order_acquire),
            key_len[index].load(std::memory_order_acquire),
            key_more[index].load(std::memory_order_acquire)};
    }

    void set_key(unsigned index, const SegmentKey& key) noexcept {
        key_ikey[index].store(key.ikey, std::memory_order_release);
        key_len[index].store(key.len, std::memory_order_release);
        key_more[index].store(key.more, std::memory_order_release);
    }

    unsigned child_index_for(const SegmentKey& target) const noexcept {
        const unsigned count = this->count();
        unsigned index = 0;
        while (index < count && !(target < key_at(index))) {
            ++index;
        }
        return index;
    }

    NodeBase* child(unsigned index) const noexcept {
        return children[index].load(std::memory_order_acquire);
    }

    void set_child(unsigned index, NodeBase* child) noexcept {
        children[index].store(child, std::memory_order_release);
    }
};

template <class Value>
class Masstree {
public:
    using ValueType = Value;
    using ValuePtr = std::shared_ptr<Value>;
    using EntryPtr = std::shared_ptr<Entry<Value>>;

    Masstree() : root_(create_node<BorderNode<Value>>()) {}

    ~Masstree() = default;
    Masstree(const Masstree&) = delete;
    Masstree& operator=(const Masstree&) = delete;

    void put(std::string_view key, Value value) {
        auto value_ptr = std::make_shared<Value>(std::move(value));
        insert_layer(root_, key, std::move(value_ptr), true);
    }

    void insert(std::string_view key, Value value) {
        put(key, std::move(value));
    }

    std::optional<Value> get(std::string_view key) const {
        for (;;) {
            ValuePtr found;
            const bool conflict = lookup_layer(root_.load(std::memory_order_acquire),
                                               key, found);
            if (conflict) {
                optimistic_pause();
                continue;
            }
            if (found) {
                return *found;
            }
            return std::nullopt;
        }
    }

    bool erase(std::string_view key) {
        const bool removed = erase_layer(root_, key);
        if (removed) {
            entry_count_.fetch_sub(1U, std::memory_order_release);
        }
        return removed;
    }

    std::vector<std::pair<std::string, Value>> scan_all() const {
        return scan_bounded(nullptr, nullptr, true);
    }

    std::vector<std::pair<std::string, Value>> scan_range(
        std::string_view lower, std::string_view upper) const {
        const std::string lower_storage(lower);
        const std::string upper_storage(upper);
        return scan_bounded(&lower_storage, &upper_storage, true);
    }

    std::vector<std::pair<std::string, Value>> scan_prefix(
        std::string_view prefix) const {
        auto all = scan_all();
        std::vector<std::pair<std::string, Value>> result;
        result.reserve(all.size());
        for (auto& item : all) {
            if (item.first.size() >= prefix.size() &&
                std::string_view(item.first).substr(0, prefix.size()) == prefix) {
                result.push_back(std::move(item));
            }
        }
        return result;
    }

    std::size_t size() const noexcept {
        return static_cast<std::size_t>(entry_count_.load(std::memory_order_acquire));
    }

    std::size_t node_count() const {
        std::lock_guard<std::mutex> guard(nodes_mutex_);
        return nodes_.size();
    }

private:
    struct PathEntry {
        NodeBase* node;
        int child_index;
    };

    struct ScanItem {
        std::string key;
        ValuePtr value;
    };

    enum class ScanFlow {
        Continue,
        Stop,
        Conflict
    };

    struct BorderSplitResult {
        BorderNode<Value>* right;
        SegmentKey separator;
    };

    struct InteriorSplitResult {
        InteriorNode<Value>* right;
        SegmentKey separator;
    };

    mutable std::mutex nodes_mutex_;
    std::vector<std::unique_ptr<NodeBase>> nodes_;
    std::atomic<NodeBase*> root_;
    std::atomic<std::uint64_t> entry_count_{0};

    template <class NodeType, class... Args>
    NodeType* create_node(Args&&... args) {
        auto node = std::make_unique<NodeType>(std::forward<Args>(args)...);
        NodeType* raw = node.get();
        std::lock_guard<std::mutex> guard(nodes_mutex_);
        nodes_.push_back(std::move(node));
        return raw;
    }

    void store_entry_at_rank(BorderNode<Value>* leaf, unsigned rank,
                             const EntryPtr& entry) {
        const unsigned physical = leaf->physical_at(rank);
        std::atomic_store_explicit(&leaf->slots[physical].entry, entry,
                                  std::memory_order_release);
    }

    void link_sibling_nodes(NodeBase* old_node, NodeBase* right_node) {
        NodeBase* next_node = old_node->next.load(std::memory_order_acquire);
        std::unique_ptr<SpinGuard> next_guard;
        if (next_node != nullptr) {
            next_guard = std::make_unique<SpinGuard>(next_node->spin);
        }
        right_node->prev.store(old_node, std::memory_order_release);
        right_node->next.store(next_node, std::memory_order_release);
        if (next_node != nullptr) {
            next_node->prev.store(right_node, std::memory_order_release);
        }
        old_node->next.store(right_node, std::memory_order_release);
    }

    bool merge_terminal(BorderNode<Value>* leaf, unsigned rank,
                        const EntryPtr& old_entry, const ValuePtr& value) {
        begin_mutation(*leaf, kFlagInserting);
        auto next_entry = std::make_shared<Entry<Value>>();
        next_entry->segment = old_entry->segment;
        next_entry->suffix = old_entry->suffix;
        next_entry->value = old_entry->value;
        next_entry->has_prefix = old_entry->has_prefix;
        next_entry->prefix_value = old_entry->prefix_value;
        next_entry->layer = old_entry->layer;

        const bool has_longer_key =
            !old_entry->suffix.empty() || static_cast<bool>(old_entry->layer);
        const bool added_prefix = has_longer_key && !old_entry->has_prefix;
        if (has_longer_key) {
            next_entry->has_prefix = true;
            next_entry->prefix_value = value;
        } else {
            next_entry->value = value;
        }
        store_entry_at_rank(leaf, rank, next_entry);
        commit_mutation(*leaf, kFlagVInsert, false);
        return added_prefix;
    }

    void replace_primary_value(BorderNode<Value>* leaf, unsigned rank,
                              const EntryPtr& old_entry,
                              const ValuePtr& value) {
        begin_mutation(*leaf, kFlagInserting);
        auto next_entry = std::make_shared<Entry<Value>>();
        next_entry->segment = old_entry->segment;
        next_entry->suffix = old_entry->suffix;
        next_entry->value = value;
        next_entry->has_prefix = old_entry->has_prefix;
        next_entry->prefix_value = old_entry->prefix_value;
        next_entry->layer = old_entry->layer;
        store_entry_at_rank(leaf, rank, next_entry);
        commit_mutation(*leaf, kFlagVInsert, false);
    }

    void add_long_suffix_to_terminal(BorderNode<Value>* leaf, unsigned rank,
                                     const EntryPtr& old_entry,
                                     std::string_view rest,
                                     const ValuePtr& value) {
        begin_mutation(*leaf, kFlagInserting);
        auto next_entry = std::make_shared<Entry<Value>>();
        next_entry->segment = old_entry->segment;
        next_entry->segment.more = true;
        next_entry->suffix = std::string(rest);
        next_entry->value = value;
        next_entry->has_prefix = true;
        next_entry->prefix_value = old_entry->value;
        next_entry->layer = nullptr;
        store_entry_at_rank(leaf, rank, next_entry);
        commit_mutation(*leaf, kFlagVInsert, false);
    }

    void promote_suffix_collision(BorderNode<Value>* leaf, unsigned rank,
                                  const EntryPtr& old_entry,
                                  std::string_view rest,
                                  const ValuePtr& value, bool account) {
        begin_mutation(*leaf, kFlagInserting);
        auto layer = std::make_shared<LayerState>();
        auto* child_root = create_node<BorderNode<Value>>();
        layer->root.store(child_root, std::memory_order_release);

        insert_layer(layer->root, old_entry->suffix, old_entry->value, false);
        insert_layer(layer->root, rest, value, account);

        auto next_entry = std::make_shared<Entry<Value>>();
        next_entry->segment = old_entry->segment;
        next_entry->has_prefix = old_entry->has_prefix;
        next_entry->prefix_value = old_entry->prefix_value;
        next_entry->layer = layer;
        store_entry_at_rank(leaf, rank, next_entry);
        commit_mutation(*leaf, kFlagVInsert, false);
    }

    void insert_new_slot(BorderNode<Value>* leaf, unsigned position,
                         const SegmentKey& segment, std::string_view key,
                         const ValuePtr& value) {
        begin_mutation(*leaf, kFlagInserting);
        const unsigned current_size = leaf->size();
        int physical = -1;
        for (unsigned slot = 0; slot < BorderNode<Value>::kSlotCount; ++slot) {
            if ((leaf->used_mask & (std::uint32_t{1} << slot)) == 0U) {
                physical = static_cast<int>(slot);
                break;
            }
        }
        if (physical < 0) {
            std::abort();
        }

        auto entry = std::make_shared<Entry<Value>>();
        entry->segment = segment;
        entry->value = value;
        if (segment.more) {
            entry->suffix = std::string(key.substr(segment.len));
        }
        std::atomic_store_explicit(&leaf->slots[static_cast<unsigned>(physical)].entry,
                                   entry, std::memory_order_release);
        leaf->permutation_insert(position, static_cast<unsigned>(physical));
        leaf->used_mask |= std::uint32_t{1} << static_cast<unsigned>(physical);
        leaf->logical_size.store(static_cast<std::uint8_t>(current_size + 1U),
                                 std::memory_order_release);
        commit_mutation(*leaf, kFlagVInsert, false);
    }

    BorderSplitResult split_border_locked(BorderNode<Value>* leaf) {
        begin_mutation(*leaf, kFlagSplitting);
        const unsigned total = leaf->size();
        const unsigned middle = total / 2U;
        std::array<EntryPtr, BorderNode<Value>::kSlotCount> entries{};
        for (unsigned rank = 0; rank < total; ++rank) {
            entries[rank] = leaf->entry_at_rank(rank);
        }

        auto* right = create_node<BorderNode<Value>>();
        std::uint64_t right_permutation = 0;
        const unsigned right_count = total - middle;
        for (unsigned local_rank = 0; local_rank < right_count; ++local_rank) {
            const EntryPtr& entry = entries[middle + local_rank];
            const unsigned physical = local_rank;
            std::atomic_store_explicit(&right->slots[physical].entry, entry,
                                       std::memory_order_release);
            right_permutation |=
                static_cast<std::uint64_t>(physical) << (4U * local_rank);
        }
        right->permutation.store(right_permutation, std::memory_order_release);
        right->logical_size.store(static_cast<std::uint8_t>(right_count),
                                  std::memory_order_release);
        right->used_mask = (std::uint32_t{1} << right_count) - 1U;
        right->version.store(kVersionStep | kFlagVSplit,
                             std::memory_order_release);

        const std::uint64_t old_permutation = leaf->permutation.load(
            std::memory_order_relaxed);
        const std::uint64_t keep_mask =
            middle == 0U ? 0ULL : ((1ULL << (4U * middle)) - 1ULL);
        const std::uint64_t left_permutation = old_permutation & keep_mask;
        std::uint32_t left_mask = 0;
        for (unsigned rank = 0; rank < middle; ++rank) {
            const unsigned physical = static_cast<unsigned>(
                (left_permutation >> (4U * rank)) & 0xFULL);
            left_mask |= std::uint32_t{1} << physical;
        }

        for (unsigned physical = 0;
             physical < BorderNode<Value>::kSlotCount; ++physical) {
            if ((left_mask & (std::uint32_t{1} << physical)) == 0U) {
                std::atomic_store_explicit(&leaf->slots[physical].entry,
                                           EntryPtr{}, std::memory_order_release);
            }
        }
        leaf->used_mask = left_mask;
        leaf->permutation.store(left_permutation, std::memory_order_release);
        leaf->logical_size.store(static_cast<std::uint8_t>(middle),
                                 std::memory_order_release);

        link_sibling_nodes(leaf, right);
        commit_mutation(*leaf, kFlagVSplit, false);
        return BorderSplitResult{right, entries[middle]->segment};
    }

    void insert_interior_child_raw(InteriorNode<Value>* parent,
                                   unsigned child_index,
                                   SegmentKey separator,
                                   NodeBase* right_child) {
        const unsigned count = parent->count();
        for (unsigned index = count; index > child_index; --index) {
            parent->set_key(index, parent->key_at(index - 1U));
        }
        for (unsigned index = count + 1U; index > child_index + 1U; --index) {
            parent->set_child(index, parent->child(index - 1U));
        }
        parent->set_key(child_index, separator);
        parent->set_child(child_index + 1U, right_child);
        parent->key_count.store(static_cast<std::uint8_t>(count + 1U),
                                std::memory_order_release);
    }

    InteriorSplitResult split_interior_locked(InteriorNode<Value>* old_node) {
        const unsigned total = old_node->count();
        constexpr unsigned split_index = 8U;
        auto* right = create_node<InteriorNode<Value>>();
        const unsigned right_count = total - split_index - 1U;

        for (unsigned local_index = 0; local_index < right_count; ++local_index) {
            const unsigned source = split_index + 1U + local_index;
            right->set_key(local_index, old_node->key_at(source));
            right->set_child(local_index, old_node->child(source));
        }
        right->set_child(right_count, old_node->child(total));
        right->key_count.store(static_cast<std::uint8_t>(right_count),
                              std::memory_order_release);
        right->version.store(kVersionStep | kFlagVSplit,
                            std::memory_order_release);

        const SegmentKey promoted = old_node->key_at(split_index);
        old_node->key_count.store(static_cast<std::uint8_t>(split_index),
                                  std::memory_order_release);
        link_sibling_nodes(old_node, right);
        commit_mutation(*old_node, kFlagVSplit, false);
        return InteriorSplitResult{right, promoted};
    }

    void split_and_propagate(const std::vector<PathEntry>& path,
                             std::atomic<NodeBase*>& root_reference) {
        auto* split_leaf = static_cast<BorderNode<Value>*>(path.back().node);
        BorderSplitResult border_split = split_border_locked(split_leaf);
        NodeBase* pending_right = border_split.right;
        SegmentKey pending_separator = border_split.separator;
        int child_position = static_cast<int>(path.size()) - 1;

        while (child_position > 0) {
            const int parent_position = child_position - 1;
            auto* parent =
                static_cast<InteriorNode<Value>*>(path[parent_position].node);
            const unsigned child_index =
                static_cast<unsigned>(path[parent_position].child_index);

            if (parent->count() < InteriorNode<Value>::kMaxKeys) {
                begin_mutation(*parent, kFlagSplitting);
                insert_interior_child_raw(parent, child_index, pending_separator,
                                          pending_right);
                commit_mutation(*parent, kFlagVSplit, false);
                return;
            }

            begin_mutation(*parent, kFlagSplitting);
            insert_interior_child_raw(parent, child_index, pending_separator,
                                     pending_right);
            InteriorSplitResult interior_split = split_interior_locked(parent);
            pending_right = interior_split.right;
            pending_separator = interior_split.separator;
            child_position = parent_position;
        }

        auto* new_root = create_node<InteriorNode<Value>>();
        new_root->set_key(0, pending_separator);
        new_root->set_child(0, path[0].node);
        new_root->set_child(1, pending_right);
        new_root->key_count.store(1U, std::memory_order_release);
        new_root->version.store(kVersionStep | kFlagVSplit,
                                std::memory_order_release);
        root_reference.store(new_root, std::memory_order_release);
    }

    void insert_layer(std::atomic<NodeBase*>& root_reference,
                      std::string_view key, ValuePtr value, bool account) {
        for (;;) {
            std::vector<std::unique_ptr<SpinGuard>> locks;
            std::vector<PathEntry> path;
            NodeBase* node = root_reference.load(std::memory_order_acquire);
            if (node == nullptr) {
                node = create_node<BorderNode<Value>>();
                root_reference.store(node, std::memory_order_release);
                continue;
            }

            while (node != nullptr) {
                locks.push_back(std::make_unique<SpinGuard>(node->spin));
                path.push_back(PathEntry{node, -1});

                if (node->is_interior()) {
                    auto* interior = static_cast<InteriorNode<Value>*>(node);
                    const SegmentKey chunk = make_segment(key);
                    const unsigned child_index =
                        interior->child_index_for(chunk);
                    path.back().child_index = static_cast<int>(child_index);
                    node = interior->child(child_index);
                    continue;
                }

                auto* leaf = static_cast<BorderNode<Value>*>(node);
                const SegmentKey chunk = make_segment(key);
                const int group_rank = leaf->find_chunk_rank(chunk);

                if (group_rank >= 0) {
                    const unsigned rank = static_cast<unsigned>(group_rank);
                    const EntryPtr old_entry = leaf->entry_at_rank(rank);
                    if (!old_entry) {
                        break;
                    }

                    if (!chunk.more) {
                        const bool added_prefix =
                            merge_terminal(leaf, rank, old_entry, value);
                        if (added_prefix && account) {
                            entry_count_.fetch_add(1U, std::memory_order_release);
                        }
                        return;
                    }

                    const std::string_view rest = key.substr(chunk.len);
                    if (old_entry->layer) {
                        insert_layer(old_entry->layer->root, rest,
                                     std::move(value), account);
                        return;
                    }

                    if (!old_entry->suffix.empty() && old_entry->suffix == rest) {
                        replace_primary_value(leaf, rank, old_entry, value);
                        return;
                    }

                    if (!old_entry->suffix.empty()) {
                        promote_suffix_collision(leaf, rank, old_entry, rest,
                                                 value, account);
                        return;
                    }

                    add_long_suffix_to_terminal(leaf, rank, old_entry, rest,
                                                value);
                    if (account) {
                        entry_count_.fetch_add(1U, std::memory_order_release);
                    }
                    return;
                }

                const unsigned position = leaf->insertion_position(chunk);
                if (leaf->size() >= BorderNode<Value>::kSlotCount) {
                    split_and_propagate(path, root_reference);
                    break;
                }

                insert_new_slot(leaf, position, chunk, key, value);
                if (account) {
                    entry_count_.fetch_add(1U, std::memory_order_release);
                }
                return;
            }
        }
    }

    bool erase_layer(std::atomic<NodeBase*>& root_reference,
                     std::string_view key) {
        for (;;) {
            std::vector<std::unique_ptr<SpinGuard>> locks;
            std::vector<PathEntry> path;
            NodeBase* node = root_reference.load(std::memory_order_acquire);
            if (node == nullptr) {
                return false;
            }

            while (node != nullptr) {
                locks.push_back(std::make_unique<SpinGuard>(node->spin));
                path.push_back(PathEntry{node, -1});

                if (node->is_interior()) {
                    auto* interior = static_cast<InteriorNode<Value>*>(node);
                    const SegmentKey chunk = make_segment(key);
                    const unsigned child_index =
                        interior->child_index_for(chunk);
                    path.back().child_index = static_cast<int>(child_index);
                    node = interior->child(child_index);
                    continue;
                }

                auto* leaf = static_cast<BorderNode<Value>*>(node);
                const SegmentKey chunk = make_segment(key);
                const int group_rank = leaf->find_chunk_rank(chunk);
                if (group_rank < 0) {
                    return false;
                }

                const unsigned rank = static_cast<unsigned>(group_rank);
                const EntryPtr old_entry = leaf->entry_at_rank(rank);
                if (!old_entry) {
                    return false;
                }

                if (!chunk.more) {
                    return erase_terminal_at_rank(leaf, rank, old_entry);
                }

                const std::string_view rest = key.substr(chunk.len);
                if (old_entry->layer) {
                    return erase_layer(old_entry->layer->root, rest);
                }

                if (!old_entry->suffix.empty()) {
                    if (old_entry->suffix != rest) {
                        return false;
                    }
                    erase_matching_suffix(leaf, rank, old_entry);
                    return true;
                }
                return false;
            }
            return false;
        }
    }

    void remove_slot_at_rank(BorderNode<Value>* leaf, unsigned rank) {
        begin_mutation(*leaf, kFlagInserting);
        const unsigned current_size = leaf->size();
        const unsigned physical = leaf->physical_at(rank);
        leaf->permutation_erase(rank, current_size);
        std::atomic_store_explicit(&leaf->slots[physical].entry, EntryPtr{},
                                   std::memory_order_release);
        leaf->used_mask &= ~(std::uint32_t{1} << physical);
        leaf->logical_size.store(static_cast<std::uint8_t>(current_size - 1U),
                                 std::memory_order_release);
        commit_deletion(*leaf);
    }

    bool erase_terminal_at_rank(BorderNode<Value>* leaf, unsigned rank,
                                 const EntryPtr& old_entry) {
        const bool has_longer_key =
            !old_entry->suffix.empty() || static_cast<bool>(old_entry->layer);
        const bool has_terminal =
            has_longer_key
                ? (old_entry->has_prefix &&
                   static_cast<bool>(old_entry->prefix_value))
                : static_cast<bool>(old_entry->value);
        if (!has_terminal) {
            return false;
        }

        if (!has_longer_key) {
            remove_slot_at_rank(leaf, rank);
            return true;
        }

        begin_mutation(*leaf, kFlagInserting);
        auto next_entry = std::make_shared<Entry<Value>>();
        next_entry->segment = old_entry->segment;
        next_entry->suffix = old_entry->suffix;
        next_entry->value = old_entry->value;
        next_entry->layer = old_entry->layer;
        next_entry->has_prefix = false;
        next_entry->prefix_value = nullptr;
        store_entry_at_rank(leaf, rank, next_entry);
        commit_deletion(*leaf);
        return true;
    }

    void erase_matching_suffix(BorderNode<Value>* leaf, unsigned rank,
                               const EntryPtr& old_entry) {
        if (old_entry->has_prefix && old_entry->prefix_value) {
            begin_mutation(*leaf, kFlagInserting);
            auto next_entry = std::make_shared<Entry<Value>>();
            next_entry->segment = old_entry->segment;
            next_entry->segment.more = false;
            next_entry->value = old_entry->prefix_value;
            store_entry_at_rank(leaf, rank, next_entry);
            commit_deletion(*leaf);
            return;
        }
        remove_slot_at_rank(leaf, rank);
    }

    bool lookup_layer(NodeBase* root, std::string_view key,
                      ValuePtr& found) const {
        const std::uint64_t version = read_version(*root);
        if (version == kConflictVersion) {
            return true;
        }

        if (root->is_interior()) {
            auto* interior = static_cast<InteriorNode<Value>*>(root);
            const SegmentKey chunk = make_segment(key);
            const unsigned child_index = interior->child_index_for(chunk);
            NodeBase* child = interior->child(child_index);
            if (!version_matches(*root, version) || child == nullptr) {
                return true;
            }
            return lookup_layer(child, key, found);
        }

        auto* leaf = static_cast<BorderNode<Value>*>(root);
        const SegmentKey chunk = make_segment(key);
        const int group_rank = leaf->find_chunk_rank(chunk);
        if (group_rank < 0) {
            return !version_matches(*leaf, version);
        }

        const unsigned rank = static_cast<unsigned>(group_rank);
        const EntryPtr entry = leaf->entry_at_rank(rank);
        if (!entry || !version_matches(*leaf, version)) {
            return true;
        }

        if (!chunk.more) {
            if (entry->has_prefix && entry->prefix_value) {
                found = entry->prefix_value;
            } else if (!entry->layer && entry->suffix.empty() && entry->value) {
                found = entry->value;
            }
            return false;
        }

        const std::string_view rest = key.substr(chunk.len);
        if (entry->layer) {
            NodeBase* next_root = entry->layer->root.load(
                std::memory_order_acquire);
            if (!version_matches(*leaf, version) || next_root == nullptr) {
                return true;
            }
            return lookup_layer(next_root, rest, found);
        }

        if (!entry->suffix.empty()) {
            if (entry->suffix != rest) {
                return false;
            }
            found = entry->value;
            return false;
        }
        return false;
    }

    ScanFlow append_scan_item(const std::string& key, const ValuePtr& value,
                              const std::string* lower,
                              const std::string* upper,
                              bool upper_exclusive,
                              std::vector<ScanItem>& items) const {
        if (lower != nullptr && key < *lower) {
            return ScanFlow::Continue;
        }
        if (upper != nullptr) {
            const bool beyond = upper_exclusive ? key >= *upper : key > *upper;
            if (beyond) {
                return ScanFlow::Stop;
            }
        }
        items.push_back(ScanItem{key, value});
        return ScanFlow::Continue;
    }

    ScanFlow scan_layer(NodeBase* root, const std::string& prefix,
                        const std::string* lower, const std::string* upper,
                        bool upper_exclusive,
                        std::vector<ScanItem>& items) const {
        const std::uint64_t version = read_version(*root);
        if (version == kConflictVersion) {
            return ScanFlow::Conflict;
        }

        if (root->is_interior()) {
            auto* interior = static_cast<InteriorNode<Value>*>(root);
            const unsigned count = interior->count();
            for (unsigned index = 0; index <= count; ++index) {
                NodeBase* child = interior->child(index);
                if (!version_matches(*root, version) || child == nullptr) {
                    return ScanFlow::Conflict;
                }
                const ScanFlow flow = scan_layer(child, prefix, lower, upper,
                                                  upper_exclusive, items);
                if (flow != ScanFlow::Continue) {
                    return flow;
                }
            }
            return version_matches(*root, version) ? ScanFlow::Continue
                                                   : ScanFlow::Conflict;
        }

        auto* leaf = static_cast<BorderNode<Value>*>(root);
        const unsigned count = leaf->size();
        for (unsigned rank = 0; rank < count; ++rank) {
            const EntryPtr entry = leaf->entry_at_rank(rank);
            if (!entry || !version_matches(*leaf, version)) {
                return ScanFlow::Conflict;
            }

            std::string current_prefix = prefix;
            current_prefix += segment_bytes(entry->segment);

            if (entry->has_prefix && entry->prefix_value) {
                const ScanFlow flow = append_scan_item(
                    current_prefix, entry->prefix_value, lower, upper,
                    upper_exclusive, items);
                if (flow != ScanFlow::Continue) {
                    return flow;
                }
            } else if (!entry->layer && entry->suffix.empty() && entry->value) {
                const ScanFlow flow = append_scan_item(
                    current_prefix, entry->value, lower, upper,
                    upper_exclusive, items);
                if (flow != ScanFlow::Continue) {
                    return flow;
                }
            }

            if (entry->layer) {
                NodeBase* next_root = entry->layer->root.load(
                    std::memory_order_acquire);
                if (!version_matches(*leaf, version) || next_root == nullptr) {
                    return ScanFlow::Conflict;
                }
                const ScanFlow flow = scan_layer(next_root, current_prefix,
                                                  lower, upper,
                                                  upper_exclusive, items);
                if (flow != ScanFlow::Continue) {
                    return flow;
                }
            } else if (!entry->suffix.empty()) {
                std::string full_key = current_prefix;
                full_key += entry->suffix;
                const ScanFlow flow = append_scan_item(
                    full_key, entry->value, lower, upper, upper_exclusive,
                    items);
                if (flow != ScanFlow::Continue) {
                    return flow;
                }
            }

            if (!version_matches(*leaf, version)) {
                return ScanFlow::Conflict;
            }
        }
        return ScanFlow::Continue;
    }

    std::vector<std::pair<std::string, Value>> scan_bounded(
        const std::string* lower, const std::string* upper,
        bool upper_exclusive) const {
        for (;;) {
            std::vector<ScanItem> items;
            ScanFlow flow = ScanFlow::Continue;
            NodeBase* root = root_.load(std::memory_order_acquire);
            if (root != nullptr) {
                flow = scan_layer(root, std::string{}, lower, upper,
                                  upper_exclusive, items);
            }
            if (flow == ScanFlow::Conflict) {
                optimistic_pause();
                continue;
            }

            std::vector<std::pair<std::string, Value>> result;
            result.reserve(items.size());
            for (auto& item : items) {
                result.emplace_back(std::move(item.key), *item.value);
            }
            return result;
        }
    }
};

} // namespace masstree

#endif
