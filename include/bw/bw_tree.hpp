#ifndef BW_BW_TREE_HPP
#define BW_BW_TREE_HPP

#include "bw/delta_node.hpp"
#include "bw/epoch_manager.hpp"
#include "bw/mapping_table.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace bw {

template <class Key, class Value, class Compare = std::less<Key>>
class BwTree {
public:
    using NodeType = Node<Key, Value>;
    using DeltaTypeBase = DeltaBase<Key, Value>;
    using Entry = std::pair<Key, Value>;

    struct Options {
        std::size_t max_mapping_entries = 1U << 20U;
        std::size_t leaf_fanout = 64;
        std::size_t internal_fanout = 32;
        std::size_t delta_threshold = 8;
        std::size_t epoch_slots = 256;
        std::size_t max_tree_depth = 256;
    };

    struct Stats {
        std::size_t live_nodes = 0;
        std::size_t created_nodes = 0;
        std::size_t pending_reclaims = 0;
        std::size_t mapping_entries = 0;
        std::uint64_t splits = 0;
        std::uint64_t merges = 0;
        std::uint64_t consolidations = 0;
        std::uint64_t helped_links = 0;
        std::uint64_t retries = 0;
    };

    explicit BwTree(Options options = Options())
        : options_(normalize_options(options)),
          mapping_(options_.max_mapping_entries),
          epochs_(options_.epoch_slots) {
        const Pid root = allocate_pid();
        auto page = std::make_unique<BasePage<Key, Value>>(NodeKind::Leaf);
        NodeType* node = new NodeType(root, std::move(page));
        if (!mapping_.install(root, node)) {
            delete node;
            throw std::runtime_error("BwTree: failed to install initial root");
        }
        root_pid_.store(root, std::memory_order_release);
    }

    ~BwTree() {
        epochs_.reclaim_all();
        mapping_.for_each([](Pid, NodeType* node) {
            delete node;
        });
    }

    BwTree(const BwTree&) = delete;
    BwTree& operator=(const BwTree&) = delete;

    // Inserts a new key or updates an existing key.  Returns true when the key
    // was absent at this operation's linearization point.
    bool insert(const Key& key, const Value& value) {
        for (;;) {
            EpochManager::Guard guard = epochs_.enter();
            Pid pid = root_pid_.load(std::memory_order_acquire);
            NodeType* leaf = find_leaf_node(pid, key, true);
            if (leaf == nullptr) {
                retries_.fetch_add(1, std::memory_order_relaxed);
                std::this_thread::yield();
                continue;
            }

            bool inserted = false;
            bool should_split = false;
            bool should_consolidate = false;
            {
                SharedNodeGuard node_guard(leaf);
                if (!is_current(leaf) || node_is_redirected(leaf, key) ||
                    leaf->removed_.load(std::memory_order_acquire)) {
                    retries_.fetch_add(1, std::memory_order_relaxed);
                    continue;
                }

                const std::optional<Value> previous = lookup_leaf(leaf, key);
                inserted = !previous.has_value();
                if (inserted) {
                    leaf->prepend_delta(
                        new InsertDelta<Key, Value>(key, value));
                } else {
                    leaf->prepend_delta(
                        new UpdateDelta<Key, Value>(key, value));
                }

                should_split =
                    leaf->base()->leaf.size() + leaf->delta_count() >
                    options_.leaf_fanout;
                should_consolidate =
                    leaf->delta_count() >= options_.delta_threshold;
            }

            const bool split_performed =
                should_split && maybe_split(pid, NodeKind::Leaf);
            if (!split_performed && should_consolidate) {
                maybe_consolidate(pid);
            }
            return inserted;
        }
    }

    bool erase(const Key& key) {
        for (;;) {
            EpochManager::Guard guard = epochs_.enter();
            Pid pid = root_pid_.load(std::memory_order_acquire);
            NodeType* leaf = find_leaf_node(pid, key, true);
            if (leaf == nullptr) {
                retries_.fetch_add(1, std::memory_order_relaxed);
                std::this_thread::yield();
                continue;
            }

            bool empty_after_delete = false;
            bool should_consolidate = false;
            {
                SharedNodeGuard node_guard(leaf);
                if (!is_current(leaf) || node_is_redirected(leaf, key) ||
                    leaf->removed_.load(std::memory_order_acquire)) {
                    retries_.fetch_add(1, std::memory_order_relaxed);
                    continue;
                }
                if (!lookup_leaf(leaf, key).has_value()) {
                    return false;
                }

                leaf->prepend_delta(new DeleteDelta<Key, Value>(key));
                empty_after_delete = logical_leaf_empty(leaf);
                should_consolidate =
                    leaf->delta_count() >= options_.delta_threshold;
            }

            bool merged = false;
            if (empty_after_delete) {
                merged = maybe_merge(pid);
            }
            if (!merged && should_consolidate) {
                maybe_consolidate(pid);
            }
            return true;
        }
    }

    [[nodiscard]] bool contains(const Key& key) const {
        return find(key).has_value();
    }

    [[nodiscard]] std::optional<Value> find(const Key& key) const {
        for (;;) {
            EpochManager::Guard guard = epochs_.enter();
            Pid pid = root_pid_.load(std::memory_order_acquire);
            NodeType* leaf = find_leaf_node(pid, key, true);
            if (leaf == nullptr) {
                retries_.fetch_add(1, std::memory_order_relaxed);
                std::this_thread::yield();
                continue;
            }
            if (leaf->removed_.load(std::memory_order_acquire)) {
                return std::nullopt;
            }
            return lookup_leaf(leaf, key);
        }
    }

    // Inclusive range scan.  Concurrent scans observe a snapshot assembled
    // from immutable pages/deltas; the result is ordered and de-duplicated.
    [[nodiscard]] std::vector<Entry> scan(const Key& low,
                                          const Key& high) const {
        std::vector<Entry> result;
        {
            EpochManager::Guard guard = epochs_.enter();
            scan_pid(root_pid_.load(std::memory_order_acquire), &low, &high,
                     result, 0);
        }
        finish_scan(result);
        return result;
    }

    [[nodiscard]] std::vector<Entry> scan_all() const {
        std::vector<Entry> result;
        {
            EpochManager::Guard guard = epochs_.enter();
            scan_pid(root_pid_.load(std::memory_order_acquire), nullptr,
                     nullptr, result, 0);
        }
        finish_scan(result);
        return result;
    }

    [[nodiscard]] std::size_t size() const { return scan_all().size(); }

    [[nodiscard]] bool empty() const {
        EpochManager::Guard guard = epochs_.enter();
        return scan_pid_empty(root_pid_.load(std::memory_order_acquire), 0);
    }

    [[nodiscard]] Stats stats() const {
        Stats result;
        result.live_nodes = NodeType::live_node_count();
        result.created_nodes = NodeType::created_node_count();
        result.pending_reclaims = epochs_.pending();
        result.mapping_entries = mapping_.occupied();
        result.splits = splits_.load(std::memory_order_relaxed);
        result.merges = merges_.load(std::memory_order_relaxed);
        result.consolidations =
            consolidations_.load(std::memory_order_relaxed);
        result.helped_links = helped_links_.load(std::memory_order_relaxed);
        result.retries = retries_.load(std::memory_order_relaxed);
        return result;
    }

    [[nodiscard]] static std::size_t live_node_count() noexcept {
        return NodeType::live_node_count();
    }

    [[nodiscard]] static std::size_t created_node_count() noexcept {
        return NodeType::created_node_count();
    }

    [[nodiscard]] static std::size_t live_delta_count() noexcept {
        return DeltaTypeBase::live_delta_count();
    }

    [[nodiscard]] static std::size_t created_delta_count() noexcept {
        return DeltaTypeBase::created_delta_count();
    }

    [[nodiscard]] const EpochManager& epoch_manager() const noexcept {
        return epochs_;
    }

    [[nodiscard]] EpochManager& epoch_manager() noexcept { return epochs_; }

    void reclaim_retired() { epochs_.reclaim(); }

private:
    class SharedNodeGuard {
    public:
        explicit SharedNodeGuard(const NodeType* node) : node_(node) {
            node_->lock_shared();
        }
        ~SharedNodeGuard() { node_->unlock_shared(); }

        SharedNodeGuard(const SharedNodeGuard&) = delete;
        SharedNodeGuard& operator=(const SharedNodeGuard&) = delete;

    private:
        const NodeType* node_;
    };

    class ExclusiveNodeGuard {
    public:
        explicit ExclusiveNodeGuard(const NodeType* node) : node_(node) {
            node_->lock_exclusive();
        }
        ~ExclusiveNodeGuard() { node_->unlock_exclusive(); }

        ExclusiveNodeGuard(const ExclusiveNodeGuard&) = delete;
        ExclusiveNodeGuard& operator=(const ExclusiveNodeGuard&) = delete;

    private:
        const NodeType* node_;
    };

    static Options normalize_options(Options options) {
        if (options.max_mapping_entries == 0) {
            options.max_mapping_entries = 1;
        }
        if (options.leaf_fanout < 2) {
            options.leaf_fanout = 2;
        }
        if (options.internal_fanout < 3) {
            options.internal_fanout = 3;
        }
        if (options.delta_threshold < 1) {
            options.delta_threshold = 1;
        }
        if (options.epoch_slots == 0) {
            options.epoch_slots = 1;
        }
        if (options.max_tree_depth < 8) {
            options.max_tree_depth = 8;
        }
        return options;
    }

    [[nodiscard]] Pid allocate_pid() {
        const Pid pid = mapping_.allocate_pid();
        if (pid == kInvalidPid) {
            throw std::length_error("BwTree: mapping table capacity exhausted");
        }
        return pid;
    }

    [[nodiscard]] bool key_equal(const Key& left, const Key& right) const {
        return !comp_(left, right) && !comp_(right, left);
    }

    [[nodiscard]] bool is_current(const NodeType* node) const {
        return mapping_.load(node->pid()) == node;
    }

    [[nodiscard]] bool node_is_redirected(const NodeType* node,
                                          const Key& key) const {
        if (!node->split_active_.load(std::memory_order_acquire)) {
            return false;
        }
        return !comp_(key, node->split_key_);
    }

    [[nodiscard]] bool in_range(const Key& key, const Key* low,
                                const Key* high) const {
        if (low != nullptr && comp_(key, *low)) {
            return false;
        }
        if (high != nullptr && comp_(*high, key)) {
            return false;
        }
        return true;
    }

    [[nodiscard]] std::vector<DeltaTypeBase*> delta_chain_oldest_first(
        const NodeType* node) const {
        std::vector<DeltaTypeBase*> chain;
        for (DeltaTypeBase* delta = node->delta_head(); delta != nullptr;
             delta = delta->next) {
            chain.push_back(delta);
        }
        std::reverse(chain.begin(), chain.end());
        return chain;
    }

    [[nodiscard]] std::vector<Entry> effective_leaf(
        const NodeType* node) const {
        std::vector<Entry> entries = node->base()->leaf;
        for (DeltaTypeBase* raw : delta_chain_oldest_first(node)) {
            switch (raw->type) {
                case DeltaType::Insert: {
                    auto* delta =
                        static_cast<InsertDelta<Key, Value>*>(raw);
                    set_entry(entries, delta->key, delta->value);
                    break;
                }
                case DeltaType::Update: {
                    auto* delta =
                        static_cast<UpdateDelta<Key, Value>*>(raw);
                    set_entry(entries, delta->key, delta->value);
                    break;
                }
                case DeltaType::Delete: {
                    auto* delta = static_cast<DeleteDelta<Key, Value>*>(raw);
                    erase_entry(entries, delta->key);
                    break;
                }
                default:
                    break;
            }
        }
        return entries;
    }

    [[nodiscard]] std::vector<ChildEntry<Key>> effective_children(
        const NodeType* node) const {
        std::vector<ChildEntry<Key>> children = node->base()->internal;
        for (DeltaTypeBase* raw : delta_chain_oldest_first(node)) {
            switch (raw->type) {
                case DeltaType::IndexTerm: {
                    auto* delta =
                        static_cast<IndexTermDelta<Key, Value>*>(raw);
                    const bool already_present =
                        std::any_of(children.begin(), children.end(),
                                    [delta](const ChildEntry<Key>& entry) {
                                        return entry.pid == delta->child_pid;
                                    });
                    if (!already_present) {
                        const auto position = std::lower_bound(
                            children.begin(), children.end(), delta->separator,
                            [this](const ChildEntry<Key>& entry,
                                   const Key& key) {
                                return comp_(entry.key, key);
                            });
                        children.insert(
                            position,
                            ChildEntry<Key>{delta->separator,
                                            delta->child_pid});
                    }
                    break;
                }
                case DeltaType::IndexTermDelete: {
                    auto* delta =
                        static_cast<IndexTermDeleteDelta<Key, Value>*>(raw);
                    children.erase(
                        std::remove_if(
                            children.begin(), children.end(),
                            [delta](const ChildEntry<Key>& entry) {
                                return entry.pid == delta->child_pid;
                            }),
                        children.end());
                    break;
                }
                default:
                    break;
            }
        }
        return children;
    }

    void set_entry(std::vector<Entry>& entries, const Key& key,
                   const Value& value) const {
        auto position = std::lower_bound(
            entries.begin(), entries.end(), key,
            [this](const Entry& entry, const Key& needle) {
                return comp_(entry.first, needle);
            });
        if (position != entries.end() && key_equal(position->first, key)) {
            position->second = value;
        } else {
            entries.insert(position, Entry{key, value});
        }
    }

    void erase_entry(std::vector<Entry>& entries, const Key& key) const {
        auto position = std::lower_bound(
            entries.begin(), entries.end(), key,
            [this](const Entry& entry, const Key& needle) {
                return comp_(entry.first, needle);
            });
        if (position != entries.end() && key_equal(position->first, key)) {
            entries.erase(position);
        }
    }

    [[nodiscard]] std::optional<Value> lookup_leaf(const NodeType* node,
                                                   const Key& key) const {
        if (node->removed_.load(std::memory_order_acquire)) {
            return std::nullopt;
        }

        std::optional<Value> result;
        auto base_position = std::lower_bound(
            node->base()->leaf.begin(), node->base()->leaf.end(), key,
            [this](const Entry& entry, const Key& needle) {
                return comp_(entry.first, needle);
            });
        if (base_position != node->base()->leaf.end() &&
            key_equal(base_position->first, key)) {
            result = base_position->second;
        }

        for (DeltaTypeBase* raw = node->delta_head(); raw != nullptr;
             raw = raw->next) {
            switch (raw->type) {
                case DeltaType::Insert: {
                    auto* delta =
                        static_cast<InsertDelta<Key, Value>*>(raw);
                    if (key_equal(delta->key, key)) {
                        return delta->value;
                    }
                    break;
                }
                case DeltaType::Update: {
                    auto* delta =
                        static_cast<UpdateDelta<Key, Value>*>(raw);
                    if (key_equal(delta->key, key)) {
                        return delta->value;
                    }
                    break;
                }
                case DeltaType::Delete: {
                    auto* delta = static_cast<DeleteDelta<Key, Value>*>(raw);
                    if (key_equal(delta->key, key)) {
                        return std::nullopt;
                    }
                    break;
                }
                default:
                    break;
            }
        }
        return result;
    }

    [[nodiscard]] bool logical_leaf_empty(const NodeType* node) const {
        const std::vector<Entry> entries = effective_leaf(node);
        if (!node->split_active_.load(std::memory_order_acquire)) {
            return entries.empty();
        }
        return std::none_of(entries.begin(), entries.end(),
                            [this, node](const Entry& entry) {
                                return comp_(entry.first, node->split_key_);
                            });
    }

    [[nodiscard]] std::size_t choose_child(
        const std::vector<ChildEntry<Key>>& children,
        const Key& key) const {
        auto position = std::upper_bound(
            children.begin(), children.end(), key,
            [this](const Key& needle, const ChildEntry<Key>& entry) {
                return comp_(needle, entry.key);
            });
        if (position == children.begin()) {
            return 0;
        }
        --position;
        return static_cast<std::size_t>(
            std::distance(children.begin(), position));
    }

    [[nodiscard]] NodeType* find_leaf_node(Pid& pid, const Key& key,
                                           bool allow_helping) const {
        for (std::size_t depth = 0; depth < options_.max_tree_depth; ++depth) {
            NodeType* node = mapping_.load(pid);
            if (node == nullptr) {
                return nullptr;
            }

            if (node->split_active_.load(std::memory_order_acquire) &&
                !comp_(key, node->split_key_)) {
                const Pid old_pid = pid;
                const Pid right = node->split_right_;
                if (allow_helping) {
                    const_cast<BwTree*>(this)->help_split(old_pid);
                }
                pid = right;
                continue;
            }

            if (node->kind() == NodeKind::Leaf) {
                return node;
            }

            const std::vector<ChildEntry<Key>> children =
                effective_children(node);
            if (children.empty()) {
                return nullptr;
            }
            pid = children[choose_child(children, key)].pid;
        }
        return nullptr;
    }

    [[nodiscard]] NodeType* adjust_parent_for_separator(
        NodeType* parent, const Key& separator) const {
        if (parent != nullptr &&
            parent->split_active_.load(std::memory_order_acquire) &&
            !comp_(separator, parent->split_key_)) {
            NodeType* right = mapping_.load(parent->split_right_);
            if (right != nullptr) {
                return right;
            }
        }
        return parent;
    }

    [[nodiscard]] static bool contains_child(
        const NodeType* node, Pid child_pid) {
        if (node->kind() != NodeKind::Internal) {
            return false;
        }
        const auto& children = node->base()->internal;
        return std::any_of(children.begin(), children.end(),
                           [child_pid](const ChildEntry<Key>& entry) {
                               return entry.pid == child_pid;
                           });
    }

    [[nodiscard]] bool effective_contains_child(const NodeType* node,
                                                Pid child_pid) const {
        const std::vector<ChildEntry<Key>> children =
            effective_children(node);
        return std::any_of(children.begin(), children.end(),
                           [child_pid](const ChildEntry<Key>& entry) {
                               return entry.pid == child_pid;
                           });
    }

    [[nodiscard]] NodeType* find_parent_for_child(
        Pid child_pid, const Key& separator, Pid hint) const {
        if (hint != kInvalidPid) {
            NodeType* hinted = mapping_.load(hint);
            hinted = adjust_parent_for_separator(hinted, separator);
            if (hinted != nullptr && hinted->kind() == NodeKind::Internal &&
                effective_contains_child(hinted, child_pid)) {
                return hinted;
            }
        }

        std::vector<Pid> visited;
        return find_parent_dfs(root_pid_.load(std::memory_order_acquire),
                               child_pid, separator, visited, 0);
    }

    [[nodiscard]] NodeType* find_parent_dfs(Pid current_pid, Pid child_pid,
                                            const Key& separator,
                                            std::vector<Pid>& visited,
                                            std::size_t depth) const {
        if (depth >= options_.max_tree_depth ||
            std::find(visited.begin(), visited.end(), current_pid) !=
                visited.end()) {
            return nullptr;
        }
        visited.push_back(current_pid);

        NodeType* node = mapping_.load(current_pid);
        if (node == nullptr || node->kind() != NodeKind::Internal) {
            return nullptr;
        }

        const std::vector<ChildEntry<Key>> children =
            effective_children(node);
        const bool direct = std::any_of(
            children.begin(), children.end(),
            [child_pid](const ChildEntry<Key>& entry) {
                return entry.pid == child_pid;
            });
        if (direct) {
            NodeType* adjusted = adjust_parent_for_separator(node, separator);
            if (adjusted != nullptr &&
                adjusted->kind() == NodeKind::Internal &&
                effective_contains_child(adjusted, child_pid)) {
                return adjusted;
            }
            return node;
        }

        for (const ChildEntry<Key>& entry : children) {
            NodeType* found =
                find_parent_dfs(entry.pid, child_pid, separator, visited,
                                depth + 1);
            if (found != nullptr) {
                return found;
            }
        }
        if (node->split_active_.load(std::memory_order_acquire)) {
            NodeType* found = find_parent_dfs(
                node->split_right_, child_pid, separator, visited, depth + 1);
            if (found != nullptr) {
                return found;
            }
        }
        return nullptr;
    }

    [[nodiscard]] Key min_key_after_split(const NodeType* node,
                                          const Key& separator) const {
        if (node->kind() == NodeKind::Leaf) {
            for (const Entry& entry : effective_leaf(node)) {
                if (comp_(entry.first, separator)) {
                    return entry.first;
                }
            }
        } else {
            for (const ChildEntry<Key>& entry : effective_children(node)) {
                if (comp_(entry.key, separator)) {
                    return entry.key;
                }
            }
        }
        return separator;
    }

    void help_split(Pid split_pid) {
        NodeType* node = mapping_.load(split_pid);
        if (node == nullptr ||
            !node->split_active_.load(std::memory_order_acquire)) {
            return;
        }
        NodeType* right = mapping_.load(node->split_right_);
        if (right == nullptr ||
            right->parent_linked_.load(std::memory_order_acquire)) {
            return;
        }

        std::lock_guard<std::mutex> structural_lock(smo_mutex_);
        node = mapping_.load(split_pid);
        if (node == nullptr ||
            !node->split_active_.load(std::memory_order_acquire)) {
            return;
        }
        right = mapping_.load(node->split_right_);
        if (right == nullptr ||
            right->parent_linked_.load(std::memory_order_acquire)) {
            return;
        }

        const Key separator = node->split_key_;
        helped_links_.fetch_add(1, std::memory_order_relaxed);
        if (root_pid_.load(std::memory_order_acquire) == node->pid()) {
            const Key left_min = min_key_after_split(node, separator);
            (void)publish_new_root_locked(node, right, separator, left_min);
        } else {
            install_index_term_locked(node, right, separator);
        }
    }

    [[nodiscard]] bool publish_new_root_locked(NodeType* old_root,
                                               NodeType* right,
                                               const Key& separator,
                                               const Key& left_min) {
        if (root_pid_.load(std::memory_order_acquire) != old_root->pid()) {
            return false;
        }

        const Pid new_root_pid = allocate_pid();
        auto page = std::make_unique<BasePage<Key, Value>>(NodeKind::Internal);
        page->internal.push_back(ChildEntry<Key>{left_min, old_root->pid()});
        page->internal.push_back(ChildEntry<Key>{separator, right->pid()});
        NodeType* new_root = new NodeType(new_root_pid, std::move(page));
        if (!mapping_.install(new_root_pid, new_root)) {
            delete new_root;
            return false;
        }

        old_root->parent_pid_.store(new_root_pid, std::memory_order_release);
        old_root->parent_linked_.store(true, std::memory_order_release);
        right->parent_pid_.store(new_root_pid, std::memory_order_release);
        right->parent_linked_.store(true, std::memory_order_release);

        Pid expected = old_root->pid();
        if (!root_pid_.compare_exchange_strong(
                expected, new_root_pid, std::memory_order_acq_rel,
                std::memory_order_acquire)) {
            (void)mapping_.clear(new_root_pid, new_root);
            delete new_root;
            return false;
        }
        return true;
    }

    void install_index_term_locked(NodeType* old_child, NodeType* right,
                                   const Key& separator) {
        if (root_pid_.load(std::memory_order_acquire) == old_child->pid()) {
            const Key left_min = min_key_after_split(old_child, separator);
            (void)publish_new_root_locked(old_child, right, separator,
                                          left_min);
            return;
        }

        NodeType* parent = find_parent_for_child(
            old_child->pid(), separator,
            old_child->parent_pid_.load(std::memory_order_acquire));
        for (std::size_t attempt = 0; attempt < 8 && parent != nullptr;
             ++attempt) {
            parent = adjust_parent_for_separator(parent, separator);
            if (parent == nullptr) {
                break;
            }
            std::size_t parent_size = 0;
            {
                ExclusiveNodeGuard parent_guard(parent);
                if (!is_current(parent)) {
                    parent = find_parent_for_child(
                        old_child->pid(), separator,
                        old_child->parent_pid_.load(std::memory_order_acquire));
                    continue;
                }
                if (!effective_contains_child(parent, right->pid())) {
                    parent->prepend_delta(
                        new IndexTermDelta<Key, Value>(separator,
                                                       right->pid()));
                }
                right->parent_pid_.store(parent->pid(),
                                         std::memory_order_release);
                right->parent_linked_.store(true, std::memory_order_release);
                NodeType* current_right = mapping_.load(right->pid());
                if (current_right != nullptr) {
                    current_right->parent_pid_.store(
                        parent->pid(), std::memory_order_release);
                    current_right->parent_linked_.store(
                        true, std::memory_order_release);
                }
                parent_size = effective_children(parent).size();
            }

            const Pid parent_pid = parent->pid();
            if (parent_size > options_.internal_fanout) {
                (void)split_node_locked(parent_pid, NodeKind::Internal);
            } else {
                maybe_consolidate(parent_pid);
            }
            return;
        }
    }

    [[nodiscard]] bool maybe_split(Pid pid, NodeKind expected_kind) {
        NodeType* node = mapping_.load(pid);
        if (node == nullptr || node->kind() != expected_kind) {
            return false;
        }
        const std::size_t estimated =
            (expected_kind == NodeKind::Leaf
                 ? node->base()->leaf.size()
                 : node->base()->internal.size()) +
            static_cast<std::size_t>(node->delta_count());
        const std::size_t threshold =
            expected_kind == NodeKind::Leaf ? options_.leaf_fanout
                                            : options_.internal_fanout;
        if (estimated <= threshold) {
            return false;
        }

        {
            std::lock_guard<std::mutex> structural_lock(smo_mutex_);
            if (!split_node_locked(pid, expected_kind, false)) {
                return false;
            }
        }
        // Deliberately drop the structural mutex between publishing the split
        // delta and linking the new right sibling into its parent.  A reader
        // that encounters the split can now win the helping race.
        help_split(pid);
        return true;
    }

    [[nodiscard]] bool split_node_locked(Pid pid, NodeKind expected_kind,
                                         bool complete_parent_link = true) {
        NodeType* node = mapping_.load(pid);
        if (node == nullptr || node->kind() != expected_kind) {
            return false;
        }

        std::optional<Key> separator;
        std::optional<Key> left_min;
        Pid right_pid = kInvalidPid;
        NodeType* right = nullptr;
        std::vector<Entry> right_leaf;
        std::vector<ChildEntry<Key>> right_children;

        {
            ExclusiveNodeGuard node_guard(node);
            if (!is_current(node) ||
                node->removed_.load(std::memory_order_acquire) ||
                node->split_active_.load(std::memory_order_acquire)) {
                return false;
            }

            if (expected_kind == NodeKind::Leaf) {
                const std::vector<Entry> entries = effective_leaf(node);
                if (entries.size() <= options_.leaf_fanout) {
                    return false;
                }
                const std::size_t middle = entries.size() / 2;
                separator = entries[middle].first;
                left_min = entries.front().first;
                right_leaf.assign(entries.begin() +
                                      static_cast<std::ptrdiff_t>(middle),
                                  entries.end());
            } else {
                const std::vector<ChildEntry<Key>> children =
                    effective_children(node);
                if (children.size() <= options_.internal_fanout) {
                    return false;
                }
                const std::size_t middle = children.size() / 2;
                separator = children[middle].key;
                left_min = children.front().key;
                right_children.assign(
                    children.begin() +
                        static_cast<std::ptrdiff_t>(middle),
                    children.end());
            }

            auto page =
                std::make_unique<BasePage<Key, Value>>(expected_kind);
            if (expected_kind == NodeKind::Leaf) {
                page->leaf = right_leaf;
            } else {
                page->internal = right_children;
            }

            right_pid = allocate_pid();
            right = new NodeType(right_pid, std::move(page));
            right->parent_pid_.store(
                node->parent_pid_.load(std::memory_order_acquire),
                std::memory_order_release);
            right->parent_linked_.store(false, std::memory_order_release);
            right->right_split_child_.store(true, std::memory_order_release);
            if (!mapping_.install(right_pid, right)) {
                delete right;
                return false;
            }

            auto* split_delta =
                new SplitDelta<Key, Value>(*separator, right_pid);
            node->split_key_ = *separator;
            node->split_right_ = right_pid;
            node->prepend_delta(split_delta);
            node->split_active_.store(true, std::memory_order_release);
        }

        if (expected_kind == NodeKind::Internal) {
            for (const ChildEntry<Key>& entry : right_children) {
                NodeType* child = mapping_.load(entry.pid);
                if (child != nullptr) {
                    child->parent_pid_.store(right_pid,
                                             std::memory_order_release);
                }
            }
        }

        splits_.fetch_add(1, std::memory_order_relaxed);
        if (!complete_parent_link) {
            return true;
        }
        if (root_pid_.load(std::memory_order_acquire) == node->pid()) {
            (void)publish_new_root_locked(node, right, *separator, *left_min);
        } else {
            install_index_term_locked(node, right, *separator);
        }
        return true;
    }

    void maybe_consolidate(Pid pid) {
        NodeType* node = mapping_.load(pid);
        if (node == nullptr ||
            node->delta_count() < options_.delta_threshold ||
            node->removed_.load(std::memory_order_acquire)) {
            return;
        }

        ExclusiveNodeGuard node_guard(node);
        if (!is_current(node) ||
            node->delta_count() < options_.delta_threshold ||
            node->removed_.load(std::memory_order_acquire)) {
            return;
        }

        auto page = std::make_unique<BasePage<Key, Value>>(node->kind());
        if (node->kind() == NodeKind::Leaf) {
            std::vector<Entry> entries = effective_leaf(node);
            if (node->split_active_.load(std::memory_order_acquire)) {
                entries.erase(
                    std::remove_if(
                        entries.begin(), entries.end(),
                        [this, node](const Entry& entry) {
                            return !comp_(entry.first, node->split_key_);
                        }),
                    entries.end());
            }
            page->leaf = std::move(entries);
        } else {
            std::vector<ChildEntry<Key>> children = effective_children(node);
            if (node->split_active_.load(std::memory_order_acquire)) {
                children.erase(
                    std::remove_if(
                        children.begin(), children.end(),
                        [this, node](const ChildEntry<Key>& entry) {
                            return !comp_(entry.key, node->split_key_);
                        }),
                    children.end());
            }
            page->internal = std::move(children);
        }

        NodeType* replacement = new NodeType(pid, std::move(page));
        replacement->parent_pid_.store(
            node->parent_pid_.load(std::memory_order_acquire),
            std::memory_order_release);
        replacement->parent_linked_.store(
            node->parent_linked_.load(std::memory_order_acquire),
            std::memory_order_release);
        replacement->right_split_child_.store(
            node->right_split_child_.load(std::memory_order_acquire),
            std::memory_order_release);

        if (node->split_active_.load(std::memory_order_acquire)) {
            replacement->split_key_ = node->split_key_;
            replacement->split_right_ = node->split_right_;
            replacement->prepend_delta(
                new SplitDelta<Key, Value>(node->split_key_,
                                           node->split_right_));
            replacement->split_active_.store(true, std::memory_order_release);
        }

        if (mapping_.compare_exchange(pid, node, replacement)) {
            consolidations_.fetch_add(1, std::memory_order_relaxed);
            epochs_.retire(node);
        } else {
            delete replacement;
        }
    }

    [[nodiscard]] bool maybe_merge(Pid pid) {
        std::lock_guard<std::mutex> structural_lock(smo_mutex_);
        NodeType* leaf = mapping_.load(pid);
        if (leaf == nullptr || leaf->kind() != NodeKind::Leaf ||
            leaf->removed_.load(std::memory_order_acquire) ||
            root_pid_.load(std::memory_order_acquire) == pid) {
            return false;
        }

        Pid left_pid = kInvalidPid;
        Pid merge_parent_pid = kInvalidPid;
        {
            ExclusiveNodeGuard leaf_guard(leaf);
            if (!is_current(leaf) || !logical_leaf_empty(leaf) ||
                leaf->removed_.load(std::memory_order_acquire)) {
                return false;
            }

            const Pid hint =
                leaf->parent_pid_.load(std::memory_order_acquire);
            NodeType* parent = nullptr;
            std::vector<ChildEntry<Key>> siblings;
            typename std::vector<ChildEntry<Key>>::const_iterator position;
            bool located = false;
            for (std::size_t attempt = 0; attempt < 8; ++attempt) {
                parent = find_parent_for_child(pid, Key{}, hint);
                if (parent == nullptr ||
                    parent->kind() != NodeKind::Internal) {
                    return false;
                }
                siblings = effective_children(parent);
                position = std::find_if(
                    siblings.begin(), siblings.end(),
                    [pid](const ChildEntry<Key>& entry) {
                        return entry.pid == pid;
                    });
                if (position == siblings.end()) {
                    return false;
                }
                NodeType* adjusted =
                    adjust_parent_for_separator(parent, position->key);
                if (adjusted == nullptr) {
                    return false;
                }
                if (adjusted != parent) {
                    parent = adjusted;
                    continue;
                }
                located = true;
                break;
            }
            if (!located || position == siblings.begin()) {
                return false;
            }
            --position;
            left_pid = position->pid;
            merge_parent_pid = parent->pid();

            leaf->removed_left_.store(left_pid, std::memory_order_release);
            leaf->prepend_delta(new RemoveNodeDelta<Key, Value>(left_pid));
            leaf->removed_.store(true, std::memory_order_release);
        }

        NodeType* parent = mapping_.load(merge_parent_pid);
        if (parent != nullptr) {
            ExclusiveNodeGuard parent_guard(parent);
            if (is_current(parent) && effective_contains_child(parent, pid)) {
                parent->prepend_delta(
                    new IndexTermDeleteDelta<Key, Value>(pid));
            }
        }

        NodeType* left = mapping_.load(left_pid);
        if (left != nullptr) {
            ExclusiveNodeGuard left_guard(left);
            if (is_current(left) &&
                !left->removed_.load(std::memory_order_acquire)) {
                left->prepend_delta(new MergeDelta<Key, Value>(pid));
            }
        }
        clear_split_redirect_locked(left_pid, pid);

        if (mapping_.clear(pid, leaf)) {
            merges_.fetch_add(1, std::memory_order_relaxed);
            epochs_.retire(leaf);
        }
        return true;
    }

    void clear_split_redirect_locked(Pid left_pid, Pid removed_right_pid) {
        for (std::size_t attempt = 0; attempt < 8; ++attempt) {
            NodeType* left = mapping_.load(left_pid);
            if (left == nullptr || left->kind() != NodeKind::Leaf ||
                !left->split_active_.load(std::memory_order_acquire) ||
                left->split_right_ != removed_right_pid ||
                left->removed_.load(std::memory_order_acquire)) {
                return;
            }

            ExclusiveNodeGuard left_guard(left);
            if (!is_current(left) ||
                !left->split_active_.load(std::memory_order_acquire) ||
                left->split_right_ != removed_right_pid) {
                continue;
            }

            auto page =
                std::make_unique<BasePage<Key, Value>>(NodeKind::Leaf);
            page->leaf = effective_leaf(left);
            page->leaf.erase(
                std::remove_if(
                    page->leaf.begin(), page->leaf.end(),
                    [this, left](const Entry& entry) {
                        return !comp_(entry.first, left->split_key_);
                    }),
                page->leaf.end());

            NodeType* replacement =
                new NodeType(left_pid, std::move(page));
            replacement->parent_pid_.store(
                left->parent_pid_.load(std::memory_order_acquire),
                std::memory_order_release);
            replacement->parent_linked_.store(
                left->parent_linked_.load(std::memory_order_acquire),
                std::memory_order_release);
            replacement->right_split_child_.store(
                left->right_split_child_.load(std::memory_order_acquire),
                std::memory_order_release);

            if (mapping_.compare_exchange(left_pid, left, replacement)) {
                consolidations_.fetch_add(1, std::memory_order_relaxed);
                epochs_.retire(left);
                return;
            }
            delete replacement;
        }
    }

    void scan_pid(Pid pid, const Key* low, const Key* high,
                  std::vector<Entry>& output, std::size_t depth) const {
        if (depth >= options_.max_tree_depth) {
            return;
        }
        NodeType* node = mapping_.load(pid);
        if (node == nullptr ||
            node->removed_.load(std::memory_order_acquire)) {
            return;
        }

        const bool split =
            node->split_active_.load(std::memory_order_acquire);
        if (node->kind() == NodeKind::Leaf) {
            for (const Entry& entry : effective_leaf(node)) {
                if (split && !comp_(entry.first, node->split_key_)) {
                    continue;
                }
                if (in_range(entry.first, low, high)) {
                    output.push_back(entry);
                }
            }
            if (split) {
                scan_pid(node->split_right_, low, high, output, depth + 1);
            }
            return;
        }

        const std::vector<ChildEntry<Key>> children = effective_children(node);
        for (const ChildEntry<Key>& child : children) {
            if (split && !comp_(child.key, node->split_key_)) {
                continue;
            }
            scan_pid(child.pid, low, high, output, depth + 1);
        }
        if (split) {
            scan_pid(node->split_right_, low, high, output, depth + 1);
        }
    }

    [[nodiscard]] bool scan_pid_empty(Pid pid, std::size_t depth) const {
        if (depth >= options_.max_tree_depth) {
            return true;
        }
        NodeType* node = mapping_.load(pid);
        if (node == nullptr ||
            node->removed_.load(std::memory_order_acquire)) {
            return true;
        }
        const bool split =
            node->split_active_.load(std::memory_order_acquire);
        if (node->kind() == NodeKind::Leaf) {
            for (const Entry& entry : effective_leaf(node)) {
                if (!split || comp_(entry.first, node->split_key_)) {
                    return false;
                }
            }
            return !split ||
                   scan_pid_empty(node->split_right_, depth + 1);
        }

        const std::vector<ChildEntry<Key>> children = effective_children(node);
        for (const ChildEntry<Key>& child : children) {
            if (split && !comp_(child.key, node->split_key_)) {
                continue;
            }
            if (!scan_pid_empty(child.pid, depth + 1)) {
                return false;
            }
        }
        return !split || scan_pid_empty(node->split_right_, depth + 1);
    }

    void finish_scan(std::vector<Entry>& entries) const {
        std::sort(entries.begin(), entries.end(),
                  [this](const Entry& left, const Entry& right) {
                      if (comp_(left.first, right.first)) {
                          return true;
                      }
                      if (comp_(right.first, left.first)) {
                          return false;
                      }
                      return false;
                  });
        entries.erase(
            std::unique(entries.begin(), entries.end(),
                        [this](const Entry& left, const Entry& right) {
                            return key_equal(left.first, right.first);
                        }),
            entries.end());
    }

    Options options_;
    Compare comp_{};
    mutable MappingTable<NodeType> mapping_;
    mutable EpochManager epochs_;
    mutable std::mutex smo_mutex_;
    std::atomic<Pid> root_pid_{kInvalidPid};
    mutable std::atomic<std::uint64_t> splits_{0};
    mutable std::atomic<std::uint64_t> merges_{0};
    mutable std::atomic<std::uint64_t> consolidations_{0};
    mutable std::atomic<std::uint64_t> helped_links_{0};
    mutable std::atomic<std::uint64_t> retries_{0};
};

}  // namespace bw

#endif  // BW_BW_TREE_HPP
