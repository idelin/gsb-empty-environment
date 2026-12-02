#pragma once

#include <algorithm>
#include <cstdint>
#include <functional>
#include <limits>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

namespace gsb::timing_wheel {

inline constexpr std::uint64_t kInvalidHandleIndex = UINT64_MAX;

struct TimerHandle {
    std::uint64_t index = kInvalidHandleIndex;
    std::uint64_t generation = 0;

    bool valid() const noexcept {
        return index != kInvalidHandleIndex;
    }

    bool operator==(const TimerHandle& other) const noexcept {
        return index == other.index && generation == other.generation;
    }

    bool operator!=(const TimerHandle& other) const noexcept {
        return !(*this == other);
    }

    bool operator<(const TimerHandle& other) const noexcept {
        if (index != other.index) {
            return index < other.index;
        }
        return generation < other.generation;
    }
};

namespace detail {

using u128 = __uint128_t;

template <typename Time>
Time checked_add(Time left, Time right) {
    static_assert(std::is_integral<Time>::value, "Time must be an integral tick type");
    if constexpr (std::is_signed<Time>::value) {
        if (left < 0 || right < 0) {
            throw std::invalid_argument("timing wheel times must be non-negative");
        }
        if (right > std::numeric_limits<Time>::max() - left) {
            throw std::overflow_error("timing wheel time overflow");
        }
    } else {
        if (right > std::numeric_limits<Time>::max() - left) {
            throw std::overflow_error("timing wheel time overflow");
        }
    }
    return static_cast<Time>(left + right);
}

template <typename F>
std::function<void(TimerHandle)> make_callback(F&& callback) {
    using Decayed = std::decay_t<F>;
    if constexpr (std::is_invocable_v<Decayed, TimerHandle>) {
        return std::function<void(TimerHandle)>(std::forward<F>(callback));
    } else if constexpr (std::is_invocable_v<Decayed>) {
        auto callable = std::forward<F>(callback);
        return std::function<void(TimerHandle)>(
            [callable = std::move(callable)](TimerHandle) mutable { callable(); });
    } else {
        static_assert(std::is_invocable_v<Decayed, TimerHandle> ||
                          std::is_invocable_v<Decayed>,
                      "callback must be callable as void(TimerHandle) or void()");
    }
}

}  // namespace detail

template <typename Time = std::uint64_t>
class TimingWheel {
public:
    using TimeType = Time;
    using Callback = std::function<void(TimerHandle)>;

    enum class NodeState : std::uint8_t {
        Inactive = 0,
        Active = 1,
        Firing = 2,
    };

    struct Slot {
        std::int64_t head = -1;
        std::int64_t tail = -1;
        Time start = 0;
        bool has_start = false;
    };

    struct Level {
        std::vector<Slot> slots;
        std::vector<std::uint64_t> occupied_mask;

        explicit Level(std::size_t slot_count)
            : slots(slot_count), occupied_mask((slot_count + 63U) / 64U, 0) {}
    };

    struct Node {
        Callback callback;
        Time deadline = 0;
        std::uint64_t sequence = 0;
        std::uint64_t generation = 1;
        NodeState state = NodeState::Inactive;
        int level = -1;
        int slot = -1;
        std::int64_t previous = -1;
        std::int64_t next = -1;
    };

    explicit TimingWheel(std::size_t slot_count = 256, std::size_t initial_level_count = 8)
        : slot_count_(slot_count) {
        if (slot_count < 2) {
            throw std::invalid_argument("slot_count must be at least 2");
        }
        if (initial_level_count == 0) {
            throw std::invalid_argument("initial_level_count must be at least 1");
        }

        cascade_incoming_head_.assign(slot_count_, -1);
        cascade_incoming_tail_.assign(slot_count_, -1);

        const detail::u128 max_time = static_cast<detail::u128>(
            std::numeric_limits<Time>::max());

        spans_.reserve(initial_level_count + 1);
        levels_.reserve(initial_level_count + 1);
        spans_.push_back(static_cast<Time>(1));
        levels_.emplace_back(slot_count_);

        for (std::size_t level = 1; level < initial_level_count; ++level) {
            const detail::u128 next_span =
                static_cast<detail::u128>(spans_.back()) * slot_count_;
            if (next_span > max_time) {
                throw std::runtime_error(
                    "configured timing wheel range exceeds the tick type");
            }
            spans_.push_back(static_cast<Time>(next_span));
            levels_.emplace_back(slot_count_);
        }
    }

    TimingWheel(const TimingWheel&) = delete;
    TimingWheel& operator=(const TimingWheel&) = delete;

    Time now() const noexcept {
        return now_;
    }

    std::size_t size() const noexcept {
        return static_cast<std::size_t>(active_count_);
    }

    bool empty() const noexcept {
        return active_count_ == 0;
    }

    std::size_t slot_count() const noexcept {
        return slot_count_;
    }

    std::size_t level_count() const noexcept {
        return levels_.size();
    }

    std::uint64_t active_count() const noexcept {
        return active_count_;
    }

    void reserve_nodes(std::size_t count) {
        nodes_.reserve(count);
        free_nodes_.reserve(count);
    }

    template <typename CallbackF>
    TimerHandle schedule_after(Time delay, CallbackF&& callback) {
        if constexpr (std::is_signed<Time>::value) {
            if (delay < 0) {
                throw std::invalid_argument("delay must be non-negative");
            }
        }
        const Time deadline = detail::checked_add(now_, delay);
        return insert_at(deadline, detail::make_callback(std::forward<CallbackF>(callback)));
    }

    template <typename CallbackF>
    TimerHandle schedule_at(Time deadline, CallbackF&& callback) {
        if constexpr (std::is_signed<Time>::value) {
            if (deadline < 0) {
                throw std::invalid_argument("deadline must be non-negative");
            }
        }
        if (deadline < now_) {
            throw std::invalid_argument("deadline is before the current wheel time");
        }
        return insert_at(deadline, detail::make_callback(std::forward<CallbackF>(callback)));
    }

    bool cancel(TimerHandle handle) {
        Node* node = node_for(handle);
        if (node == nullptr || node->generation != handle.generation) {
            return false;
        }

        if (node->state == NodeState::Active) {
            remove_from_slot(*node);
            node->state = NodeState::Inactive;
            node->callback = {};
            --active_count_;
            free_nodes_.push_back(handle.index);
            return true;
        }

        if (node->state == NodeState::Firing) {
            node->state = NodeState::Inactive;
            return true;
        }

        return false;
    }

    bool reschedule_after(TimerHandle handle, Time delay) {
        if constexpr (std::is_signed<Time>::value) {
            if (delay < 0) {
                throw std::invalid_argument("delay must be non-negative");
            }
        }
        return reschedule_at_impl(
            handle, detail::checked_add(now_, delay), nullptr);
    }

    template <typename CallbackF>
    bool reschedule_after(TimerHandle handle, Time delay, CallbackF&& callback) {
        if constexpr (std::is_signed<Time>::value) {
            if (delay < 0) {
                throw std::invalid_argument("delay must be non-negative");
            }
        }
        Callback replacement = detail::make_callback(std::forward<CallbackF>(callback));
        return reschedule_at_impl(
            handle, detail::checked_add(now_, delay), &replacement);
    }

    bool reschedule_at(TimerHandle handle, Time deadline) {
        if constexpr (std::is_signed<Time>::value) {
            if (deadline < 0) {
                throw std::invalid_argument("deadline must be non-negative");
            }
        }
        if (deadline < now_) {
            throw std::invalid_argument("deadline is before the current wheel time");
        }
        return reschedule_at_impl(handle, deadline, nullptr);
    }

    template <typename CallbackF>
    bool reschedule_at(TimerHandle handle, Time deadline, CallbackF&& callback) {
        if constexpr (std::is_signed<Time>::value) {
            if (deadline < 0) {
                throw std::invalid_argument("deadline must be non-negative");
            }
        }
        if (deadline < now_) {
            throw std::invalid_argument("deadline is before the current wheel time");
        }
        Callback replacement = detail::make_callback(std::forward<CallbackF>(callback));
        return reschedule_at_impl(handle, deadline, &replacement);
    }

    void advance_by(Time delta) {
        if constexpr (std::is_signed<Time>::value) {
            if (delta < 0) {
                throw std::invalid_argument("clock cannot move backward");
            }
        }
        advance_to(detail::checked_add(now_, delta));
    }

    void step() {
        advance_by(static_cast<Time>(1));
    }

    void tick() {
        step();
    }

    void advance(Time delta) {
        advance_by(delta);
    }

    void advance_to(Time target) {
        if constexpr (std::is_signed<Time>::value) {
            if (target < 0) {
                throw std::invalid_argument("target time must be non-negative");
            }
        }
        if (target < now_) {
            throw std::invalid_argument("clock cannot move backward");
        }

        process_due_at(now_);

        while (now_ < target) {
            Time best_time = 0;
            bool found = false;

            for (std::size_t level = 0; level < levels_.size(); ++level) {
                const std::size_t slot = first_occupied_after(level, now_);
                if (slot == kNoSlot) {
                    continue;
                }
                const Slot& candidate = levels_[level].slots[slot];
                if (!candidate.has_start || candidate.head == -1) {
                    continue;
                }
                if (!found || candidate.start < best_time) {
                    best_time = candidate.start;
                    found = true;
                }
            }

            if (!found || best_time > target) {
                break;
            }

            now_ = best_time;
            process_due_at(best_time);
        }

        now_ = target;
    }

    std::string diagnose() const {
        std::string error;
        std::uint64_t reachable = 0;

        for (std::size_t level = 0; level < levels_.size(); ++level) {
            const Level& wheel_level = levels_[level];
            for (std::size_t slot_index = 0; slot_index < slot_count_; ++slot_index) {
                const Slot& slot = wheel_level.slots[slot_index];
                const bool mask_bit =
                    (wheel_level.occupied_mask[slot_index / 64] >> (slot_index % 64)) & 1ULL;
                if ((slot.head == -1) != (!mask_bit)) {
                    return "mask/list mismatch at level " + std::to_string(level) +
                           " slot " + std::to_string(slot_index);
                }
                if (slot.head == -1) {
                    if (slot.has_start || slot.tail != -1) {
                        return "empty slot metadata mismatch";
                    }
                    continue;
                }
                if (!slot.has_start) {
                    return "non-empty slot without start";
                }

                std::int64_t current = slot.head;
                std::int64_t previous = -1;
                std::uint64_t last_sequence = 0;
                while (current != -1) {
                    if (static_cast<std::uint64_t>(current) >= nodes_.size()) {
                        return "dangling list index";
                    }
                    const Node& node = nodes_[static_cast<std::size_t>(current)];
                    if (node.state != NodeState::Active) {
                        return "non-active node in wheel list";
                    }
                    if (node.previous != previous) {
                        return "broken previous link";
                    }
                    if (node.sequence < last_sequence) {
                        return "slot list is not sequence ordered";
                    }
                    last_sequence = node.sequence;
                    if (static_cast<int>(level) != node.level ||
                        static_cast<int>(slot_index) != node.slot) {
                        return "node location mismatch";
                    }
                    if (bucket_start(level, node.deadline) != slot.start) {
                        return "slot start/deadline bucket mismatch";
                    }
                    if (slot_index_for(level, node.deadline) != slot_index) {
                        return "slot index mapping mismatch";
                    }
                    ++reachable;
                    previous = current;
                    current = node.next;
                }
                if (slot.tail != previous) {
                    return "broken tail link";
                }
            }
        }

        if (reachable != active_count_) {
            return "active count mismatch: reachable=" + std::to_string(reachable) +
                   " count=" + std::to_string(active_count_);
        }
        return error;
    }

private:
    static constexpr std::size_t kNoSlot = static_cast<std::size_t>(-1);

    TimerHandle make_handle(std::uint64_t id, const Node& node) const {
        return TimerHandle{id, node.generation};
    }

    Node* node_for(const TimerHandle& handle) {
        if (!handle.valid() || handle.index >= nodes_.size()) {
            return nullptr;
        }
        return &nodes_[static_cast<std::size_t>(handle.index)];
    }

    std::uint64_t allocate_node() {
        if (!free_nodes_.empty()) {
            const std::uint64_t id = free_nodes_.back();
            free_nodes_.pop_back();
            Node& node = nodes_[static_cast<std::size_t>(id)];
            const std::uint64_t next_generation = node.generation + 1;
            node = Node{};
            node.generation = next_generation;
            return id;
        }
        nodes_.emplace_back();
        nodes_.back().generation = 1;
        return static_cast<std::uint64_t>(nodes_.size() - 1);
    }

    TimerHandle insert_at(Time deadline, Callback callback) {
        const std::uint64_t id = allocate_node();
        Node& node = nodes_[static_cast<std::size_t>(id)];
        node.callback = std::move(callback);
        node.deadline = deadline;
        node.sequence = next_sequence_++;
        node.state = NodeState::Active;

        const Time delay = deadline - now_;
        const std::size_t level = choose_level(delay == 0 ? static_cast<Time>(1) : delay);
        // A deadline equal to the current clock belongs to the current leaf tick.
        const std::size_t target_level = (deadline == now_) ? 0 : level;
        const std::size_t slot = slot_index_for(target_level, deadline);

        node.level = static_cast<int>(target_level);
        node.slot = static_cast<int>(slot);

        Slot& wheel_slot = levels_[target_level].slots[slot];
        const bool was_empty = wheel_slot.head == -1;
        link_back(wheel_slot, id);
        if (was_empty) {
            wheel_slot.start = bucket_start(target_level, deadline);
            wheel_slot.has_start = true;
            set_occupied(target_level, slot);
        }

        ++active_count_;
        return make_handle(id, node);
    }

    bool reschedule_at_impl(TimerHandle handle, Time deadline, Callback* replacement) {
        Node* node = node_for(handle);
        if (node == nullptr || node->generation != handle.generation) {
            return false;
        }

        const bool was_firing = node->state == NodeState::Firing;
        if (node->state == NodeState::Active) {
            remove_from_slot(*node);
            --active_count_;
        } else if (!was_firing) {
            return false;
        }

        if (replacement != nullptr) {
            node->callback = std::move(*replacement);
        }

        node->deadline = deadline;
        node->sequence = next_sequence_++;
        node->state = NodeState::Active;

        const Time delay = deadline - now_;
        const std::size_t target_level =
            (deadline == now_) ? 0 : choose_level(delay);
        const std::size_t slot = slot_index_for(target_level, deadline);
        node->level = static_cast<int>(target_level);
        node->slot = static_cast<int>(slot);

        Slot& wheel_slot = levels_[target_level].slots[slot];
        const bool was_empty = wheel_slot.head == -1;
        link_back(wheel_slot, handle.index);
        if (was_empty) {
            wheel_slot.start = bucket_start(target_level, deadline);
            wheel_slot.has_start = true;
            set_occupied(target_level, slot);
        }

        ++active_count_;
        return true;
    }

    std::size_t choose_level(Time delay) {
        if (delay == 0) {
            return 0;
        }

        const detail::u128 max_time = static_cast<detail::u128>(
            std::numeric_limits<Time>::max());

        while (true) {
            for (std::size_t level = 0; level + 1 < spans_.size(); ++level) {
                if (static_cast<detail::u128>(delay) <
                    static_cast<detail::u128>(spans_[level + 1])) {
                    return level;
                }
            }

            const detail::u128 next_span =
                static_cast<detail::u128>(spans_.back()) * slot_count_;
            if (static_cast<detail::u128>(delay) < next_span) {
                return levels_.size() - 1;
            }
            if (next_span > max_time) {
                throw std::overflow_error("timing wheel range overflow");
            }

            spans_.push_back(static_cast<Time>(next_span));
            levels_.emplace_back(slot_count_);
        }
    }

    Time bucket_start(std::size_t level, Time deadline) const {
        return (deadline / spans_[level]) * spans_[level];
    }

    std::size_t slot_index_for(std::size_t level, Time deadline) const {
        const detail::u128 quotient =
            static_cast<detail::u128>(deadline) /
            static_cast<detail::u128>(spans_[level]);
        return static_cast<std::size_t>(quotient % static_cast<detail::u128>(slot_count_));
    }

    void set_occupied(std::size_t level, std::size_t slot) {
        Level& wheel_level = levels_[level];
        wheel_level.occupied_mask[slot / 64] |= 1ULL << (slot % 64);
    }

    void clear_occupied(std::size_t level, std::size_t slot) {
        Level& wheel_level = levels_[level];
        wheel_level.occupied_mask[slot / 64] &= ~(1ULL << (slot % 64));
    }

    void link_back(Slot& slot, std::uint64_t id) {
        Node& node = nodes_[static_cast<std::size_t>(id)];
        node.previous = static_cast<std::int64_t>(slot.tail);
        node.next = -1;
        if (slot.tail != -1) {
            nodes_[static_cast<std::size_t>(slot.tail)].next =
                static_cast<std::int64_t>(id);
        } else {
            slot.head = static_cast<std::int64_t>(id);
        }
        slot.tail = static_cast<std::int64_t>(id);
    }

    void remove_from_slot(Node& node) {
        Slot& slot = levels_[static_cast<std::size_t>(node.level)].slots[
            static_cast<std::size_t>(node.slot)];

        if (node.previous != -1) {
            nodes_[static_cast<std::size_t>(node.previous)].next = node.next;
        } else {
            slot.head = node.next;
        }

        if (node.next != -1) {
            nodes_[static_cast<std::size_t>(node.next)].previous = node.previous;
        } else {
            slot.tail = node.previous;
        }

        node.previous = -1;
        node.next = -1;

        if (slot.head == -1) {
            slot.tail = -1;
            slot.has_start = false;
            slot.start = 0;
            clear_occupied(static_cast<std::size_t>(node.level),
                           static_cast<std::size_t>(node.slot));
        }
    }

    static std::size_t first_set_in_range(const std::vector<std::uint64_t>& mask,
                                          std::size_t begin,
                                          std::size_t end) {
        if (begin >= end || mask.empty()) {
            return kNoSlot;
        }

        const std::size_t first_word = begin / 64;
        const std::size_t last_word = (end - 1) / 64;
        const unsigned first_bit = static_cast<unsigned>(begin % 64);
        const unsigned last_end_bit = static_cast<unsigned>(end % 64);

        for (std::size_t word_index = first_word; word_index <= last_word; ++word_index) {
            std::uint64_t word = mask[word_index];
            if (word_index == first_word && first_bit != 0) {
                word &= (~0ULL << first_bit);
            }
            if (word_index == last_word && last_end_bit != 0) {
                word &= (1ULL << last_end_bit) - 1ULL;
            }
            if (word != 0) {
                const unsigned bit = static_cast<unsigned>(__builtin_ctzll(word));
                const std::size_t index = word_index * 64 + bit;
                if (index < end) {
                    return index;
                }
            }
        }
        return kNoSlot;
    }

    std::size_t first_occupied_after(std::size_t level, Time current_time) const {
        const detail::u128 next_block =
            static_cast<detail::u128>(current_time / spans_[level]) + 1;
        const std::size_t start = static_cast<std::size_t>(
            next_block % static_cast<detail::u128>(slot_count_));
        const Level& wheel_level = levels_[level];

        std::size_t result = first_set_in_range(
            wheel_level.occupied_mask, start, slot_count_);
        if (result != kNoSlot) {
            return result;
        }
        return first_set_in_range(wheel_level.occupied_mask, 0, start);
    }

    void process_due_at(Time time) {
        for (std::size_t level = levels_.size(); level-- > 0;) {
            if ((time % spans_[level]) != 0) {
                continue;
            }
            const std::size_t slot = slot_index_for(level, time);
            Slot& wheel_slot = levels_[level].slots[slot];
            if (!wheel_slot.has_start || wheel_slot.head == -1 ||
                wheel_slot.start != time) {
                continue;
            }

            if (level == 0) {
                dispatch_leaf(level, slot);
            } else {
                cascade_level(level, slot);
            }
        }
    }

    void dispatch_leaf(std::size_t level, std::size_t slot) {
        Slot& wheel_slot = levels_[level].slots[slot];

        while (wheel_slot.head != -1) {
            const std::uint64_t id = static_cast<std::uint64_t>(wheel_slot.head);
            const std::int64_t next_id = nodes_[static_cast<std::size_t>(id)].next;
            wheel_slot.head = next_id;
            if (next_id != -1) {
                nodes_[static_cast<std::size_t>(next_id)].previous = -1;
            } else {
                wheel_slot.tail = -1;
            }

            Node& node = nodes_[static_cast<std::size_t>(id)];
            if (node.state != NodeState::Active) {
                continue;
            }

            node.state = NodeState::Firing;
            --active_count_;

            const TimerHandle handle{id, node.generation};
            Callback executing_callback = std::move(node.callback);
            executing_callback(handle);

            Node& completed = nodes_[static_cast<std::size_t>(id)];
            if (completed.state == NodeState::Active) {
                if (!completed.callback) {
                    completed.callback = std::move(executing_callback);
                }
            } else {
                completed.state = NodeState::Inactive;
                completed.callback = {};
                free_nodes_.push_back(id);
            }
        }

        if (wheel_slot.head == -1) {
            wheel_slot.tail = -1;
            wheel_slot.has_start = false;
            wheel_slot.start = 0;
            clear_occupied(level, slot);
        }
    }

    void cascade_level(std::size_t level, std::size_t slot) {
        Slot& source = levels_[level].slots[slot];
        std::int64_t source_head = source.head;
        source.head = -1;
        source.tail = -1;
        source.has_start = false;
        source.start = 0;
        clear_occupied(level, slot);

        std::fill(cascade_incoming_head_.begin(), cascade_incoming_head_.end(), -1);
        std::fill(cascade_incoming_tail_.begin(), cascade_incoming_tail_.end(), -1);
        std::vector<std::int64_t>& incoming_head = cascade_incoming_head_;
        std::vector<std::int64_t>& incoming_tail = cascade_incoming_tail_;

        std::int64_t current_id = source_head;
        while (current_id != -1) {
            const std::uint64_t id = static_cast<std::uint64_t>(current_id);
            Node& node = nodes_[static_cast<std::size_t>(id)];
            const std::int64_t next_id = node.next;

            const std::size_t destination_slot = slot_index_for(level - 1, node.deadline);
            node.level = static_cast<int>(level - 1);
            node.slot = static_cast<int>(destination_slot);

            append_raw(incoming_head[destination_slot],
                       incoming_tail[destination_slot], id);
            current_id = next_id;
        }

        for (std::size_t destination_slot = 0; destination_slot < slot_count_;
             ++destination_slot) {
            if (incoming_head[destination_slot] == -1) {
                continue;
            }

            Level& destination_level = levels_[level - 1];
            Slot& destination = destination_level.slots[destination_slot];
            const Time destination_start = bucket_start(
                level - 1,
                nodes_[static_cast<std::size_t>(incoming_head[destination_slot])].deadline);

            if (destination.head == -1) {
                destination.head = incoming_head[destination_slot];
                destination.tail = incoming_tail[destination_slot];
                destination.start = destination_start;
                destination.has_start = true;
                set_occupied(level - 1, destination_slot);
            } else {
                if (destination.start != destination_start) {
                    throw std::runtime_error("timing wheel bucket epoch mismatch");
                }
                merge_sorted(destination,
                             incoming_head[destination_slot],
                             incoming_tail[destination_slot]);
                set_occupied(level - 1, destination_slot);
            }
        }
    }

    void append_raw(std::int64_t& head, std::int64_t& tail, std::uint64_t id) {
        Node& node = nodes_[static_cast<std::size_t>(id)];
        node.previous = tail;
        node.next = -1;
        if (tail != -1) {
            nodes_[static_cast<std::size_t>(tail)].next = static_cast<std::int64_t>(id);
        } else {
            head = static_cast<std::int64_t>(id);
        }
        tail = static_cast<std::int64_t>(id);
    }

    void merge_sorted(Slot& destination,
                      std::int64_t incoming_head,
                      std::int64_t incoming_tail) {
        (void)incoming_tail;
        std::int64_t existing = destination.head;
        std::int64_t incoming = incoming_head;
        std::int64_t merged_head = -1;
        std::int64_t merged_tail = -1;

        auto append_merged = [&](std::int64_t id) {
            Node& node = nodes_[static_cast<std::size_t>(id)];
            node.previous = merged_tail;
            node.next = -1;
            if (merged_tail != -1) {
                nodes_[static_cast<std::size_t>(merged_tail)].next = id;
            } else {
                merged_head = id;
            }
            merged_tail = id;
        };

        while (existing != -1 && incoming != -1) {
            const Node& existing_node = nodes_[static_cast<std::size_t>(existing)];
            const Node& incoming_node = nodes_[static_cast<std::size_t>(incoming)];
            if (existing_node.sequence < incoming_node.sequence) {
                const std::int64_t next_existing = existing_node.next;
                append_merged(existing);
                existing = next_existing;
            } else {
                const std::int64_t next_incoming = incoming_node.next;
                append_merged(incoming);
                incoming = next_incoming;
            }
        }

        while (existing != -1) {
            const std::int64_t next_existing =
                nodes_[static_cast<std::size_t>(existing)].next;
            append_merged(existing);
            existing = next_existing;
        }
        while (incoming != -1) {
            const std::int64_t next_incoming =
                nodes_[static_cast<std::size_t>(incoming)].next;
            append_merged(incoming);
            incoming = next_incoming;
        }

        destination.head = merged_head;
        destination.tail = merged_tail;
    }

    std::size_t slot_count_;
    Time now_ = 0;
    std::uint64_t next_sequence_ = 1;
    std::uint64_t active_count_ = 0;

    std::vector<Time> spans_;
    std::vector<Level> levels_;
    std::vector<Node> nodes_;
    std::vector<std::uint64_t> free_nodes_;
    std::vector<std::int64_t> cascade_incoming_head_;
    std::vector<std::int64_t> cascade_incoming_tail_;
};

using DefaultTimingWheel = TimingWheel<std::uint64_t>;

}  // namespace gsb::timing_wheel
