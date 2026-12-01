#include "art/adaptive_radix_tree.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <utility>
#include <vector>

namespace art {
namespace {

constexpr std::uint64_t kLockBit = std::uint64_t{1} << 62;
constexpr std::uint64_t kObsoleteBit = std::uint64_t{1} << 63;
constexpr std::uint64_t kVersionMask = ~(kLockBit | kObsoleteBit);
constexpr std::size_t kPrefixInline = 16;

enum class Tag : std::uint8_t { Node = 0, Leaf = 1 };
enum class NodeType : std::uint8_t { Node4, Node16, Node48, Node256 };

struct NodeBase {
    std::atomic<std::uint64_t> version{0};
    Tag tag{Tag::Node};

    virtual ~NodeBase() = default;
};

struct Leaf final : NodeBase {
    std::string key;
    std::atomic<std::uint64_t> value;

    Leaf(std::string_view key_, std::uint64_t value_)
        : key(key_), value(value_) {
        tag = Tag::Leaf;
    }
};

struct PrefixView {
    const std::uint8_t* data;
    std::size_t length;
};

struct Node : NodeBase {
    NodeType type;
    std::size_t prefix_length = 0;
    std::uint8_t prefix_inline[kPrefixInline]{};
    std::uint8_t* prefix_extension = nullptr;
    std::atomic<Leaf*> terminal{nullptr};
    std::atomic<std::uint16_t> child_count{0};

    explicit Node(NodeType type_) : type(type_) {
        tag = Tag::Node;
    }

    ~Node() override {
        delete[] prefix_extension;
    }

    PrefixView prefix() const {
        if (prefix_length <= kPrefixInline) {
            return {prefix_inline, prefix_length};
        }
        return {prefix_extension, prefix_length};
    }
};

struct Node4 final : Node {
    std::atomic<std::uint8_t> keys[4];
    std::atomic<NodeBase*> children[4];

    Node4() : Node(NodeType::Node4) {
        for (std::size_t i = 0; i < 4; ++i) {
            keys[i].store(0, std::memory_order_relaxed);
            children[i].store(nullptr, std::memory_order_relaxed);
        }
    }
};

struct Node16 final : Node {
    std::atomic<std::uint8_t> keys[16];
    std::atomic<NodeBase*> children[16];

    Node16() : Node(NodeType::Node16) {
        for (std::size_t i = 0; i < 16; ++i) {
            keys[i].store(0, std::memory_order_relaxed);
            children[i].store(nullptr, std::memory_order_relaxed);
        }
    }
};

struct Node48 final : Node {
    std::atomic<std::uint8_t> key_index[256];
    std::atomic<std::uint8_t> slot_keys[48];
    std::atomic<NodeBase*> children[48];

    Node48() : Node(NodeType::Node48) {
        for (std::size_t i = 0; i < 256; ++i) {
            key_index[i].store(0, std::memory_order_relaxed);
        }
        for (std::size_t i = 0; i < 48; ++i) {
            slot_keys[i].store(0, std::memory_order_relaxed);
            children[i].store(nullptr, std::memory_order_relaxed);
        }
    }
};

struct Node256 final : Node {
    std::atomic<NodeBase*> children[256];

    Node256() : Node(NodeType::Node256) {
        for (std::size_t i = 0; i < 256; ++i) {
            children[i].store(nullptr, std::memory_order_relaxed);
        }
    }
};

void destroy_node_base(void* pointer) {
    delete static_cast<NodeBase*>(pointer);
}

class Ebr {
public:
    using Deleter = void (*)(void*);

private:
    struct Slot {
        std::atomic<std::uint64_t> epoch{0};
        std::atomic<bool> active{false};
    };

public:
    class Guard {
    public:
        explicit Guard(Ebr& ebr) : ebr_(&ebr) {
            slot_.epoch.store(ebr_->global_epoch_.load(std::memory_order_acquire),
                               std::memory_order_relaxed);
            slot_.active.store(true, std::memory_order_release);
            ebr_->register_slot(&slot_);
        }

        ~Guard() {
            slot_.active.store(false, std::memory_order_release);
            ebr_->unregister_slot(&slot_);
            ebr_->maybe_reclaim();
        }

        Guard(const Guard&) = delete;
        Guard& operator=(const Guard&) = delete;

    private:
        Ebr* ebr_;
        Slot slot_;
    };

    Ebr() = default;
    ~Ebr() { drain(); }

    Ebr(const Ebr&) = delete;
    Ebr& operator=(const Ebr&) = delete;

    void retire(NodeBase* node, Deleter deleter) {
        const std::uint64_t epoch = global_epoch_.load(std::memory_order_acquire);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            retired_.push_back(Record{node, deleter, epoch});
        }
        maybe_reclaim();
    }

    void drain() {
        std::lock_guard<std::mutex> lock(mutex_);
        for (Record& record : retired_) {
            record.deleter(record.node);
        }
        retired_.clear();
    }

    std::size_t retired_count() {
        std::lock_guard<std::mutex> lock(mutex_);
        return retired_.size();
    }

    std::uint64_t current_epoch() const {
        return global_epoch_.load(std::memory_order_acquire);
    }

private:
    struct Record {
        NodeBase* node;
        Deleter deleter;
        std::uint64_t epoch;
    };

    std::atomic<std::uint64_t> global_epoch_{0};
    std::mutex mutex_;
    std::vector<Slot*> slots_;
    std::vector<Record> retired_;
    std::atomic<bool> reclaim_in_progress_{false};

    void register_slot(Slot* slot) {
        std::lock_guard<std::mutex> lock(mutex_);
        slots_.push_back(slot);
    }

    void unregister_slot(Slot* slot) {
        std::lock_guard<std::mutex> lock(mutex_);
        for (std::size_t i = 0; i < slots_.size(); ++i) {
            if (slots_[i] == slot) {
                slots_[i] = slots_.back();
                slots_.pop_back();
                return;
            }
        }
    }

    void maybe_reclaim() {
        bool expected = false;
        if (!reclaim_in_progress_.compare_exchange_strong(
                expected, true, std::memory_order_acq_rel,
                std::memory_order_acquire)) {
            return;
        }

        std::lock_guard<std::mutex> lock(mutex_);
        global_epoch_.fetch_add(1, std::memory_order_acq_rel);

        std::uint64_t minimum_epoch = std::numeric_limits<std::uint64_t>::max();
        for (const Slot* slot : slots_) {
            if (slot->active.load(std::memory_order_acquire)) {
                minimum_epoch = std::min(
                    minimum_epoch, slot->epoch.load(std::memory_order_acquire));
            }
        }

        std::size_t write = 0;
        for (std::size_t read = 0; read < retired_.size(); ++read) {
            Record& record = retired_[read];
            if (record.epoch < minimum_epoch) {
                record.deleter(record.node);
            } else {
                retired_[write++] = record;
            }
        }
        retired_.resize(write);

        reclaim_in_progress_.store(false, std::memory_order_release);
    }
};

class WriteLock {
public:
    WriteLock() = default;
    explicit WriteLock(NodeBase* node) { acquire(node); }
    ~WriteLock() { unlock(); }

    WriteLock(const WriteLock&) = delete;
    WriteLock& operator=(const WriteLock&) = delete;

    bool acquire(NodeBase* node) {
        node_ = node;
        for (;;) {
            std::uint64_t version = node->version.load(std::memory_order_acquire);
            if ((version & (kLockBit | kObsoleteBit)) != 0) {
                return false;
            }
            const std::uint64_t locked = version | kLockBit;
            if (node->version.compare_exchange_weak(
                    version, locked, std::memory_order_acq_rel,
                    std::memory_order_acquire)) {
                locked_word_ = locked;
                held_ = true;
                return true;
            }
            __builtin_ia32_pause();
        }
    }

    bool held() const { return held_; }

    void unlock() {
        if (!held_) {
            return;
        }
        const std::uint64_t next =
            ((locked_word_ & kVersionMask) + 1) & kVersionMask;
        node_->version.store(next, std::memory_order_release);
        held_ = false;
    }

    void mark_obsolete_and_unlock() {
        if (!held_) {
            return;
        }
        const std::uint64_t next =
            ((locked_word_ & kVersionMask) + 1) & kVersionMask;
        node_->version.store(kObsoleteBit | next, std::memory_order_release);
        held_ = false;
    }

private:
    NodeBase* node_ = nullptr;
    std::uint64_t locked_word_ = 0;
    bool held_ = false;
};

struct ParentLink {
    Node* parent = nullptr;
    std::uint8_t slot_byte = 0;
};

enum class TraceKind {
    Retry,
    EmptyRoot,
    Exact,
    MissingTerminal,
    MissingSlot,
    PrefixMismatch,
    LeafDiverge,
    RootLeafDiverge
};

struct Trace {
    TraceKind kind = TraceKind::Retry;
    Node* owner = nullptr;
    ParentLink parent{};
    Leaf* leaf = nullptr;
    std::uint8_t slot_byte = 0;
    bool terminal_location = false;
    std::size_t offset = 0;
    std::size_t common_prefix = 0;
};

enum class PutResult { Inserted, Existed, Retry };
enum class NormalizeResult { Stable, Changed, Retry };

int compare_bytes(const std::uint8_t* left, std::size_t left_length,
                  const std::uint8_t* right, std::size_t right_length) {
    const std::size_t common = std::min(left_length, right_length);
    if (common != 0) {
        const int result = std::memcmp(left, right, common);
        if (result != 0) {
            return result;
        }
    }
    if (left_length < right_length) {
        return -1;
    }
    if (left_length > right_length) {
        return 1;
    }
    return 0;
}

bool starts_with_bytes(std::string_view key, std::string_view prefix) {
    if (key.size() < prefix.size()) {
        return false;
    }
    if (prefix.empty()) {
        return true;
    }
    return std::memcmp(key.data(), prefix.data(), prefix.size()) == 0;
}

void assign_prefix(Node& node, const std::uint8_t* data, std::size_t length) {
    delete[] node.prefix_extension;
    node.prefix_extension = nullptr;
    node.prefix_length = length;

    if (length <= kPrefixInline) {
        if (length != 0) {
            std::memcpy(node.prefix_inline, data, length);
        }
        if (length < kPrefixInline) {
            std::memset(node.prefix_inline + length, 0, kPrefixInline - length);
        }
    } else {
        node.prefix_extension = new std::uint8_t[length];
        std::memcpy(node.prefix_extension, data, length);
    }
}

Node* make_node(NodeType type) {
    switch (type) {
    case NodeType::Node4:
        return new Node4();
    case NodeType::Node16:
        return new Node16();
    case NodeType::Node48:
        return new Node48();
    case NodeType::Node256:
        return new Node256();
    }
    return nullptr;
}

std::size_t node_capacity(NodeType type) {
    switch (type) {
    case NodeType::Node4:
        return 4;
    case NodeType::Node16:
        return 16;
    case NodeType::Node48:
        return 48;
    case NodeType::Node256:
        return 256;
    }
    return 0;
}

NodeType next_node_type(NodeType type) {
    switch (type) {
    case NodeType::Node4:
        return NodeType::Node16;
    case NodeType::Node16:
        return NodeType::Node48;
    case NodeType::Node48:
        return NodeType::Node256;
    case NodeType::Node256:
        return NodeType::Node256;
    }
    return NodeType::Node4;
}

NodeType downgrade_node_type(NodeType type) {
    switch (type) {
    case NodeType::Node16:
        return NodeType::Node4;
    case NodeType::Node48:
        return NodeType::Node16;
    case NodeType::Node256:
        return NodeType::Node48;
    case NodeType::Node4:
        return NodeType::Node4;
    }
    return NodeType::Node4;
}

bool should_downgrade(const Node& node) {
    const std::size_t count = node.child_count.load(std::memory_order_acquire);
    switch (node.type) {
    case NodeType::Node16:
        return count < 4;
    case NodeType::Node48:
        return count <= 16;
    case NodeType::Node256:
        return count <= 48;
    case NodeType::Node4:
        return false;
    }
    return false;
}

bool version_stable(const NodeBase* node, std::uint64_t version) {
    const std::uint64_t current = node->version.load(std::memory_order_acquire);
    return current == version &&
           (version & (kLockBit | kObsoleteBit)) == 0;
}

NodeBase* load_child(const Node& node, std::uint8_t byte) {
    const std::size_t count = node.child_count.load(std::memory_order_acquire);
    switch (node.type) {
    case NodeType::Node4: {
        const Node4& typed = static_cast<const Node4&>(node);
        for (std::size_t i = 0; i < count && i < 4; ++i) {
            if (typed.keys[i].load(std::memory_order_acquire) == byte) {
                return typed.children[i].load(std::memory_order_acquire);
            }
        }
        return nullptr;
    }
    case NodeType::Node16: {
        const Node16& typed = static_cast<const Node16&>(node);
        for (std::size_t i = 0; i < count && i < 16; ++i) {
            if (typed.keys[i].load(std::memory_order_acquire) == byte) {
                return typed.children[i].load(std::memory_order_acquire);
            }
        }
        return nullptr;
    }
    case NodeType::Node48: {
        const Node48& typed = static_cast<const Node48&>(node);
        const std::uint8_t index_plus_one =
            typed.key_index[byte].load(std::memory_order_acquire);
        if (index_plus_one == 0) {
            return nullptr;
        }
        const std::size_t slot = static_cast<std::size_t>(index_plus_one) - 1;
        return typed.children[slot].load(std::memory_order_acquire);
    }
    case NodeType::Node256: {
        const Node256& typed = static_cast<const Node256&>(node);
        return typed.children[byte].load(std::memory_order_acquire);
    }
    }
    return nullptr;
}

struct OrderedChild {
    std::uint8_t byte;
    NodeBase* child;
};

std::vector<OrderedChild> ordered_children(const Node& node) {
    std::vector<OrderedChild> result;
    const std::size_t count = node.child_count.load(std::memory_order_acquire);
    result.reserve(count);

    switch (node.type) {
    case NodeType::Node4: {
        const Node4& typed = static_cast<const Node4&>(node);
        for (std::size_t i = 0; i < count && i < 4; ++i) {
            result.push_back(OrderedChild{
                typed.keys[i].load(std::memory_order_acquire),
                typed.children[i].load(std::memory_order_acquire)});
        }
        break;
    }
    case NodeType::Node16: {
        const Node16& typed = static_cast<const Node16&>(node);
        for (std::size_t i = 0; i < count && i < 16; ++i) {
            result.push_back(OrderedChild{
                typed.keys[i].load(std::memory_order_acquire),
                typed.children[i].load(std::memory_order_acquire)});
        }
        break;
    }
    case NodeType::Node48: {
        const Node48& typed = static_cast<const Node48&>(node);
        for (std::size_t byte = 0; byte < 256; ++byte) {
            const std::uint8_t index_plus_one =
                typed.key_index[byte].load(std::memory_order_acquire);
            if (index_plus_one != 0) {
                const std::size_t slot =
                    static_cast<std::size_t>(index_plus_one) - 1;
                result.push_back(OrderedChild{
                    static_cast<std::uint8_t>(byte),
                    typed.children[slot].load(std::memory_order_acquire)});
            }
        }
        break;
    }
    case NodeType::Node256: {
        const Node256& typed = static_cast<const Node256&>(node);
        for (std::size_t byte = 0; byte < 256; ++byte) {
            NodeBase* child =
                typed.children[byte].load(std::memory_order_acquire);
            if (child != nullptr) {
                result.push_back(OrderedChild{
                    static_cast<std::uint8_t>(byte), child});
            }
        }
        break;
    }
    }
    return result;
}

void add_child_locked(Node& node, std::uint8_t byte, NodeBase* child) {
    const std::uint16_t count = node.child_count.load(std::memory_order_relaxed);
    switch (node.type) {
    case NodeType::Node4: {
        Node4& typed = static_cast<Node4&>(node);
        std::size_t position = 0;
        while (position < count &&
               typed.keys[position].load(std::memory_order_relaxed) < byte) {
            ++position;
        }
        for (std::size_t i = count; i > position; --i) {
            typed.keys[i].store(typed.keys[i - 1].load(std::memory_order_relaxed),
                                std::memory_order_release);
            typed.children[i].store(
                typed.children[i - 1].load(std::memory_order_relaxed),
                std::memory_order_release);
        }
        typed.keys[position].store(byte, std::memory_order_release);
        typed.children[position].store(child, std::memory_order_release);
        node.child_count.store(static_cast<std::uint16_t>(count + 1),
                               std::memory_order_release);
        break;
    }
    case NodeType::Node16: {
        Node16& typed = static_cast<Node16&>(node);
        std::size_t position = 0;
        while (position < count &&
               typed.keys[position].load(std::memory_order_relaxed) < byte) {
            ++position;
        }
        for (std::size_t i = count; i > position; --i) {
            typed.keys[i].store(typed.keys[i - 1].load(std::memory_order_relaxed),
                                std::memory_order_release);
            typed.children[i].store(
                typed.children[i - 1].load(std::memory_order_relaxed),
                std::memory_order_release);
        }
        typed.keys[position].store(byte, std::memory_order_release);
        typed.children[position].store(child, std::memory_order_release);
        node.child_count.store(static_cast<std::uint16_t>(count + 1),
                               std::memory_order_release);
        break;
    }
    case NodeType::Node48: {
        Node48& typed = static_cast<Node48&>(node);
        const std::size_t slot = count;
        typed.slot_keys[slot].store(byte, std::memory_order_release);
        typed.children[slot].store(child, std::memory_order_release);
        typed.key_index[byte].store(static_cast<std::uint8_t>(slot + 1),
                                     std::memory_order_release);
        node.child_count.store(static_cast<std::uint16_t>(count + 1),
                               std::memory_order_release);
        break;
    }
    case NodeType::Node256: {
        Node256& typed = static_cast<Node256&>(node);
        typed.children[byte].store(child, std::memory_order_release);
        node.child_count.store(static_cast<std::uint16_t>(count + 1),
                               std::memory_order_release);
        break;
    }
    }
}

NodeBase* remove_child_locked(Node& node, std::uint8_t byte) {
    const std::uint16_t count = node.child_count.load(std::memory_order_relaxed);
    switch (node.type) {
    case NodeType::Node4: {
        Node4& typed = static_cast<Node4&>(node);
        std::size_t position = 0;
        while (position < count &&
               typed.keys[position].load(std::memory_order_relaxed) != byte) {
            ++position;
        }
        if (position == count) {
            return nullptr;
        }
        NodeBase* removed =
            typed.children[position].load(std::memory_order_relaxed);
        for (std::size_t i = position; i + 1 < count; ++i) {
            typed.keys[i].store(typed.keys[i + 1].load(std::memory_order_relaxed),
                                std::memory_order_release);
            typed.children[i].store(
                typed.children[i + 1].load(std::memory_order_relaxed),
                std::memory_order_release);
        }
        const std::size_t last = static_cast<std::size_t>(count) - 1;
        typed.keys[last].store(0, std::memory_order_release);
        typed.children[last].store(nullptr, std::memory_order_release);
        node.child_count.store(static_cast<std::uint16_t>(count - 1),
                               std::memory_order_release);
        return removed;
    }
    case NodeType::Node16: {
        Node16& typed = static_cast<Node16&>(node);
        std::size_t position = 0;
        while (position < count &&
               typed.keys[position].load(std::memory_order_relaxed) != byte) {
            ++position;
        }
        if (position == count) {
            return nullptr;
        }
        NodeBase* removed =
            typed.children[position].load(std::memory_order_relaxed);
        for (std::size_t i = position; i + 1 < count; ++i) {
            typed.keys[i].store(typed.keys[i + 1].load(std::memory_order_relaxed),
                                std::memory_order_release);
            typed.children[i].store(
                typed.children[i + 1].load(std::memory_order_relaxed),
                std::memory_order_release);
        }
        const std::size_t last = static_cast<std::size_t>(count) - 1;
        typed.keys[last].store(0, std::memory_order_release);
        typed.children[last].store(nullptr, std::memory_order_release);
        node.child_count.store(static_cast<std::uint16_t>(count - 1),
                               std::memory_order_release);
        return removed;
    }
    case NodeType::Node48: {
        Node48& typed = static_cast<Node48&>(node);
        const std::uint8_t index_plus_one =
            typed.key_index[byte].load(std::memory_order_relaxed);
        if (index_plus_one == 0) {
            return nullptr;
        }
        const std::size_t position = static_cast<std::size_t>(index_plus_one) - 1;
        NodeBase* removed =
            typed.children[position].load(std::memory_order_relaxed);
        for (std::size_t i = position; i + 1 < count; ++i) {
            const std::uint8_t moved_byte =
                typed.slot_keys[i + 1].load(std::memory_order_relaxed);
            typed.slot_keys[i].store(moved_byte, std::memory_order_release);
            typed.children[i].store(
                typed.children[i + 1].load(std::memory_order_relaxed),
                std::memory_order_release);
            typed.key_index[moved_byte].store(
                static_cast<std::uint8_t>(i + 1), std::memory_order_release);
        }
        const std::size_t last = static_cast<std::size_t>(count) - 1;
        typed.slot_keys[last].store(0, std::memory_order_release);
        typed.children[last].store(nullptr, std::memory_order_release);
        typed.key_index[byte].store(0, std::memory_order_release);
        node.child_count.store(static_cast<std::uint16_t>(count - 1),
                               std::memory_order_release);
        return removed;
    }
    case NodeType::Node256: {
        Node256& typed = static_cast<Node256&>(node);
        NodeBase* removed = typed.children[byte].load(std::memory_order_relaxed);
        typed.children[byte].store(nullptr, std::memory_order_release);
        node.child_count.store(static_cast<std::uint16_t>(count - 1),
                               std::memory_order_release);
        return removed;
    }
    }
    return nullptr;
}

void replace_child_locked(Node& node, std::uint8_t byte, NodeBase* child) {
    switch (node.type) {
    case NodeType::Node4: {
        Node4& typed = static_cast<Node4&>(node);
        const std::size_t count = node.child_count.load(std::memory_order_relaxed);
        for (std::size_t i = 0; i < count && i < 4; ++i) {
            if (typed.keys[i].load(std::memory_order_relaxed) == byte) {
                typed.children[i].store(child, std::memory_order_release);
                return;
            }
        }
        break;
    }
    case NodeType::Node16: {
        Node16& typed = static_cast<Node16&>(node);
        const std::size_t count = node.child_count.load(std::memory_order_relaxed);
        for (std::size_t i = 0; i < count && i < 16; ++i) {
            if (typed.keys[i].load(std::memory_order_relaxed) == byte) {
                typed.children[i].store(child, std::memory_order_release);
                return;
            }
        }
        break;
    }
    case NodeType::Node48: {
        Node48& typed = static_cast<Node48&>(node);
        const std::uint8_t index_plus_one =
            typed.key_index[byte].load(std::memory_order_relaxed);
        if (index_plus_one != 0) {
            const std::size_t slot =
                static_cast<std::size_t>(index_plus_one) - 1;
            typed.children[slot].store(child, std::memory_order_release);
        }
        break;
    }
    case NodeType::Node256: {
        Node256& typed = static_cast<Node256&>(node);
        typed.children[byte].store(child, std::memory_order_release);
        break;
    }
    }
}

Node* clone_with_type(const Node& source, NodeType target,
                      const std::uint8_t* prefix_data = nullptr,
                      std::size_t prefix_length = 0) {
    Node* destination = make_node(target);
    const PrefixView source_prefix = source.prefix();
    if (prefix_data == nullptr) {
        assign_prefix(*destination, source_prefix.data, source_prefix.length);
    } else {
        assign_prefix(*destination, prefix_data, prefix_length);
    }
    destination->terminal.store(source.terminal.load(std::memory_order_acquire),
                                std::memory_order_release);
    const std::vector<OrderedChild> children = ordered_children(source);
    for (const OrderedChild& child : children) {
        add_child_locked(*destination, child.byte, child.child);
    }
    return destination;
}

void mark_obsolete_unlocked(NodeBase* node) {
    const std::uint64_t version = node->version.load(std::memory_order_acquire);
    if ((version & kObsoleteBit) != 0) {
        return;
    }
    const std::uint64_t next = ((version & kVersionMask) + 1) & kVersionMask;
    node->version.store(kObsoleteBit | next, std::memory_order_release);
}

} // namespace

struct AdaptiveRadixTree::Impl {
    mutable Ebr ebr;
    std::atomic<NodeBase*> root{nullptr};
    std::atomic<std::size_t> entry_count{0};

    ~Impl() { clear(); }

    Trace trace_attempt(std::string_view key) const {
        NodeBase* current_root = root.load(std::memory_order_acquire);
        if (current_root == nullptr) {
            return Trace{TraceKind::EmptyRoot};
        }

        if (current_root->tag == Tag::Leaf) {
            Leaf* leaf = static_cast<Leaf*>(current_root);
            const std::uint64_t version = leaf->version.load(std::memory_order_acquire);
            const bool equal = leaf->key == key;
            if (!version_stable(leaf, version)) {
                return Trace{TraceKind::Retry};
            }
            if (equal) {
                Trace trace;
                trace.kind = TraceKind::Exact;
                trace.leaf = leaf;
                return trace;
            }
            Trace trace;
            trace.kind = TraceKind::RootLeafDiverge;
            trace.leaf = leaf;
            return trace;
        }

        Node* node = static_cast<Node*>(current_root);
        ParentLink link{};
        std::size_t offset = 0;

        for (;;) {
            const std::uint64_t version =
                node->version.load(std::memory_order_acquire);
            if ((version & (kLockBit | kObsoleteBit)) != 0) {
                return Trace{TraceKind::Retry};
            }

            const PrefixView prefix = node->prefix();
            std::size_t common = 0;
            while (common < prefix.length && offset + common < key.size() &&
                   static_cast<std::uint8_t>(key[offset + common]) ==
                       prefix.data[common]) {
                ++common;
            }

            if (common < prefix.length) {
                if (!version_stable(node, version)) {
                    return Trace{TraceKind::Retry};
                }
                Trace trace;
                trace.kind = TraceKind::PrefixMismatch;
                trace.owner = node;
                trace.parent = link;
                trace.offset = offset;
                trace.common_prefix = common;
                return trace;
            }

            offset += prefix.length;
            if (offset == key.size()) {
                Leaf* terminal = node->terminal.load(std::memory_order_acquire);
                if (!version_stable(node, version)) {
                    return Trace{TraceKind::Retry};
                }
                if (terminal != nullptr && terminal->key == key) {
                    Trace trace;
                    trace.kind = TraceKind::Exact;
                    trace.owner = node;
                    trace.parent = link;
                    trace.leaf = terminal;
                    trace.terminal_location = true;
                    return trace;
                }
                Trace trace;
                trace.kind = TraceKind::MissingTerminal;
                trace.owner = node;
                trace.parent = link;
                return trace;
            }

            const std::uint8_t byte =
                static_cast<std::uint8_t>(key[offset]);
            NodeBase* child = load_child(*node, byte);
            if (!version_stable(node, version)) {
                return Trace{TraceKind::Retry};
            }

            if (child == nullptr) {
                Trace trace;
                trace.kind = TraceKind::MissingSlot;
                trace.owner = node;
                trace.parent = link;
                trace.slot_byte = byte;
                return trace;
            }

            if (child->tag == Tag::Leaf) {
                Leaf* leaf = static_cast<Leaf*>(child);
                if (!version_stable(node, version)) {
                    return Trace{TraceKind::Retry};
                }
                if (leaf->key == key) {
                    Trace trace;
                    trace.kind = TraceKind::Exact;
                    trace.owner = node;
                    trace.parent = link;
                    trace.leaf = leaf;
                    trace.slot_byte = byte;
                    trace.terminal_location = false;
                    return trace;
                }
                Trace trace;
                trace.kind = TraceKind::LeafDiverge;
                trace.owner = node;
                trace.parent = link;
                trace.leaf = leaf;
                trace.slot_byte = byte;
                trace.offset = offset;
                return trace;
            }

            ParentLink next_link;
            next_link.parent = node;
            next_link.slot_byte = byte;
            link = next_link;
            node = static_cast<Node*>(child);
            offset += 1;
        }
    }

    void replace_in_parent(const ParentLink& link, NodeBase* old_node,
                           NodeBase* new_node) {
        if (link.parent == nullptr) {
            root.store(new_node, std::memory_order_release);
            return;
        }
        replace_child_locked(*link.parent, link.slot_byte, new_node);
        (void)old_node;
    }

    PutResult commit_missing_terminal(const Trace& trace, std::string_view key,
                                      std::uint64_t value, bool overwrite) {
        WriteLock lock(trace.owner);
        if (!lock.held()) {
            return PutResult::Retry;
        }
        Leaf* existing = trace.owner->terminal.load(std::memory_order_acquire);
        if (existing != nullptr) {
            if (overwrite) {
                existing->value.store(value, std::memory_order_release);
            }
            return PutResult::Existed;
        }
        Leaf* leaf = new Leaf(key, value);
        trace.owner->terminal.store(leaf, std::memory_order_release);
        lock.unlock();
        entry_count.fetch_add(1, std::memory_order_relaxed);
        return PutResult::Inserted;
    }

    PutResult commit_add_child(const Trace& trace, std::string_view key,
                              std::uint64_t value) {
        Node* owner = trace.owner;
        const std::size_t count =
            owner->child_count.load(std::memory_order_acquire);
        const bool upgrade = count >= node_capacity(owner->type);

        if (upgrade) {
            WriteLock parent_lock;
            if (trace.parent.parent != nullptr &&
                !parent_lock.acquire(trace.parent.parent)) {
                return PutResult::Retry;
            }
            WriteLock node_lock(owner);
            if (!node_lock.held()) {
                return PutResult::Retry;
            }

            if (trace.parent.parent != nullptr) {
                if (load_child(*trace.parent.parent, trace.parent.slot_byte) !=
                    owner) {
                    return PutResult::Retry;
                }
            } else if (root.load(std::memory_order_acquire) != owner) {
                return PutResult::Retry;
            }
            if (load_child(*owner, trace.slot_byte) != nullptr) {
                return PutResult::Retry;
            }

            Leaf* leaf = new Leaf(key, value);
            std::unique_ptr<Node> upgraded(
                clone_with_type(*owner, next_node_type(owner->type)));
            add_child_locked(*upgraded, trace.slot_byte, leaf);
            replace_in_parent(trace.parent, owner, upgraded.get());
            node_lock.mark_obsolete_and_unlock();
            ebr.retire(owner, &destroy_node_base);
            upgraded.release();
            entry_count.fetch_add(1, std::memory_order_relaxed);
            return PutResult::Inserted;
        }

        WriteLock node_lock(owner);
        if (!node_lock.held()) {
            return PutResult::Retry;
        }
        if (load_child(*owner, trace.slot_byte) != nullptr) {
            return PutResult::Retry;
        }
        Leaf* leaf = new Leaf(key, value);
        add_child_locked(*owner, trace.slot_byte, leaf);
        node_lock.unlock();
        entry_count.fetch_add(1, std::memory_order_relaxed);
        return PutResult::Inserted;
    }

    PutResult commit_prefix_split(const Trace& trace, std::string_view key,
                                  std::uint64_t value) {
        Node* old_node = trace.owner;
        WriteLock parent_lock;
        if (trace.parent.parent != nullptr &&
            !parent_lock.acquire(trace.parent.parent)) {
            return PutResult::Retry;
        }
        WriteLock node_lock(old_node);
        if (!node_lock.held()) {
            return PutResult::Retry;
        }

        if (trace.parent.parent != nullptr) {
            if (load_child(*trace.parent.parent, trace.parent.slot_byte) !=
                old_node) {
                return PutResult::Retry;
            }
        } else if (root.load(std::memory_order_acquire) != old_node) {
            return PutResult::Retry;
        }

        const PrefixView old_prefix = old_node->prefix();
        const std::size_t common = trace.common_prefix;
        const std::size_t split_position = trace.offset + common;

        std::unique_ptr<Node> upper(new Node4());
        assign_prefix(*upper, old_prefix.data, common);

        std::unique_ptr<Node> adjusted(
            clone_with_type(*old_node, old_node->type));
        const std::uint8_t* suffix_begin = old_prefix.data + common + 1;
        const std::size_t suffix_length = old_prefix.length - common - 1;
        assign_prefix(*adjusted, suffix_begin, suffix_length);

        const std::uint8_t old_divergence = old_prefix.data[common];
        add_child_locked(*upper, old_divergence, adjusted.get());
        adjusted.release();

        Leaf* new_leaf = nullptr;
        if (split_position == key.size()) {
            new_leaf = new Leaf(key, value);
            upper->terminal.store(new_leaf, std::memory_order_release);
        } else {
            const std::uint8_t new_divergence =
                static_cast<std::uint8_t>(key[split_position]);
            new_leaf = new Leaf(key, value);
            add_child_locked(*upper, new_divergence, new_leaf);
        }

        replace_in_parent(trace.parent, old_node, upper.get());
        node_lock.mark_obsolete_and_unlock();
        ebr.retire(old_node, &destroy_node_base);
        upper.release();
        entry_count.fetch_add(1, std::memory_order_relaxed);
        return PutResult::Inserted;
    }

    PutResult commit_leaf_split(const Trace& trace, std::string_view key,
                                std::uint64_t value) {
        Node* owner = trace.owner;
        WriteLock node_lock(owner);
        if (!node_lock.held()) {
            return PutResult::Retry;
        }
        Leaf* old_leaf = trace.leaf;
        if (load_child(*owner, trace.slot_byte) != old_leaf) {
            return PutResult::Retry;
        }

        const std::size_t start = trace.offset + 1;
        std::size_t common = 0;
        while (start + common < key.size() &&
               start + common < old_leaf->key.size() &&
               static_cast<std::uint8_t>(key[start + common]) ==
                   static_cast<std::uint8_t>(old_leaf->key[start + common])) {
            ++common;
        }
        const std::size_t split_position = start + common;

        std::unique_ptr<Node> upper(new Node4());
        assign_prefix(
            *upper, reinterpret_cast<const std::uint8_t*>(key.data()) + start,
            common);

        if (split_position == old_leaf->key.size()) {
            upper->terminal.store(old_leaf, std::memory_order_release);
        } else {
            const std::uint8_t old_byte = static_cast<std::uint8_t>(
                old_leaf->key[split_position]);
            add_child_locked(*upper, old_byte, old_leaf);
        }

        Leaf* new_leaf = new Leaf(key, value);
        if (split_position == key.size()) {
            upper->terminal.store(new_leaf, std::memory_order_release);
        } else {
            const std::uint8_t new_byte =
                static_cast<std::uint8_t>(key[split_position]);
            add_child_locked(*upper, new_byte, new_leaf);
        }

        replace_child_locked(*owner, trace.slot_byte, upper.get());
        node_lock.unlock();
        upper.release();
        entry_count.fetch_add(1, std::memory_order_relaxed);
        return PutResult::Inserted;
    }

    PutResult commit_root_leaf_split(const Trace& trace, std::string_view key,
                                      std::uint64_t value) {
        Leaf* old_leaf = trace.leaf;
        WriteLock leaf_lock(old_leaf);
        if (!leaf_lock.held()) {
            return PutResult::Retry;
        }
        if (root.load(std::memory_order_acquire) != old_leaf) {
            return PutResult::Retry;
        }

        std::size_t common = 0;
        while (common < key.size() && common < old_leaf->key.size() &&
               static_cast<std::uint8_t>(key[common]) ==
                   static_cast<std::uint8_t>(old_leaf->key[common])) {
            ++common;
        }
        const std::size_t split_position = common;

        std::unique_ptr<Node> upper(new Node4());
        assign_prefix(
            *upper, reinterpret_cast<const std::uint8_t*>(key.data()), common);

        if (split_position == old_leaf->key.size()) {
            upper->terminal.store(old_leaf, std::memory_order_release);
        } else {
            const std::uint8_t old_byte =
                static_cast<std::uint8_t>(old_leaf->key[split_position]);
            add_child_locked(*upper, old_byte, old_leaf);
        }

        Leaf* new_leaf = new Leaf(key, value);
        if (split_position == key.size()) {
            upper->terminal.store(new_leaf, std::memory_order_release);
        } else {
            const std::uint8_t new_byte =
                static_cast<std::uint8_t>(key[split_position]);
            add_child_locked(*upper, new_byte, new_leaf);
        }

        root.store(upper.get(), std::memory_order_release);
        leaf_lock.unlock();
        upper.release();
        entry_count.fetch_add(1, std::memory_order_relaxed);
        return PutResult::Inserted;
    }

    PutResult commit_existing_update(const Trace& trace, std::uint64_t value) {
        if (trace.owner == nullptr) {
            WriteLock leaf_lock(trace.leaf);
            if (!leaf_lock.held()) {
                return PutResult::Retry;
            }
            if (root.load(std::memory_order_acquire) != trace.leaf) {
                return PutResult::Retry;
            }
            trace.leaf->value.store(value, std::memory_order_release);
            leaf_lock.unlock();
            return PutResult::Existed;
        }

        WriteLock owner_lock(trace.owner);
        if (!owner_lock.held()) {
            return PutResult::Retry;
        }
        if (trace.terminal_location) {
            if (trace.owner->terminal.load(std::memory_order_acquire) !=
                trace.leaf) {
                return PutResult::Retry;
            }
        } else if (load_child(*trace.owner, trace.slot_byte) != trace.leaf) {
            return PutResult::Retry;
        }

        trace.leaf->value.store(value, std::memory_order_release);
        owner_lock.unlock();
        return PutResult::Existed;
    }

    PutResult put(std::string_view key, std::uint64_t value, bool overwrite) {
        for (;;) {
            Ebr::Guard guard(ebr);
            const Trace trace = trace_attempt(key);
            switch (trace.kind) {
            case TraceKind::Retry:
                __builtin_ia32_pause();
                continue;
            case TraceKind::EmptyRoot: {
                Leaf* leaf = new Leaf(key, value);
                NodeBase* expected = nullptr;
                if (root.compare_exchange_strong(
                        expected, leaf, std::memory_order_acq_rel,
                        std::memory_order_acquire)) {
                    entry_count.fetch_add(1, std::memory_order_relaxed);
                    return PutResult::Inserted;
                }
                delete leaf;
                continue;
            }
            case TraceKind::Exact:
                if (overwrite) {
                    if (commit_existing_update(trace, value) ==
                        PutResult::Retry) {
                        continue;
                    }
                }
                return PutResult::Existed;
            case TraceKind::MissingTerminal:
                if (commit_missing_terminal(trace, key, value, overwrite) ==
                    PutResult::Retry) {
                    continue;
                }
                return PutResult::Inserted;
            case TraceKind::MissingSlot:
                if (commit_add_child(trace, key, value) == PutResult::Retry) {
                    continue;
                }
                return PutResult::Inserted;
            case TraceKind::PrefixMismatch:
                if (commit_prefix_split(trace, key, value) ==
                    PutResult::Retry) {
                    continue;
                }
                return PutResult::Inserted;
            case TraceKind::LeafDiverge:
                if (commit_leaf_split(trace, key, value) == PutResult::Retry) {
                    continue;
                }
                return PutResult::Inserted;
            case TraceKind::RootLeafDiverge:
                if (commit_root_leaf_split(trace, key, value) ==
                    PutResult::Retry) {
                    continue;
                }
                return PutResult::Inserted;
            }
        }
    }

    bool get(std::string_view key, std::uint64_t& value) const {
        for (;;) {
            Ebr::Guard guard(ebr);
            const Trace trace = trace_attempt(key);
            if (trace.kind == TraceKind::Exact) {
                value = trace.leaf->value.load(std::memory_order_acquire);
                return true;
            }
            if (trace.kind != TraceKind::Retry) {
                return false;
            }
            __builtin_ia32_pause();
        }
    }

    bool remove_exact(const Trace& trace) {
        if (trace.owner == nullptr) {
            WriteLock leaf_lock(trace.leaf);
            if (!leaf_lock.held()) {
                return false;
            }
            if (root.load(std::memory_order_acquire) != trace.leaf) {
                return false;
            }
            root.store(nullptr, std::memory_order_release);
            leaf_lock.mark_obsolete_and_unlock();
            ebr.retire(trace.leaf, &destroy_node_base);
            entry_count.fetch_sub(1, std::memory_order_relaxed);
            return true;
        }

        WriteLock owner_lock(trace.owner);
        if (!owner_lock.held()) {
            return false;
        }

        if (trace.terminal_location) {
            Leaf* terminal =
                trace.owner->terminal.load(std::memory_order_acquire);
            if (terminal != trace.leaf) {
                return false;
            }
            trace.owner->terminal.store(nullptr, std::memory_order_release);
            owner_lock.unlock();
            mark_obsolete_unlocked(trace.leaf);
            ebr.retire(trace.leaf, &destroy_node_base);
            entry_count.fetch_sub(1, std::memory_order_relaxed);
            return true;
        }

        if (load_child(*trace.owner, trace.slot_byte) != trace.leaf) {
            return false;
        }
        NodeBase* removed =
            remove_child_locked(*trace.owner, trace.slot_byte);
        if (removed != trace.leaf) {
            return false;
        }
        owner_lock.unlock();
        mark_obsolete_unlocked(trace.leaf);
        ebr.retire(trace.leaf, &destroy_node_base);
        entry_count.fetch_sub(1, std::memory_order_relaxed);
        return true;
    }

    NormalizeResult normalize_one(Node* node, const ParentLink& link) {
        WriteLock parent_lock;
        if (link.parent != nullptr && !parent_lock.acquire(link.parent)) {
            return NormalizeResult::Retry;
        }
        WriteLock node_lock(node);
        if (!node_lock.held()) {
            return NormalizeResult::Retry;
        }

        if (link.parent != nullptr) {
            if (load_child(*link.parent, link.slot_byte) != node) {
                return NormalizeResult::Retry;
            }
        } else if (root.load(std::memory_order_acquire) != node) {
            return NormalizeResult::Retry;
        }

        const std::size_t count =
            node->child_count.load(std::memory_order_acquire);
        Leaf* terminal = node->terminal.load(std::memory_order_acquire);

        if (count == 0 && terminal == nullptr) {
            if (link.parent == nullptr) {
                root.store(nullptr, std::memory_order_release);
                node_lock.mark_obsolete_and_unlock();
                ebr.retire(node, &destroy_node_base);
                return NormalizeResult::Changed;
            }
            NodeBase* removed =
                remove_child_locked(*link.parent, link.slot_byte);
            if (removed != node) {
                return NormalizeResult::Retry;
            }
            node_lock.mark_obsolete_and_unlock();
            ebr.retire(node, &destroy_node_base);
            return NormalizeResult::Changed;
        }

        if (count == 1 && terminal == nullptr) {
            const std::vector<OrderedChild> children = ordered_children(*node);
            if (children.size() != 1 || children[0].child == nullptr) {
                return NormalizeResult::Retry;
            }
            const std::uint8_t sole_byte = children[0].byte;
            NodeBase* sole_child = children[0].child;

            if (sole_child->tag == Tag::Leaf) {
                replace_in_parent(link, node, sole_child);
                node_lock.mark_obsolete_and_unlock();
                ebr.retire(node, &destroy_node_base);
                return NormalizeResult::Changed;
            }

            Node* child_node = static_cast<Node*>(sole_child);
            WriteLock child_lock(child_node);
            if (!child_lock.held()) {
                return NormalizeResult::Retry;
            }

            const PrefixView node_prefix = node->prefix();
            const PrefixView child_prefix = child_node->prefix();
            std::vector<std::uint8_t> merged_prefix;
            merged_prefix.reserve(node_prefix.length + 1 + child_prefix.length);
            merged_prefix.insert(merged_prefix.end(), node_prefix.data,
                                 node_prefix.data + node_prefix.length);
            merged_prefix.push_back(sole_byte);
            merged_prefix.insert(merged_prefix.end(), child_prefix.data,
                                 child_prefix.data + child_prefix.length);

            std::unique_ptr<Node> merged(clone_with_type(
                *child_node, child_node->type, merged_prefix.data(),
                merged_prefix.size()));
            replace_in_parent(link, node, merged.get());
            child_lock.mark_obsolete_and_unlock();
            ebr.retire(child_node, &destroy_node_base);
            node_lock.mark_obsolete_and_unlock();
            ebr.retire(node, &destroy_node_base);
            merged.release();
            return NormalizeResult::Changed;
        }

        if (should_downgrade(*node)) {
            const NodeType target = downgrade_node_type(node->type);
            std::unique_ptr<Node> smaller(clone_with_type(*node, target));
            replace_in_parent(link, node, smaller.get());
            node_lock.mark_obsolete_and_unlock();
            ebr.retire(node, &destroy_node_base);
            smaller.release();
            return NormalizeResult::Changed;
        }

        return NormalizeResult::Stable;
    }

    void normalize_after_removal(std::string_view key) {
        for (;;) {
            const Trace trace = trace_attempt(key);
            if (trace.kind == TraceKind::Retry) {
                __builtin_ia32_pause();
                continue;
            }
            if (trace.owner == nullptr) {
                return;
            }
            const NormalizeResult result =
                normalize_one(trace.owner, trace.parent);
            if (result == NormalizeResult::Stable) {
                return;
            }
        }
    }

    bool erase(std::string_view key) {
        for (;;) {
            Ebr::Guard guard(ebr);
            const Trace trace = trace_attempt(key);
            if (trace.kind == TraceKind::Retry) {
                __builtin_ia32_pause();
                continue;
            }
            if (trace.kind != TraceKind::Exact) {
                return false;
            }
            if (!remove_exact(trace)) {
                continue;
            }
            normalize_after_removal(key);
            return true;
        }
    }

    void clear() {
        Ebr::Guard guard(ebr);
        NodeBase* old_root = root.exchange(nullptr, std::memory_order_acq_rel);
        entry_count.store(0, std::memory_order_relaxed);
        if (old_root == nullptr) {
            return;
        }

        std::vector<NodeBase*> stack;
        stack.push_back(old_root);
        while (!stack.empty()) {
            NodeBase* current = stack.back();
            stack.pop_back();

            if (current->tag == Tag::Leaf) {
                mark_obsolete_unlocked(current);
                ebr.retire(current, &destroy_node_base);
                continue;
            }

            Node* node = static_cast<Node*>(current);
            Leaf* terminal = node->terminal.load(std::memory_order_acquire);
            if (terminal != nullptr) {
                stack.push_back(terminal);
            }
            for (const OrderedChild& child : ordered_children(*node)) {
                if (child.child != nullptr) {
                    stack.push_back(child.child);
                }
            }
            mark_obsolete_unlocked(node);
            ebr.retire(node, &destroy_node_base);
        }
    }

    std::vector<Entry> collect_all() const {
        for (;;) {
            Ebr::Guard guard(ebr);
            std::vector<Entry> result;
            std::vector<NodeBase*> stack;
            NodeBase* scan_root = root.load(std::memory_order_acquire);
            if (scan_root != nullptr) {
                stack.push_back(scan_root);
            }
            bool consistent = true;

            while (!stack.empty() && consistent) {
                NodeBase* current = stack.back();
                stack.pop_back();

                const std::uint64_t version =
                    current->version.load(std::memory_order_acquire);
                if ((version & (kLockBit | kObsoleteBit)) != 0) {
                    consistent = false;
                    break;
                }

                if (current->tag == Tag::Leaf) {
                    Leaf* leaf = static_cast<Leaf*>(current);
                    result.push_back(Entry{
                        leaf->key, leaf->value.load(std::memory_order_acquire)});
                    continue;
                }

                Node* node = static_cast<Node*>(current);
                Leaf* terminal =
                    node->terminal.load(std::memory_order_acquire);
                const std::vector<OrderedChild> children = ordered_children(*node);

                if (!version_stable(node, version)) {
                    consistent = false;
                    break;
                }

                for (auto it = children.rbegin(); it != children.rend(); ++it) {
                    if (it->child != nullptr) {
                        stack.push_back(it->child);
                    }
                }
                if (terminal != nullptr) {
                    stack.push_back(terminal);
                }
            }

            if (consistent &&
                root.load(std::memory_order_acquire) == scan_root) {
                return result;
            }
        }
    }

    DebugStats debug_stats() const {
        Ebr::Guard guard(ebr);
        DebugStats stats;
        std::vector<NodeBase*> stack;
        NodeBase* scan_root = root.load(std::memory_order_acquire);
        if (scan_root != nullptr) {
            stack.push_back(scan_root);
        }

        while (!stack.empty()) {
            NodeBase* current = stack.back();
            stack.pop_back();
            if (current->tag == Tag::Leaf) {
                ++stats.leaves;
                ++stats.entries;
                continue;
            }

            Node* node = static_cast<Node*>(current);
            switch (node->type) {
            case NodeType::Node4: ++stats.node4; break;
            case NodeType::Node16: ++stats.node16; break;
            case NodeType::Node48: ++stats.node48; break;
            case NodeType::Node256: ++stats.node256; break;
            }

            Leaf* terminal = node->terminal.load(std::memory_order_acquire);
            if (terminal != nullptr) {
                ++stats.terminal_slots;
                stack.push_back(terminal);
            }
            for (const OrderedChild& child : ordered_children(*node)) {
                if (child.child != nullptr) {
                    stack.push_back(child.child);
                }
            }
        }

        stats.retired_records = ebr.retired_count();
        stats.ebr_epoch = ebr.current_epoch();
        stats.entries = entry_count.load(std::memory_order_relaxed);
        return stats;
    }
};

AdaptiveRadixTree::AdaptiveRadixTree() : impl_(new Impl) {}

AdaptiveRadixTree::~AdaptiveRadixTree() {
    delete impl_;
}

bool AdaptiveRadixTree::insert(std::string_view key, std::uint64_t value) {
    return impl_->put(key, value, false) == PutResult::Inserted;
}

bool AdaptiveRadixTree::upsert(std::string_view key, std::uint64_t value) {
    impl_->put(key, value, true);
    return true;
}

bool AdaptiveRadixTree::get(std::string_view key, std::uint64_t& value) const {
    return impl_->get(key, value);
}

bool AdaptiveRadixTree::erase(std::string_view key) {
    return impl_->erase(key);
}

void AdaptiveRadixTree::clear() {
    impl_->clear();
}

std::size_t AdaptiveRadixTree::size() const noexcept {
    return impl_->entry_count.load(std::memory_order_relaxed);
}

bool AdaptiveRadixTree::empty() const noexcept {
    return size() == 0;
}

std::vector<Entry> AdaptiveRadixTree::prefix_scan(
    std::string_view prefix, std::size_t limit) const {
    std::vector<Entry> all = impl_->collect_all();
    std::vector<Entry> result;
    for (Entry& entry : all) {
        if (starts_with_bytes(entry.key, prefix)) {
            result.push_back(std::move(entry));
            if (result.size() == limit) {
                break;
            }
        }
    }
    return result;
}

std::vector<Entry> AdaptiveRadixTree::range_scan(
    std::string_view lower, std::string_view upper, std::size_t limit) const {
    std::vector<Entry> all = impl_->collect_all();
    std::vector<Entry> result;
    for (Entry& entry : all) {
        const int below_lower = compare_bytes(
            reinterpret_cast<const std::uint8_t*>(entry.key.data()),
            entry.key.size(),
            reinterpret_cast<const std::uint8_t*>(lower.data()), lower.size());
        const int at_or_above_upper = compare_bytes(
            reinterpret_cast<const std::uint8_t*>(entry.key.data()),
            entry.key.size(),
            reinterpret_cast<const std::uint8_t*>(upper.data()), upper.size());
        if (below_lower < 0 || at_or_above_upper >= 0) {
            continue;
        }
        result.push_back(std::move(entry));
        if (result.size() == limit) {
            break;
        }
    }
    return result;
}

std::vector<Entry> AdaptiveRadixTree::all(std::size_t limit) const {
    return prefix_scan(std::string_view{}, limit);
}

DebugStats AdaptiveRadixTree::debug_stats() const {
    return impl_->debug_stats();
}

} // namespace art
