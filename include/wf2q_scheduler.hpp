#ifndef WF2Q_SCHEDULER_HPP
#define WF2Q_SCHEDULER_HPP

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <ostream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace wf2q {

using NodeId = std::uint64_t;
using Weight = std::uint64_t;
using SectorCount = std::uint64_t;
using Microseconds = std::uint64_t;

inline constexpr NodeId kRootNode = 0;
inline constexpr NodeId kInvalidNode = 0;

const char* version() noexcept;

class Fixed128 {
public:
    __extension__ using Rep = unsigned __int128;
    static constexpr unsigned kFractionBits = 64;

    constexpr Fixed128() noexcept : raw_(0) {}

    static Fixed128 from_integer(std::uint64_t value) noexcept {
        return Fixed128(static_cast<Rep>(value) << kFractionBits);
    }

    static Fixed128 from_ratio(std::uint64_t numerator, std::uint64_t denominator) {
        if (denominator == 0) {
            throw std::invalid_argument("Fixed128::from_ratio: zero denominator");
        }
        const Rep scaled = static_cast<Rep>(numerator) << kFractionBits;
        return Fixed128(scaled / static_cast<Rep>(denominator));
    }

    static Fixed128 from_raw(Rep raw) noexcept {
        return Fixed128(raw);
    }

    Rep raw() const noexcept {
        return raw_;
    }

    std::uint64_t integer_part() const noexcept {
        return static_cast<std::uint64_t>(raw_ >> kFractionBits);
    }

    Rep fractional_part_raw() const noexcept {
        return raw_ & ((static_cast<Rep>(1) << kFractionBits) - static_cast<Rep>(1));
    }

    double to_double() const noexcept {
        return static_cast<double>(raw_) / 18446744073709551616.0;
    }

    bool is_zero() const noexcept {
        return raw_ == 0;
    }

    Fixed128& operator+=(const Fixed128& other) noexcept {
        const Rep maximum = ~static_cast<Rep>(0);
        raw_ = raw_ > maximum - other.raw_ ? maximum : raw_ + other.raw_;
        return *this;
    }

    friend Fixed128 operator+(Fixed128 lhs, const Fixed128& rhs) noexcept {
        lhs += rhs;
        return lhs;
    }

    friend bool operator==(const Fixed128& lhs, const Fixed128& rhs) noexcept {
        return lhs.raw_ == rhs.raw_;
    }

    friend bool operator!=(const Fixed128& lhs, const Fixed128& rhs) noexcept {
        return !(lhs == rhs);
    }

    friend bool operator<(const Fixed128& lhs, const Fixed128& rhs) noexcept {
        return lhs.raw_ < rhs.raw_;
    }

    friend bool operator<=(const Fixed128& lhs, const Fixed128& rhs) noexcept {
        return lhs.raw_ <= rhs.raw_;
    }

    friend bool operator>(const Fixed128& lhs, const Fixed128& rhs) noexcept {
        return rhs < lhs;
    }

    friend bool operator>=(const Fixed128& lhs, const Fixed128& rhs) noexcept {
        return rhs <= lhs;
    }

    friend std::ostream& operator<<(std::ostream& os, const Fixed128& value) {
        return os << value.to_double();
    }

private:
    explicit constexpr Fixed128(Rep raw) noexcept : raw_(raw) {}

    Rep raw_;
};

enum class QueueClass : std::uint8_t {
    Async = 0,
    SyncSequentialRead = 1,
    SyncRandomRead = 2
};

enum class DispatchStatus : std::uint8_t {
    NoWork = 0,
    Ready = 1,
    IdleWait = 2
};

namespace detail {

inline Microseconds saturating_add(Microseconds lhs, Microseconds rhs) noexcept {
    const Microseconds maximum = std::numeric_limits<Microseconds>::max();
    return lhs > maximum - rhs ? maximum : lhs + rhs;
}

}  // namespace detail

struct SchedulerConfig {
    SectorCount min_budget = 32;
    SectorCount initial_budget = 512;
    SectorCount max_budget = 8192;
    double budget_growth = 1.25;
    double budget_headroom = 1.25;
    double ewma_alpha = 0.25;
    double target_slice_us = 4000.0;
    bool adaptive_budget = true;
    Microseconds idle_slice_us = 5000;
    SectorCount lba_continuity_threshold = 128;
};

struct NodeInfo {
    NodeId id = kInvalidNode;
    NodeId parent = kInvalidNode;
    std::string name;
    bool is_group = false;
    QueueClass queue_class = QueueClass::Async;
    Weight weight = 1;
    bool active = false;
    bool round_open = false;
    bool anticipating = false;
    bool is_current = false;
    SectorCount pending = 0;
    SectorCount current_budget = 0;
    SectorCount served_in_round = 0;
    SectorCount remaining_budget = 0;
    SectorCount total_served = 0;
    SectorCount rounds = 0;
    Fixed128 start_time;
    Fixed128 finish_time;
    Fixed128 next_start_time;
    Microseconds idle_deadline_us = 0;
};

struct Dispatch {
    DispatchStatus status = DispatchStatus::NoWork;
    NodeId queue = kInvalidNode;
    SectorCount max_sectors = 0;
    SectorCount pending = 0;
    SectorCount remaining_budget = 0;
    Microseconds deadline_us = 0;
    Fixed128 virtual_time;
    Fixed128 start_tag;
    Fixed128 finish_tag;

    bool ready() const noexcept {
        return status == DispatchStatus::Ready;
    }

    bool waiting() const noexcept {
        return status == DispatchStatus::IdleWait;
    }
};

class Scheduler {
public:
    explicit Scheduler(SchedulerConfig config = SchedulerConfig());

    Scheduler(const Scheduler&) = delete;
    Scheduler& operator=(const Scheduler&) = delete;
    Scheduler(Scheduler&&) = delete;
    Scheduler& operator=(Scheduler&&) = delete;

    NodeId create_group(NodeId parent, Weight weight, std::string name = std::string());
    NodeId create_queue(NodeId parent, Weight weight, QueueClass queue_class,
                        std::string name = std::string());
    bool remove_node(NodeId id, Microseconds now_us);
    void set_weight(NodeId id, Weight weight, Microseconds now_us);

    void enqueue(NodeId queue, SectorCount sectors, SectorCount lba, Microseconds now_us);
    Dispatch dispatch(Microseconds now_us);
    SectorCount consume(NodeId queue, SectorCount sectors, Microseconds now_us);
    void yield(NodeId queue, Microseconds now_us);
    void end_service(NodeId queue, Microseconds now_us);

    NodeInfo info(NodeId id) const;
    bool is_idling(NodeId queue) const;
    bool has_work() const;
    const Fixed128& virtual_time() const noexcept;
    Fixed128 level_virtual_time(NodeId group) const;
    const std::vector<NodeId>& last_dispatch_path() const noexcept;
    std::size_t node_count() const noexcept;
    const SchedulerConfig& config() const noexcept;

    void reset();

private:
    struct BudgetState {
        SectorCount budget = 0;
        double ewma_rate = 0.0;
        Microseconds round_start_us = 0;
        bool initialized = false;
    };

    struct Node {
        NodeId id = kInvalidNode;
        NodeId parent = kInvalidNode;
        std::vector<NodeId> children;
        std::string name;
        bool is_group = true;
        bool removed = false;
        QueueClass queue_class = QueueClass::Async;
        Weight weight = 1;

        bool active = false;
        bool round_open = false;
        bool anticipating = false;
        bool has_lba = false;
        Microseconds idle_deadline_us = 0;

        std::uint32_t active_children = 0;
        SectorCount pending = 0;
        SectorCount total_served = 0;
        SectorCount rounds = 0;
        SectorCount last_lba_end = 0;

        Fixed128 start;
        Fixed128 finish;
        Fixed128 next_start;
        Fixed128 level_v;
        SectorCount served = 0;
        BudgetState budget;
    };

    Node* find_node(NodeId id) noexcept;
    const Node* find_node(NodeId id) const noexcept;
    Node& require_node(NodeId id);
    const Node& require_node(NodeId id) const;
    Node& require_queue(NodeId id);

    NodeId create_node(NodeId parent, Weight weight, bool is_group,
                       QueueClass queue_class, std::string name);
    bool is_ancestor(NodeId ancestor, NodeId node) const;
    bool is_contiguous(const Node& queue, SectorCount lba) const;

    void begin_round(Node& node, Microseconds now_us, bool clamp_to_virtual_time);
    void close_round(Node& node, Microseconds now_us);
    void update_budget_after_round(Node& node, Microseconds now_us);
    SectorCount clamp_budget(double value) const;

    void set_leaf_active(Node& leaf, bool active, Microseconds now_us);
    void adjust_ancestor_counts(NodeId parent, int change, Microseconds now_us);
    void reopen_active_ancestors(NodeId node, Microseconds now_us);

    const Fixed128& parent_clock(const Node& node) const;
    bool subtree_has_work(const Node& node) const;
    NodeId select_child(Node& parent);
    NodeId select_leaf();
    bool advance_level(Node& parent);

    SectorCount remaining_budget(const Node& node) const;
    SectorCount grant_limit(const Node& leaf) const;
    void charge_ancestors(Node& leaf, SectorCount sectors);
    void enter_anticipation(Node& leaf, Microseconds now_us);
    void stop_current(Microseconds now_us);
    bool chain_has_budget(const Node& leaf) const;

    void mark_subtree_removed(NodeId id);
    void record_path(const Node& leaf);

    SchedulerConfig config_;
    std::vector<std::unique_ptr<Node>> nodes_;
    std::vector<std::size_t> free_slots_;
    std::unordered_map<NodeId, std::size_t> index_;
    NodeId next_node_id_ = 1;
    Fixed128 virtual_time_;
    NodeId current_ = kInvalidNode;
    std::vector<NodeId> last_path_;
};

inline Scheduler::Scheduler(SchedulerConfig config) : config_(std::move(config)) {
    if (config_.min_budget == 0) {
        config_.min_budget = 1;
    }
    if (config_.max_budget < config_.min_budget) {
        config_.max_budget = config_.min_budget;
    }
    if (config_.initial_budget < config_.min_budget) {
        config_.initial_budget = config_.min_budget;
    }
    if (config_.initial_budget > config_.max_budget) {
        config_.initial_budget = config_.max_budget;
    }
    if (config_.budget_growth < 1.0) {
        config_.budget_growth = 1.0;
    }
    if (config_.budget_headroom < 1.0) {
        config_.budget_headroom = 1.0;
    }
    if (config_.ewma_alpha < 0.0) {
        config_.ewma_alpha = 0.0;
    } else if (config_.ewma_alpha > 1.0) {
        config_.ewma_alpha = 1.0;
    }
    reset();
}

inline Scheduler::Node* Scheduler::find_node(NodeId id) noexcept {
    const auto it = index_.find(id);
    if (it == index_.end()) {
        return nullptr;
    }
    Node* node = nodes_[it->second].get();
    if (node == nullptr || node->removed) {
        return nullptr;
    }
    return node;
}

inline const Scheduler::Node* Scheduler::find_node(NodeId id) const noexcept {
    const auto it = index_.find(id);
    if (it == index_.end()) {
        return nullptr;
    }
    const Node* node = nodes_[it->second].get();
    if (node == nullptr || node->removed) {
        return nullptr;
    }
    return node;
}

inline Scheduler::Node& Scheduler::require_node(NodeId id) {
    Node* node = find_node(id);
    if (node == nullptr) {
        throw std::invalid_argument("wf2q: unknown node id");
    }
    return *node;
}

inline const Scheduler::Node& Scheduler::require_node(NodeId id) const {
    const Node* node = find_node(id);
    if (node == nullptr) {
        throw std::invalid_argument("wf2q: unknown node id");
    }
    return *node;
}

inline Scheduler::Node& Scheduler::require_queue(NodeId id) {
    Node& node = require_node(id);
    if (node.is_group) {
        throw std::invalid_argument("wf2q: operation requires a queue, not a group");
    }
    return node;
}

inline NodeId Scheduler::create_group(NodeId parent, Weight weight, std::string name) {
    return create_node(parent, weight, true, QueueClass::Async, std::move(name));
}

inline NodeId Scheduler::create_queue(NodeId parent, Weight weight, QueueClass queue_class,
                                      std::string name) {
    return create_node(parent, weight, false, queue_class, std::move(name));
}

inline NodeId Scheduler::create_node(NodeId parent, Weight weight, bool is_group,
                                     QueueClass queue_class, std::string name) {
    if (weight == 0) {
        throw std::invalid_argument("wf2q: weight must be greater than zero");
    }
    Node& parent_node = require_node(parent);
    if (!parent_node.is_group) {
        throw std::invalid_argument("wf2q: parent must be a group");
    }

    auto created = std::make_unique<Node>();
    created->id = next_node_id_++;
    created->parent = parent;
    created->name = std::move(name);
    created->is_group = is_group;
    created->queue_class = queue_class;
    created->weight = weight;
    created->next_start = parent_clock(*created);
    created->start = created->next_start;
    created->level_v = created->next_start;
    created->budget.budget = config_.initial_budget;
    created->finish =
        created->next_start + Fixed128::from_ratio(config_.initial_budget, weight);

    const NodeId id = created->id;
    std::size_t slot = 0;
    if (!free_slots_.empty()) {
        slot = free_slots_.back();
        free_slots_.pop_back();
        nodes_[slot] = std::move(created);
    } else {
        nodes_.push_back(std::move(created));
        slot = nodes_.size() - 1U;
    }
    index_.emplace(id, slot);
    parent_node.children.push_back(id);
    return id;
}

inline bool Scheduler::is_ancestor(NodeId ancestor, NodeId node) const {
    if (ancestor == kRootNode) {
        return node != kRootNode;
    }
    NodeId cursor = node;
    while (cursor != kRootNode) {
        const Node* entry = find_node(cursor);
        if (entry == nullptr) {
            return false;
        }
        if (entry->parent == ancestor) {
            return true;
        }
        cursor = entry->parent;
    }
    return false;
}

inline const Fixed128& Scheduler::parent_clock(const Node& node) const {
    if (node.parent == kRootNode) {
        return virtual_time_;
    }
    const Node& parent = require_node(node.parent);
    return parent.level_v;
}

inline void Scheduler::begin_round(Node& node, Microseconds now_us, bool clamp_to_virtual_time) {
    Fixed128 base = node.next_start;
    const Fixed128& clock = parent_clock(node);
    if (clamp_to_virtual_time && base < clock) {
        base = clock;
    }
    node.start = base;
    node.next_start = base;
    node.served = 0;
    if (!node.budget.initialized) {
        node.budget.budget = config_.initial_budget;
        node.budget.initialized = true;
    }
    node.finish = node.start + Fixed128::from_ratio(node.budget.budget, node.weight);
    node.round_open = true;
    node.budget.round_start_us = now_us;
}

inline void Scheduler::close_round(Node& node, Microseconds now_us) {
    if (!node.round_open) {
        return;
    }
    node.next_start = node.start + Fixed128::from_ratio(node.served, node.weight);
    update_budget_after_round(node, now_us);
    node.start = node.next_start;
    node.finish = node.start + Fixed128::from_ratio(node.budget.budget, node.weight);
    node.round_open = false;
    ++node.rounds;
}

inline SectorCount Scheduler::clamp_budget(double value) const {
    if (!(value > 0.0)) {
        return config_.min_budget;
    }
    if (value >= static_cast<double>(config_.max_budget)) {
        return config_.max_budget;
    }
    SectorCount rounded = static_cast<SectorCount>(value);
    if (rounded < config_.min_budget) {
        rounded = config_.min_budget;
    }
    return rounded;
}

inline void Scheduler::update_budget_after_round(Node& node, Microseconds now_us) {
    if (!config_.adaptive_budget) {
        return;
    }

    const bool still_backlogged =
        node.active && (node.is_group ? node.active_children > 0U : node.pending > 0U);
    const Microseconds elapsed =
        now_us >= node.budget.round_start_us ? now_us - node.budget.round_start_us : 0;
    if (elapsed > 0) {
        const double instantaneous =
            static_cast<double>(node.served) / static_cast<double>(elapsed);
        if (node.budget.ewma_rate <= 0.0) {
            node.budget.ewma_rate = instantaneous;
        } else {
            node.budget.ewma_rate =
                config_.ewma_alpha * instantaneous +
                (1.0 - config_.ewma_alpha) * node.budget.ewma_rate;
        }
    }

    double candidate = 0.0;
    if (node.served == 0) {
        candidate = static_cast<double>(node.budget.budget) * 0.5;
    } else if (node.served < node.budget.budget) {
        candidate = static_cast<double>(node.served) * config_.budget_headroom;
    } else {
        candidate = static_cast<double>(node.budget.budget) * config_.budget_growth;
    }

    if (config_.target_slice_us > 0.0 && node.budget.ewma_rate > 0.0) {
        const double throughput_candidate =
            node.budget.ewma_rate * config_.target_slice_us;
        candidate = 0.5 * candidate + 0.5 * throughput_candidate;
    }

    if (still_backlogged) {
        const SectorCount remaining =
            node.budget.budget > node.served ? node.budget.budget - node.served : 0;
        if (candidate < static_cast<double>(remaining)) {
            candidate = static_cast<double>(remaining);
        }
    }

    node.budget.budget = clamp_budget(candidate);
}

inline void Scheduler::set_leaf_active(Node& leaf, bool active, Microseconds now_us) {
    if (leaf.active == active) {
        if (active && !leaf.round_open) {
            begin_round(leaf, now_us, false);
        }
        return;
    }

    leaf.active = active;
    if (active) {
        if (!leaf.round_open) {
            begin_round(leaf, now_us, true);
        }
        adjust_ancestor_counts(leaf.parent, 1, now_us);
    } else {
        leaf.anticipating = false;
        leaf.idle_deadline_us = 0;
        if (leaf.round_open) {
            close_round(leaf, now_us);
        }
        adjust_ancestor_counts(leaf.parent, -1, now_us);
    }
}

inline void Scheduler::adjust_ancestor_counts(NodeId parent, int change, Microseconds now_us) {
    NodeId cursor = parent;
    int delta = change;
    while (cursor != kRootNode) {
        Node& group = require_node(cursor);
        const bool was_active = group.active;

        if (delta > 0) {
            ++group.active_children;
        } else if (group.active_children > 0) {
            --group.active_children;
        }

        const bool now_active = group.active_children > 0;
        group.active = now_active;

        if (now_active && !was_active) {
            if (!group.round_open) {
                begin_round(group, now_us, true);
            }
            delta = 1;
        } else if (!now_active && was_active) {
            if (group.round_open) {
                close_round(group, now_us);
            }
            delta = -1;
        } else {
            if (now_active && !group.round_open) {
                begin_round(group, now_us, false);
            }
            break;
        }
        cursor = group.parent;
    }
}

inline void Scheduler::reopen_active_ancestors(NodeId node, Microseconds now_us) {
    NodeId cursor = node;
    while (cursor != kRootNode) {
        Node& ancestor = require_node(cursor);
        if (ancestor.active && !ancestor.round_open) {
            begin_round(ancestor, now_us, false);
        }
        cursor = ancestor.parent;
    }
}

inline SectorCount Scheduler::remaining_budget(const Node& node) const {
    if (!node.round_open || node.served >= node.budget.budget) {
        return 0;
    }
    return node.budget.budget - node.served;
}

inline bool Scheduler::chain_has_budget(const Node& leaf) const {
    if (remaining_budget(leaf) == 0) {
        return false;
    }
    NodeId cursor = leaf.parent;
    while (cursor != kRootNode) {
        const Node& ancestor = require_node(cursor);
        if (remaining_budget(ancestor) == 0) {
            return false;
        }
        cursor = ancestor.parent;
    }
    return true;
}

inline bool Scheduler::subtree_has_work(const Node& node) const {
    if (!node.active || !node.round_open) {
        return false;
    }
    if (!node.is_group) {
        return node.pending > 0;
    }
    for (const NodeId child_id : node.children) {
        const Node* child = find_node(child_id);
        if (child != nullptr && subtree_has_work(*child)) {
            return true;
        }
    }
    return false;
}

inline bool Scheduler::advance_level(Node& parent) {
    Fixed128& clock = parent.id == kRootNode ? virtual_time_ : parent.level_v;
    bool found = false;
    Fixed128 next;
    for (const NodeId child_id : parent.children) {
        const Node* child = find_node(child_id);
        if (child == nullptr || !child->active || !child->round_open ||
            child->start <= clock || !subtree_has_work(*child)) {
            continue;
        }
        if (!found || child->start < next) {
            next = child->start;
            found = true;
        }
    }
    if (!found) {
        return false;
    }
    clock = next;
    return true;
}

inline NodeId Scheduler::select_child(Node& parent) {
    Fixed128& clock = parent.id == kRootNode ? virtual_time_ : parent.level_v;
    for (;;) {
        NodeId best_id = kInvalidNode;
        const Fixed128* best_finish = nullptr;
        const Fixed128* best_start = nullptr;

        for (const NodeId child_id : parent.children) {
            const Node* child = find_node(child_id);
            if (child == nullptr || !child->active || !child->round_open ||
                child->start > clock || !subtree_has_work(*child)) {
                continue;
            }

            const bool better_finish =
                best_id == kInvalidNode || *best_finish > child->finish;
            const bool same_finish =
                best_id != kInvalidNode && *best_finish == child->finish;
            const bool better_start = same_finish && *best_start > child->start;
            const bool same_start = same_finish && *best_start == child->start;

            if (better_finish || better_start || (same_start && child_id < best_id)) {
                best_id = child_id;
                best_finish = &child->finish;
                best_start = &child->start;
            }
        }

        if (best_id != kInvalidNode) {
            return best_id;
        }
        if (!advance_level(parent)) {
            return kInvalidNode;
        }
    }
}

inline NodeId Scheduler::select_leaf() {
    Node& root = require_node(kRootNode);
    NodeId current = select_child(root);
    if (current == kInvalidNode) {
        return kInvalidNode;
    }
    for (;;) {
        Node& entry = require_node(current);
        if (!entry.is_group) {
            return current;
        }
        const NodeId child = select_child(entry);
        if (child == kInvalidNode) {
            return kInvalidNode;
        }
        current = child;
    }
}

inline SectorCount Scheduler::grant_limit(const Node& leaf) const {
    if (leaf.pending == 0) {
        return 0;
    }
    SectorCount limit = std::min(leaf.pending, remaining_budget(leaf));
    NodeId cursor = leaf.parent;
    while (cursor != kRootNode) {
        const Node& ancestor = require_node(cursor);
        limit = std::min(limit, remaining_budget(ancestor));
        if (limit == 0) {
            break;
        }
        cursor = ancestor.parent;
    }
    return limit;
}

inline void Scheduler::charge_ancestors(Node& leaf, SectorCount sectors) {
    NodeId cursor = leaf.parent;
    while (cursor != kRootNode) {
        Node& ancestor = require_node(cursor);
        ancestor.served += sectors;
        ancestor.total_served += sectors;
        if (ancestor.pending >= sectors) {
            ancestor.pending -= sectors;
        } else {
            ancestor.pending = 0;
        }
        cursor = ancestor.parent;
    }
}

inline void Scheduler::enter_anticipation(Node& leaf, Microseconds now_us) {
    leaf.anticipating = true;
    leaf.idle_deadline_us = detail::saturating_add(now_us, config_.idle_slice_us);
}

inline void Scheduler::stop_current(Microseconds now_us) {
    if (current_ == kInvalidNode) {
        return;
    }

    Node* current = find_node(current_);
    current_ = kInvalidNode;
    if (current == nullptr) {
        return;
    }

    current->anticipating = false;
    current->idle_deadline_us = 0;
    const bool keep_active = current->pending > 0;

    if (current->round_open) {
        close_round(*current, now_us);
    }

    NodeId cursor = current->parent;
    while (cursor != kRootNode) {
        Node& ancestor = require_node(cursor);
        if (ancestor.round_open && remaining_budget(ancestor) == 0) {
            close_round(ancestor, now_us);
        }
        cursor = ancestor.parent;
    }

    if (!keep_active) {
        set_leaf_active(*current, false, now_us);
        return;
    }

    if (!current->round_open) {
        begin_round(*current, now_us, false);
    }
    reopen_active_ancestors(current->parent, now_us);
}

inline bool Scheduler::is_contiguous(const Node& queue, SectorCount lba) const {
    if (!queue.has_lba) {
        return true;
    }
    if (lba < queue.last_lba_end) {
        return false;
    }
    return (lba - queue.last_lba_end) <= config_.lba_continuity_threshold;
}

inline void Scheduler::enqueue(NodeId queue, SectorCount sectors, SectorCount lba,
                               Microseconds now_us) {
    if (sectors == 0) {
        return;
    }

    Node& leaf = require_queue(queue);
    if (leaf.anticipating) {
        const bool in_window = now_us < leaf.idle_deadline_us;
        const bool contiguous = in_window && is_contiguous(leaf, lba);
        leaf.anticipating = false;
        leaf.idle_deadline_us = 0;
        if (!contiguous) {
            stop_current(now_us);
        }
    }

    const SectorCount max_sectors = std::numeric_limits<SectorCount>::max();
    leaf.pending = sectors > max_sectors - leaf.pending
                       ? max_sectors
                       : leaf.pending + sectors;

    NodeId cursor = leaf.parent;
    while (cursor != kRootNode) {
        Node& ancestor = require_node(cursor);
        ancestor.pending = sectors > max_sectors - ancestor.pending
                               ? max_sectors
                               : ancestor.pending + sectors;
        cursor = ancestor.parent;
    }

    const SectorCount end = lba > max_sectors - sectors
                                ? max_sectors
                                : lba + sectors;
    leaf.last_lba_end = end;
    leaf.has_lba = true;

    if (!leaf.active) {
        set_leaf_active(leaf, true, now_us);
    } else if (!leaf.round_open) {
        begin_round(leaf, now_us, false);
    }
}

inline Dispatch Scheduler::dispatch(Microseconds now_us) {
    for (;;) {
        if (current_ != kInvalidNode) {
            Node* current = find_node(current_);
            if (current == nullptr) {
                current_ = kInvalidNode;
                continue;
            }

            if (current->anticipating) {
                if (now_us < current->idle_deadline_us) {
                    Dispatch waiting;
                    waiting.status = DispatchStatus::IdleWait;
                    waiting.queue = current->id;
                    waiting.pending = current->pending;
                    waiting.remaining_budget = remaining_budget(*current);
                    waiting.deadline_us = current->idle_deadline_us;
                    waiting.virtual_time = virtual_time_;
                    waiting.start_tag = current->start;
                    waiting.finish_tag = current->finish;
                    record_path(*current);
                    return waiting;
                }
                stop_current(now_us);
                continue;
            }

            if (current->pending > 0) {
                const SectorCount limit = grant_limit(*current);
                if (limit > 0) {
                    Dispatch ready;
                    ready.status = DispatchStatus::Ready;
                    ready.queue = current->id;
                    ready.max_sectors = limit;
                    ready.pending = current->pending;
                    ready.remaining_budget = remaining_budget(*current);
                    ready.virtual_time = virtual_time_;
                    ready.start_tag = current->start;
                    ready.finish_tag = current->finish;
                    record_path(*current);
                    return ready;
                }
            }
            stop_current(now_us);
            continue;
        }

        const NodeId leaf_id = select_leaf();
        if (leaf_id == kInvalidNode) {
            return Dispatch();
        }

        current_ = leaf_id;
        Node& leaf = require_node(leaf_id);
        const SectorCount limit = grant_limit(leaf);
        if (limit == 0) {
            stop_current(now_us);
            continue;
        }

        Dispatch ready;
        ready.status = DispatchStatus::Ready;
        ready.queue = leaf.id;
        ready.max_sectors = limit;
        ready.pending = leaf.pending;
        ready.remaining_budget = remaining_budget(leaf);
        ready.virtual_time = virtual_time_;
        ready.start_tag = leaf.start;
        ready.finish_tag = leaf.finish;
        record_path(leaf);
        return ready;
    }
}

inline SectorCount Scheduler::consume(NodeId queue, SectorCount sectors,
                                      Microseconds now_us) {
    if (current_ != queue) {
        throw std::logic_error("wf2q: consume called for a queue that is not running");
    }

    Node& leaf = require_queue(queue);
    SectorCount accepted = std::min(sectors, grant_limit(leaf));
    accepted = std::min(accepted, leaf.pending);
    if (accepted == 0) {
        return 0;
    }

    leaf.pending -= accepted;
    leaf.served += accepted;
    leaf.total_served += accepted;
    charge_ancestors(leaf, accepted);

    if (leaf.anticipating) {
        leaf.anticipating = false;
        leaf.idle_deadline_us = 0;
    }

    const bool budget_available = chain_has_budget(leaf);
    if (leaf.pending == 0) {
        if (leaf.queue_class == QueueClass::SyncSequentialRead &&
            budget_available && config_.idle_slice_us > 0) {
            enter_anticipation(leaf, now_us);
            return accepted;
        }
        stop_current(now_us);
        return accepted;
    }

    if (!budget_available) {
        stop_current(now_us);
    }
    return accepted;
}

inline void Scheduler::yield(NodeId queue, Microseconds now_us) {
    if (current_ != queue) {
        throw std::logic_error("wf2q: yield called for a queue that is not running");
    }
    stop_current(now_us);
}

inline void Scheduler::end_service(NodeId queue, Microseconds now_us) {
    yield(queue, now_us);
}

inline bool Scheduler::is_idling(NodeId queue) const {
    const Node* node = find_node(queue);
    return node != nullptr && !node->is_group && node->anticipating;
}

inline NodeInfo Scheduler::info(NodeId id) const {
    const Node& node = require_node(id);
    NodeInfo result;
    result.id = node.id;
    result.parent = node.parent;
    result.name = node.name;
    result.is_group = node.is_group;
    result.queue_class = node.queue_class;
    result.weight = node.weight;
    result.active = node.active;
    result.round_open = node.round_open;
    result.anticipating = node.anticipating;
    result.is_current = current_ == id;
    result.pending = node.pending;
    result.current_budget = node.budget.budget;
    result.served_in_round = node.served;
    result.remaining_budget = remaining_budget(node);
    result.total_served = node.total_served;
    result.rounds = node.rounds;
    result.start_time = node.start;
    result.finish_time = node.finish;
    result.next_start_time = node.next_start;
    result.idle_deadline_us = node.idle_deadline_us;
    return result;
}

inline bool Scheduler::has_work() const {
    if (current_ != kInvalidNode) {
        return true;
    }
    const Node& root = require_node(kRootNode);
    for (const NodeId child_id : root.children) {
        const Node* child = find_node(child_id);
        if (child != nullptr && child->active) {
            return true;
        }
    }
    return false;
}

inline const Fixed128& Scheduler::virtual_time() const noexcept {
    return virtual_time_;
}

inline Fixed128 Scheduler::level_virtual_time(NodeId group) const {
    if (group == kRootNode) {
        return virtual_time_;
    }
    const Node& node = require_node(group);
    if (!node.is_group) {
        throw std::invalid_argument("wf2q: level_virtual_time requires a group");
    }
    return node.level_v;
}

inline const std::vector<NodeId>& Scheduler::last_dispatch_path() const noexcept {
    return last_path_;
}

inline std::size_t Scheduler::node_count() const noexcept {
    std::size_t count = 0;
    for (const std::unique_ptr<Node>& entry : nodes_) {
        if (entry != nullptr && !entry->removed && entry->id != kRootNode) {
            ++count;
        }
    }
    return count;
}

inline const SchedulerConfig& Scheduler::config() const noexcept {
    return config_;
}

inline void Scheduler::record_path(const Node& leaf) {
    last_path_.clear();
    NodeId cursor = leaf.id;
    while (cursor != kRootNode) {
        last_path_.push_back(cursor);
        const Node& entry = require_node(cursor);
        cursor = entry.parent;
    }
    std::reverse(last_path_.begin(), last_path_.end());
}

inline void Scheduler::mark_subtree_removed(NodeId id) {
    Node* node = find_node(id);
    if (node == nullptr) {
        return;
    }
    const std::vector<NodeId> children = node->children;
    for (const NodeId child : children) {
        mark_subtree_removed(child);
    }
    node->removed = true;
    node->active = false;
    node->round_open = false;
    node->anticipating = false;
    node->idle_deadline_us = 0;
    node->children.clear();

    const auto it = index_.find(id);
    if (it != index_.end()) {
        const std::size_t slot = it->second;
        index_.erase(it);
        nodes_[slot].reset();
        free_slots_.push_back(slot);
    }
}

inline bool Scheduler::remove_node(NodeId id, Microseconds now_us) {
    if (id == kRootNode) {
        return false;
    }
    Node* node = find_node(id);
    if (node == nullptr) {
        return false;
    }

    if (current_ != kInvalidNode &&
        (current_ == id || is_ancestor(id, current_))) {
        stop_current(now_us);
    }

    Node* parent = find_node(node->parent);
    if (parent == nullptr) {
        return false;
    }

    const bool was_active = node->active;
    const SectorCount withdrawn_pending = node->pending;
    NodeId cursor = node->parent;
    while (cursor != kRootNode) {
        Node& ancestor = require_node(cursor);
        if (ancestor.pending >= withdrawn_pending) {
            ancestor.pending -= withdrawn_pending;
        } else {
            ancestor.pending = 0;
        }
        cursor = ancestor.parent;
    }

    if (node->round_open) {
        close_round(*node, now_us);
    }

    if (was_active) {
        adjust_ancestor_counts(node->parent, -1, now_us);
    }

    auto& siblings = parent->children;
    siblings.erase(std::remove(siblings.begin(), siblings.end(), id), siblings.end());
    mark_subtree_removed(id);
    return true;
}

inline void Scheduler::set_weight(NodeId id, Weight weight, Microseconds now_us) {
    if (id == kRootNode) {
        throw std::invalid_argument("wf2q: cannot change the root weight");
    }
    if (weight == 0) {
        throw std::invalid_argument("wf2q: weight must be greater than zero");
    }

    Node& node = require_node(id);
    if (current_ != kInvalidNode &&
        (current_ == id || is_ancestor(id, current_))) {
        stop_current(now_us);
    }

    if (node.anticipating) {
        node.anticipating = false;
        node.idle_deadline_us = 0;
        if (node.round_open) {
            close_round(node, now_us);
        }
        if (!node.is_group && node.pending == 0) {
            set_leaf_active(node, false, now_us);
        }
    }

    if (node.round_open) {
        close_round(node, now_us);
    }
    node.weight = weight;
    if (node.active && !node.round_open) {
        begin_round(node, now_us, false);
    } else if (!node.active) {
        node.finish = node.start + Fixed128::from_ratio(node.budget.budget, node.weight);
    }
}

inline void Scheduler::reset() {
    nodes_.clear();
    free_slots_.clear();
    index_.clear();
    next_node_id_ = 1;
    virtual_time_ = Fixed128();
    current_ = kInvalidNode;
    last_path_.clear();

    auto root = std::make_unique<Node>();
    root->id = kRootNode;
    root->parent = kRootNode;
    root->name = "root";
    root->is_group = true;
    root->active = true;
    root->budget.budget = config_.initial_budget;
    nodes_.push_back(std::move(root));
    index_.emplace(kRootNode, 0U);
}

}  // namespace wf2q

#endif  // WF2Q_SCHEDULER_HPP
