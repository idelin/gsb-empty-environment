#include "test_framework.hpp"
#include "sim_helpers.hpp"

#include <cmath>
#include <cstdint>
#include <vector>

using namespace tcfq;
using namespace tcfq_test;

namespace {

constexpr std::uint32_t kPacketSize = 1000;
constexpr Nanoseconds kTick = 10 * kMicrosecondNs; // 10 us clock granularity

// Assert the per-packet EDT chain spacing produced by the rate arithmetic.
void check_edt_spacing(const std::vector<Record>& records, FlowId flow_id,
                      Nanoseconds expected_spacing) {
    const std::vector<Record> mine = records_for_flow(records, flow_id);
    CHECK(mine.size() >= 2);
    for (std::size_t i = 1; i < mine.size(); ++i) {
        CHECK_EQ(mine[i].edt_ns - mine[i - 1].edt_ns, expected_spacing);
    }
}

} // namespace

TEST_CASE("three equal rate flows pace at precise measured throughput") {
    Config config;
    config.horizon_ns = 10 * kSecondNs;
    config.quantum_bytes = 1500;
    config.initial_quantum_bytes = 1500;
    FqScheduler scheduler(config);

    constexpr int kFlowCount = 3;
    constexpr int kPacketsPerFlow = 30;
    constexpr RateBytesPerSecond kRate = 1'000'000; // 1 MB/s (8 Mbps)
    constexpr Nanoseconds kSpacing =
        static_cast<Nanoseconds>(kPacketSize) * kSecondNs / kRate; // 1 ms
    CHECK_EQ(kSpacing, 1 * kMillisecondNs);

    std::vector<FlowKey> keys;
    std::vector<FlowId> ids;
    for (int f = 0; f < kFlowCount; ++f) {
        const FlowKey key = make_key(10, static_cast<std::uint16_t>(6000 + f),
                                    20, 443, 6);
        keys.push_back(key);
        scheduler.set_flow_rate(key, kRate);
        ids.push_back(scheduler.flow_stats(key)->id);
        for (int i = 0; i < kPacketsPerFlow; ++i) {
            const EnqueueResult result =
                scheduler.enqueue(make_packet(key, kPacketSize));
            CHECK(result.status == EnqueueStatus::Accepted);
            // Every packet's assigned EDT follows the exact rate chain.
            CHECK_EQ(result.edt_ns, static_cast<Nanoseconds>(i) * kSpacing);
        }
    }

    // Last EDT is (30-1) * 1 ms = 29 ms; run the clock to 40 ms in 10 us steps.
    const std::vector<Record> records =
        run_clock(scheduler, kTick, 40 * kMillisecondNs);

    CHECK_EQ(records.size(),
             static_cast<std::size_t>(kFlowCount * kPacketsPerFlow));
    CHECK_EQ(scheduler.stats().horizon_drops, 0ULL);
    CHECK_EQ(scheduler.stats().queued_packets, 0ULL);

    for (FlowId id : ids) {
        CHECK_EQ(count_flow(records, id),
                 static_cast<std::size_t>(kPacketsPerFlow));
        check_edt_spacing(records, id, kSpacing);

        const double observed = measured_rate_bps(records, id);
        // Fine-grained virtual clock + EDT gating reproduces the configured
        // rate to well within 2%; the discrete tick contributes <= 10 us.
        CHECK_NEAR(observed, static_cast<double>(kRate),
                   static_cast<double>(kRate) * 0.02);

        // Actual dequeue times track the EDT schedule within one tick.
        const std::vector<Record> mine = records_for_flow(records, id);
        for (const Record& record : mine) {
            const Nanoseconds error = record.dequeue_ns - record.edt_ns;
            CHECK(error >= 0);
            CHECK(error <= kTick);
        }
    }

    // Equal-rate flows receive byte-equal shares.
    for (const FlowKey& key : keys) {
        const FlowStats stats = *scheduler.flow_stats(key);
        CHECK_EQ(stats.bytes_sent,
                 static_cast<ByteCount>(kPacketsPerFlow) * kPacketSize);
        CHECK_NEAR(static_cast<double>(stats.bytes_sent),
                   static_cast<double>(scheduler.stats().bytes_sent) /
                       static_cast<double>(kFlowCount),
                   1.0);
    }
}

TEST_CASE("port max rate caps an aggressive per flow local rate") {
    Config config;
    config.horizon_ns = 10 * kSecondNs;
    config.port_max_rate_bps = 200'000; // 200 KB/s port cap
    FqScheduler scheduler(config);

    const FlowKey fast = make_key(10, 6100, 20, 443, 6);
    scheduler.set_flow_rate(fast, 1'000'000); // local 1 MB/s wants 5x cap
    CHECK_EQ(scheduler.flow_stats(fast)->effective_rate_bps, 200'000ULL);

    constexpr int kPackets = 12;
    for (int i = 0; i < kPackets; ++i) {
        CHECK(scheduler.enqueue(make_packet(fast, kPacketSize)).status ==
              EnqueueStatus::Accepted);
    }

    // Effective spacing: 1000 B / 200000 B/s = 5 ms exactly.
    const std::vector<Record> records =
        run_clock(scheduler, 100 * kMicrosecondNs, 80 * kMillisecondNs);
    CHECK_EQ(records.size(), static_cast<std::size_t>(kPackets));
    check_edt_spacing(records, scheduler.flow_stats(fast)->id,
                      5 * kMillisecondNs);

    const double observed =
        measured_rate_bps(records, scheduler.flow_stats(fast)->id);
    CHECK_NEAR(observed, 200'000.0, 200'000.0 * 0.02);
    CHECK_EQ(scheduler.stats().horizon_drops, 0ULL);
}

TEST_CASE("distinct local rates are coordinated under port cap") {
    Config config;
    config.horizon_ns = 10 * kSecondNs;
    config.port_max_rate_bps = 200'000; // cap binds the fast flow only
    FqScheduler scheduler(config);

    const FlowKey slow_key = make_key(10, 6200, 20, 443, 6);
    const FlowKey fast_key = make_key(10, 6201, 20, 443, 6);
    scheduler.set_flow_rate(slow_key, 100'000); // effective 100 KB/s
    scheduler.set_flow_rate(fast_key, 300'000);  // capped to 200 KB/s
    const FlowId slow_id = scheduler.flow_stats(slow_key)->id;
    const FlowId fast_id = scheduler.flow_stats(fast_key)->id;
    CHECK_EQ(scheduler.flow_stats(slow_key)->effective_rate_bps, 100'000ULL);
    CHECK_EQ(scheduler.flow_stats(fast_key)->effective_rate_bps, 200'000ULL);

    constexpr int kPackets = 12;
    for (int i = 0; i < kPackets; ++i) {
        scheduler.enqueue(make_packet(slow_key, kPacketSize));
        scheduler.enqueue(make_packet(fast_key, kPacketSize));
    }

    // Slow spacing 10 ms; fast (capped) spacing 5 ms.
    const std::vector<Record> records =
        run_clock(scheduler, 100 * kMicrosecondNs, 130 * kMillisecondNs);
    CHECK_EQ(records.size(), 2u * kPackets);
    check_edt_spacing(records, slow_id, 10 * kMillisecondNs);
    check_edt_spacing(records, fast_id, 5 * kMillisecondNs);

    const double slow_rate = measured_rate_bps(records, slow_id);
    const double fast_rate = measured_rate_bps(records, fast_id);
    CHECK_NEAR(slow_rate, 100'000.0, 100'000.0 * 0.03);
    CHECK_NEAR(fast_rate, 200'000.0, 200'000.0 * 0.03);

    // Weighted EDT fairness: the capped-fast flow delivers ~2x the slow flow.
    CHECK_NEAR(fast_rate / slow_rate, 2.0, 0.08);

    // Coordination rule (tc-fq `maxrate` semantics): the port-global maximum
    // is a per-flow ceiling applied via min(local_rate, port_max). The slow
    // flow keeps its 100 KB/s local rate; the aggressive fast flow is clamped
    // to 200 KB/s. Their measured aggregate therefore tracks the sum of the
    // coordinated effective rates (300 KB/s), and neither flow exceeds the
    // port ceiling.
    CHECK(slow_rate <= 200'000.0 * 1.05);
    CHECK(fast_rate <= 200'000.0 * 1.05);
    CHECK_NEAR(slow_rate + fast_rate, 300'000.0, 300'000.0 * 0.05);
    CHECK_EQ(scheduler.stats().bytes_sent, 24ULL * kPacketSize);
}

TEST_CASE("rate helper units are correct") {
    CHECK_EQ(rate_from_bits_per_second(8'000'000ULL), 1'000'000ULL);
    CHECK_NEAR(static_cast<double>(rate_from_megabits_per_second(8.0)),
               1'000'000.0, 1.0);
    CHECK_NEAR(static_cast<double>(rate_from_megabits_per_second(1.0)),
               125'000.0, 1.0);
}

TCFQ_TEST_MAIN()
