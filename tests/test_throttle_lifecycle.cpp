#include "test_framework.hpp"
#include "sim_helpers.hpp"

#include <algorithm>
#include <cstdint>
#include <initializer_list>

using namespace tcfq;
using namespace tcfq_test;

TEST_CASE("throttle heap releases a flow exactly at its EDT") {
    Config config;
    config.horizon_ns = 10 * kSecondNs;
    config.quantum_bytes = 1500;
    config.initial_quantum_bytes = 1500;
    FqScheduler scheduler(config);

    const FlowKey flow = make_key(10, 7100, 20, 443, 6);
    scheduler.set_flow_rate(flow, 1'000'000); // 1000B -> 1 ms spacing

    scheduler.enqueue(make_packet(flow, 1000, 10));
    scheduler.enqueue(make_packet(flow, 1000, 11));
    scheduler.enqueue(make_packet(flow, 1000, 12));

    // t=0 delivers the head packet immediately and parks the flow at 1 ms.
    const auto first = scheduler.dequeue(0);
    CHECK(first.has_value());
    if (first.has_value()) {
        CHECK_EQ(first->packet_id, 10ULL);
        CHECK_EQ(first->edt_ns, 0);
    }
    CHECK_EQ(scheduler.stats().throttled_flow_count, 1ULL);
    CHECK_EQ(scheduler.stats().throttle_releases, 0ULL);

    // One nanosecond before the EDT the heap must not release the flow.
    CHECK_EQ(scheduler.release_due(999'999), 0ULL);
    CHECK(!scheduler.dequeue(999'999).has_value());
    CHECK_EQ(scheduler.stats().throttled_flow_count, 1ULL);
    CHECK_EQ(scheduler.stats().throttle_releases, 0ULL);

    // At the exact EDT the heap migrates the flow back to the active queue.
    CHECK_EQ(scheduler.release_due(1'000'000), 1ULL);
    CHECK_EQ(scheduler.stats().throttled_flow_count, 0ULL);
    CHECK_EQ(scheduler.stats().new_flow_count, 1ULL);
    CHECK_EQ(scheduler.stats().throttle_releases, 1ULL);

    const auto second = scheduler.dequeue(1'000'000);
    CHECK(second.has_value());
    if (second.has_value()) {
        CHECK_EQ(second->packet_id, 11ULL);
        CHECK_EQ(second->edt_ns, 1'000'000);
        CHECK_EQ(second->dequeue_ns, 1'000'000);
    }

    // The third packet is due at 2 ms and follows the same precise migration.
    CHECK(!scheduler.dequeue(1'999'999).has_value());
    const auto third = scheduler.dequeue(2'000'000);
    CHECK(third.has_value());
    if (third.has_value()) {
        CHECK_EQ(third->packet_id, 12ULL);
        CHECK_EQ(third->edt_ns, 2'000'000);
    }
    CHECK_EQ(scheduler.stats().queued_packets, 0ULL);
}

TEST_CASE("min heap orders multiple throttled flows by EDT") {
    Config config;
    config.horizon_ns = 10 * kSecondNs;
    FqScheduler scheduler(config);

    // Three flows with 1000B packets and rates chosen for 1/2/4 ms spacing.
    const FlowKey fast = make_key(10, 7201, 20, 443, 6);  // 1 ms
    const FlowKey medium = make_key(10, 7202, 20, 443, 6); // 2 ms
    const FlowKey slow = make_key(10, 7203, 20, 443, 6);   // 4 ms
    scheduler.set_flow_rate(fast, 1'000'000);
    scheduler.set_flow_rate(medium, 500'000);
    scheduler.set_flow_rate(slow, 250'000);

    for (const FlowKey& key : {fast, medium, slow}) {
        scheduler.enqueue(make_packet(key, 1000, 1));
        scheduler.enqueue(make_packet(key, 1000, 2));
    }

    // Drain the t=0 heads: each flow sends packet id 1 and parks with its
    // second packet at its respective spacing.
    const std::vector<DequeuedPacket> heads = scheduler.drain(0);
    CHECK_EQ(heads.size(), 3u);
    CHECK_EQ(scheduler.stats().throttled_flow_count, 3ULL);

    CHECK_EQ(scheduler.release_due(1'000'000), 1ULL); // only fast
    CHECK_EQ(scheduler.release_due(2'000'000), 1ULL); // + medium
    CHECK_EQ(scheduler.release_due(4'000'000), 1ULL); // + slow
    CHECK_EQ(scheduler.stats().throttle_releases, 3ULL);

    // All three second packets are now active at t=4 ms; drain in RR order
    // and confirm each carries its own expected EDT.
    const std::vector<DequeuedPacket> rest = scheduler.drain(4'000'000);
    CHECK_EQ(rest.size(), 3u);
    std::vector<Nanoseconds> edts;
    for (const DequeuedPacket& packet : rest) {
        edts.push_back(packet.edt_ns);
    }
    std::sort(edts.begin(), edts.end());
    CHECK_EQ(edts[0], 1'000'000);
    CHECK_EQ(edts[1], 2'000'000);
    CHECK_EQ(edts[2], 4'000'000);
}

TEST_CASE("scheduler starts empty and reset clears all state") {
    FqScheduler scheduler(Config{});
    CHECK_EQ(scheduler.now_ns(), 0);
    CHECK_EQ(scheduler.stats().flow_count, 0ULL);
    CHECK(!scheduler.dequeue(0).has_value());
    CHECK(scheduler.drain(0).empty());

    const FlowKey flow = make_key(10, 7300, 20, 80, 6);
    scheduler.enqueue(make_packet(flow, 100, 1));
    scheduler.enqueue(make_packet(flow, 200, 2));
    scheduler.set_flow_rate(flow, 12345);
    CHECK_EQ(scheduler.stats().queued_packets, 2ULL);
    CHECK(scheduler.dequeue(0).has_value());
    CHECK_EQ(scheduler.stats().queued_packets, 1ULL);

    scheduler.reset();
    const SchedulerStats stats = scheduler.stats();
    CHECK_EQ(stats.flow_count, 0ULL);
    CHECK_EQ(stats.queued_packets, 0ULL);
    CHECK_EQ(stats.packets_sent, 0ULL);
    CHECK_EQ(stats.horizon_drops, 0ULL);
    CHECK_EQ(scheduler.now_ns(), 0);
    CHECK(!scheduler.flow_stats(flow).has_value());
    CHECK(!scheduler.dequeue(0).has_value());

    // Configuration is retained and the scheduler is usable after reset.
    const EnqueueResult result = scheduler.enqueue(make_packet(flow, 64, 9));
    CHECK(result.status == EnqueueStatus::Accepted);
    const auto packet = scheduler.dequeue(0);
    CHECK(packet.has_value());
    if (packet.has_value()) {
        CHECK_EQ(packet->packet_id, 9ULL);
    }
}

TEST_CASE("drain honors max_packets cap") {
    Config config;
    config.quantum_bytes = 1000;
    config.initial_quantum_bytes = 1000;
    FqScheduler scheduler(config);
    const FlowKey flow = make_key(10, 7400, 20, 80, 6);
    for (int i = 0; i < 10; ++i) {
        scheduler.enqueue(make_packet(flow, 1000));
    }
    const std::vector<DequeuedPacket> first_batch = scheduler.drain(0, 3);
    CHECK_EQ(first_batch.size(), 3u);
    CHECK_EQ(scheduler.stats().packets_sent, 3ULL);
    const std::vector<DequeuedPacket> rest = scheduler.drain(0);
    CHECK_EQ(rest.size(), 7u);
    CHECK_EQ(scheduler.stats().queued_packets, 0ULL);
}

TCFQ_TEST_MAIN()
