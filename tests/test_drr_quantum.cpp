#include "test_framework.hpp"
#include "sim_helpers.hpp"

#include <cstdint>
#include <limits>
#include <vector>

using namespace tcfq;
using namespace tcfq_test;

TEST_CASE("exact quantum yields strict one packet round robin") {
    Config config;
    config.horizon_ns = 10 * kSecondNs;
    config.quantum_bytes = 1000;            // quantum == packet size
    config.initial_quantum_bytes = 1000;
    FqScheduler scheduler(config);

    constexpr int kFlowCount = 3;
    constexpr int kRounds = 4;
    std::vector<FlowKey> keys;
    std::vector<FlowId> expected_ids;
    for (int f = 0; f < kFlowCount; ++f) {
        const FlowKey key = make_key(10, static_cast<std::uint16_t>(7000 + f),
                                    20, 80, 6);
        keys.push_back(key);
        for (int i = 0; i < 20; ++i) {
            CHECK(scheduler.enqueue(make_packet(key, 1000)).status ==
                  EnqueueStatus::Accepted);
        }
        expected_ids.push_back(scheduler.flow_stats(key)->id);
    }

    // Each dequeue call returns exactly one packet; with quantum equal to the
    // packet size every turn sends exactly one packet and rotates the flow.
    std::vector<FlowId> sequence;
    for (int i = 0; i < kFlowCount * kRounds; ++i) {
        std::optional<DequeuedPacket> packet = scheduler.dequeue(0);
        CHECK(packet.has_value());
        if (packet.has_value()) {
            sequence.push_back(packet->flow_id);
        }
    }

    CHECK_EQ(sequence.size(), static_cast<std::size_t>(kFlowCount * kRounds));
    for (int round = 0; round < kRounds; ++round) {
        for (int f = 0; f < kFlowCount; ++f) {
            CHECK_EQ(sequence[static_cast<std::size_t>(round * kFlowCount + f)],
                     expected_ids[f]);
        }
    }

    for (const FlowKey& key : keys) {
        const FlowStats stats = *scheduler.flow_stats(key);
        CHECK_EQ(stats.packets_sent, static_cast<std::uint64_t>(kRounds));
        CHECK_EQ(stats.bytes_sent, 1000ULL * kRounds);
        CHECK(stats.established); // promoted out of the new-flow tier
    }
    CHECK(scheduler.stats().rr_rotations > 0ULL);
}

TEST_CASE("deficit carries across turns and preserves per flow FIFO") {
    Config config;
    config.quantum_bytes = 1000;
    config.initial_quantum_bytes = 1000;
    FqScheduler scheduler(config);

    const FlowKey flow = make_key(10, 8001, 20, 80, 6);
    // Five 600-byte packets: a 1000-byte quantum covers one packet with
    // 400 bytes residual; the next turn accumulates the carried deficit.
    const std::vector<PacketId> ids = {101, 102, 103, 104, 105};
    for (PacketId id : ids) {
        CHECK(scheduler.enqueue(make_packet(flow, 600, id)).status ==
              EnqueueStatus::Accepted);
    }

    std::vector<PacketId> served;
    for (int i = 0; i < 5; ++i) {
        std::optional<DequeuedPacket> packet = scheduler.dequeue(0);
        CHECK(packet.has_value());
        if (packet.has_value()) {
            served.push_back(packet->packet_id);
        }
    }

    CHECK_EQ(served, ids); // FIFO order within the flow is never reordered
    const FlowStats stats = *scheduler.flow_stats(flow);
    CHECK_EQ(stats.packets_sent, 5ULL);
    CHECK_EQ(stats.bytes_sent, 3000ULL);
    CHECK_EQ(stats.queued_packets, 0ULL);
    // Final deficit: 5 quanta granted across turns minus 3000 bytes sent.
    // The exact grant pattern depends on rotation/reselection, but DRR never
    // lets deficit go negative and the residual stays bounded by one quantum.
    CHECK(stats.deficit_bytes <= config.quantum_bytes + 600);
}

TEST_CASE("byte deficit round robin stays fair under partial drain") {
    Config config;
    config.horizon_ns = 10 * kSecondNs;
    config.quantum_bytes = 1500;
    config.initial_quantum_bytes = 1500;
    FqScheduler scheduler(config);

    constexpr int kFlowCount = 4;
    constexpr int kPacketsPerFlow = 40;
    std::vector<FlowKey> keys;
    for (int f = 0; f < kFlowCount; ++f) {
        const FlowKey key = make_key(10, static_cast<std::uint16_t>(9000 + f),
                                    20, 80, 6);
        keys.push_back(key);
        for (int i = 0; i < kPacketsPerFlow; ++i) {
            scheduler.enqueue(make_packet(key, 1000));
        }
    }

    // Partial drain: 20 packets total across 4 backlogged flows.
    for (int i = 0; i < 20; ++i) {
        std::optional<DequeuedPacket> packet = scheduler.dequeue(0);
        CHECK(packet.has_value());
    }

    ByteCount min_bytes = std::numeric_limits<ByteCount>::max();
    ByteCount max_bytes = 0;
    for (const FlowKey& key : keys) {
        const FlowStats stats = *scheduler.flow_stats(key);
        CHECK(stats.packets_sent > 0);
        min_bytes = std::min(min_bytes, stats.bytes_sent);
        max_bytes = std::max(max_bytes, stats.bytes_sent);
    }
    // DRR fairness bound: the gap between any two flows is bounded by roughly
    // one quantum plus one maximum packet, even mid-round.
    CHECK(max_bytes - min_bytes <= 2ULL * config.quantum_bytes + 1000);
    CHECK_EQ(scheduler.stats().bytes_sent, 20ULL * 1000);

    // Complete the drain: every flow's full backlog is delivered exactly.
    const std::vector<DequeuedPacket> rest = scheduler.drain(0);
    CHECK_EQ(rest.size(),
             static_cast<std::size_t>(kFlowCount * kPacketsPerFlow - 20));
    for (const FlowKey& key : keys) {
        const FlowStats stats = *scheduler.flow_stats(key);
        CHECK_EQ(stats.packets_sent,
                 static_cast<std::uint64_t>(kPacketsPerFlow));
        CHECK_EQ(stats.bytes_sent,
                 static_cast<ByteCount>(kPacketsPerFlow) * 1000);
    }
    CHECK_EQ(scheduler.stats().queued_packets, 0ULL);
}

TEST_CASE("explicit promote moves flow into old polling tier") {
    Config config;
    FqScheduler scheduler(config);
    const FlowKey key = make_key(10, 9100, 20, 80, 6);
    scheduler.enqueue(make_packet(key, 500)); // creates a new active flow

    CHECK_EQ(scheduler.stats().new_flow_count, 1ULL);
    CHECK_EQ(scheduler.stats().old_flow_count, 0ULL);

    scheduler.promote_flow(key);
    const FlowStats stats = *scheduler.flow_stats(key);
    CHECK(stats.established);
    CHECK_EQ(scheduler.stats().new_flow_count, 0ULL);
    CHECK_EQ(scheduler.stats().old_flow_count, 1ULL);

    // Promotion is idempotent and the queued packet is still delivered.
    scheduler.promote_flow(key);
    const auto packet = scheduler.dequeue(0);
    CHECK(packet.has_value());
    CHECK_EQ(packet->size_bytes, 500u);
}

TCFQ_TEST_MAIN()
