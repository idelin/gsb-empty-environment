#include "zero_bubble_scheduler.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iostream>
#include <numeric>
#include <string>
#include <vector>

namespace {

int failure_count = 0;

void check_impl(bool condition,
                const char* expression,
                const char* file,
                int line) {
    if (!condition) {
        ++failure_count;
        std::cerr << file << ":" << line << ": check failed: " << expression
                  << '\n';
    }
}

#define CHECK(expression) check_impl((expression), #expression, __FILE__, __LINE__)

const zbs::ComputeOp* find_operation(const zbs::Schedule& schedule,
                                     zbs::ComputeKind kind,
                                     int logical_stage,
                                     int microbatch) {
    for (const zbs::ComputeOp& operation : schedule.operations) {
        if (operation.kind == kind &&
            operation.logical_stage == logical_stage &&
            operation.microbatch == microbatch) {
            return &operation;
        }
    }
    return nullptr;
}

bool has_dependency(const zbs::Schedule& schedule, int before, int after) {
    for (const zbs::Dependency& dependency : schedule.dependencies) {
        if (dependency.predecessor == before && dependency.successor == after) {
            return true;
        }
    }
    return false;
}

bool has_partial_order(const zbs::Schedule& schedule,
                       zbs::ComputeKind before_kind,
                       int before_stage,
                       zbs::ComputeKind after_kind,
                       int after_stage,
                       int microbatch) {
    const zbs::ComputeOp* before =
        find_operation(schedule, before_kind, before_stage, microbatch);
    const zbs::ComputeOp* after =
        find_operation(schedule, after_kind, after_stage, microbatch);
    return before != nullptr && after != nullptr &&
           has_dependency(schedule, before->id, after->id);
}

zbs::PipelineConfig nonuniform_config(int physical_stages,
                                      int microbatches,
                                      int virtual_stages,
                                      double memory_limit,
                                      double p2p_latency) {
    zbs::PipelineConfig config;
    config.physical_stages = physical_stages;
    config.microbatches = microbatches;
    config.virtual_stages = virtual_stages;
    config.p2p_latency = p2p_latency;
    config.activation_memory = 1.0;
    config.residual_memory = 0.25;
    config.stages.resize(static_cast<std::size_t>(physical_stages));
    for (int rank = 0; rank < physical_stages; ++rank) {
        zbs::StageProfile& profile =
            config.stages[static_cast<std::size_t>(rank)];
        const double rank_value = static_cast<double>(rank);
        profile.forward_time = 1.35 - 0.11 * rank_value;
        profile.backward_input_time = 0.72 + 0.09 * rank_value;
        profile.backward_weight_time = 0.48 + 0.07 * rank_value;
        profile.memory_limit = memory_limit;
    }
    return config;
}

void check_all_peaks_within_limit(
    const zbs::PipelineConfig& config,
    const zbs::Evaluation& evaluation) {
    for (int rank = 0; rank < config.physical_stages; ++rank) {
        CHECK(evaluation.peak_memory[static_cast<std::size_t>(rank)] <=
              config.stages[static_cast<std::size_t>(rank)].memory_limit +
                  zbs::kTimeEpsilon);
    }
}

void test_nonuniform_zero_bubble() {
    const zbs::PipelineConfig config =
        nonuniform_config(4, 8, 1, 8.0, 0.15);
    zbs::Scheduler scheduler(config);
    const zbs::Schedule baseline = scheduler.generate_one_f_one_b();
    const zbs::Schedule zero_bubble =
        scheduler.generate_zero_bubble(zbs::ZeroBubbleVariant::H1);
    const zbs::Evaluation baseline_evaluation =
        zbs::ScheduleValidator::evaluate(baseline);
    const zbs::Evaluation zero_bubble_evaluation =
        zbs::ScheduleValidator::evaluate(zero_bubble);

    CHECK(baseline_evaluation.valid);
    CHECK(zero_bubble_evaluation.valid);
    CHECK(zero_bubble_evaluation.deadlock_free);
    CHECK(zero_bubble.metrics.makespan > 0.0);
    CHECK(zero_bubble.metrics.bubble_ratio >= 0.0);
    CHECK(zero_bubble.metrics.bubble_ratio < 1.0);
    check_all_peaks_within_limit(config, zero_bubble_evaluation);

    const int expected_compute = 3 * config.physical_stages * config.microbatches;
    CHECK(static_cast<int>(zero_bubble.operations.size()) == expected_compute);

    for (int stage = 0; stage + 1 < config.physical_stages; ++stage) {
        for (int micro = 0; micro < config.microbatches; ++micro) {
            CHECK(has_partial_order(zero_bubble,
                                    zbs::ComputeKind::Forward,
                                    stage,
                                    zbs::ComputeKind::Forward,
                                    stage + 1,
                                    micro));
            CHECK(has_partial_order(zero_bubble,
                                    zbs::ComputeKind::BackwardInput,
                                    stage + 1,
                                    zbs::ComputeKind::BackwardInput,
                                    stage,
                                    micro));
        }
    }
    for (int micro = 0; micro < config.microbatches; ++micro) {
        CHECK(has_partial_order(zero_bubble,
                                zbs::ComputeKind::Forward,
                                config.physical_stages - 1,
                                zbs::ComputeKind::BackwardInput,
                                config.physical_stages - 1,
                                micro));
        for (int stage = 0; stage < config.physical_stages; ++stage) {
            CHECK(has_partial_order(zero_bubble,
                                    zbs::ComputeKind::BackwardInput,
                                    stage,
                                    zbs::ComputeKind::BackwardWeight,
                                    stage,
                                    micro));
        }
    }

    const zbs::ZeroBubbleComparison comparison =
        zbs::ScheduleComparison::verify_zero_bubble_advantage(
            config, zbs::ZeroBubbleVariant::H1);
    CHECK(comparison.one_f_one_b.valid);
    CHECK(comparison.zero_bubble.valid);
    CHECK(comparison.strict_bubble_improvement);
    CHECK(comparison.requirement_satisfied);
}

void test_tight_memory_weight_fill_and_reclaim() {
    zbs::PipelineConfig config;
    config.physical_stages = 3;
    config.microbatches = 6;
    config.virtual_stages = 1;
    config.p2p_latency = 0.2;
    config.activation_memory = 1.0;
    config.residual_memory = 0.25;
    config.stages.resize(3U);
    for (std::size_t rank = 0; rank < config.stages.size(); ++rank) {
        config.stages[rank].forward_time = 1.0;
        config.stages[rank].backward_input_time = 0.8;
        config.stages[rank].backward_weight_time = 0.5;
        config.stages[rank].memory_limit = 2.0;
    }

    zbs::Scheduler scheduler(config);
    for (zbs::ZeroBubbleVariant variant :
         {zbs::ZeroBubbleVariant::H1, zbs::ZeroBubbleVariant::H2}) {
        const zbs::Schedule schedule = scheduler.generate_zero_bubble(variant);
        const zbs::Evaluation evaluation =
            zbs::ScheduleValidator::evaluate(schedule);
        CHECK(evaluation.valid);
        CHECK(schedule.metrics.weight_bubble_fills > 0);
        CHECK(schedule.metrics.early_memory_reclaims > 0);
        check_all_peaks_within_limit(config, evaluation);

        bool observed_early_weight = false;
        for (const zbs::ComputeOp& operation : schedule.operations) {
            if (operation.kind == zbs::ComputeKind::BackwardWeight &&
                operation.early_reclaim) {
                observed_early_weight = true;
            }
        }
        CHECK(observed_early_weight);
    }

    for (zbs::ZeroBubbleVariant variant :
         {zbs::ZeroBubbleVariant::H1, zbs::ZeroBubbleVariant::H2}) {
        const zbs::ZeroBubbleComparison comparison =
            zbs::ScheduleComparison::verify_zero_bubble_advantage(config,
                                                                 variant);
        CHECK(comparison.one_f_one_b.valid);
        CHECK(comparison.zero_bubble.valid);
        CHECK(comparison.strict_bubble_improvement);
        CHECK(comparison.requirement_satisfied);
    }
}

void test_interleaved_virtual_stages() {
    const zbs::PipelineConfig config =
        nonuniform_config(3, 6, 2, 6.0, 0.25);
    zbs::Scheduler scheduler(config);
    const zbs::Schedule interleaved =
        scheduler.generate_interleaved_one_f_one_b();
    const zbs::Schedule zero_bubble =
        scheduler.generate_zero_bubble(zbs::ZeroBubbleVariant::H1);
    const zbs::Schedule zero_bubble_h2 =
        scheduler.generate_zero_bubble(zbs::ZeroBubbleVariant::H2);

    CHECK(zbs::ScheduleValidator::evaluate(interleaved).valid);
    CHECK(zbs::ScheduleValidator::evaluate(zero_bubble).valid);
    CHECK(zbs::ScheduleValidator::evaluate(zero_bubble_h2).valid);

    const int logical_stages = config.logical_stages();
    CHECK(static_cast<int>(zero_bubble.operations.size()) ==
          3 * logical_stages * config.microbatches);
    for (int stage = 0; stage + 1 < logical_stages; ++stage) {
        for (int micro = 0; micro < config.microbatches; ++micro) {
            CHECK(has_partial_order(zero_bubble,
                                    zbs::ComputeKind::Forward,
                                    stage,
                                    zbs::ComputeKind::Forward,
                                    stage + 1,
                                    micro));
            CHECK(has_partial_order(zero_bubble,
                                    zbs::ComputeKind::BackwardInput,
                                    stage + 1,
                                    zbs::ComputeKind::BackwardInput,
                                    stage,
                                    micro));
        }
    }

    for (int logical_stage = 0; logical_stage < logical_stages; ++logical_stage) {
        const int rank = config.physical_stage_for_logical(logical_stage);
        const int chunk = config.chunk_for_logical(logical_stage);
        for (int micro = 0; micro < config.microbatches; ++micro) {
            const zbs::ComputeOp* forward =
                find_operation(zero_bubble,
                               zbs::ComputeKind::Forward,
                               logical_stage,
                               micro);
            CHECK(forward != nullptr);
            if (forward != nullptr) {
                CHECK(forward->physical_stage == rank);
                CHECK(forward->chunk == chunk);
            }
        }
    }

    for (zbs::ZeroBubbleVariant variant :
         {zbs::ZeroBubbleVariant::H1, zbs::ZeroBubbleVariant::H2}) {
        const zbs::ZeroBubbleComparison comparison =
            zbs::ScheduleComparison::verify_zero_bubble_advantage(config,
                                                                 variant);
        CHECK(comparison.strict_bubble_improvement);
        CHECK(comparison.requirement_satisfied);
    }
}

std::vector<std::vector<zbs::SyncCommStep>> safe_exchange_streams() {
    std::vector<std::vector<zbs::SyncCommStep>> streams(2U);
    streams[0].push_back(
        zbs::SyncCommStep{zbs::SyncStepKind::Send, 1, 0, 1, 0.0});
    streams[0].push_back(
        zbs::SyncCommStep{zbs::SyncStepKind::Recv, 2, 0, 1, 0.0});
    streams[1].push_back(
        zbs::SyncCommStep{zbs::SyncStepKind::Recv, 1, 1, 0, 0.0});
    streams[1].push_back(
        zbs::SyncCommStep{zbs::SyncStepKind::Send, 2, 1, 0, 0.0});
    return streams;
}

std::vector<std::vector<zbs::SyncCommStep>> deadlocked_exchange_streams() {
    std::vector<std::vector<zbs::SyncCommStep>> streams(2U);
    streams[0].push_back(
        zbs::SyncCommStep{zbs::SyncStepKind::Send, 1, 0, 1, 0.0});
    streams[0].push_back(
        zbs::SyncCommStep{zbs::SyncStepKind::Recv, 2, 0, 1, 0.0});
    streams[1].push_back(
        zbs::SyncCommStep{zbs::SyncStepKind::Send, 2, 1, 0, 0.0});
    streams[1].push_back(
        zbs::SyncCommStep{zbs::SyncStepKind::Recv, 1, 1, 0, 0.0});
    return streams;
}

void test_sync_p2p_deadlock_detection() {
    const zbs::SyncSimulationResult safe =
        zbs::SyncP2PSimulator::simulate(safe_exchange_streams(), 1.0);
    CHECK(safe.valid);
    CHECK(safe.ok);
    CHECK(!safe.deadlocked);
    CHECK(std::fabs(safe.makespan - 2.0) < zbs::kTimeEpsilon);
    CHECK(safe.rank_finish.size() == 2U);
    CHECK(std::fabs(safe.rank_finish[0] - 2.0) < zbs::kTimeEpsilon);
    CHECK(std::fabs(safe.rank_finish[1] - 2.0) < zbs::kTimeEpsilon);

    const zbs::SyncSimulationResult deadlocked =
        zbs::SyncP2PSimulator::simulate(deadlocked_exchange_streams(), 1.0);
    CHECK(deadlocked.valid);
    CHECK(!deadlocked.ok);
    CHECK(deadlocked.deadlocked);
    CHECK(deadlocked.deadlock.deadlocked);
    CHECK(deadlocked.deadlock.rank_cycle.size() >= 2U);
    CHECK(deadlocked.deadlock.transfer_cycle.size() >= 2U);
    const bool has_rank_zero =
        std::find(deadlocked.deadlock.rank_cycle.begin(),
                  deadlocked.deadlock.rank_cycle.end(),
                  0) != deadlocked.deadlock.rank_cycle.end();
    const bool has_rank_one =
        std::find(deadlocked.deadlock.rank_cycle.begin(),
                  deadlocked.deadlock.rank_cycle.end(),
                  1) != deadlocked.deadlock.rank_cycle.end();
    CHECK(has_rank_zero);
    CHECK(has_rank_one);
}

void test_validator_rejects_broken_precedence() {
    const zbs::PipelineConfig config =
        nonuniform_config(3, 6, 1, 6.0, 0.1);
    zbs::Scheduler scheduler(config);
    zbs::Schedule schedule =
        scheduler.generate_zero_bubble(zbs::ZeroBubbleVariant::H1);
    const zbs::ComputeOp* forward =
        find_operation(schedule, zbs::ComputeKind::Forward, 0, 0);
    const zbs::ComputeOp* backward =
        find_operation(schedule, zbs::ComputeKind::BackwardInput, 0, 0);
    CHECK(forward != nullptr);
    CHECK(backward != nullptr);
    if (forward != nullptr && backward != nullptr) {
        zbs::ComputeOp& mutable_backward =
            schedule.operations[static_cast<std::size_t>(backward->id)];
        mutable_backward.start = forward->start;
        mutable_backward.end =
            mutable_backward.start + mutable_backward.duration;
    }
    const zbs::Evaluation evaluation = zbs::ScheduleValidator::evaluate(schedule);
    CHECK(!evaluation.valid);
    CHECK(!evaluation.precedence_ok);
}

} // namespace

int main() {
    test_nonuniform_zero_bubble();
    test_tight_memory_weight_fill_and_reclaim();
    test_interleaved_virtual_stages();
    test_sync_p2p_deadlock_detection();
    test_validator_rejects_broken_precedence();

    if (failure_count != 0) {
        std::cerr << failure_count << " test assertion(s) failed\n";
        return 1;
    }
    std::cout << "all zero-bubble scheduler tests passed\n";
    return 0;
}
