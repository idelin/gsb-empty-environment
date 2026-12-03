#include "test_framework.hpp"
#include "sim_helpers.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

using namespace tcfq;
using namespace tcfq_test;

TEST_CASE("five tuple identity and deterministic hash") {
    const FlowKey first = make_key(0x0a000001u, 1234, 0x0a000002u, 80, 6);
    const FlowKey same = make_key(0x0a000001u, 1234, 0x0a000002u, 80, 6);
    const FlowKey other_port = make_key(0x0a000001u, 1235, 0x0a000002u, 80, 6);
    const FlowKey other_proto = make_key(0x0a000001u, 1234, 0x0a000002u, 80, 17);
    const FlowKey other_addr = make_key(0x0a000003u, 1234, 0x0a000002u, 80, 6);

    CHECK(first == same);
    CHECK(!(first == other_port));
    CHECK(!(first == other_proto));
    CHECK(!(first == other_addr));

    const FlowKeyHash hasher;
    CHECK_EQ(hasher(first), hasher(same));
    // The mixer is a strong avalanche: distinct tuples almost surely hash to
    // different 64-bit values (this only guards against a broken hash).
    CHECK(hasher(first) != hasher(other_port));
    CHECK(hasher(first) != hasher(other_proto));

    FlowKey ipv6_style = FlowKey{}; // opaque address words are plain integers
    ipv6_style.src_addr = 0xffffffffu;
    CHECK(ipv6_style != first);
}

TEST_CASE("hash bucket table reuses one flow per five tuple and distributes") {
    Config config;
    config.hash_bucket_count = 256;
    FqScheduler scheduler(config);

    CHECK_EQ(scheduler.hash_bucket_count(), static_cast<std::size_t>(256));

    constexpr std::size_t kKeyCount = 1000;
    std::vector<FlowKey> keys;
    keys.reserve(kKeyCount);
    for (std::uint32_t i = 0; i < kKeyCount; ++i) {
        // Spread source ports and low address bits to exercise all fields.
        const FlowKey key =
            make_key(0x0a000000u | (i & 0xffu),
                     static_cast<std::uint16_t>(1024 + (i % 60000)),
                     0x0a000100u | ((i >> 8) & 0xffu),
                     static_cast<std::uint16_t>(80 + (i % 400)),
                     static_cast<std::uint8_t>(6 + (i % 2)));
        keys.push_back(key);
        const EnqueueResult result = scheduler.enqueue(make_packet(key, 100));
        CHECK(result.status == EnqueueStatus::Accepted);
    }

    CHECK_EQ(scheduler.stats().flow_count, kKeyCount);

    // Re-enqueueing the same five-tuple must hit the same flow record.
    const EnqueueResult repeat = scheduler.enqueue(make_packet(keys[0], 100));
    CHECK(repeat.status == EnqueueStatus::Accepted);
    CHECK_EQ(scheduler.stats().flow_count, kKeyCount);
    const std::optional<FlowStats> stats = scheduler.flow_stats(keys[0]);
    CHECK(stats.has_value());
    CHECK_EQ(stats->packets_enqueued, 2ULL);

    // A different protocol is a different flow even with identical addresses.
    const FlowKey tcp = make_key(10, 1000, 20, 80, 6);
    const FlowKey udp = make_key(10, 1000, 20, 80, 17);
    scheduler.enqueue(make_packet(tcp, 100));
    scheduler.enqueue(make_packet(udp, 100));
    CHECK_EQ(scheduler.stats().flow_count, kKeyCount + 2);

    const std::vector<std::size_t> loads = scheduler.hash_bucket_loads();
    CHECK_EQ(loads.size(), scheduler.hash_bucket_count());
    std::size_t total = 0;
    std::size_t max_load = 0;
    std::size_t occupied = 0;
    for (std::size_t load : loads) {
        total += load;
        max_load = std::max(max_load, load);
        if (load > 0) {
            ++occupied;
        }
    }
    CHECK_EQ(total, kKeyCount + 2);
    // Poisson-ish load for 1002 keys / 256 buckets (mean ~3.9): a sane
    // mixer must not produce pathological chains.
    CHECK(max_load <= 14u);
    CHECK(occupied >= 200u);
}

TEST_CASE("bucket count is rounded up to a power of two with floor") {
    Config small;
    small.hash_bucket_count = 3;
    FqScheduler s1(small);
    CHECK_EQ(s1.hash_bucket_count(), static_cast<std::size_t>(16));

    Config exact;
    exact.hash_bucket_count = 64;
    FqScheduler s2(exact);
    CHECK_EQ(s2.hash_bucket_count(), static_cast<std::size_t>(64));

    Config odd;
    odd.hash_bucket_count = 100;
    FqScheduler s3(odd);
    CHECK_EQ(s3.hash_bucket_count(), static_cast<std::size_t>(128));
}

TCFQ_TEST_MAIN()
