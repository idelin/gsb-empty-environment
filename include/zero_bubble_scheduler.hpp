#ifndef ZERO_BUBBLE_SCHEDULER_HPP
#define ZERO_BUBBLE_SCHEDULER_HPP

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <map>
#include <queue>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace zbs {

inline constexpr double kTimeEpsilon = 1e-9;

enum class ScheduleKind {
    OneFOneB,
    InterleavedOneFOneB,
    ZeroBubble
};

enum class ZeroBubbleVariant {
    H1,
    H2
};

enum class ComputeKind {
    Forward,
    BackwardInput,
    BackwardWeight,
    BackwardCombined
};

enum class CommunicationFlow {
    Local,
    ForwardActivation,
    BackwardGradient
};

enum class SyncStepKind {
    Send,
    Recv
};

inline const char* to_string(ScheduleKind kind) noexcept {
    switch (kind) {
    case ScheduleKind::OneFOneB:
        return "1F1B";
    case ScheduleKind::InterleavedOneFOneB:
        return "Interleaved-1F1B";
    case ScheduleKind::ZeroBubble:
        return "Zero-Bubble";
    }
    return "Unknown";
}

inline const char* to_string(ZeroBubbleVariant variant) noexcept {
    switch (variant) {
    case ZeroBubbleVariant::H1:
        return "ZB-H1";
    case ZeroBubbleVariant::H2:
        return "ZB-H2";
    }
    return "Unknown";
}

inline const char* to_string(ComputeKind kind) noexcept {
    switch (kind) {
    case ComputeKind::Forward:
        return "F";
    case ComputeKind::BackwardInput:
        return "B";
    case ComputeKind::BackwardWeight:
        return "W";
    case ComputeKind::BackwardCombined:
        return "BW";
    }
    return "?";
}

inline const char* to_string(CommunicationFlow flow) noexcept {
    switch (flow) {
    case CommunicationFlow::Local:
        return "local";
    case CommunicationFlow::ForwardActivation:
        return "forward-activation";
    case CommunicationFlow::BackwardGradient:
        return "backward-gradient";
    }
    return "?";
}

inline const char* to_string(SyncStepKind kind) noexcept {
    switch (kind) {
    case SyncStepKind::Send:
        return "Send";
    case SyncStepKind::Recv:
        return "Recv";
    }
    return "?";
}

struct StageProfile {
    double forward_time = 1.0;
    double backward_input_time = 1.0;
    double backward_weight_time = 1.0;
    double memory_limit = 4.0;
};

struct PipelineConfig {
    int physical_stages = 1;
    int microbatches = 1;
    int virtual_stages = 1;
    double p2p_latency = 0.0;
    double activation_memory = 1.0;
    double residual_memory = 0.25;
    std::vector<StageProfile> stages;

    int logical_stages() const {
        return physical_stages * virtual_stages;
    }

    int physical_stage_for_logical(int logical_stage) const {
        if (physical_stages <= 0 || logical_stage < 0) {
            throw std::invalid_argument("invalid logical stage");
        }
        return logical_stage % physical_stages;
    }

    int chunk_for_logical(int logical_stage) const {
        if (physical_stages <= 0 || logical_stage < 0) {
            throw std::invalid_argument("invalid logical stage");
        }
        return logical_stage / physical_stages;
    }

    PipelineConfig normalized() const {
        PipelineConfig result = *this;
        if (result.stages.empty()) {
            if (result.physical_stages > 0) {
                result.stages.resize(static_cast<std::size_t>(result.physical_stages));
            }
        }
        return result;
    }

    void validate() const {
        if (physical_stages < 1) {
            throw std::invalid_argument("physical_stages must be >= 1");
        }
        if (microbatches < 1) {
            throw std::invalid_argument("microbatches must be >= 1");
        }
        if (virtual_stages < 1) {
            throw std::invalid_argument("virtual_stages must be >= 1");
        }
        if (!std::isfinite(p2p_latency) || p2p_latency < 0.0) {
            throw std::invalid_argument("p2p_latency must be finite and >= 0");
        }
        if (!std::isfinite(activation_memory) || activation_memory <= 0.0) {
            throw std::invalid_argument("activation_memory must be finite and > 0");
        }
        if (!std::isfinite(residual_memory) || residual_memory < 0.0 ||
            residual_memory > activation_memory + kTimeEpsilon) {
            throw std::invalid_argument(
                "residual_memory must be finite, >= 0, and <= activation_memory");
        }
        if (stages.empty() || static_cast<int>(stages.size()) != physical_stages) {
            throw std::invalid_argument(
                "stages must contain exactly one profile per physical stage");
        }
        for (std::size_t index = 0; index < stages.size(); ++index) {
            const StageProfile& profile = stages[index];
            if (!std::isfinite(profile.forward_time) || profile.forward_time < 0.0) {
                throw std::invalid_argument("forward_time must be finite and >= 0");
            }
            if (!std::isfinite(profile.backward_input_time) ||
                profile.backward_input_time < 0.0) {
                throw std::invalid_argument("backward_input_time must be finite and >= 0");
            }
            if (!std::isfinite(profile.backward_weight_time) ||
                profile.backward_weight_time < 0.0) {
                throw std::invalid_argument("backward_weight_time must be finite and >= 0");
            }
            if (!std::isfinite(profile.memory_limit) ||
                profile.memory_limit + kTimeEpsilon < activation_memory) {
                throw std::invalid_argument(
                    "memory_limit must be finite and at least activation_memory");
            }
        }
    }
};

struct Precedence {
    int operation = -1;
    double latency = 0.0;
};

struct ComputeOp {
    int id = -1;
    ComputeKind kind = ComputeKind::Forward;
    int logical_stage = 0;
    int physical_stage = 0;
    int chunk = 0;
    int microbatch = 0;
    double duration = 0.0;
    double criticality = 0.0;
    double start = 0.0;
    double end = 0.0;
    double memory_before = 0.0;
    double memory_after = 0.0;
    bool bubble_fill = false;
    bool early_reclaim = false;
    bool scheduled = false;
    std::vector<Precedence> predecessors;
};

struct Dependency {
    int predecessor = -1;
    int successor = -1;
    double latency = 0.0;
    CommunicationFlow flow = CommunicationFlow::Local;
};

struct P2PTransfer {
    int id = -1;
    int source_compute = -1;
    int destination_compute = -1;
    int source_rank = 0;
    int destination_rank = 0;
    int source_logical_stage = 0;
    int destination_logical_stage = 0;
    int microbatch = 0;
    CommunicationFlow flow = CommunicationFlow::ForwardActivation;
    double source_ready = 0.0;
    double destination_ready = 0.0;
    double data_available = 0.0;
};

struct SyncCommStep {
    SyncStepKind kind = SyncStepKind::Send;
    int transfer_id = -1;
    int rank = 0;
    int peer_rank = 0;
    double ready_time = 0.0;
};

struct DeadlockReport {
    bool deadlocked = false;
    double detected_at_time = 0.0;
    std::vector<int> rank_cycle;
    std::vector<int> transfer_cycle;
    std::string message;
};

struct SyncSimulationResult {
    bool valid = false;
    bool deadlocked = false;
    bool ok = false;
    double makespan = 0.0;
    std::vector<double> rank_finish;
    DeadlockReport deadlock;
    std::string error;
};

struct ScheduleMetrics {
    double makespan = 0.0;
    double bubble_ratio = 0.0;
    double total_compute_time = 0.0;
    std::vector<double> peak_memory;
    int weight_bubble_fills = 0;
    int early_memory_reclaims = 0;
};

struct Schedule {
    PipelineConfig config;
    ScheduleKind kind = ScheduleKind::OneFOneB;
    ZeroBubbleVariant variant = ZeroBubbleVariant::H1;
    std::vector<ComputeOp> operations;
    std::vector<Dependency> dependencies;
    std::vector<P2PTransfer> transfers;
    std::vector<std::vector<SyncCommStep>> communication_streams;
    ScheduleMetrics metrics;
    bool deadlock_free = false;
};

struct Evaluation {
    bool valid = false;
    bool precedence_ok = false;
    bool resource_order_ok = false;
    bool memory_ok = false;
    bool deadlock_free = false;
    double makespan = 0.0;
    double bubble_ratio = 0.0;
    std::vector<double> peak_memory;
    SyncSimulationResult communication;
    std::vector<std::string> errors;
};

struct ZeroBubbleComparison {
    Schedule one_f_one_b_schedule;
    Schedule zero_bubble_schedule;
    Evaluation one_f_one_b;
    Evaluation zero_bubble;
    double bubble_improvement = 0.0;
    bool strict_bubble_improvement = false;
    bool requirement_satisfied = false;
};

class SyncP2PSimulator {
public:
    static SyncSimulationResult simulate(
        const std::vector<std::vector<SyncCommStep>>& streams,
        double comm_latency);
};

class Scheduler {
public:
    explicit Scheduler(const PipelineConfig& config);

    const PipelineConfig& config() const noexcept {
        return config_;
    }

    Schedule generate(ScheduleKind kind,
                      ZeroBubbleVariant variant = ZeroBubbleVariant::H1) const;

    Schedule generate_one_f_one_b() const {
        return generate(ScheduleKind::OneFOneB, ZeroBubbleVariant::H1);
    }

    Schedule generate_interleaved_one_f_one_b() const {
        return generate(ScheduleKind::InterleavedOneFOneB, ZeroBubbleVariant::H1);
    }

    Schedule generate_zero_bubble(
        ZeroBubbleVariant variant = ZeroBubbleVariant::H1) const {
        return generate(ScheduleKind::ZeroBubble, variant);
    }

private:
    PipelineConfig config_;
};

class ScheduleValidator {
public:
    static Evaluation evaluate(const Schedule& schedule);
};

class ScheduleComparison {
public:
    static ZeroBubbleComparison verify_zero_bubble_advantage(
        const PipelineConfig& config,
        ZeroBubbleVariant variant = ZeroBubbleVariant::H1);
};

namespace detail {

struct TransferEndpoint {
    int rank = -1;
    int stream = -1;
    int peer_rank = -1;
    bool arrived = false;
    double arrival = 0.0;
    bool completed = false;
};

struct TransferRuntime {
    TransferEndpoint send;
    TransferEndpoint recv;
    bool in_flight = false;
    bool completed = false;
    double completion = 0.0;
};

struct StreamRuntime {
    std::size_t next = 0U;
    double available = 0.0;
    bool waiting = false;
    int waiting_transfer = -1;
    double finish = 0.0;
};

struct RankRuntime {
    double free_time = 0.0;
    double memory = 0.0;
    double peak_memory = 0.0;
    int forwards_started = 0;
    int backwards_started = 0;
    std::vector<std::vector<int>> sequences;
    std::vector<std::size_t> sequence_positions;
    std::size_t cursor = 0U;
};

struct Pick {
    int operation = -1;
    int chunk = -1;
    bool weight_fill = false;
    bool early_reclaim = false;
};

enum class PriorityMode {
    MicroBatchCritical,
    CriticalPathFirst,
    EarliestStart,
    BackwardFirst,
    ForwardFirst
};

inline bool nearly_less_equal(double left, double right) {
    return left <= right + kTimeEpsilon;
}

inline bool nearly_equal(double left, double right) {
    return std::fabs(left - right) <= kTimeEpsilon;
}

inline int to_int(std::size_t value) {
    return static_cast<int>(value);
}

inline std::size_t to_size(int value) {
    return static_cast<std::size_t>(value);
}

inline double clamp_nonnegative(double value) {
    return value < 0.0 ? 0.0 : value;
}

class SchedulerEngine {
public:
    SchedulerEngine(const PipelineConfig& config,
                    ScheduleKind kind,
                    ZeroBubbleVariant variant,
                    PriorityMode mode = PriorityMode::MicroBatchCritical)
        : config_(config.normalized()),
          kind_(kind),
          variant_(variant),
          physical_stages_(config_.physical_stages),
          microbatches_(config_.microbatches),
          virtual_stages_(config_.virtual_stages),
          logical_stages_(config_.logical_stages()),
          scheduled_(0U, static_cast<char>(0)),
          unscheduled_(0),
          split_backward_(kind == ScheduleKind::ZeroBubble),
          priority_mode_(mode) {
        config_.validate();
    }

    Schedule run() {
        schedule_.config = config_;
        schedule_.kind = kind_;
        schedule_.variant = variant_;
        build_operations();
        compute_criticality();
        prepare_ranks();
        schedule_operations();
        finalize();
        return schedule_;
    }

private:
    int add_operation(ComputeKind kind, int logical_stage, int microbatch, double duration) {
        ComputeOp op;
        op.id = to_int(schedule_.operations.size());
        op.kind = kind;
        op.logical_stage = logical_stage;
        op.physical_stage = config_.physical_stage_for_logical(logical_stage);
        op.chunk = config_.chunk_for_logical(logical_stage);
        op.microbatch = microbatch;
        op.duration = duration;
        schedule_.operations.push_back(op);
        return op.id;
    }

    int operation_index(int logical_stage, int microbatch) const {
        return logical_stage * microbatches_ + microbatch;
    }

    double link_latency(int from_logical, int to_logical) const {
        const int from_rank = config_.physical_stage_for_logical(from_logical);
        const int to_rank = config_.physical_stage_for_logical(to_logical);
        return from_rank == to_rank ? 0.0 : config_.p2p_latency;
    }

    void add_dependency(int predecessor,
                        int successor,
                        CommunicationFlow flow,
                        double latency) {
        if (predecessor < 0 || successor < 0) {
            return;
        }
        schedule_.operations[to_size(successor)].predecessors.push_back(
            Precedence{predecessor, latency});
        schedule_.dependencies.push_back(
            Dependency{predecessor, successor, latency, flow});
    }

    void build_operations() {
        const std::size_t stage_micro =
            to_size(logical_stages_) * to_size(microbatches_);
        std::vector<int> forward_ids(stage_micro, -1);
        std::vector<int> backward_ids(stage_micro, -1);
        std::vector<int> weight_ids(stage_micro, -1);

        std::size_t reserve_count = stage_micro * (split_backward_ ? 3U : 2U);
        schedule_.operations.reserve(reserve_count);

        for (int stage = 0; stage < logical_stages_; ++stage) {
            const int rank = config_.physical_stage_for_logical(stage);
            const StageProfile& profile = config_.stages[to_size(rank)];
            for (int micro = 0; micro < microbatches_; ++micro) {
                const int index = operation_index(stage, micro);
                const int forward_id =
                    add_operation(ComputeKind::Forward, stage, micro, profile.forward_time);
                forward_ids[to_size(index)] = forward_id;
                if (split_backward_) {
                    const int backward_id = add_operation(ComputeKind::BackwardInput,
                                                          stage,
                                                          micro,
                                                          profile.backward_input_time);
                    const int weight_id = add_operation(ComputeKind::BackwardWeight,
                                                        stage,
                                                        micro,
                                                        profile.backward_weight_time);
                    backward_ids[to_size(index)] = backward_id;
                    weight_ids[to_size(index)] = weight_id;
                } else {
                    backward_ids[to_size(index)] =
                        add_operation(ComputeKind::BackwardCombined,
                                      stage,
                                      micro,
                                      profile.backward_input_time +
                                          profile.backward_weight_time);
                }
            }
        }

        for (int stage = 0; stage < logical_stages_; ++stage) {
            for (int micro = 0; micro < microbatches_; ++micro) {
                const int index = operation_index(stage, micro);
                const int forward_id = forward_ids[to_size(index)];
                const int backward_id = backward_ids[to_size(index)];
                if (stage > 0) {
                    add_dependency(forward_ids[to_size(operation_index(stage - 1, micro))],
                                   forward_id,
                                   CommunicationFlow::ForwardActivation,
                                   link_latency(stage - 1, stage));
                }
                add_dependency(forward_id, backward_id, CommunicationFlow::Local, 0.0);
                if (stage + 1 < logical_stages_) {
                    add_dependency(
                        backward_ids[to_size(operation_index(stage + 1, micro))],
                        backward_id,
                        CommunicationFlow::BackwardGradient,
                        link_latency(stage + 1, stage));
                }
                if (split_backward_) {
                    add_dependency(backward_id,
                                   weight_ids[to_size(index)],
                                   CommunicationFlow::Local,
                                   0.0);
                }
            }
        }
        scheduled_.assign(schedule_.operations.size(), static_cast<char>(0));
        unscheduled_ = to_int(schedule_.operations.size());
    }

    void compute_criticality() {
        const std::size_t count = schedule_.operations.size();
        std::vector<std::vector<std::pair<int, double>>> successors(count);
        std::vector<int> indegree(count, 0);
        for (const Dependency& dependency : schedule_.dependencies) {
            successors[to_size(dependency.predecessor)].push_back(
                std::make_pair(dependency.successor, dependency.latency));
            ++indegree[to_size(dependency.successor)];
        }

        std::queue<int> ready;
        for (std::size_t index = 0; index < count; ++index) {
            if (indegree[index] == 0) {
                ready.push(to_int(index));
            }
        }

        std::vector<int> topological;
        topological.reserve(count);
        while (!ready.empty()) {
            const int current = ready.front();
            ready.pop();
            topological.push_back(current);
            for (const std::pair<int, double>& edge : successors[to_size(current)]) {
                if (--indegree[to_size(edge.first)] == 0) {
                    ready.push(edge.first);
                }
            }
        }
        if (topological.size() != count) {
            throw std::runtime_error("scheduler dependency graph contains a cycle");
        }

        for (std::size_t offset = topological.size(); offset > 0U; --offset) {
            const int current = topological[offset - 1U];
            const ComputeOp& op = schedule_.operations[to_size(current)];
            double value = op.duration;
            for (const std::pair<int, double>& edge : successors[to_size(current)]) {
                value = std::max(value,
                                 op.duration + edge.second +
                                     schedule_.operations[to_size(edge.first)].criticality);
            }
            schedule_.operations[to_size(current)].criticality = value;
        }
    }

    void prepare_ranks() {
        ranks_.assign(to_size(physical_stages_), RankRuntime{});
        if (kind_ == ScheduleKind::OneFOneB) {
            for (std::size_t rank = 0; rank < ranks_.size(); ++rank) {
                ranks_[rank].sequences.resize(to_size(virtual_stages_));
                ranks_[rank].sequence_positions.assign(to_size(virtual_stages_), 0U);
            }
            for (int stage = 0; stage < logical_stages_; ++stage) {
                const int rank = config_.physical_stage_for_logical(stage);
                const int chunk = config_.chunk_for_logical(stage);
                std::vector<int> sequence;
                sequence.reserve(to_size(2 * microbatches_));
                const int local_rank =
                    config_.physical_stage_for_logical(stage);
                const int warmup = std::min(
                    microbatches_,
                    std::max(1, physical_stages_ - local_rank));
                for (int micro = 0; micro < warmup; ++micro) {
                    sequence.push_back(forward_index(stage, micro));
                }
                for (int micro = 0; micro < microbatches_; ++micro) {
                    sequence.push_back(backward_index(stage, micro));
                    const int next_forward = warmup + micro;
                    if (next_forward < microbatches_) {
                        sequence.push_back(forward_index(stage, next_forward));
                    }
                }
                ranks_[to_size(rank)].sequences[to_size(chunk)] = std::move(sequence);
            }
        } else {
            for (RankRuntime& rank : ranks_) {
                rank.sequences.resize(to_size(virtual_stages_));
                rank.sequence_positions.assign(to_size(virtual_stages_), 0U);
            }
        }
    }

    int forward_index(int stage, int micro) const {
        const int index = operation_index(stage, micro);
        if (split_backward_) {
            return index * 3;
        }
        return index * 2;
    }

    int backward_index(int stage, int micro) const {
        const int index = operation_index(stage, micro);
        if (split_backward_) {
            return index * 3 + 1;
        }
        return index * 2 + 1;
    }

    bool predecessors_scheduled(int operation) const {
        for (const Precedence& precedence :
             schedule_.operations[to_size(operation)].predecessors) {
            if (!scheduled_[to_size(precedence.operation)]) {
                return false;
            }
        }
        return true;
    }

    double earliest_start(int operation, double rank_free_time) const {
        double result = rank_free_time;
        for (const Precedence& precedence :
             schedule_.operations[to_size(operation)].predecessors) {
            result = std::max(
                result,
                schedule_.operations[to_size(precedence.operation)].end +
                    precedence.latency);
        }
        return result;
    }

    bool memory_fits(int operation, double current_memory) const {
        const ComputeOp& op = schedule_.operations[to_size(operation)];
        if (op.kind != ComputeKind::Forward) {
            return true;
        }
        const double limit =
            config_.stages[to_size(op.physical_stage)].memory_limit;
        return nearly_less_equal(current_memory + config_.activation_memory, limit);
    }

    double memory_after_operation(const ComputeOp& op, double current_memory) const {
        switch (op.kind) {
        case ComputeKind::Forward:
            return current_memory + config_.activation_memory;
        case ComputeKind::BackwardInput:
            return clamp_nonnegative(current_memory - config_.activation_memory +
                                     config_.residual_memory);
        case ComputeKind::BackwardWeight:
            return clamp_nonnegative(current_memory - config_.residual_memory);
        case ComputeKind::BackwardCombined:
            return clamp_nonnegative(current_memory - config_.activation_memory);
        }
        return current_memory;
    }

    void commit(int operation, double start, Pick pick) {
        ComputeOp& op = schedule_.operations[to_size(operation)];
        RankRuntime& rank = ranks_[to_size(op.physical_stage)];
        op.memory_before = rank.memory;
        rank.memory = memory_after_operation(op, rank.memory);
        rank.peak_memory = std::max(rank.peak_memory, rank.memory);
        op.memory_after = rank.memory;
        op.start = start;
        op.end = start + op.duration;
        op.scheduled = true;
        op.bubble_fill = pick.weight_fill;
        op.early_reclaim = pick.early_reclaim;
        scheduled_[to_size(operation)] = static_cast<char>(1);
        --unscheduled_;
        rank.free_time = op.end;
        if (op.kind == ComputeKind::Forward) {
            ++rank.forwards_started;
        } else if (op.kind == ComputeKind::BackwardInput ||
                   op.kind == ComputeKind::BackwardCombined) {
            ++rank.backwards_started;
        }
        if (pick.weight_fill) {
            ++schedule_.metrics.weight_bubble_fills;
        }
        if (pick.early_reclaim) {
            ++schedule_.metrics.early_memory_reclaims;
        }
    }

    Pick pick_ordered(int rank_index) {
        RankRuntime& rank = ranks_[to_size(rank_index)];
        const std::size_t chunk_count = rank.sequences.size();
        if (chunk_count == 0U) {
            return Pick{};
        }
        for (std::size_t offset = 0U; offset < chunk_count; ++offset) {
            const std::size_t chunk = (rank.cursor + offset) % chunk_count;
            const std::vector<int>& sequence = rank.sequences[chunk];
            for (std::size_t position = 0U; position < sequence.size(); ++position) {
                const int operation = sequence[position];
                if (scheduled_[to_size(operation)] != 0) {
                    continue;
                }
                if (!predecessors_scheduled(operation) ||
                    !memory_fits(operation, rank.memory)) {
                    continue;
                }
                rank.cursor = (chunk + 1U) % chunk_count;
                return Pick{operation, to_int(chunk), false, false};
            }
        }
        return Pick{};
    }

    bool better_candidate(int candidate, int current, double rank_free) const {
        if (current < 0) {
            return true;
        }
        const ComputeOp& left = schedule_.operations[to_size(candidate)];
        const ComputeOp& right = schedule_.operations[to_size(current)];
        const double left_start = earliest_start(candidate, rank_free);
        const double right_start = earliest_start(current, rank_free);
        switch (priority_mode_) {
        case PriorityMode::CriticalPathFirst:
            if (std::fabs(left.criticality - right.criticality) >
                kTimeEpsilon) {
                return left.criticality > right.criticality;
            }
            if (left.microbatch != right.microbatch) {
                return left.microbatch < right.microbatch;
            }
            break;
        case PriorityMode::EarliestStart:
            if (std::fabs(left_start - right_start) > kTimeEpsilon) {
                return left_start < right_start;
            }
            if (std::fabs(left.criticality - right.criticality) >
                kTimeEpsilon) {
                return left.criticality > right.criticality;
            }
            break;
        case PriorityMode::BackwardFirst:
            if (left.kind != right.kind &&
                left.kind == ComputeKind::BackwardInput) {
                return true;
            }
            if (left.kind != right.kind &&
                right.kind == ComputeKind::BackwardInput) {
                return false;
            }
            if (left.microbatch != right.microbatch) {
                return left.microbatch < right.microbatch;
            }
            if (std::fabs(left.criticality - right.criticality) >
                kTimeEpsilon) {
                return left.criticality > right.criticality;
            }
            break;
        case PriorityMode::ForwardFirst:
            if (left.kind != right.kind && left.kind == ComputeKind::Forward) {
                return true;
            }
            if (left.kind != right.kind && right.kind == ComputeKind::Forward) {
                return false;
            }
            if (left.microbatch != right.microbatch) {
                return left.microbatch < right.microbatch;
            }
            if (std::fabs(left.criticality - right.criticality) >
                kTimeEpsilon) {
                return left.criticality > right.criticality;
            }
            break;
        case PriorityMode::MicroBatchCritical:
        default:
            if (left.microbatch != right.microbatch) {
                return left.microbatch < right.microbatch;
            }
            if (std::fabs(left.criticality - right.criticality) >
                kTimeEpsilon) {
                return left.criticality > right.criticality;
            }
            if (std::fabs(left_start - right_start) > kTimeEpsilon) {
                return left_start < right_start;
            }
            break;
        }
        if (left.kind != right.kind) {
            return left.kind == ComputeKind::Forward;
        }
        return left.id < right.id;
    }

    int best_ready_in_chunk(int rank_index,
                            ComputeKind kind,
                            int preferred_chunk) const {
        const RankRuntime& rank = ranks_[to_size(rank_index)];
        int best = -1;
        for (std::size_t index = 0U; index < schedule_.operations.size(); ++index) {
            const ComputeOp& op = schedule_.operations[index];
            if (op.physical_stage != rank_index || op.kind != kind ||
                scheduled_[index] != 0 ||
                !predecessors_scheduled(to_int(index)) ||
                !memory_fits(to_int(index), rank.memory)) {
                continue;
            }
            if (preferred_chunk >= 0 && op.chunk != preferred_chunk) {
                continue;
            }
            if (better_candidate(to_int(index), best, rank.free_time)) {
                best = to_int(index);
            }
        }
        return best;
    }

    int choose_interleaved_candidate(int rank_index, ComputeKind kind) const {
        const RankRuntime& rank = ranks_[to_size(rank_index)];
        for (int offset = 0; offset < virtual_stages_; ++offset) {
            const int chunk =
                (to_int(rank.cursor) + offset) % virtual_stages_;
            const int candidate =
                best_ready_in_chunk(rank_index, kind, chunk);
            if (candidate >= 0) {
                return candidate;
            }
        }
        return best_ready_in_chunk(rank_index, kind, -1);
    }

    Pick pick_interleaved(int rank_index) {
        RankRuntime& rank = ranks_[to_size(rank_index)];
        const int best_forward =
            choose_interleaved_candidate(rank_index, ComputeKind::Forward);
        const int best_backward =
            choose_interleaved_candidate(rank_index,
                                         ComputeKind::BackwardCombined);
        const int in_flight_forward =
            rank.forwards_started - rank.backwards_started;
        int chosen = -1;
        if (in_flight_forward < virtual_stages_ && best_forward >= 0) {
            chosen = best_forward;
        } else if (best_backward >= 0) {
            chosen = best_backward;
        } else {
            chosen = best_forward;
        }
        if (chosen < 0) {
            return Pick{};
        }
        const ComputeOp& op = schedule_.operations[to_size(chosen)];
        const std::size_t chunk_count =
            static_cast<std::size_t>(virtual_stages_);
        rank.cursor = (to_size(op.chunk) + 1U) % chunk_count;
        return Pick{chosen, op.chunk, false, false};
    }

    Pick pick_zero_bubble(int rank_index) {
        RankRuntime& rank = ranks_[to_size(rank_index)];
        const double limit = config_.stages[to_size(rank_index)].memory_limit;
        int best_work = -1;
        int best_weight = -1;
        bool blocked_forward = false;

        for (std::size_t index = 0U; index < schedule_.operations.size(); ++index) {
            const ComputeOp& op = schedule_.operations[index];
            if (op.physical_stage != rank_index ||
                scheduled_[index] != 0 ||
                !predecessors_scheduled(to_int(index))) {
                continue;
            }
            if (!memory_fits(to_int(index), rank.memory)) {
                if (op.kind == ComputeKind::Forward) {
                    blocked_forward = true;
                }
                continue;
            }
            if (op.kind == ComputeKind::BackwardWeight) {
                if (better_candidate(to_int(index), best_weight, rank.free_time)) {
                    best_weight = to_int(index);
                }
            } else if (better_candidate(to_int(index), best_work, rank.free_time)) {
                best_work = to_int(index);
            }
        }

        if (best_work >= 0) {
            bool h2_reclaim = false;
            const ComputeOp& work = schedule_.operations[to_size(best_work)];
            if (variant_ == ZeroBubbleVariant::H2 && best_weight >= 0 &&
                work.kind == ComputeKind::Forward &&
                rank.memory + 2.0 * config_.activation_memory >
                    limit + kTimeEpsilon) {
                h2_reclaim = true;
            }

            if (best_weight >= 0) {
                const ComputeOp& weight = schedule_.operations[to_size(best_weight)];
                const double weight_start = earliest_start(best_weight, rank.free_time);
                const double work_start = earliest_start(best_work, rank.free_time);
                const bool fills_gap =
                    weight_start + weight.duration <= work_start + kTimeEpsilon;
                const bool reclaims = blocked_forward || h2_reclaim;
                if (fills_gap || reclaims) {
                    return Pick{best_weight,
                                weight.chunk,
                                fills_gap,
                                reclaims};
                }
            }
            return Pick{best_work, work.chunk, false, false};
        }

        if (best_weight >= 0) {
            const ComputeOp& weight = schedule_.operations[to_size(best_weight)];
            return Pick{best_weight,
                        weight.chunk,
                        blocked_forward,
                        blocked_forward};
        }
        return Pick{};
    }

    void schedule_operations() {
        while (unscheduled_ > 0) {
            bool progress = false;
            for (int rank = 0; rank < physical_stages_; ++rank) {
                Pick pick = kind_ == ScheduleKind::ZeroBubble
                                ? pick_zero_bubble(rank)
                                : (kind_ == ScheduleKind::InterleavedOneFOneB
                                       ? pick_interleaved(rank)
                                       : pick_ordered(rank));
                if (pick.operation < 0) {
                    continue;
                }
                const double start =
                    earliest_start(pick.operation, ranks_[to_size(rank)].free_time);
                commit(pick.operation, start, pick);
                progress = true;
            }
            if (!progress) {
                std::string details = "unscheduled operations:";
                int listed = 0;
                for (std::size_t index = 0U;
                     index < schedule_.operations.size() && listed < 8;
                     ++index) {
                    if (scheduled_[index] != 0) {
                        continue;
                    }
                    const ComputeOp& op = schedule_.operations[index];
                    details += " " + std::to_string(op.id) + "(" +
                               to_string(op.kind) + ",s" +
                               std::to_string(op.logical_stage) + ",m" +
                               std::to_string(op.microbatch) + ")<";
                    for (const Precedence& precedence : op.predecessors) {
                        details += std::to_string(precedence.operation) + ",";
                    }
                    details += ">";
                    ++listed;
                }
                throw std::runtime_error(
                    "no feasible operation can be scheduled under memory and "
                    "precedence constraints; " + details);
            }
        }
    }

    void finalize() {
        std::vector<int> cross_dependencies;
        cross_dependencies.reserve(schedule_.dependencies.size());
        for (std::size_t index = 0U; index < schedule_.dependencies.size(); ++index) {
            const Dependency& dependency = schedule_.dependencies[index];
            const int from_rank =
                schedule_.operations[to_size(dependency.predecessor)].physical_stage;
            const int to_rank =
                schedule_.operations[to_size(dependency.successor)].physical_stage;
            if (from_rank != to_rank) {
                cross_dependencies.push_back(to_int(index));
            }
        }
        std::sort(cross_dependencies.begin(),
                  cross_dependencies.end(),
                  [this](int left_index, int right_index) {
                      const Dependency& left =
                          schedule_.dependencies[to_size(left_index)];
                      const Dependency& right =
                          schedule_.dependencies[to_size(right_index)];
                      const ComputeOp& left_source =
                          schedule_.operations[to_size(left.predecessor)];
                      const ComputeOp& right_source =
                          schedule_.operations[to_size(right.predecessor)];
                      if (std::fabs(left_source.end - right_source.end) >
                          kTimeEpsilon) {
                          return left_source.end < right_source.end;
                      }
                      const ComputeOp& left_destination =
                          schedule_.operations[to_size(left.successor)];
                      const ComputeOp& right_destination =
                          schedule_.operations[to_size(right.successor)];
                      if (std::fabs(left_destination.start -
                                    right_destination.start) > kTimeEpsilon) {
                          return left_destination.start <
                                 right_destination.start;
                      }
                      if (left.predecessor != right.predecessor) {
                          return left.predecessor < right.predecessor;
                      }
                      return left.successor < right.successor;
                  });

        schedule_.transfers.clear();
        schedule_.transfers.reserve(cross_dependencies.size());
        schedule_.communication_streams.assign(
            to_size(physical_stages_), std::vector<SyncCommStep>{});

        for (std::size_t offset = 0U; offset < cross_dependencies.size(); ++offset) {
            const Dependency& dependency =
                schedule_.dependencies[to_size(cross_dependencies[offset])];
            const ComputeOp& source =
                schedule_.operations[to_size(dependency.predecessor)];
            const ComputeOp& destination =
                schedule_.operations[to_size(dependency.successor)];
            P2PTransfer transfer;
            transfer.id = to_int(offset);
            transfer.source_compute = source.id;
            transfer.destination_compute = destination.id;
            transfer.source_rank = source.physical_stage;
            transfer.destination_rank = destination.physical_stage;
            transfer.source_logical_stage = source.logical_stage;
            transfer.destination_logical_stage = destination.logical_stage;
            transfer.microbatch = source.microbatch;
            transfer.flow = dependency.flow;
            transfer.source_ready = source.end;
            transfer.destination_ready = destination.start;
            transfer.data_available = source.end + dependency.latency;
            schedule_.transfers.push_back(transfer);

            schedule_.communication_streams[to_size(transfer.source_rank)].push_back(
                SyncCommStep{SyncStepKind::Send,
                             transfer.id,
                             transfer.source_rank,
                             transfer.destination_rank,
                             source.end});
            schedule_.communication_streams[to_size(transfer.destination_rank)]
                .push_back(SyncCommStep{SyncStepKind::Recv,
                                        transfer.id,
                                        transfer.destination_rank,
                                        transfer.source_rank,
                                        destination.start});
        }

        for (std::vector<SyncCommStep>& stream : schedule_.communication_streams) {
            std::sort(stream.begin(),
                      stream.end(),
                      [](const SyncCommStep& left, const SyncCommStep& right) {
                          return left.transfer_id < right.transfer_id;
                      });
        }

        const SyncSimulationResult communication =
            SyncP2PSimulator::simulate(schedule_.communication_streams,
                                       config_.p2p_latency);
        schedule_.deadlock_free = communication.ok;

        double makespan = 0.0;
        double total_compute = 0.0;
        for (const ComputeOp& op : schedule_.operations) {
            makespan = std::max(makespan, op.end);
            total_compute += op.duration;
        }
        schedule_.metrics.makespan = makespan;
        schedule_.metrics.total_compute_time = total_compute;
        schedule_.metrics.peak_memory.assign(to_size(physical_stages_), 0.0);
        for (int rank = 0; rank < physical_stages_; ++rank) {
            schedule_.metrics.peak_memory[to_size(rank)] =
                ranks_[to_size(rank)].peak_memory;
        }
        if (makespan > kTimeEpsilon) {
            const double utilization =
                total_compute /
                (static_cast<double>(physical_stages_) * makespan);
            schedule_.metrics.bubble_ratio =
                std::max(0.0, std::min(1.0, 1.0 - utilization));
        } else {
            schedule_.metrics.bubble_ratio = 0.0;
        }
    }

    PipelineConfig config_;
    ScheduleKind kind_;
    ZeroBubbleVariant variant_;
    int physical_stages_;
    int microbatches_;
    int virtual_stages_;
    int logical_stages_;
    Schedule schedule_;
    std::vector<char> scheduled_;
    int unscheduled_;
    bool split_backward_;
    PriorityMode priority_mode_;
    std::vector<RankRuntime> ranks_;
};

} // namespace detail

inline SyncSimulationResult SyncP2PSimulator::simulate(
    const std::vector<std::vector<SyncCommStep>>& streams,
    double comm_latency) {
    using detail::nearly_less_equal;
    using detail::to_int;
    using detail::to_size;

    SyncSimulationResult result;
    const std::size_t rank_count = streams.size();
    result.rank_finish.assign(rank_count, 0.0);
    if (!std::isfinite(comm_latency) || comm_latency < 0.0) {
        result.error = "communication latency must be finite and >= 0";
        return result;
    }

    std::map<int, detail::TransferRuntime> transfers;
    std::size_t total_steps = 0U;
    for (std::size_t rank = 0U; rank < rank_count; ++rank) {
        for (const SyncCommStep& step : streams[rank]) {
            if (step.rank != to_int(rank)) {
                result.error = "communication step rank does not match its stream";
                return result;
            }
            if (!std::isfinite(step.ready_time) || step.ready_time < 0.0) {
                result.error = "communication ready_time must be finite and >= 0";
                return result;
            }
            detail::TransferRuntime& transfer = transfers[step.transfer_id];
            detail::TransferEndpoint* endpoint =
                step.kind == SyncStepKind::Send ? &transfer.send : &transfer.recv;
            if (endpoint->rank >= 0) {
                result.error = "duplicate Send or Recv for transfer id";
                return result;
            }
            endpoint->rank = to_int(rank);
            endpoint->stream = to_int(rank);
            endpoint->peer_rank = step.peer_rank;
            ++total_steps;
        }
    }

    for (const std::pair<const int, detail::TransferRuntime>& item : transfers) {
        const detail::TransferRuntime& transfer = item.second;
        if (transfer.send.rank < 0 || transfer.recv.rank < 0) {
            result.error = "every transfer needs exactly one Send and one Recv";
            return result;
        }
        if (transfer.send.rank == transfer.recv.rank) {
            result.error = "a transfer cannot have both endpoints on one rank";
            return result;
        }
        if (transfer.send.peer_rank != transfer.recv.rank ||
            transfer.recv.peer_rank != transfer.send.rank) {
            result.error = "transfer peer_rank does not match the paired endpoint";
            return result;
        }
    }

    result.valid = true;
    if (total_steps == 0U) {
        result.ok = true;
        return result;
    }

    std::vector<detail::StreamRuntime> stream_runtime(rank_count);
    std::size_t completed_steps = 0U;
    double now = 0.0;

    while (completed_steps < total_steps) {
        for (std::size_t rank = 0U; rank < rank_count; ++rank) {
            detail::StreamRuntime& stream = stream_runtime[rank];
            if (stream.waiting || stream.next >= streams[rank].size()) {
                continue;
            }
            const SyncCommStep& step = streams[rank][stream.next];
            const double post_time = std::max(stream.available, step.ready_time);
            if (!nearly_less_equal(post_time, now)) {
                continue;
            }
            detail::TransferRuntime& transfer = transfers[step.transfer_id];
            detail::TransferEndpoint* endpoint =
                step.kind == SyncStepKind::Send ? &transfer.send : &transfer.recv;
            if (endpoint->completed || endpoint->arrived) {
                result.valid = false;
                result.error = "communication endpoint was posted more than once";
                return result;
            }
            endpoint->arrived = true;
            endpoint->arrival = now;
            stream.waiting = true;
            stream.waiting_transfer = step.transfer_id;
        }

        bool any_in_flight = false;
        double next_completion = std::numeric_limits<double>::infinity();
        for (std::pair<const int, detail::TransferRuntime>& item : transfers) {
            detail::TransferRuntime& transfer = item.second;
            if (transfer.completed) {
                continue;
            }
            if (!transfer.in_flight && transfer.send.arrived && transfer.recv.arrived) {
                transfer.in_flight = true;
                transfer.completion =
                    std::max(transfer.send.arrival, transfer.recv.arrival) +
                    comm_latency;
            }
            if (transfer.in_flight) {
                any_in_flight = true;
                next_completion = std::min(next_completion, transfer.completion);
            }
        }

        if (any_in_flight) {
            now = std::max(now, next_completion);
            for (std::pair<const int, detail::TransferRuntime>& item : transfers) {
                detail::TransferRuntime& transfer = item.second;
                if (!transfer.in_flight ||
                    !nearly_less_equal(transfer.completion, now)) {
                    continue;
                }
                transfer.in_flight = false;
                transfer.completed = true;
                transfer.send.completed = true;
                transfer.recv.completed = true;
                const std::pair<int, int> endpoint_ranks =
                    std::make_pair(transfer.send.rank, transfer.recv.rank);
                for (int endpoint_rank : {endpoint_ranks.first,
                                          endpoint_ranks.second}) {
                    detail::StreamRuntime& stream =
                        stream_runtime[to_size(endpoint_rank)];
                    stream.next += 1U;
                    stream.waiting = false;
                    stream.waiting_transfer = -1;
                    stream.available = transfer.completion;
                    if (stream.next == streams[to_size(endpoint_rank)].size()) {
                        stream.finish = transfer.completion;
                        result.rank_finish[to_size(endpoint_rank)] =
                            transfer.completion;
                    }
                }
                completed_steps += 2U;
            }
            continue;
        }

        bool future_event = false;
        double next_future = std::numeric_limits<double>::infinity();
        for (std::size_t rank = 0U; rank < rank_count; ++rank) {
            const detail::StreamRuntime& stream = stream_runtime[rank];
            if (stream.waiting || stream.next >= streams[rank].size()) {
                continue;
            }
            const SyncCommStep& step = streams[rank][stream.next];
            const double post_time = std::max(stream.available, step.ready_time);
            if (post_time > now + kTimeEpsilon) {
                future_event = true;
                next_future = std::min(next_future, post_time);
            }
        }
        if (future_event) {
            now = next_future;
            continue;
        }

        result.deadlocked = true;
        result.ok = false;
        result.deadlock.deadlocked = true;
        result.deadlock.detected_at_time = now;
        result.deadlock.message =
            "all unfinished ranks are blocked in synchronous Send/Recv";
        result.makespan = now;

        std::vector<int> wait_target(rank_count, -1);
        int first_waiting = -1;
        for (std::size_t rank = 0U; rank < rank_count; ++rank) {
            const detail::StreamRuntime& stream = stream_runtime[rank];
            if (!stream.waiting || stream.next >= streams[rank].size()) {
                continue;
            }
            if (first_waiting < 0) {
                first_waiting = to_int(rank);
            }
            const SyncCommStep& step = streams[rank][stream.next];
            const detail::TransferRuntime& transfer =
                transfers.at(step.transfer_id);
            const int peer = step.kind == SyncStepKind::Send
                                 ? transfer.recv.rank
                                 : transfer.send.rank;
            wait_target[rank] = peer;
        }

        if (first_waiting >= 0) {
            std::vector<int> path;
            std::map<int, int> seen;
            int current = first_waiting;
            while (current >= 0 && current < to_int(rank_count)) {
                const std::map<int, int>::iterator found = seen.find(current);
                if (found != seen.end()) {
                    const int cycle_begin = found->second;
                    result.deadlock.rank_cycle.assign(
                        path.begin() + cycle_begin,
                        path.end());
                    for (int rank : result.deadlock.rank_cycle) {
                        const detail::StreamRuntime& stream =
                            stream_runtime[to_size(rank)];
                        if (stream.waiting) {
                            result.deadlock.transfer_cycle.push_back(
                                stream.waiting_transfer);
                        }
                    }
                    break;
                }
                seen.emplace(current, to_int(path.size()));
                path.push_back(current);
                current = wait_target[to_size(current)];
            }
        }
        return result;
    }

    result.deadlocked = false;
    result.ok = true;
    result.makespan = 0.0;
    for (double finish : result.rank_finish) {
        result.makespan = std::max(result.makespan, finish);
    }
    return result;
}

inline Scheduler::Scheduler(const PipelineConfig& config) : config_(config.normalized()) {
    config_.validate();
}

inline Schedule Scheduler::generate(ScheduleKind kind,
                                    ZeroBubbleVariant variant) const {
    if (kind == ScheduleKind::OneFOneB && config_.virtual_stages != 1) {
        throw std::invalid_argument(
            "plain 1F1B requires virtual_stages == 1; use Interleaved-1F1B");
    }
    if (kind != ScheduleKind::ZeroBubble) {
        detail::SchedulerEngine engine(config_, kind, variant);
        return engine.run();
    }

    const std::vector<detail::PriorityMode> modes = {
        detail::PriorityMode::MicroBatchCritical,
        detail::PriorityMode::CriticalPathFirst,
        detail::PriorityMode::EarliestStart,
        detail::PriorityMode::BackwardFirst,
        detail::PriorityMode::ForwardFirst};
    std::vector<ZeroBubbleVariant> variants{ZeroBubbleVariant::H1};
    if (variant == ZeroBubbleVariant::H2) {
        variants.push_back(ZeroBubbleVariant::H2);
    }

    Schedule best;
    bool have_best = false;
    std::string last_error;
    for (detail::PriorityMode mode : modes) {
        for (ZeroBubbleVariant candidate_variant : variants) {
            try {
                detail::SchedulerEngine engine(config_,
                                              kind,
                                              candidate_variant,
                                              mode);
                Schedule candidate = engine.run();
                if (!candidate.deadlock_free) {
                    continue;
                }
                if (!have_best) {
                    best = std::move(candidate);
                    have_best = true;
                    continue;
                }
                const bool faster =
                    candidate.metrics.makespan + kTimeEpsilon <
                    best.metrics.makespan;
                bool lower_peak = false;
                if (detail::nearly_equal(candidate.metrics.makespan,
                                         best.metrics.makespan)) {
                    const double candidate_peak =
                        *std::max_element(candidate.metrics.peak_memory.begin(),
                                          candidate.metrics.peak_memory.end());
                    const double best_peak =
                        *std::max_element(best.metrics.peak_memory.begin(),
                                          best.metrics.peak_memory.end());
                    lower_peak = candidate_peak + kTimeEpsilon < best_peak;
                }
                if (faster || lower_peak) {
                    best = std::move(candidate);
                }
            } catch (const std::exception& exception) {
                last_error = exception.what();
            }
        }
    }
    if (!have_best) {
        throw std::runtime_error(
            "zero-bubble scheduler could not produce a deadlock-free schedule: " +
            last_error);
    }
    best.variant = variant;
    return best;
}

inline Evaluation ScheduleValidator::evaluate(const Schedule& schedule) {
    using detail::nearly_less_equal;
    using detail::to_int;
    using detail::to_size;

    Evaluation evaluation;
    if (schedule.operations.empty()) {
        evaluation.errors.emplace_back("schedule has no compute operations");
        return evaluation;
    }

    bool precedence_ok = true;
    bool resource_order_ok = true;
    bool memory_ok = true;
    double makespan = 0.0;
    double total_compute = 0.0;

    for (std::size_t index = 0U; index < schedule.operations.size(); ++index) {
        const ComputeOp& op = schedule.operations[index];
        if (op.id != to_int(index)) {
            evaluation.errors.emplace_back("operation id is not contiguous");
            precedence_ok = false;
        }
        if (!std::isfinite(op.start) || !std::isfinite(op.end) ||
            !std::isfinite(op.duration) || op.start < 0.0 || op.duration < 0.0) {
            evaluation.errors.emplace_back("operation has invalid timing");
            precedence_ok = false;
        }
        if (!op.scheduled) {
            evaluation.errors.emplace_back("operation was not scheduled");
            precedence_ok = false;
        }
        makespan = std::max(makespan, op.end);
        total_compute += op.duration;
    }

    for (const Dependency& dependency : schedule.dependencies) {
        if (dependency.predecessor < 0 || dependency.successor < 0 ||
            dependency.predecessor >= to_int(schedule.operations.size()) ||
            dependency.successor >= to_int(schedule.operations.size())) {
            evaluation.errors.emplace_back("dependency references an invalid operation");
            precedence_ok = false;
            continue;
        }
        const ComputeOp& before =
            schedule.operations[to_size(dependency.predecessor)];
        const ComputeOp& after =
            schedule.operations[to_size(dependency.successor)];
        if (before.end + dependency.latency >
            after.start + kTimeEpsilon) {
            evaluation.errors.emplace_back(
                "precedence violation between operation " +
                std::to_string(before.id) + " and operation " +
                std::to_string(after.id));
            precedence_ok = false;
        }
    }

    std::vector<double> peak_memory(to_size(schedule.config.physical_stages), 0.0);
    for (int rank = 0; rank < schedule.config.physical_stages; ++rank) {
        std::vector<int> operations;
        operations.reserve(schedule.operations.size());
        for (std::size_t index = 0U; index < schedule.operations.size(); ++index) {
            if (schedule.operations[index].physical_stage == rank) {
                operations.push_back(to_int(index));
            }
        }
        std::sort(operations.begin(),
                  operations.end(),
                  [&schedule](int left, int right) {
                      const ComputeOp& left_op =
                          schedule.operations[to_size(left)];
                      const ComputeOp& right_op =
                          schedule.operations[to_size(right)];
                      if (std::fabs(left_op.start - right_op.start) >
                          kTimeEpsilon) {
                          return left_op.start < right_op.start;
                      }
                      return left_op.id < right_op.id;
                  });
        for (std::size_t offset = 1U; offset < operations.size(); ++offset) {
            const ComputeOp& previous =
                schedule.operations[to_size(operations[offset - 1U])];
            const ComputeOp& current =
                schedule.operations[to_size(operations[offset])];
            if (previous.end > current.start + kTimeEpsilon) {
                evaluation.errors.emplace_back(
                    "compute operations overlap on physical stage " +
                    std::to_string(rank));
                resource_order_ok = false;
            }
        }

        struct MemoryEvent {
            double time = 0.0;
            int order = 0;
            double delta = 0.0;
            bool allocation = false;
        };
        std::vector<MemoryEvent> events;
        events.reserve(operations.size());
        for (int operation : operations) {
            const ComputeOp& op = schedule.operations[to_size(operation)];
            if (op.kind == ComputeKind::Forward) {
                events.push_back(MemoryEvent{
                    op.start, 1, schedule.config.activation_memory, true});
            } else if (op.kind == ComputeKind::BackwardInput) {
                events.push_back(MemoryEvent{
                    op.end,
                    0,
                    schedule.config.residual_memory -
                        schedule.config.activation_memory,
                    false});
            } else if (op.kind == ComputeKind::BackwardCombined) {
                events.push_back(MemoryEvent{
                    op.end, 0, -schedule.config.activation_memory, false});
            } else if (op.kind == ComputeKind::BackwardWeight) {
                events.push_back(MemoryEvent{
                    op.end, 0, -schedule.config.residual_memory, false});
            }
        }
        std::sort(events.begin(),
                  events.end(),
                  [](const MemoryEvent& left, const MemoryEvent& right) {
                      if (std::fabs(left.time - right.time) > kTimeEpsilon) {
                          return left.time < right.time;
                      }
                      return left.order < right.order;
                  });
        double memory = 0.0;
        double peak = 0.0;
        const double limit =
            schedule.config.stages[to_size(rank)].memory_limit;
        for (const MemoryEvent& event : events) {
            memory += event.delta;
            if (memory < -kTimeEpsilon) {
                evaluation.errors.emplace_back(
                    "activation memory became negative on physical stage " +
                    std::to_string(rank));
                memory_ok = false;
            }
            peak = std::max(peak, memory);
            if (event.allocation && memory > limit + kTimeEpsilon) {
                evaluation.errors.emplace_back(
                    "activation memory limit exceeded on physical stage " +
                    std::to_string(rank));
                memory_ok = false;
            }
        }
        peak_memory[to_size(rank)] = peak;
    }

    evaluation.communication =
        SyncP2PSimulator::simulate(schedule.communication_streams,
                                   schedule.config.p2p_latency);
    evaluation.deadlock_free = evaluation.communication.ok;
    if (!evaluation.communication.valid) {
        evaluation.errors.emplace_back(evaluation.communication.error);
    } else if (evaluation.communication.deadlocked) {
        evaluation.errors.emplace_back("synchronous P2P deadlock detected");
    }

    evaluation.precedence_ok = precedence_ok;
    evaluation.resource_order_ok = resource_order_ok;
    evaluation.memory_ok = memory_ok;
    evaluation.makespan = makespan;
    if (makespan > kTimeEpsilon) {
        const double utilization =
            total_compute /
            (static_cast<double>(schedule.config.physical_stages) * makespan);
        evaluation.bubble_ratio =
            std::max(0.0, std::min(1.0, 1.0 - utilization));
    } else {
        evaluation.bubble_ratio = 0.0;
    }
    evaluation.peak_memory = peak_memory;
    evaluation.valid = precedence_ok && resource_order_ok && memory_ok &&
                       evaluation.deadlock_free && evaluation.errors.empty();
    return evaluation;
}

inline ZeroBubbleComparison ScheduleComparison::verify_zero_bubble_advantage(
    const PipelineConfig& config,
    ZeroBubbleVariant variant) {
    ZeroBubbleComparison comparison;
    PipelineConfig normalized = config.normalized();
    normalized.validate();
    Scheduler scheduler(normalized);
    const ScheduleKind baseline_kind =
        normalized.virtual_stages == 1
            ? ScheduleKind::OneFOneB
            : ScheduleKind::InterleavedOneFOneB;
    comparison.one_f_one_b_schedule =
        scheduler.generate(baseline_kind, ZeroBubbleVariant::H1);
    comparison.zero_bubble_schedule =
        scheduler.generate(ScheduleKind::ZeroBubble, variant);
    comparison.one_f_one_b =
        ScheduleValidator::evaluate(comparison.one_f_one_b_schedule);
    comparison.zero_bubble =
        ScheduleValidator::evaluate(comparison.zero_bubble_schedule);
    comparison.bubble_improvement =
        comparison.one_f_one_b.bubble_ratio -
        comparison.zero_bubble.bubble_ratio;
    comparison.strict_bubble_improvement =
        comparison.zero_bubble.bubble_ratio + kTimeEpsilon <
        comparison.one_f_one_b.bubble_ratio;
    comparison.requirement_satisfied =
        normalized.microbatches >= 2 * normalized.physical_stages &&
        comparison.one_f_one_b.valid && comparison.zero_bubble.valid &&
        comparison.strict_bubble_improvement;
    return comparison;
}

} // namespace zbs

#endif
