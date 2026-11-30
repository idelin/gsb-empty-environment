#include "wf2q_scheduler.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

using wf2q::Dispatch;
using wf2q::Fixed128;
using wf2q::Microseconds;
using wf2q::NodeId;
using wf2q::QueueClass;
using wf2q::Scheduler;
using wf2q::SchedulerConfig;
using wf2q::SectorCount;

int failures = 0;

void check(bool condition, const std::string& message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message.c_str());
        ++failures;
    }
}

bool near(double actual, double expected, double tolerance) {
    return std::fabs(actual - expected) <= tolerance;
}

double relative_error(SectorCount actual, SectorCount expected) {
    const double a = static_cast<double>(actual);
    const double e = static_cast<double>(expected);
    if (e == 0.0) {
        return a == 0.0 ? 0.0 : 1.0;
    }
    return std::fabs(a - e) / e;
}

SchedulerConfig fixed_budget_config(SectorCount budget) {
    SchedulerConfig config;
    config.min_budget = budget;
    config.initial_budget = budget;
    config.max_budget = budget;
    config.adaptive_budget = false;
    config.idle_slice_us = 0;
    return config;
}

void run_until(Scheduler& scheduler, SectorCount target, SectorCount enqueue_chunk) {
    SectorCount total = 0;
    Microseconds now = 0;
    std::uint64_t guard = 0;
    while (total < target && guard < 20000000U) {
        const Dispatch grant = scheduler.dispatch(now);
        if (grant.status == wf2q::DispatchStatus::IdleWait) {
            now = grant.deadline_us;
            ++guard;
            continue;
        }
        if (!grant.ready()) {
            check(false, "scheduler returned NoWork while all queues were backlogged");
            return;
        }

        const wf2q::NodeInfo before = scheduler.info(grant.queue);
        now += grant.max_sectors;
        const SectorCount served = scheduler.consume(grant.queue, grant.max_sectors, now);
        check(served > 0, "consume accepted zero sectors for a ready grant");
        total += served;
        ++guard;

        if (before.pending <= served && before.pending < enqueue_chunk) {
            scheduler.enqueue(grant.queue, enqueue_chunk, 0, now);
        }
    }
    check(guard < 20000000U, "scheduler progress guard exceeded");
}

void test_weighted_long_term_fairness() {
    constexpr SectorCount kTarget = 3000000;
    constexpr SectorCount kQuantum = 1024;

    Scheduler scheduler(fixed_budget_config(kQuantum));
    const NodeId q1 = scheduler.create_queue(wf2q::kRootNode, 1, QueueClass::Async, "w1");
    const NodeId q2 = scheduler.create_queue(wf2q::kRootNode, 2, QueueClass::Async, "w2");
    const NodeId q3 = scheduler.create_queue(wf2q::kRootNode, 5, QueueClass::Async, "w5");

    scheduler.enqueue(q1, 4000000, 0, 0);
    scheduler.enqueue(q2, 4000000, 0, 0);
    scheduler.enqueue(q3, 4000000, 0, 0);

    run_until(scheduler, kTarget, 4000000);

    const SectorCount s1 = scheduler.info(q1).total_served;
    const SectorCount s2 = scheduler.info(q2).total_served;
    const SectorCount s3 = scheduler.info(q3).total_served;
    const SectorCount total = s1 + s2 + s3;
    const double expected1 = static_cast<double>(total) / 8.0;
    const double expected2 = 2.0 * static_cast<double>(total) / 8.0;
    const double expected3 = 5.0 * static_cast<double>(total) / 8.0;

    check(relative_error(s1, static_cast<SectorCount>(expected1)) < 0.02,
          "weight=1 long-term throughput is outside 2%");
    check(relative_error(s2, static_cast<SectorCount>(expected2)) < 0.02,
          "weight=2 long-term throughput is outside 2%");
    check(relative_error(s3, static_cast<SectorCount>(expected3)) < 0.02,
          "weight=5 long-term throughput is outside 2%");
    check(total >= kTarget, "weighted fairness target was not reached");
}

void test_adaptive_budget_fairness() {
    constexpr SectorCount kTarget = 3000000;
    SchedulerConfig config;
    config.min_budget = 64;
    config.initial_budget = 128;
    config.max_budget = 4096;
    config.adaptive_budget = true;
    config.target_slice_us = 200.0;
    config.idle_slice_us = 0;

    Scheduler scheduler(config);
    const NodeId q1 = scheduler.create_queue(wf2q::kRootNode, 1, QueueClass::Async, "a1");
    const NodeId q2 = scheduler.create_queue(wf2q::kRootNode, 2, QueueClass::Async, "a2");
    const NodeId q3 = scheduler.create_queue(wf2q::kRootNode, 5, QueueClass::Async, "a5");

    scheduler.enqueue(q1, 4000000, 0, 0);
    scheduler.enqueue(q2, 4000000, 0, 0);
    scheduler.enqueue(q3, 4000000, 0, 0);
    run_until(scheduler, kTarget, 0);

    const SectorCount s1 = scheduler.info(q1).total_served;
    const SectorCount s2 = scheduler.info(q2).total_served;
    const SectorCount s3 = scheduler.info(q3).total_served;
    const SectorCount total = s1 + s2 + s3;
    check(relative_error(s1, total / 8U) < 0.02,
          "adaptive weight=1 throughput is outside 2%");
    check(relative_error(s2, (2U * total) / 8U) < 0.02,
          "adaptive weight=2 throughput is outside 2%");
    check(relative_error(s3, (5U * total) / 8U) < 0.02,
          "adaptive weight=5 throughput is outside 2%");
    check(scheduler.info(q1).current_budget >= config.min_budget,
          "adaptive budget fell below the configured floor");
    check(scheduler.info(q3).current_budget <= config.max_budget,
          "adaptive budget exceeded the configured ceiling");
}

void test_early_requeue_settles_actual_service() {
    constexpr SectorCount kQuantum = 256;
    Scheduler scheduler(fixed_budget_config(kQuantum));
    const NodeId q1 = scheduler.create_queue(wf2q::kRootNode, 1, QueueClass::Async, "early");
    const NodeId q2 = scheduler.create_queue(wf2q::kRootNode, 1, QueueClass::Async, "peer");

    scheduler.enqueue(q1, 1000000, 0, 0);
    scheduler.enqueue(q2, 1000000, 0, 0);

    const Dispatch first = scheduler.dispatch(0);
    check(first.ready() && first.queue == q1, "first dispatch should select the low id queue");
    const SectorCount charged = scheduler.consume(q1, 40, 0);
    check(charged == 40, "early service charge mismatch");

    scheduler.yield(q1, 0);
    const wf2q::NodeInfo after = scheduler.info(q1);
    check(after.start_time == Fixed128::from_ratio(40, 1),
          "early exit must advance start by served/weight, not by the full budget");
    check(after.start_time == Fixed128::from_ratio(40, 1),
          "early exit start tag was charged with unused budget");
    check(after.remaining_budget == kQuantum,
          "early exit should open a fresh adaptive round after settlement");
    check(after.next_start_time == Fixed128::from_ratio(40, 1),
          "next start tag lost the exact virtual service charge");

    const Dispatch second = scheduler.dispatch(0);
    check(second.ready() && second.queue == q2,
          "peer queue should run after an early-yielding queue is requeued");

    run_until(scheduler, 400000, 0);

    const SectorCount s1 = scheduler.info(q1).total_served;
    const SectorCount s2 = scheduler.info(q2).total_served;
    const SectorCount total = s1 + s2;
    check(relative_error(s1, total / 2U) < 0.02,
          "early exit damaged equal-weight long-term fairness");
    check(relative_error(s2, total / 2U) < 0.02,
          "peer throughput diverged after early exit");
}

void test_early_exit_does_not_roll_back_finish_time() {
    SchedulerConfig config;
    config.min_budget = 64;
    config.initial_budget = 256;
    config.max_budget = 4096;
    config.adaptive_budget = true;
    config.target_slice_us = 0.0;
    config.idle_slice_us = 0;

    Scheduler scheduler(config);
    const NodeId q1 = scheduler.create_queue(wf2q::kRootNode, 1, QueueClass::Async, "q1");
    const NodeId q2 = scheduler.create_queue(wf2q::kRootNode, 1, QueueClass::Async, "q2");
    scheduler.enqueue(q1, 1000000, 0, 0);
    scheduler.enqueue(q2, 1000000, 0, 0);

    const Dispatch first = scheduler.dispatch(0);
    check(first.ready() && first.queue == q1, "finish rollback test initial selection mismatch");
    const Fixed128 finish_before = scheduler.info(q1).finish_time;
    check(scheduler.consume(q1, 40, 0) == 40, "finish rollback test initial charge mismatch");
    scheduler.yield(q1, 0);

    const wf2q::NodeInfo after = scheduler.info(q1);
    check(after.start_time == Fixed128::from_ratio(40, 1),
          "finish rollback test lost actual service settlement");
    check(after.finish_time >= finish_before,
          "early exit rolled the active queue finish time backwards");
    check(after.current_budget == 216,
          "active early exit should retain the unconsumed budget portion");
}

void test_sync_read_idling_continuation_and_timeout() {
    SchedulerConfig config = fixed_budget_config(1000);
    config.idle_slice_us = 500;
    config.lba_continuity_threshold = 64;

    Scheduler scheduler(config);
    const NodeId read = scheduler.create_queue(wf2q::kRootNode, 1,
                                               QueueClass::SyncSequentialRead, "seq-read");
    const NodeId async = scheduler.create_queue(wf2q::kRootNode, 1,
                                                QueueClass::Async, "async");

    scheduler.enqueue(read, 100, 0, 0);
    scheduler.enqueue(async, 100000, 0, 0);

    const Dispatch first = scheduler.dispatch(0);
    check(first.ready() && first.queue == read, "sync read should win the initial tie");
    check(scheduler.consume(read, 100, 0) == 100, "sync read first charge mismatch");
    check(scheduler.is_idling(read), "sync read did not enter anticipation on temporary emptiness");

    const Dispatch waiting = scheduler.dispatch(100);
    check(waiting.waiting() && waiting.queue == read && waiting.deadline_us == 500,
          "idling grant did not expose the anticipation deadline");

    scheduler.enqueue(read, 50, 100, 200);
    check(!scheduler.is_idling(read), "contiguous arrival failed to end anticipation");

    const Dispatch resumed = scheduler.dispatch(200);
    check(resumed.ready() && resumed.queue == read,
          "contiguous arrival should resume the same sync read queue");
    check(resumed.max_sectors == 50,
          "resumed grant should be limited by the newly arrived sectors");
    check(scheduler.consume(read, 50, 250) == 50,
          "resumed sync read charge mismatch");

    const wf2q::NodeInfo continued = scheduler.info(read);
    check(continued.served_in_round == 150,
          "contiguous continuation must reuse the remaining budget, not start a new round");
    check(continued.current_budget == 1000,
          "contiguous continuation changed the round budget");
    check(continued.remaining_budget == 850,
          "contiguous continuation did not preserve the remaining budget");
    check(scheduler.is_idling(read), "second temporary emptiness did not re-enter anticipation");

    const Dispatch timeout = scheduler.dispatch(1000);
    check(timeout.ready() && timeout.queue == async,
          "idle timeout must settle and switch to the other queue");
    check(!scheduler.is_idling(read), "idle timeout did not clear anticipation");
}

void test_noncontiguous_arrival_aborts_idling() {
    SchedulerConfig config = fixed_budget_config(1000);
    config.idle_slice_us = 500;
    config.lba_continuity_threshold = 64;

    Scheduler scheduler(config);
    const NodeId read = scheduler.create_queue(wf2q::kRootNode, 1,
                                               QueueClass::SyncSequentialRead, "seq-read");
    const NodeId async = scheduler.create_queue(wf2q::kRootNode, 1,
                                                QueueClass::Async, "async");

    scheduler.enqueue(read, 100, 0, 0);
    scheduler.enqueue(async, 100000, 0, 0);

    const Dispatch first = scheduler.dispatch(0);
    check(first.ready() && first.queue == read, "non-contiguous test initial selection mismatch");
    check(scheduler.consume(read, 100, 0) == 100, "non-contiguous test initial charge mismatch");
    check(scheduler.is_idling(read), "non-contiguous test did not enter anticipation");

    scheduler.enqueue(read, 20, 1000, 100);
    const wf2q::NodeInfo read_info = scheduler.info(read);
    check(!scheduler.is_idling(read), "far LBA request did not abort anticipation");
    check(read_info.start_time == Fixed128::from_ratio(100, 1),
          "aborted anticipation must settle the actual 100 sectors");

    const Dispatch next = scheduler.dispatch(100);
    check(next.ready() && next.queue == async,
          "far LBA request should return control to the competing queue");
}

struct FairnessSample {
    SectorCount q1 = 0;
    SectorCount q2 = 0;
};

FairnessSample run_nested(Scheduler& scheduler, NodeId a1, NodeId a2,
                          SectorCount target, Microseconds& now) {
    FairnessSample sample;
    SectorCount total = 0;
    std::uint64_t guard = 0;
    while (total < target && guard < 20000000U) {
        const Dispatch grant = scheduler.dispatch(now);
        if (!grant.ready()) {
            check(false, "nested scheduler returned NoWork with backlog");
            break;
        }
        const SectorCount served = scheduler.consume(grant.queue, grant.max_sectors, now);
        check(served > 0, "nested consume accepted zero sectors");
        total += served;
        now += served;
        if (grant.queue == a1 || grant.queue == a2) {
            sample.q1 += served;
        } else {
            sample.q2 += served;
        }
        ++guard;
    }
    check(guard < 20000000U, "nested scheduler progress guard exceeded");
    return sample;
}

void test_three_level_cgroup_hierarchy() {
    constexpr SectorCount kQuantum = 1024;
    Scheduler scheduler(fixed_budget_config(kQuantum));

    const NodeId tenant_a = scheduler.create_group(wf2q::kRootNode, 1, "tenant-a");
    const NodeId service_a = scheduler.create_group(tenant_a, 1, "service-a");
    const NodeId workload_a = scheduler.create_group(service_a, 1, "workload-a");
    const NodeId a1 = scheduler.create_queue(workload_a, 1, QueueClass::Async, "a1");
    const NodeId a2 = scheduler.create_queue(workload_a, 1, QueueClass::Async, "a2");

    const NodeId tenant_b = scheduler.create_group(wf2q::kRootNode, 2, "tenant-b");
    const NodeId service_b = scheduler.create_group(tenant_b, 1, "service-b");
    const NodeId workload_b = scheduler.create_group(service_b, 1, "workload-b");
    const NodeId b1 = scheduler.create_queue(workload_b, 1, QueueClass::Async, "b1");
    const NodeId b2 = scheduler.create_queue(workload_b, 1, QueueClass::Async, "b2");

    scheduler.enqueue(a1, 3000000, 0, 0);
    scheduler.enqueue(a2, 3000000, 0, 0);
    scheduler.enqueue(b1, 3000000, 0, 0);
    scheduler.enqueue(b2, 3000000, 0, 0);

    Microseconds now = 0;
    const FairnessSample sample = run_nested(scheduler, a1, a2, 3000000, now);
    const SectorCount total = sample.q1 + sample.q2;
    const SectorCount expected_a = total / 3U;
    const SectorCount expected_b = (2U * total) / 3U;
    check(relative_error(sample.q1, expected_a) < 0.02,
          "weight=1 tenant throughput is outside 2% in three-level tree");
    check(relative_error(sample.q2, expected_b) < 0.02,
          "weight=2 tenant throughput is outside 2% in three-level tree");

    const SectorCount a1s = scheduler.info(a1).total_served;
    const SectorCount a2s = scheduler.info(a2).total_served;
    const SectorCount b1s = scheduler.info(b1).total_served;
    const SectorCount b2s = scheduler.info(b2).total_served;
    check(relative_error(a1s, a2s) < 0.02,
          "equal-weight siblings under service-a diverged");
    check(relative_error(b1s, b2s) < 0.02,
          "equal-weight siblings under service-b diverged");

    const Dispatch next = scheduler.dispatch(now);
    check(next.ready(), "nested scheduler lost runnable work");
    const std::vector<NodeId>& path = scheduler.last_dispatch_path();
    check(path.size() == 4,
          "three-level dispatch path should contain tenant, service, workload and queue");
    if (path.size() == 4) {
        check(path[0] == tenant_a || path[0] == tenant_b,
              "dispatch path does not start at a tenant group");
        check(path[1] == service_a || path[1] == service_b,
              "dispatch path does not traverse a service group");
        check(path[2] == workload_a || path[2] == workload_b,
              "dispatch path does not traverse a workload group");
    }
    scheduler.yield(next.queue, now);

    const Fixed128 v_before = scheduler.virtual_time();
    const Fixed128 a_start_before = scheduler.info(tenant_a).start_time;
    const Fixed128 b_start_before = scheduler.info(tenant_b).start_time;

    check(scheduler.remove_node(a2, now), "failed to remove an active nested queue");
    scheduler.set_weight(service_b, 3, now);
    const NodeId b3 = scheduler.create_queue(workload_b, 1, QueueClass::Async, "b3");
    scheduler.enqueue(b3, 500000, 0, now);

    check(scheduler.virtual_time() >= v_before,
          "global virtual clock moved backwards after dynamic hierarchy changes");
    check(scheduler.info(tenant_a).start_time >= a_start_before,
          "tenant-a virtual start moved backwards after topology change");
    check(scheduler.info(tenant_b).start_time >= b_start_before,
          "tenant-b virtual start moved backwards after weight change");

    Microseconds after = now;
    std::uint64_t dynamic_guard = 0;
    while (scheduler.info(b3).total_served == 0 && dynamic_guard < 200000U) {
        const Dispatch dynamic = scheduler.dispatch(after);
        if (!dynamic.ready()) {
            check(false, "no runnable queue after dynamic topology update");
            break;
        }
        const SectorCount served = scheduler.consume(dynamic.queue, dynamic.max_sectors, after);
        check(served > 0, "dynamic topology consume accepted zero sectors");
        after += served;
        ++dynamic_guard;
    }
    check(dynamic_guard < 200000U, "dynamic topology progress guard exceeded");
    check(scheduler.info(b3).total_served > 0,
          "dynamically added child queue never received service");
}

void test_fixed_point_precision() {
    const Fixed128 one_third = Fixed128::from_ratio(1, 3);
    const Fixed128 two_thirds = Fixed128::from_ratio(2, 3);
    check(one_third < two_thirds, "fixed-point comparison failed");
    check(near(one_third.to_double(), 1.0 / 3.0, 1e-15),
          "fixed-point precision is insufficient");
    check(Fixed128::from_ratio(7, 1) == Fixed128::from_integer(7),
          "fixed-point integer conversion mismatch");
}

void test_midstream_weight_change_preserves_fairness() {
    constexpr SectorCount kQuantum = 1024;
    Scheduler scheduler(fixed_budget_config(kQuantum));
    const NodeId q1 = scheduler.create_queue(wf2q::kRootNode, 1, QueueClass::Async, "w1");
    const NodeId q2 = scheduler.create_queue(wf2q::kRootNode, 1, QueueClass::Async, "w1b");
    scheduler.enqueue(q1, 6000000, 0, 0);
    scheduler.enqueue(q2, 6000000, 0, 0);

    run_until(scheduler, 200000, 0);
    const SectorCount before1 = scheduler.info(q1).total_served;
    const SectorCount before2 = scheduler.info(q2).total_served;
    const Fixed128 v_before = scheduler.virtual_time();
    const Fixed128 s1_before = scheduler.info(q1).start_time;
    const Fixed128 s2_before = scheduler.info(q2).start_time;

    scheduler.set_weight(q2, 3, 200000);
    check(scheduler.virtual_time() >= v_before,
          "virtual clock moved backwards during weight change");
    check(scheduler.info(q1).start_time >= s1_before,
          "peer start tag moved backwards during weight change");
    check(scheduler.info(q2).start_time >= s2_before,
          "changed queue start tag moved backwards during weight change");

    run_until(scheduler, 2000000, 0);
    const SectorCount delta1 = scheduler.info(q1).total_served - before1;
    const SectorCount delta2 = scheduler.info(q2).total_served - before2;
    const SectorCount delta_total = delta1 + delta2;
    check(relative_error(delta1, delta_total / 4U) < 0.03,
          "weight=1 flow did not converge after peer weight change");
    check(relative_error(delta2, (3U * delta_total) / 4U) < 0.03,
          "weight=3 flow did not converge after peer weight change");
}

void test_group_weight_recalculation() {
    constexpr SectorCount kQuantum = 1024;
    Scheduler scheduler(fixed_budget_config(kQuantum));
    const NodeId g1 = scheduler.create_group(wf2q::kRootNode, 1, "g1");
    const NodeId g2 = scheduler.create_group(wf2q::kRootNode, 1, "g2");
    const NodeId q1 = scheduler.create_queue(g1, 1, QueueClass::Async, "q1");
    const NodeId q2 = scheduler.create_queue(g2, 1, QueueClass::Async, "q2");
    scheduler.enqueue(q1, 6000000, 0, 0);
    scheduler.enqueue(q2, 6000000, 0, 0);

    run_until(scheduler, 200000, 0);
    const SectorCount before1 = scheduler.info(q1).total_served;
    const SectorCount before2 = scheduler.info(q2).total_served;
    const Fixed128 g1_start = scheduler.info(g1).start_time;
    const Fixed128 g2_start = scheduler.info(g2).start_time;

    scheduler.set_weight(g2, 4, 200000);
    check(scheduler.info(g1).start_time >= g1_start,
          "untouched group start moved backwards after peer group reweight");
    check(scheduler.info(g2).start_time >= g2_start,
          "reweighted group start moved backwards");

    run_until(scheduler, 2000000, 0);
    const SectorCount delta1 = scheduler.info(q1).total_served - before1;
    const SectorCount delta2 = scheduler.info(q2).total_served - before2;
    const SectorCount delta_total = delta1 + delta2;
    check(relative_error(delta1, delta_total / 5U) < 0.03,
          "group weight=1 did not converge after ancestor reweight");
    check(relative_error(delta2, (4U * delta_total) / 5U) < 0.03,
          "group weight=4 did not converge after ancestor reweight");
}

void test_active_subtree_removal() {
    constexpr SectorCount kQuantum = 1024;
    Scheduler scheduler(fixed_budget_config(kQuantum));
    const NodeId doomed = scheduler.create_group(wf2q::kRootNode, 1, "doomed");
    const NodeId d1 = scheduler.create_queue(doomed, 1, QueueClass::Async, "d1");
    const NodeId d2 = scheduler.create_queue(doomed, 1, QueueClass::Async, "d2");
    const NodeId survivor = scheduler.create_queue(wf2q::kRootNode, 1, QueueClass::Async, "survivor");
    scheduler.enqueue(d1, 1000000, 0, 0);
    scheduler.enqueue(d2, 1000000, 0, 0);
    scheduler.enqueue(survivor, 1000000, 0, 0);

    run_until(scheduler, 100000, 0);
    const Fixed128 v_before = scheduler.virtual_time();
    const SectorCount survivor_before = scheduler.info(survivor).total_served;
    check(scheduler.remove_node(doomed, 100000),
          "failed to remove an active group subtree");
    check(scheduler.virtual_time() >= v_before,
          "global virtual clock moved backwards after subtree removal");
    check(scheduler.node_count() == 1,
          "subtree removal left unexpected live nodes");

    std::uint64_t guard = 0;
    Microseconds now = 100000;
    while (scheduler.info(survivor).total_served < survivor_before + 100000 &&
           guard < 200000U) {
        const Dispatch grant = scheduler.dispatch(now);
        if (!grant.ready()) {
            check(false, "survivor queue was not runnable after subtree removal");
            break;
        }
        check(grant.queue == survivor,
              "removed subtree continued to receive dispatch");
        const SectorCount served = scheduler.consume(grant.queue, grant.max_sectors, now);
        now += served;
        ++guard;
    }
    check(guard < 200000U, "subtree removal progress guard exceeded");
}

}  // namespace

int main() {
    test_fixed_point_precision();
    test_weighted_long_term_fairness();
    test_adaptive_budget_fairness();
    test_early_requeue_settles_actual_service();
    test_early_exit_does_not_roll_back_finish_time();
    test_sync_read_idling_continuation_and_timeout();
    test_noncontiguous_arrival_aborts_idling();
    test_three_level_cgroup_hierarchy();
    test_midstream_weight_change_preserves_fairness();
    test_group_weight_recalculation();
    test_active_subtree_removal();

    if (failures == 0) {
        std::printf("all wf2q scheduler tests passed\n");
        return 0;
    }
    std::fprintf(stderr, "%d wf2q scheduler test(s) failed\n", failures);
    return 1;
}
