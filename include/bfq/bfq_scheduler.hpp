#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace bfq {

using QueueId = std::uint64_t;
using SectorCount = std::uint64_t;
using Weight = std::uint64_t;
using TimestampUs = std::int64_t;
using VirtualTime = long double;

struct SchedulerConfig {
    SectorCount default_budget = 64;
    SectorCount min_budget = 8;
    SectorCount max_budget = 512;
    SectorCount budget_increase_step = 32;
    SectorCount budget_decrease_step = 16;
    bool adaptive_budget = true;

    Weight weight_raise_coefficient = 4;
    TimestampUs weight_raise_duration_us = 100000;
    TimestampUs low_frequency_gap_us = 200000;

    TimestampUs think_time_threshold_us = 20000;
    TimestampUs idling_slice_us = 4000;
    bool enable_idling = true;
    bool high_speed_no_queueing_penalty = false;

    TimestampUs budget_timeout_us = 8000;
};

struct QueueConfig {
    std::string name;
    Weight weight = 100;
    SectorCount budget = 0;
    bool interactive = true;
    bool synchronous = false;
    bool sequential = false;
    TimestampUs think_time_us = 0;
};

struct IoRequest {
    SectorCount sectors = 0;
    bool synchronous = false;
    bool sequential = false;
    bool read = true;
};

enum class DecisionKind {
    none,
    service,
    idle
};

struct Decision {
    DecisionKind kind = DecisionKind::none;
    QueueId queue = 0;
    TimestampUs until_us = 0;

    explicit operator bool() const noexcept
    {
        return kind == DecisionKind::service;
    }
};

struct QueueSnapshot {
    QueueId id = 0;
    std::string name;
    Weight weight = 0;
    Weight effective_weight = 0;
    SectorCount budget = 0;
    SectorCount remaining_budget = 0;
    SectorCount actual_served_this_round = 0;
    SectorCount last_round_actual_sectors = 0;
    SectorCount pending_sectors = 0;
    std::size_t queued_requests = 0;
    SectorCount total_served_sectors = 0;
    std::uint64_t completed_rounds = 0;
    VirtualTime start = 0;
    VirtualTime finish = 0;
    VirtualTime last_settled_start = 0;
    VirtualTime last_settled_finish = 0;
    bool backlogged = false;
    bool selected = false;
    bool weight_raised = false;
    TimestampUs weight_raise_until_us = 0;
    TimestampUs predicted_think_time_us = 0;
    bool synchronous = false;
    bool sequential = false;
};

struct SchedulerStats {
    std::uint64_t service_decisions = 0;
    std::uint64_t sectors_served = 0;
    std::uint64_t rounds_closed = 0;
    std::uint64_t budget_timeouts = 0;
    std::uint64_t weight_raise_activations = 0;
    std::uint64_t idle_entries = 0;
    std::uint64_t idle_hits = 0;
};

class BfqScheduler {
public:
    explicit BfqScheduler(SchedulerConfig config = {})
        : config_(sanitize_config(config))
    {
    }

    const SchedulerConfig& config() const noexcept
    {
        return config_;
    }

    void set_config(const SchedulerConfig& config)
    {
        config_ = sanitize_config(config);
        for (QueueState& queue : queues_)
            clamp_budget(queue);
    }

    QueueId add_queue(const QueueConfig& config = {})
    {
        QueueState queue;
        queue.id = next_id_++;
        if (next_id_ == 0)
            throw std::overflow_error("bfq queue id space exhausted");
        queue.name = config.name;
        queue.weight = std::max<Weight>(1, config.weight);
        queue.budget = config.budget == 0
            ? config_.default_budget
            : std::clamp(config.budget, config_.min_budget, config_.max_budget);
        queue.effective_weight = queue.weight;
        queue.interactive = config.interactive;
        queue.synchronous = config.synchronous;
        queue.sequential = config.sequential;
        queue.predicted_think_time_us = std::max<TimestampUs>(0, config.think_time_us);
        queues_.push_back(std::move(queue));
        return queues_.back().id;
    }

    bool remove_queue(QueueId id)
    {
        const auto iterator = find_queue(id);
        if (iterator == queues_.end())
            return false;
        if (idle_queue_ == id)
            cancel_idle();
        if (in_service_ == id)
            in_service_ = 0;
        queues_.erase(iterator);
        return true;
    }

    bool has_queue(QueueId id) const
    {
        return find_queue(id) != queues_.end();
    }

    std::size_t queue_count() const noexcept
    {
        return queues_.size();
    }

    bool enqueue(QueueId id, SectorCount sectors, TimestampUs now_us)
    {
        const auto iterator = find_queue(id);
        if (iterator == queues_.end() || sectors == 0)
            return false;
        IoRequest request;
        request.sectors = sectors;
        request.synchronous = iterator->synchronous;
        request.sequential = iterator->sequential;
        request.read = true;
        return enqueue_request(*iterator, request, now_us);
    }

    bool enqueue(QueueId id, const IoRequest& request, TimestampUs now_us)
    {
        const auto iterator = find_queue(id);
        if (iterator == queues_.end() || request.sectors == 0)
            return false;
        return enqueue_request(*iterator, request, now_us);
    }

    Decision next(TimestampUs now_us)
    {
        expire_weight_raises(now_us);
        expire_in_service_budget(now_us);

        if (idle_queue_ != 0) {
            if (now_us >= idle_until_us_) {
                cancel_idle();
            } else {
                Decision decision;
                decision.kind = DecisionKind::idle;
                decision.queue = idle_queue_;
                decision.until_us = idle_until_us_;
                return decision;
            }
        }

        const auto selected = select_queue();
        if (selected == queues_.end()) {
            in_service_ = 0;
            return {};
        }

        QueueState& queue = *selected;
        if (in_service_ != queue.id) {
            in_service_ = queue.id;
            service_started_us_ = now_us;
        }
        queue.selected = true;
        for (QueueState& other : queues_) {
            if (other.id != queue.id)
                other.selected = false;
        }

        ++stats_.service_decisions;
        Decision decision;
        decision.kind = DecisionKind::service;
        decision.queue = queue.id;
        decision.until_us = 0;
        return decision;
    }

    std::optional<QueueId> pick_next(TimestampUs now_us)
    {
        const Decision decision = next(now_us);
        if (decision.kind != DecisionKind::service)
            return std::nullopt;
        return decision.queue;
    }

    SectorCount charge(QueueId id, SectorCount requested_sectors, TimestampUs now_us)
    {
        const auto iterator = find_queue(id);
        if (iterator == queues_.end() || requested_sectors == 0)
            return 0;

        expire_weight_raises(now_us);
        QueueState& queue = *iterator;
        if (!queue.active) {
            if (queue.requests.empty())
                return 0;
            activate_round(queue, now_us);
        }

        const SectorCount amount = std::min(
            requested_sectors, std::min(queue.pending_sectors, queue.remaining_budget));
        if (amount == 0)
            return 0;

        const VirtualTime total_weight = backlogged_weight();
        const Weight charging_weight = queue.effective_weight;

        SectorCount left = amount;
        while (left != 0 && !queue.requests.empty()) {
            IoRequest& request = queue.requests.front();
            const SectorCount consumed = std::min(left, request.sectors);
            request.sectors -= consumed;
            left -= consumed;
            queue.pending_sectors -= consumed;
            if (request.sectors == 0) {
                queue.last_completed_synchronous = request.synchronous;
                queue.last_completed_sequential = request.sequential;
                queue.last_completed_read = request.read;
                queue.requests.pop_front();
            }
        }

        queue.remaining_budget -= amount;
        queue.actual_served_this_round += amount;
        queue.total_served_sectors += amount;
        queue.served_cost += ratio(amount, charging_weight);
        stats_.sectors_served += amount;

        if (total_weight > 0)
            virtual_time_ += ratio(static_cast<VirtualTime>(amount), total_weight);

        if (queue.remaining_budget == 0 || queue.pending_sectors == 0) {
            close_round(queue, now_us);
        } else {
            queue.finish = queue.start + queue.served_cost
                + ratio(queue.remaining_budget, queue.effective_weight);
        }

        return amount;
    }

    SectorCount charge(QueueId id, const IoRequest& request, TimestampUs now_us)
    {
        const auto iterator = find_queue(id);
        if (iterator == queues_.end() || request.sectors == 0)
            return 0;
        if (!enqueue_request(*iterator, request, now_us))
            return 0;
        return charge(id, request.sectors, now_us);
    }

    bool budget_timeout(QueueId id, TimestampUs now_us)
    {
        const auto iterator = find_queue(id);
        if (iterator == queues_.end() || !iterator->active)
            return false;
        expire_weight_raises(now_us);
        close_round(*iterator, now_us);
        ++stats_.budget_timeouts;
        if (in_service_ == id)
            in_service_ = 0;
        return true;
    }

    bool expire_budget(QueueId id, TimestampUs now_us)
    {
        return budget_timeout(id, now_us);
    }

    void raise_weight(
        QueueId id,
        TimestampUs now_us,
        TimestampUs duration_us = 0)
    {
        const auto iterator = find_queue(id);
        if (iterator == queues_.end())
            return;
        const TimestampUs duration = duration_us > 0
            ? duration_us
            : config_.weight_raise_duration_us;
        if (config_.weight_raise_coefficient <= 1 || duration <= 0)
            return;
        raise_queue_weight(*iterator, now_us, duration);
    }

    void expire_weight_raises(TimestampUs now_us)
    {
        for (QueueState& queue : queues_) {
            if (!queue.weight_raised || now_us < queue.weight_raise_until_us)
                continue;
            queue.weight_raised = false;
            queue.effective_weight = queue.weight;
            if (queue.active) {
                queue.finish = queue.start + queue.served_cost
                    + ratio(queue.remaining_budget, queue.effective_weight);
            }
        }
    }

    void cancel_idle()
    {
        idle_queue_ = 0;
        idle_until_us_ = 0;
    }

    bool idling() const noexcept
    {
        return idle_queue_ != 0;
    }

    QueueId idle_queue() const noexcept
    {
        return idle_queue_;
    }

    TimestampUs idle_until_us() const noexcept
    {
        return idle_until_us_;
    }

    VirtualTime virtual_time() const noexcept
    {
        return virtual_time_;
    }

    const SchedulerStats& stats() const noexcept
    {
        return stats_;
    }

    std::optional<QueueSnapshot> snapshot(QueueId id) const
    {
        const auto iterator = find_queue(id);
        if (iterator == queues_.end())
            return std::nullopt;
        const QueueState& queue = *iterator;
        QueueSnapshot result;
        result.id = queue.id;
        result.name = queue.name;
        result.weight = queue.weight;
        result.effective_weight = queue.effective_weight;
        result.budget = queue.budget;
        result.remaining_budget = queue.remaining_budget;
        result.actual_served_this_round = queue.actual_served_this_round;
        result.last_round_actual_sectors = queue.last_round_actual_sectors;
        result.pending_sectors = queue.pending_sectors;
        result.queued_requests = queue.requests.size();
        result.total_served_sectors = queue.total_served_sectors;
        result.completed_rounds = queue.completed_rounds;
        result.start = queue.start;
        result.finish = queue.finish;
        result.last_settled_start = queue.last_settled_start;
        result.last_settled_finish = queue.last_settled_finish;
        result.backlogged = queue.active;
        result.selected = queue.selected;
        result.weight_raised = queue.weight_raised;
        result.weight_raise_until_us = queue.weight_raise_until_us;
        result.predicted_think_time_us = queue.predicted_think_time_us;
        result.synchronous = queue.synchronous;
        result.sequential = queue.sequential;
        return result;
    }

private:
    struct QueueState {
        QueueId id = 0;
        std::string name;
        Weight weight = 1;
        Weight effective_weight = 1;
        SectorCount budget = 0;
        SectorCount remaining_budget = 0;
        SectorCount actual_served_this_round = 0;
        SectorCount last_round_actual_sectors = 0;
        SectorCount pending_sectors = 0;
        SectorCount total_served_sectors = 0;
        std::uint64_t completed_rounds = 0;
        VirtualTime start = 0;
        VirtualTime finish = 0;
        VirtualTime last_settled_start = 0;
        VirtualTime last_settled_finish = 0;
        VirtualTime served_cost = 0;
        std::deque<IoRequest> requests;
        bool active = false;
        bool selected = false;
        bool interactive = true;
        bool synchronous = false;
        bool sequential = false;
        bool weight_raised = false;
        TimestampUs weight_raise_until_us = 0;
        TimestampUs predicted_think_time_us = 0;
        TimestampUs last_arrival_us = 0;
        TimestampUs last_completion_us = 0;
        bool seen_arrival = false;
        bool has_completion = false;
        bool last_completed_synchronous = false;
        bool last_completed_sequential = false;
        bool last_completed_read = false;
        TimestampUs round_started_us = 0;
    };

    static SchedulerConfig sanitize_config(SchedulerConfig config)
    {
        config.min_budget = std::max<SectorCount>(1, config.min_budget);
        config.max_budget = std::max(config.max_budget, config.min_budget);
        config.default_budget = std::clamp(
            config.default_budget, config.min_budget, config.max_budget);
        config.weight_raise_coefficient =
            std::max<Weight>(1, config.weight_raise_coefficient);
        config.weight_raise_duration_us =
            std::max<TimestampUs>(0, config.weight_raise_duration_us);
        config.low_frequency_gap_us =
            std::max<TimestampUs>(0, config.low_frequency_gap_us);
        config.think_time_threshold_us =
            std::max<TimestampUs>(0, config.think_time_threshold_us);
        config.idling_slice_us = std::max<TimestampUs>(0, config.idling_slice_us);
        config.budget_timeout_us = std::max<TimestampUs>(0, config.budget_timeout_us);
        return config;
    }

    static VirtualTime ratio(std::uint64_t numerator, std::uint64_t denominator)
    {
        if (denominator == 0)
            return 0;
        return static_cast<VirtualTime>(numerator)
            / static_cast<VirtualTime>(denominator);
    }

    static VirtualTime ratio(VirtualTime numerator, VirtualTime denominator)
    {
        if (denominator == 0)
            return 0;
        return numerator / denominator;
    }

    static TimestampUs add_time(TimestampUs base, TimestampUs delta)
    {
        if (delta <= 0)
            return base;
        const TimestampUs maximum = std::numeric_limits<TimestampUs>::max();
        if (base > maximum - delta)
            return maximum;
        return base + delta;
    }

    static TimestampUs elapsed_since(TimestampUs now_us, TimestampUs then_us)
    {
        if (now_us <= then_us)
            return 0;
        return now_us - then_us;
    }

    std::vector<QueueState>::iterator find_queue(QueueId id)
    {
        return std::find_if(
            queues_.begin(), queues_.end(),
            [id](const QueueState& queue) { return queue.id == id; });
    }

    std::vector<QueueState>::const_iterator find_queue(QueueId id) const
    {
        return std::find_if(
            queues_.begin(), queues_.end(),
            [id](const QueueState& queue) { return queue.id == id; });
    }

    void clamp_budget(QueueState& queue)
    {
        queue.budget = std::clamp(
            queue.budget == 0 ? config_.default_budget : queue.budget,
            config_.min_budget,
            config_.max_budget);
        if (queue.active) {
            queue.remaining_budget = std::min(queue.remaining_budget, queue.budget);
            if (queue.remaining_budget == 0)
                close_round(queue, queue.round_started_us);
            else
                queue.finish = queue.start + queue.served_cost
                    + ratio(queue.remaining_budget, queue.effective_weight);
        }
    }

    Weight raised_weight(const QueueState& queue) const
    {
        const Weight coefficient = config_.weight_raise_coefficient;
        const Weight maximum = std::numeric_limits<Weight>::max();
        if (queue.weight > maximum / coefficient)
            return maximum;
        return queue.weight * coefficient;
    }

    bool is_low_frequency_arrival(const QueueState& queue, TimestampUs now_us) const
    {
        if (!queue.seen_arrival)
            return true;
        const TimestampUs gap = config_.low_frequency_gap_us;
        if (queue.requests.empty() && queue.has_completion) {
            return elapsed_since(now_us, queue.last_completion_us) >= gap;
        }
        return elapsed_since(now_us, queue.last_arrival_us) >= gap;
    }

    void update_think_time(QueueState& queue, TimestampUs now_us, bool was_empty)
    {
        if (!was_empty || !queue.has_completion)
            return;
        const TimestampUs sample = elapsed_since(now_us, queue.last_completion_us);
        const TimestampUs old = queue.predicted_think_time_us;
        queue.predicted_think_time_us = (old * 7 + sample) / 8;
    }

    bool enqueue_request(
        QueueState& queue,
        const IoRequest& request,
        TimestampUs now_us)
    {
        if (request.sectors == 0)
            return false;
        if (queue.pending_sectors
            > std::numeric_limits<SectorCount>::max() - request.sectors) {
            return false;
        }
        const bool was_empty = queue.requests.empty();
        update_think_time(queue, now_us, was_empty);

        const bool low_frequency = is_low_frequency_arrival(queue, now_us);
        queue.requests.push_back(request);
        queue.pending_sectors += request.sectors;
        queue.synchronous = request.synchronous;
        queue.sequential = request.sequential;
        queue.last_arrival_us = now_us;
        queue.seen_arrival = true;

        if (idle_queue_ == queue.id) {
            if (now_us < idle_until_us_)
                ++stats_.idle_hits;
            cancel_idle();
        }

        if (queue.interactive && request.read && request.synchronous
            && low_frequency && config_.weight_raise_coefficient > 1
            && config_.weight_raise_duration_us > 0) {
            raise_queue_weight(queue, now_us, config_.weight_raise_duration_us);
        } else {
            expire_queue_weight(queue, now_us);
        }

        if (!queue.active)
            activate_round(queue, now_us);
        return true;
    }

    void raise_queue_weight(
        QueueState& queue,
        TimestampUs now_us,
        TimestampUs duration_us)
    {
        queue.weight_raised = true;
        queue.weight_raise_until_us = std::max(
            queue.weight_raise_until_us, add_time(now_us, duration_us));
        queue.effective_weight = raised_weight(queue);
        ++stats_.weight_raise_activations;
        if (queue.active) {
            queue.finish = queue.start + queue.served_cost
                + ratio(queue.remaining_budget, queue.effective_weight);
        }
    }

    void expire_queue_weight(QueueState& queue, TimestampUs now_us)
    {
        if (!queue.weight_raised || now_us < queue.weight_raise_until_us)
            return;
        queue.weight_raised = false;
        queue.effective_weight = queue.weight;
        if (queue.active) {
            queue.finish = queue.start + queue.served_cost
                + ratio(queue.remaining_budget, queue.effective_weight);
        }
    }

    void activate_round(QueueState& queue, TimestampUs now_us)
    {
        expire_queue_weight(queue, now_us);
        queue.active = true;
        queue.selected = false;
        queue.start = std::max(virtual_time_, queue.finish);
        queue.remaining_budget = queue.budget;
        queue.actual_served_this_round = 0;
        queue.served_cost = 0;
        queue.finish = queue.start + ratio(queue.budget, queue.effective_weight);
        queue.round_started_us = now_us;
    }

    void adapt_budget(QueueState& queue)
    {
        if (!config_.adaptive_budget)
            return;
        if (queue.sequential) {
            const SectorCount room = config_.max_budget - queue.budget;
            queue.budget += std::min(room, config_.budget_increase_step);
        } else {
            const SectorCount room = queue.budget - config_.min_budget;
            queue.budget -= std::min(room, config_.budget_decrease_step);
        }
    }

    void close_round(QueueState& queue, TimestampUs now_us)
    {
        if (!queue.active)
            return;

        queue.finish = queue.start + queue.served_cost;
        queue.last_settled_start = queue.start;
        queue.last_settled_finish = queue.finish;
        queue.last_round_actual_sectors = queue.actual_served_this_round;
        queue.active = false;
        queue.selected = false;
        queue.remaining_budget = 0;
        queue.last_completion_us = now_us;
        queue.has_completion = true;
        ++queue.completed_rounds;
        ++stats_.rounds_closed;
        adapt_budget(queue);

        if (queue.pending_sectors != 0) {
            activate_round(queue, now_us);
            return;
        }

        if (in_service_ == queue.id)
            in_service_ = 0;
        start_idle_if_eligible(queue, now_us);
    }

    bool another_queue_backlogged(QueueId id) const
    {
        return std::any_of(
            queues_.begin(), queues_.end(),
            [id](const QueueState& queue) {
                return queue.id != id && queue.active && queue.pending_sectors != 0;
            });
    }

    void start_idle_if_eligible(QueueState& queue, TimestampUs now_us)
    {
        if (!config_.enable_idling || config_.idling_slice_us <= 0)
            return;
        if (config_.high_speed_no_queueing_penalty)
            return;
        if (!queue.last_completed_synchronous || !queue.last_completed_sequential
            || !queue.last_completed_read) {
            return;
        }
        if (queue.predicted_think_time_us > config_.think_time_threshold_us)
            return;
        if (another_queue_backlogged(queue.id))
            return;
        idle_queue_ = queue.id;
        idle_until_us_ = add_time(now_us, config_.idling_slice_us);
        ++stats_.idle_entries;
    }

    void expire_in_service_budget(TimestampUs now_us)
    {
        if (config_.budget_timeout_us <= 0 || in_service_ == 0)
            return;
        const auto iterator = find_queue(in_service_);
        if (iterator == queues_.end() || !iterator->active)
            return;
        const TimestampUs round_start = std::max(
            service_started_us_, iterator->round_started_us);
        if (elapsed_since(now_us, round_start) < config_.budget_timeout_us)
            return;
        budget_timeout(in_service_, now_us);
    }

    VirtualTime backlogged_weight() const
    {
        VirtualTime total = 0;
        for (const QueueState& queue : queues_) {
            if (queue.active && queue.pending_sectors != 0)
                total += static_cast<VirtualTime>(queue.effective_weight);
        }
        return total;
    }

    std::vector<QueueState>::iterator select_queue()
    {
        bool has_active = false;
        bool has_eligible = false;
        VirtualTime earliest_start = std::numeric_limits<VirtualTime>::max();

        for (QueueState& queue : queues_) {
            if (!queue.active || queue.pending_sectors == 0)
                continue;
            has_active = true;
            earliest_start = std::min(earliest_start, queue.start);
            if (queue.start <= virtual_time_)
                has_eligible = true;
        }
        if (!has_active)
            return queues_.end();
        if (!has_eligible)
            virtual_time_ = earliest_start;

        auto selected = queues_.end();
        for (auto iterator = queues_.begin(); iterator != queues_.end(); ++iterator) {
            QueueState& queue = *iterator;
            if (!queue.active || queue.pending_sectors == 0)
                continue;
            if (queue.start > virtual_time_)
                continue;
            if (selected == queues_.end() || queue.finish < selected->finish
                || (queue.finish == selected->finish && queue.start < selected->start)
                || (queue.finish == selected->finish && queue.start == selected->start
                    && queue.id < selected->id)) {
                selected = iterator;
            }
        }
        return selected;
    }

    SchedulerConfig config_;
    std::vector<QueueState> queues_;
    QueueId next_id_ = 1;
    QueueId in_service_ = 0;
    QueueId idle_queue_ = 0;
    TimestampUs idle_until_us_ = 0;
    TimestampUs service_started_us_ = 0;
    VirtualTime virtual_time_ = 0;
    SchedulerStats stats_;
};

using BFQScheduler = BfqScheduler;

}
