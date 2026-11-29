#include "bfq/bfq_scheduler.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>

namespace {

int failures = 0;

void check(bool condition, std::string_view message)
{
    if (condition)
        return;
    ++failures;
    std::cerr << "FAIL: " << message << '\n';
}

void check_near(
    bfq::VirtualTime actual,
    bfq::VirtualTime expected,
    bfq::VirtualTime tolerance,
    std::string_view message)
{
    if (std::fabs(actual - expected) <= tolerance)
        return;
    ++failures;
    std::cerr << "FAIL: " << message << " (actual="
              << static_cast<double>(actual) << ", expected="
              << static_cast<double>(expected) << ")\n";
}

bfq::SchedulerConfig fixed_config(bfq::SectorCount budget)
{
    bfq::SchedulerConfig config;
    config.default_budget = budget;
    config.min_budget = budget;
    config.max_budget = budget;
    config.budget_increase_step = 0;
    config.budget_decrease_step = 0;
    config.adaptive_budget = false;
    config.weight_raise_coefficient = 1;
    config.weight_raise_duration_us = 0;
    config.low_frequency_gap_us = 0;
    config.think_time_threshold_us = 0;
    config.idling_slice_us = 0;
    config.enable_idling = false;
    config.high_speed_no_queueing_penalty = false;
    config.budget_timeout_us = 0;
    return config;
}

bfq::QueueConfig queue_config(
    std::string name,
    bfq::Weight weight,
    bool synchronous = false,
    bool sequential = false,
    bool interactive = false)
{
    bfq::QueueConfig config;
    config.name = std::move(name);
    config.weight = weight;
    config.synchronous = synchronous;
    config.sequential = sequential;
    config.interactive = interactive;
    return config;
}

bfq::IoRequest request(
    bfq::SectorCount sectors,
    bool synchronous,
    bool sequential)
{
    bfq::IoRequest io;
    io.sectors = sectors;
    io.synchronous = synchronous;
    io.sequential = sequential;
    io.read = true;
    return io;
}

void test_wf2q_tags_and_eligible_selection()
{
    bfq::BfqScheduler scheduler(fixed_config(100));
    const bfq::QueueId first = scheduler.add_queue(queue_config("first", 1));
    const bfq::QueueId second = scheduler.add_queue(queue_config("second", 2));

    check(scheduler.enqueue(first, request(1000, false, false), 0),
          "enqueue first queue");
    check(scheduler.enqueue(second, request(1000, false, false), 0),
          "enqueue second queue");

    const bfq::Decision initial = scheduler.next(0);
    check(initial.kind == bfq::DecisionKind::service,
          "initial decision is service");
    check(initial.queue == second, "smallest virtual finish is selected first");

    const auto second_before = scheduler.snapshot(second);
    check(second_before.has_value(), "second snapshot exists");
    check_near(second_before->finish, 50.0L, 1e-12L,
               "finish tag is budget divided by weight");

    check(scheduler.charge(second, 100, 0) == 100,
          "second queue consumes its budget");
    const auto first_after = scheduler.snapshot(first);
    const auto second_after = scheduler.snapshot(second);
    check(first_after.has_value() && second_after.has_value(),
          "queue snapshots remain available");
    check_near(second_after->start, 50.0L, 1e-12L,
               "reactivation start respects the previous finish");
    check_near(second_after->finish, 100.0L, 1e-12L,
               "new finish includes the next budget");
}

void test_actual_sector_settlement_has_no_penalty()
{
    bfq::BfqScheduler scheduler(fixed_config(100));
    const bfq::QueueId short_queue =
        scheduler.add_queue(queue_config("short", 1));
    const bfq::QueueId long_queue =
        scheduler.add_queue(queue_config("long", 1));

    check(scheduler.enqueue(short_queue, request(10, false, false), 0),
          "enqueue short request");
    check(scheduler.enqueue(long_queue, request(1000, false, false), 0),
          "enqueue long request");
    check(scheduler.pick_next(0) == short_queue,
          "short queue is selected first");
    check(scheduler.charge(short_queue, 10, 0) == 10,
          "short queue consumes actual sectors");

    const auto settled = scheduler.snapshot(short_queue);
    check(settled.has_value(), "settled snapshot exists");
    check(settled->last_round_actual_sectors == 10,
          "settlement records actual sectors");
    check_near(settled->last_settled_finish, 10.0L, 1e-12L,
               "finish is settled from actual, not allocated, sectors");
    check(settled->last_settled_finish < 20.0L,
          "unused budget does not remain in the finish tag");

    check(scheduler.enqueue(short_queue, request(10, false, false), 1000),
          "re-enqueue short queue");
    const auto reactivated = scheduler.snapshot(short_queue);
    check(reactivated.has_value(), "reactivated snapshot exists");
    check_near(reactivated->start, 10.0L, 1e-12L,
               "next start uses the actual-sector finish");
    check(reactivated->start < 20.0L,
          "queue is not punished for its unused budget");
}

void test_budget_timeout_uses_actual_sectors()
{
    bfq::BfqScheduler scheduler(fixed_config(100));
    const bfq::QueueId queue = scheduler.add_queue(queue_config("timeout", 1));
    check(scheduler.enqueue(queue, request(200, false, false), 0),
          "enqueue timeout test request");
    check(scheduler.pick_next(0) == queue,
          "timeout test queue is selected");
    check(scheduler.charge(queue, 15, 5) == 15,
          "timeout test queue partially consumes its budget");
    check(scheduler.budget_timeout(queue, 20),
          "budget timeout closes the active round");

    const auto snapshot = scheduler.snapshot(queue);
    check(snapshot.has_value(), "timeout snapshot exists");
    check(snapshot->last_round_actual_sectors == 15,
          "timeout settlement records actual sectors");
    check_near(snapshot->last_settled_finish, 15.0L, 1e-12L,
               "timeout finish uses actual sectors");
    check(snapshot->backlogged,
          "pending timeout queue is reactivated");
    check_near(snapshot->start, 15.0L, 1e-12L,
               "timeout reactivation start uses actual-sector settlement");
    check(snapshot->start < 20.0L,
          "timeout does not charge the initial budget");
    check(scheduler.stats().budget_timeouts == 1,
          "budget timeout statistic is updated");
}

void test_adaptive_budget()
{
    bfq::SchedulerConfig config = fixed_config(64);
    config.min_budget = 32;
    config.max_budget = 128;
    config.default_budget = 64;
    config.budget_increase_step = 32;
    config.budget_decrease_step = 16;
    config.adaptive_budget = true;
    bfq::BfqScheduler scheduler(config);

    const bfq::QueueId sequential =
        scheduler.add_queue(queue_config("sequential", 100, true, true));
    check(scheduler.enqueue(sequential, 64, 0), "enqueue sequential request");
    check(scheduler.pick_next(0) == sequential, "sequential queue selected");
    check(scheduler.charge(sequential, 64, 0) == 64,
          "sequential queue consumes budget");
    auto snapshot = scheduler.snapshot(sequential);
    check(snapshot.has_value() && snapshot->budget == 96,
          "sequential round increases the next budget");

    check(scheduler.enqueue(sequential, 96, 10), "enqueue larger request");
    check(scheduler.pick_next(10) == sequential, "sequential queue selected again");
    check(scheduler.charge(sequential, 96, 10) == 96,
          "sequential queue consumes enlarged budget");
    snapshot = scheduler.snapshot(sequential);
    check(snapshot.has_value() && snapshot->budget == 128,
          "sequential budget is capped at max_budget");

    const bfq::QueueId random =
        scheduler.add_queue(queue_config("random", 100, false, false));
    check(scheduler.enqueue(random, 64, 20), "enqueue random request");
    check(scheduler.pick_next(20) == random, "random queue selected");
    check(scheduler.charge(random, 64, 20) == 64,
          "random queue consumes budget");
    snapshot = scheduler.snapshot(random);
    check(snapshot.has_value() && snapshot->budget == 48,
          "random round decreases the next budget");
}

void test_weight_raising_and_smooth_fallback()
{
    bfq::SchedulerConfig config = fixed_config(100);
    config.weight_raise_coefficient = 8;
    config.weight_raise_duration_us = 10000;
    config.low_frequency_gap_us = 1000;
    bfq::BfqScheduler scheduler(config);

    const bfq::QueueId bulk =
        scheduler.add_queue(queue_config("bulk", 5, false, false, true));
    const bfq::QueueId interactive =
        scheduler.add_queue(queue_config("interactive", 1, false, false, true));

    check(scheduler.enqueue(bulk, request(1000, false, false), 0),
          "enqueue bulk queue");
    check(scheduler.pick_next(0) == bulk,
          "bulk queue starts service before the burst");
    check(scheduler.charge(bulk, 10, 0) == 10,
          "bulk queue consumes part of its budget");
    check(scheduler.enqueue(interactive, request(1000, true, false), 1),
          "enqueue synchronous burst");

    auto boosted = scheduler.snapshot(interactive);
    check(boosted.has_value(), "boosted snapshot exists");
    check(boosted->weight_raised, "synchronous burst enters weight raising");
    check(boosted->effective_weight == 8,
          "effective weight is multiplied by wr_coeff");
    check_near(boosted->finish, 14.5L, 1e-12L,
               "boosted finish reflects the raised weight");

    const bfq::Decision decision = scheduler.next(1);
    check(decision.kind == bfq::DecisionKind::service,
          "boosted decision is service");
    check(decision.queue == interactive,
          "weight raising preempts the bulk queue");

    check(scheduler.charge(interactive, 20, 2) == 20,
          "boosted queue consumes a partial budget");
    scheduler.expire_weight_raises(10001);

    const auto fallen = scheduler.snapshot(interactive);
    check(fallen.has_value(), "fallback snapshot exists");
    check(!fallen->weight_raised, "weight raising expires");
    check(fallen->effective_weight == 1,
          "effective weight returns to the original weight");
    check_near(fallen->finish, 84.5L, 1e-12L,
               "fallback preserves work done at the raised weight");
    check(fallen->finish < 100.0L,
          "fallback does not retroactively punish served sectors");
    check(scheduler.pick_next(10001) == bulk,
          "bulk queue resumes after the boost expires");
    check(scheduler.stats().weight_raise_activations >= 1,
          "weight raising statistic is updated");
}

void test_queue_idling_and_random_bypass()
{
    bfq::SchedulerConfig config = fixed_config(64);
    config.enable_idling = true;
    config.idling_slice_us = 4000;
    config.think_time_threshold_us = 20000;
    config.weight_raise_duration_us = 0;
    bfq::BfqScheduler scheduler(config);

    bfq::QueueConfig sequential_config =
        queue_config("sequential", 100, true, true);
    sequential_config.think_time_us = 1000;
    const bfq::QueueId sequential = scheduler.add_queue(sequential_config);
    check(scheduler.enqueue(sequential, 8, 0), "enqueue idling request");
    check(scheduler.pick_next(0) == sequential, "idling queue selected");
    check(scheduler.charge(sequential, 8, 100) == 8,
          "idling queue completes its request");

    const bfq::Decision idle = scheduler.next(100);
    check(idle.kind == bfq::DecisionKind::idle,
          "synchronous sequential queue enters idling");
    check(idle.queue == sequential, "idling decision names the queue");
    check(idle.until_us == 4100, "idling window matches idling_slice");

    check(scheduler.enqueue(sequential, 8, 2000),
          "next sequential request arrives inside the idling window");
    check(!scheduler.idling(), "arrival cancels the idling wait");
    check(scheduler.stats().idle_hits == 1,
          "idling hit statistic is updated");
    check(scheduler.pick_next(2000) == sequential,
          "idled queue is resumed for its next request");

    bfq::BfqScheduler late_scheduler(config);
    bfq::QueueId late = late_scheduler.add_queue(sequential_config);
    check(late_scheduler.enqueue(late, 8, 0), "enqueue late idling request");
    check(late_scheduler.pick_next(0) == late, "late idling queue selected");
    check(late_scheduler.charge(late, 8, 100) == 8,
          "late idling queue completes");
    check(late_scheduler.next(100).kind == bfq::DecisionKind::idle,
          "late idling window starts");
    check(late_scheduler.enqueue(late, 8, 5000),
          "request arrives after the idling deadline");
    check(!late_scheduler.idling(),
          "expired idling state is cleared on arrival");
    check(late_scheduler.stats().idle_hits == 0,
          "late arrival is not counted as an idling hit");

    bfq::BfqScheduler random_scheduler(config);
    const bfq::QueueId random =
        random_scheduler.add_queue(queue_config("random", 100, false, false));
    check(random_scheduler.enqueue(random, 8, 0), "enqueue random request");
    check(random_scheduler.pick_next(0) == random, "random queue selected");
    check(random_scheduler.charge(random, 8, 100) == 8,
          "random queue completes a request");
    check(random_scheduler.next(100).kind == bfq::DecisionKind::none,
          "random stream does not idle");

    bfq::BfqScheduler busy_scheduler(config);
    const bfq::QueueId first =
        busy_scheduler.add_queue(queue_config("first", 100, true, true));
    const bfq::QueueId second =
        busy_scheduler.add_queue(queue_config("second", 100, true, true));
    check(busy_scheduler.enqueue(first, 8, 0), "enqueue first busy request");
    check(busy_scheduler.enqueue(second, 8, 0), "enqueue second busy request");
    check(busy_scheduler.pick_next(0) == first, "first busy queue selected");
    check(busy_scheduler.charge(first, 8, 100) == 8,
          "first busy queue completes");
    check(!busy_scheduler.idling(),
          "idling is skipped while another queue is backlogged");
    check(busy_scheduler.pick_next(100) == second,
          "backlogged queue is serviced instead of idling");

    bfq::SchedulerConfig high_speed = config;
    high_speed.high_speed_no_queueing_penalty = true;
    bfq::BfqScheduler high_speed_scheduler(high_speed);
    const bfq::QueueId fast = high_speed_scheduler.add_queue(sequential_config);
    check(high_speed_scheduler.enqueue(fast, 8, 0),
          "enqueue high-speed request");
    check(high_speed_scheduler.pick_next(0) == fast,
          "high-speed queue selected");
    check(high_speed_scheduler.charge(fast, 8, 100) == 8,
          "high-speed queue completes");
    check(high_speed_scheduler.next(100).kind == bfq::DecisionKind::none,
          "queueing-penalty-free device skips idling");
}

void test_long_term_weight_convergence()
{
    bfq::BfqScheduler scheduler(fixed_config(100));
    const bfq::QueueId one =
        scheduler.add_queue(queue_config("one", 1));
    const bfq::QueueId two =
        scheduler.add_queue(queue_config("two", 2));
    const bfq::QueueId four =
        scheduler.add_queue(queue_config("four", 4));

    constexpr bfq::SectorCount backlog = 5000000;
    check(scheduler.enqueue(one, request(backlog, false, false), 0),
          "enqueue weight-one backlog");
    check(scheduler.enqueue(two, request(backlog, false, false), 0),
          "enqueue weight-two backlog");
    check(scheduler.enqueue(four, request(backlog, false, false), 0),
          "enqueue weight-four backlog");

    constexpr bfq::SectorCount target_sectors = 2000000;
    constexpr std::size_t maximum_services = 50000;
    bfq::SectorCount total = 0;
    std::size_t services = 0;
    while (total < target_sectors && services < maximum_services) {
        const bfq::Decision decision = scheduler.next(0);
        if (decision.kind != bfq::DecisionKind::service) {
            check(false, "saturated scheduler always has a service decision");
            break;
        }
        const bfq::SectorCount charged = scheduler.charge(decision.queue, 100, 0);
        check(charged == 100, "saturated queue consumes one full budget");
        total += charged;
        ++services;
    }

    check(total >= target_sectors,
          "saturated simulation reaches the target service volume");
    const auto first_stats = scheduler.snapshot(one);
    const auto second_stats = scheduler.snapshot(two);
    const auto third_stats = scheduler.snapshot(four);
    check(first_stats.has_value() && second_stats.has_value()
              && third_stats.has_value(),
          "convergence snapshots exist");
    const bfq::VirtualTime served_total = static_cast<bfq::VirtualTime>(
        first_stats->total_served_sectors + second_stats->total_served_sectors
        + third_stats->total_served_sectors);
    check(served_total > 0, "convergence produced service");

    const bfq::VirtualTime expected_one = 1.0L / 7.0L;
    const bfq::VirtualTime expected_two = 2.0L / 7.0L;
    const bfq::VirtualTime expected_four = 4.0L / 7.0L;
    const bfq::VirtualTime share_one = static_cast<bfq::VirtualTime>(
        first_stats->total_served_sectors) / served_total;
    const bfq::VirtualTime share_two = static_cast<bfq::VirtualTime>(
        second_stats->total_served_sectors) / served_total;
    const bfq::VirtualTime share_four = static_cast<bfq::VirtualTime>(
        third_stats->total_served_sectors) / served_total;

    check(std::fabs(share_one - expected_one) < 0.001L,
          "weight-one share converges");
    check(std::fabs(share_two - expected_two) < 0.001L,
          "weight-two share converges");
    check(std::fabs(share_four - expected_four) < 0.001L,
          "weight-four share converges");
    check(first_stats->total_served_sectors > 0
              && second_stats->total_served_sectors > 0
              && third_stats->total_served_sectors > 0,
          "no queue is starved");
}

}

int main()
{
    try {
        test_wf2q_tags_and_eligible_selection();
        test_actual_sector_settlement_has_no_penalty();
        test_budget_timeout_uses_actual_sectors();
        test_adaptive_budget();
        test_weight_raising_and_smooth_fallback();
        test_queue_idling_and_random_bypass();
        test_long_term_weight_convergence();
    } catch (const std::exception& error) {
        std::cerr << "UNCAUGHT: " << error.what() << '\n';
        return 1;
    }

    if (failures != 0) {
        std::cerr << failures << " test checks failed\n";
        return 1;
    }
    std::cout << "All BFQ scheduler tests passed\n";
    return 0;
}
