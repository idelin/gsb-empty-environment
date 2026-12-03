#include "test_framework.hpp"
#include "sim_helpers.hpp"

#include <cstdint>
#include <vector>

using namespace tcfq;
using namespace tcfq_test;

namespace {

constexpr std::uint32_t kOldPacketSize = 1000;
constexpr std::uint32_t kOldPacketsPerFlow = 20;

FlowKey old_flow_key(int index) {
    return make_key(10, static_cast<std::uint16_t>(4000 + index),
                    20, 80, 6);
}

} // namespace

TEST_CASE("new short packet is served before backlogged old round robin") {
    Config config;
    config.horizon_ns = 10 * kSecondNs;
    config.quantum_bytes = 1000;          // exactly one 1000B packet per turn
    config.initial_quantum_bytes = 1000;
    FqScheduler scheduler(config);

    const std::vector<FlowKey> old_keys = {old_flow_key(0), old_flow_key(1),
                                           old_flow_key(2)};
    for (const FlowKey& key : old_keys) {
        for (std::uint32_t i = 0; i < kOldPacketsPerFlow; ++i) {
            const EnqueueResult result =
                scheduler.enqueue(make_packet(key, kOldPacketSize));
            CHECK(result.status == EnqueueStatus::Accepted);
        }
    }

    // Pump six packets at t=0: each old flow sends its first packet while the
    // new-flow tier promotes it into the old quantum round-robin queue, then
    // each sends one more round.
    std::vector<FlowId> served_flows;
    for (int i = 0; i < 6; ++i) {
        std::optional<DequeuedPacket> packet = scheduler.dequeue(0);
        CHECK(packet.has_value());
        if (packet.has_value()) {
            served_flows.push_back(packet->flow_id);
        }
    }
    CHECK_EQ(served_flows.size(), 6u);
    // Each of the three old flows has already transmitted exactly two packets.
    for (const FlowKey& key : old_keys) {
        const std::optional<FlowStats> stats = scheduler.flow_stats(key);
        CHECK(stats.has_value());
        if (stats.has_value()) {
            CHECK_EQ(stats->packets_sent, 2ULL);
            CHECK(stats->established);
        }
    }
    CHECK_EQ(scheduler.stats().new_flow_count, 0ULL);
    CHECK_EQ(scheduler.stats().old_flow_count, 3ULL);

    // A brand-new flow with one tiny packet arrives at virtual time T.
    const Nanoseconds arrival = 12'345'678LL;
    scheduler.advance_to(arrival);
    const FlowKey new_key = make_key(172, 7, 192, 53, 17); // DNS/VoIP-like
    const Packet short_packet = make_packet(new_key, /*size=*/64,
                                            /*id=*/99001, /*tstamp=*/0);
    const EnqueueResult enqueued = scheduler.enqueue(short_packet);
    CHECK(enqueued.status == EnqueueStatus::Accepted);
    CHECK_EQ(enqueued.edt_ns, arrival); // fresh flow cursor clamps to now
    CHECK_EQ(scheduler.stats().new_flow_count, 1ULL);

    // The very next dequeue at the arrival timestamp must return the new
    // short packet, jumping ahead of every already-active old flow.
    const Nanoseconds before = scheduler.now_ns();
    const std::optional<DequeuedPacket> first = scheduler.dequeue(arrival);
    CHECK(first.has_value());
    if (first.has_value()) {
        CHECK_EQ(first->packet_id, 99001ULL);
        CHECK(first->flow == new_key);
        CHECK_EQ(first->size_bytes, 64u);
        CHECK_EQ(first->dequeue_ns, arrival); // zero scheduling latency
        CHECK(first->dequeue_ns - before >= 0);
    }
    CHECK_EQ(scheduler.stats().packets_sent, 7ULL);

    // Drain the remainder: all old packets are eventually delivered in FIFO
    // per flow and nothing is lost.
    const std::vector<DequeuedPacket> rest = scheduler.drain(arrival);
    std::size_t old_delivered = 0;
    for (const DequeuedPacket& packet : rest) {
        for (const FlowKey& key : old_keys) {
            if (packet.flow == key) {
                ++old_delivered;
            }
        }
    }
    CHECK_EQ(old_delivered,
              3u * (kOldPacketsPerFlow - 2)); // 54 remaining old packets
    CHECK_EQ(scheduler.stats().packets_sent,
             7ULL + 3ULL * (kOldPacketsPerFlow - 2));
    CHECK_EQ(scheduler.stats().queued_packets, 0ULL);
}

TEST_CASE("new short packet is immediate while old flows are throttled") {
    Config config;
    config.horizon_ns = 10 * kSecondNs;
    config.quantum_bytes = 1500;
    config.initial_quantum_bytes = 1500;
    FqScheduler scheduler(config);

    // Two long-lived old flows paced at 100 KB/s with 1000B packets:
    // each packet needs 10 ms of pacing, so after their first packet at t=0
    // the flows park in the throttle heap with heads at t=10 ms.
    const FlowKey old_a = make_key(10, 5001, 20, 443, 6);
    const FlowKey old_b = make_key(10, 5002, 20, 443, 6);
    scheduler.set_flow_rate(old_a, 100'000);
    scheduler.set_flow_rate(old_b, 100'000);
    for (int i = 0; i < 5; ++i) {
        CHECK(scheduler.enqueue(make_packet(old_a, 1000)).status ==
              EnqueueStatus::Accepted);
        CHECK(scheduler.enqueue(make_packet(old_b, 1000)).status ==
              EnqueueStatus::Accepted);
    }

    const std::vector<DequeuedPacket> at_zero = scheduler.drain(0);
    CHECK_EQ(at_zero.size(), 2u); // one head packet per old flow
    CHECK_EQ(scheduler.stats().throttled_flow_count, 2ULL);

    // At t=5 ms a brand-new interactive flow emits a 128B packet with no
    // pacing rate: its EDT is "now" and it must bypass the throttled old set.
    const Nanoseconds arrival = 5 * kMillisecondNs;
    scheduler.advance_to(arrival);
    const FlowKey interactive = make_key(192, 10000, 192, 5060, 17);
    CHECK(scheduler.enqueue(make_packet(interactive, 128, 777)).status ==
          EnqueueStatus::Accepted);

    const std::optional<DequeuedPacket> immediate = scheduler.dequeue(arrival);
    CHECK(immediate.has_value());
    if (immediate.has_value()) {
        CHECK_EQ(immediate->packet_id, 777ULL);
        CHECK(immediate->flow == interactive);
        CHECK_EQ(immediate->dequeue_ns, arrival);
    }
    CHECK_EQ(scheduler.stats().throttled_flow_count, 2ULL); // old remain parked

    // At the old flows' EDT (10 ms) the heap releases them and the burst
    // drains at the configured pacing cadence without horizon drops. The
    // clock helper restarts its tick loop at 0; advance_to() is monotonic so
    // the already-advanced 5 ms clock is preserved.
    const FlowId old_a_id = scheduler.flow_stats(old_a)->id;
    const FlowId old_b_id = scheduler.flow_stats(old_b)->id;
    const std::vector<Record> records =
        run_clock(scheduler, 1 * kMillisecondNs, 60 * kMillisecondNs);
    CHECK_EQ(count_flow(records, old_a_id), 4u);
    CHECK_EQ(count_flow(records, old_b_id), 4u);
    const std::vector<Record> a_records = records_for_flow(records, old_a_id);
    for (std::size_t i = 1; i < a_records.size(); ++i) {
        CHECK_EQ(a_records[i].edt_ns - a_records[i - 1].edt_ns,
                 10 * kMillisecondNs);
    }
    const SchedulerStats final_stats = scheduler.stats();
    CHECK_EQ(final_stats.horizon_drops, 0ULL);
    CHECK_EQ(final_stats.queued_packets, 0ULL);
    // 2 old head packets sent at t=0 + 4 remaining per flow during clock run
    // + the interactive packet = 11 total.
    CHECK_EQ(final_stats.packets_sent, 11ULL);
}

TCFQ_TEST_MAIN()
