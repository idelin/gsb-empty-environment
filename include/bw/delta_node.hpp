#ifndef BW_DELTA_NODE_HPP
#define BW_DELTA_NODE_HPP

#include "bw/mapping_table.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

namespace bw {

enum class DeltaType : std::uint8_t {
    Insert,
    Update,
    Delete,
    Split,
    IndexTerm,
    IndexTermDelete,
    RemoveNode,
    Merge
};

enum class NodeKind : std::uint8_t { Leaf, Internal };

template <class Key, class Value>
class DeltaBase {
public:
    explicit DeltaBase(DeltaType type) noexcept : type(type), next(nullptr) {
        live_deltas_.fetch_add(1, std::memory_order_relaxed);
        created_deltas_.fetch_add(1, std::memory_order_relaxed);
    }
    virtual ~DeltaBase() {
        live_deltas_.fetch_sub(1, std::memory_order_relaxed);
    }

    DeltaBase(const DeltaBase&) = delete;
    DeltaBase& operator=(const DeltaBase&) = delete;

    const DeltaType type;
    DeltaBase* next;

    [[nodiscard]] static std::size_t live_delta_count() noexcept {
        return live_deltas_.load(std::memory_order_relaxed);
    }

    [[nodiscard]] static std::size_t created_delta_count() noexcept {
        return created_deltas_.load(std::memory_order_relaxed);
    }

private:
    inline static std::atomic<std::size_t> live_deltas_{0};
    inline static std::atomic<std::size_t> created_deltas_{0};
};

template <class Key, class Value>
class InsertDelta final : public DeltaBase<Key, Value> {
public:
    InsertDelta(Key key, Value value)
        : DeltaBase<Key, Value>(DeltaType::Insert),
          key(std::move(key)),
          value(std::move(value)) {}

    const Key key;
    const Value value;
};

template <class Key, class Value>
class UpdateDelta final : public DeltaBase<Key, Value> {
public:
    UpdateDelta(Key key, Value value)
        : DeltaBase<Key, Value>(DeltaType::Update),
          key(std::move(key)),
          value(std::move(value)) {}

    const Key key;
    const Value value;
};

template <class Key, class Value>
class DeleteDelta final : public DeltaBase<Key, Value> {
public:
    explicit DeleteDelta(Key key)
        : DeltaBase<Key, Value>(DeltaType::Delete), key(std::move(key)) {}

    const Key key;
};

template <class Key, class Value>
class SplitDelta final : public DeltaBase<Key, Value> {
public:
    SplitDelta(Key separator, Pid right)
        : DeltaBase<Key, Value>(DeltaType::Split),
          separator(std::move(separator)),
          right_pid(right) {}

    const Key separator;
    const Pid right_pid;
};

template <class Key, class Value>
class IndexTermDelta final : public DeltaBase<Key, Value> {
public:
    IndexTermDelta(Key separator, Pid child)
        : DeltaBase<Key, Value>(DeltaType::IndexTerm),
          separator(std::move(separator)),
          child_pid(child) {}

    const Key separator;
    const Pid child_pid;
};

template <class Key, class Value>
class IndexTermDeleteDelta final : public DeltaBase<Key, Value> {
public:
    explicit IndexTermDeleteDelta(Pid child)
        : DeltaBase<Key, Value>(DeltaType::IndexTermDelete), child_pid(child) {}

    const Pid child_pid;
};

template <class Key, class Value>
class RemoveNodeDelta final : public DeltaBase<Key, Value> {
public:
    explicit RemoveNodeDelta(Pid redirect)
        : DeltaBase<Key, Value>(DeltaType::RemoveNode),
          redirect_pid(redirect) {}

    const Pid redirect_pid;
};

template <class Key, class Value>
class MergeDelta final : public DeltaBase<Key, Value> {
public:
    explicit MergeDelta(Pid merged)
        : DeltaBase<Key, Value>(DeltaType::Merge), merged_pid(merged) {}

    const Pid merged_pid;
};

template <class Key>
struct ChildEntry {
    Key key;
    Pid pid;
};

template <class Key, class Value>
struct BasePage {
    explicit BasePage(NodeKind node_kind) : kind(node_kind) {}

    NodeKind kind;
    std::vector<std::pair<Key, Value>> leaf;
    std::vector<ChildEntry<Key>> internal;
};

template <class Key, class Value>
class Node {
public:
    Node(Pid node_pid, std::unique_ptr<BasePage<Key, Value>> page)
        : pid_(node_pid),
          kind_(page->kind),
          removed_left_(kInvalidPid),
          split_key_(),
          split_right_(kInvalidPid),
          base_(std::move(page)) {
        live_nodes_.fetch_add(1, std::memory_order_relaxed);
        created_nodes_.fetch_add(1, std::memory_order_relaxed);
    }

    ~Node() {
        DeltaBase<Key, Value>* delta =
            deltas_.load(std::memory_order_acquire);
        while (delta != nullptr) {
            DeltaBase<Key, Value>* next = delta->next;
            delete delta;
            delta = next;
        }
        live_nodes_.fetch_sub(1, std::memory_order_relaxed);
    }

    Node(const Node&) = delete;
    Node& operator=(const Node&) = delete;

    [[nodiscard]] Pid pid() const noexcept { return pid_; }
    [[nodiscard]] NodeKind kind() const noexcept { return kind_; }
    [[nodiscard]] BasePage<Key, Value>* base() const noexcept {
        return base_.get();
    }
    [[nodiscard]] DeltaBase<Key, Value>* delta_head() const noexcept {
        return deltas_.load(std::memory_order_acquire);
    }

    [[nodiscard]] std::uint32_t delta_count() const noexcept {
        return delta_count_.load(std::memory_order_relaxed);
    }

    void prepend_delta(DeltaBase<Key, Value>* delta) noexcept {
        DeltaBase<Key, Value>* old = deltas_.load(std::memory_order_relaxed);
        do {
            delta->next = old;
        } while (!deltas_.compare_exchange_weak(
            old, delta, std::memory_order_release,
            std::memory_order_relaxed));
        delta_count_.fetch_add(1, std::memory_order_relaxed);
    }

    // Multiple append-only writers may hold this in shared mode while a split,
    // merge, or consolidation takes it exclusively.
    bool lock_shared() const noexcept {
        std::int32_t expected = gate_.load(std::memory_order_acquire);
        for (;;) {
            if (expected < 0) {
                std::this_thread::yield();
                expected = gate_.load(std::memory_order_acquire);
                continue;
            }
            if (gate_.compare_exchange_weak(
                    expected, expected + 1, std::memory_order_acquire,
                    std::memory_order_relaxed)) {
                return true;
            }
        }
    }

    void unlock_shared() const noexcept {
        gate_.fetch_sub(1, std::memory_order_release);
    }

    void lock_exclusive() const noexcept {
        std::int32_t expected = 0;
        while (!gate_.compare_exchange_weak(
            expected, -1, std::memory_order_acquire,
            std::memory_order_relaxed)) {
            expected = 0;
            std::this_thread::yield();
        }
    }

    void unlock_exclusive() const noexcept {
        gate_.store(0, std::memory_order_release);
    }

    [[nodiscard]] static std::size_t live_node_count() noexcept {
        return live_nodes_.load(std::memory_order_relaxed);
    }

    [[nodiscard]] static std::size_t created_node_count() noexcept {
        return created_nodes_.load(std::memory_order_relaxed);
    }

    const Pid pid_;
    const NodeKind kind_;

    mutable std::atomic<std::int32_t> gate_{0};
    std::atomic<Pid> parent_pid_{kInvalidPid};
    std::atomic<bool> parent_linked_{true};
    std::atomic<bool> removed_{false};
    std::atomic<Pid> removed_left_{kInvalidPid};
    std::atomic<bool> right_split_child_{false};

    // These fields are published by split_active_.  They are only changed while
    // the node is held exclusively and split_active_ is still false.
    Key split_key_;
    Pid split_right_;
    std::atomic<bool> split_active_{false};

private:
    std::unique_ptr<BasePage<Key, Value>> base_;
    std::atomic<DeltaBase<Key, Value>*> deltas_{nullptr};
    std::atomic<std::uint32_t> delta_count_{0};

    inline static std::atomic<std::size_t> live_nodes_{0};
    inline static std::atomic<std::size_t> created_nodes_{0};
};

}  // namespace bw

#endif  // BW_DELTA_NODE_HPP
