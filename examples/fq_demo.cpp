// End-to-end deterministic simulation of the tcfq EDT scheduler.
//
// Scenario (virtual nanosecond clock):
//   * two long-lived bulk flows are paced at distinct per-flow rates and are
//     coordinated with a port global max rate;
//   * a new interactive short packet arrives mid-run and wins new-flow
//     priority;
//   * a malformed packet carrying a far-future "hallucinated" tstamp is
//     rejected by the horizon window;
//   * the trace prints every dequeue with its EDT and simulated wire time.

#include "tcfq/tcfq.hpp"

#include <cstdio>
#include <vector>

using namespace tcfq;

namespace {

const char* flow_name(FlowId id) {
    switch (id) {
    case 1: return "bulk-A(200KB/s)";
    case 2: return "bulk-B(100KB/s)";
    case 3: return "voip-new(64B)";
    default: return "?";
    }
}

void print_event(const DequeuedPacket& packet) {
    const double wire_ms = static_cast<double>(packet.dequeue_ns) / 1'000'000.0;
    const double edt_ms = static_cast<double>(packet.edt_ns) / 1'000'000.0;
    std::printf("  t=%8.3f ms | %-18s | pkt=%-4llu size=%-4u | edt=%8.3f ms\n",
                wire_ms, flow_name(packet.flow_id),
                static_cast<unsigned long long>(packet.packet_id),
                packet.size_bytes, edt_ms);
}

} // namespace

int main() {
    Config config;
    config.horizon_ns = 50 * kMillisecondNs; // 50 ms future window
    config.quantum_bytes = 1500;
    config.initial_quantum_bytes = 1500;
    config.port_max_rate_bps = 200'000; // 200 KB/s port ceiling
    FqScheduler scheduler(config);

    const FlowKey bulk_a = FlowKey::ipv4(0x0a000001u, 5001, 0x0a000009u, 443, 6);
    const FlowKey bulk_b = FlowKey::ipv4(0x0a000002u, 5002, 0x0a000009u, 443, 6);
    const FlowKey voip = FlowKey::ipv4(0xc0a80164u, 10000, 0xc0a80101u, 5060, 17);

    // Per-flow local pacing rates; bulk-A's 1 MB/s is capped by the 200 KB/s
    // port maximum, bulk-B's 100 KB/s is untouched.
    scheduler.set_flow_rate(bulk_a, 1'000'000);
    scheduler.set_flow_rate(bulk_b, 100'000);

    std::printf("tcfq demo: horizon=%lld ns, quantum=%u B, port_max=%llu B/s\n",
                static_cast<long long>(config.horizon_ns), config.quantum_bytes,
                static_cast<unsigned long long>(config.port_max_rate_bps));
    std::printf("Enqueue bulk backlog at t=0 (8 x 1000B A, 6 x 1000B B)\n");
    for (int i = 0; i < 8; ++i) {
        scheduler.enqueue(Packet{0, bulk_a, 1000, 0});
    }
    for (int i = 0; i < 6; ++i) {
        scheduler.enqueue(Packet{0, bulk_b, 1000, 0});
    }

    std::printf("\nDelivery trace (100 us virtual ticks):\n");
    const Nanoseconds step = 100 * kMicrosecondNs;
    for (Nanoseconds now = 0; now <= 130 * kMillisecondNs; now += step) {
        if (now == 1 * kMillisecondNs) {
            // A buggy/hostile sender claims a departure 200 ms ahead while the
            // horizon window is only 50 ms: the scheduler must drop it.
            const EnqueueResult bad = scheduler.enqueue_at(
                Packet{9001, bulk_a, 1000, now + 200 * kMillisecondNs}, now);
            std::printf("  [t=%.3f ms] horizon probe status=%d (horizon drops=%llu)\n",
                        static_cast<double>(now) / 1'000'000.0,
                        static_cast<int>(bad.status),
                        static_cast<unsigned long long>(
                            scheduler.stats().horizon_drops));
        }
        if (now == 3 * kMillisecondNs) {
            // The new interactive short flow arrives at t=3 ms and must win
            // new-flow priority over the backlogged bulk flows.
            const EnqueueResult voip_result =
                scheduler.enqueue_at(Packet{9002, voip, 64, 0}, now);
            std::printf("  [t=%.3f ms] new VOIP packet accepted, EDT=%lld ns\n",
                        static_cast<double>(now) / 1'000'000.0,
                        static_cast<long long>(voip_result.edt_ns));
        }
        const std::vector<DequeuedPacket> delivered = scheduler.drain(now);
        for (const DequeuedPacket& packet : delivered) {
            print_event(packet);
        }
    }

    const SchedulerStats stats = scheduler.stats();
    std::printf("\nSummary: sent=%llu packets (%llu bytes), horizon_drops=%llu, "
                "releases=%llu, rotations=%llu, queued=%zu\n",
                static_cast<unsigned long long>(stats.packets_sent),
                static_cast<unsigned long long>(stats.bytes_sent),
                static_cast<unsigned long long>(stats.horizon_drops),
                static_cast<unsigned long long>(stats.throttle_releases),
                static_cast<unsigned long long>(stats.rr_rotations),
                stats.queued_packets);
    for (const FlowStats& flow : scheduler.all_flow_stats()) {
        std::printf("  flow %llu: sent=%llu pkts / %llu B, effective_rate=%llu B/s, "
                    "established=%s\n",
                    static_cast<unsigned long long>(flow.id),
                    static_cast<unsigned long long>(flow.packets_sent),
                    static_cast<unsigned long long>(flow.bytes_sent),
                    static_cast<unsigned long long>(flow.effective_rate_bps),
                    flow.established ? "yes" : "no");
    }

    return stats.queued_packets == 0 && stats.horizon_drops == 1 ? 0 : 1;
}
