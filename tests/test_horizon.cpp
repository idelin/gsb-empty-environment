#include "test_framework.hpp"
#include "sim_helpers.hpp"

#include <cstdint>

using namespace tcfq;
using namespace tcfq_test;

TEST_CASE("far future explicit tstamp beyond horizon is dropped") {
    Config config;
    config.horizon_ns = 100 * kMicrosecondNs; // 100 us window
    FqScheduler scheduler(config);

    scheduler.advance_to(1'000'000); // virtual now = 1 ms
    const FlowKey flow = make_key(10, 1000, 20, 80, 6);

    // "Hallucinated" timestamp 200 us ahead: strictly beyond the 100 us window.
    const Packet hallucinated =
        make_packet(flow, 1000, /*id=*/7, /*tstamp=*/1'000'000 + 200'000);
    const EnqueueResult dropped = scheduler.enqueue(hallucinated);
    CHECK(dropped.status == EnqueueStatus::DroppedHorizon);
    CHECK_EQ(scheduler.stats().horizon_drops, 1ULL);
    CHECK_EQ(scheduler.stats().queued_packets, 0ULL);
    CHECK_EQ(dropped.horizon_drops_total, 1ULL);

    // One nanosecond beyond the boundary is still rejected.
    const Packet beyond =
        make_packet(flow, 1000, 9, 1'000'000 + 100'001);
    CHECK(scheduler.enqueue(beyond).status == EnqueueStatus::DroppedHorizon);
    CHECK_EQ(scheduler.stats().horizon_drops, 2ULL);

    // Exactly `now + horizon` is inside the allowed window and accepted.
    const Packet edge =
        make_packet(flow, 1000, 8, 1'000'000 + 100'000);
    const EnqueueResult accepted = scheduler.enqueue(edge);
    CHECK(accepted.status == EnqueueStatus::Accepted);
    CHECK_EQ(accepted.edt_ns, 1'100'000);
    CHECK_EQ(scheduler.stats().queued_packets, 1ULL);

    // The boundary packet stays throttled until its precise EDT.
    CHECK(!scheduler.dequeue(1'099'999).has_value());
    CHECK_EQ(scheduler.stats().throttled_flow_count, 1ULL);

    const std::size_t released = scheduler.release_due(1'100'000);
    CHECK_EQ(released, 1ULL);
    CHECK_EQ(scheduler.stats().throttled_flow_count, 0ULL);
    CHECK_EQ(scheduler.stats().new_flow_count, 1ULL);

    const std::optional<DequeuedPacket> out = scheduler.dequeue(1'100'000);
    CHECK(out.has_value());
    if (out.has_value()) {
        CHECK_EQ(out->packet_id, 8ULL);
        CHECK_EQ(out->edt_ns, 1'100'000);
        CHECK_EQ(out->dequeue_ns, 1'100'000);
    }
    CHECK_EQ(scheduler.stats().horizon_drops, 2ULL);
    CHECK_EQ(scheduler.stats().packets_sent, 1ULL);
}

TEST_CASE("past tstamp is clamped to current clock and sent immediately") {
    Config config;
    config.horizon_ns = kSecondNs;
    FqScheduler scheduler(config);
    scheduler.advance_to(5'000'000);
    const FlowKey flow = make_key(1, 1, 2, 2, 6);
    const Packet stale = make_packet(flow, 128, 11, /*tstamp=*/123);
    const EnqueueResult result = scheduler.enqueue(stale);
    CHECK(result.status == EnqueueStatus::Accepted);
    CHECK_EQ(result.edt_ns, 5'000'000);
    const auto out = scheduler.dequeue(5'000'000);
    CHECK(out.has_value());
    if (out.has_value()) {
        CHECK_EQ(out->packet_id, 11ULL);
        CHECK_EQ(out->size_bytes, 128u);
    }
}

TEST_CASE("rate derived EDT chain beyond horizon is truncated") {
    Config config;
    config.horizon_ns = 100 * kMicrosecondNs; // 100 us
    config.port_max_rate_bps = 1'000;          // 1 KB/s => 1000B takes 1 s
    FqScheduler scheduler(config);
    const FlowKey flow = make_key(10, 2000, 20, 443, 6);

    const EnqueueResult first = scheduler.enqueue(make_packet(flow, 1000, 1));
    CHECK(first.status == EnqueueStatus::Accepted);
    CHECK_EQ(first.edt_ns, 0);

    // The second packet's rate-derived EDT is ~1 s ahead, far outside horizon.
    const EnqueueResult second = scheduler.enqueue(make_packet(flow, 1000, 2));
    CHECK(second.status == EnqueueStatus::DroppedHorizon);
    CHECK_EQ(scheduler.stats().horizon_drops, 1ULL);

    // The originally accepted first packet is still deliverable at t=0.
    const auto out = scheduler.dequeue(0);
    CHECK(out.has_value());
    if (out.has_value()) {
        CHECK_EQ(out->packet_id, 1ULL);
    }

    // Once the head has drained and the clock advances beyond the stale EDT
    // chain cursor, a fresh packet is clamped to the current clock and is
    // accepted inside the horizon window. Rejected packets never poisoned
    // the chain with their own duration.
    scheduler.advance_to(1'500'000'000LL);
    const EnqueueResult later = scheduler.enqueue(make_packet(flow, 100, 3));
    CHECK(later.status == EnqueueStatus::Accepted);
    CHECK_EQ(later.edt_ns, 1'500'000'000LL);
    CHECK_EQ(scheduler.stats().horizon_drops, 1ULL);
}

TEST_CASE("invalid and limit packets are counted and rejected") {
    Config config;
    config.max_packet_bytes = 1500;
    config.max_queued_packets = 2;
    FqScheduler scheduler(config);
    const FlowKey flow = make_key(9, 9, 9, 9, 6);

    CHECK(scheduler.enqueue(make_packet(flow, 0)).status ==
          EnqueueStatus::DroppedInvalidPacket);
    CHECK(scheduler.enqueue(make_packet(flow, 2000)).status ==
          EnqueueStatus::DroppedInvalidPacket);
    CHECK_EQ(scheduler.stats().invalid_drops, 2ULL);

    CHECK(scheduler.enqueue(make_packet(flow, 100, 1)).status ==
          EnqueueStatus::Accepted);
    CHECK(scheduler.enqueue(make_packet(flow, 100, 2)).status ==
          EnqueueStatus::Accepted);
    CHECK(scheduler.enqueue(make_packet(flow, 100, 3)).status ==
          EnqueueStatus::DroppedQueueLimit);
    CHECK_EQ(scheduler.stats().limit_drops, 1ULL);

    Config flow_limit;
    flow_limit.max_flows = 1;
    FqScheduler limited(flow_limit);
    CHECK(limited.enqueue(make_packet(make_key(1, 1, 1, 1), 10)).status ==
          EnqueueStatus::Accepted);
    CHECK(limited.enqueue(make_packet(make_key(2, 2, 2, 2), 10)).status ==
          EnqueueStatus::DroppedFlowLimit);
}

TCFQ_TEST_MAIN()
