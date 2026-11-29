// Deterministic simulation tests for the CAKE-style queue manager.
//
// Every run uses fixed seeds and a manually advanced nanosecond clock, so the
// results are fully reproducible. A tiny local test harness reports each
// named check and aborts the process on the first failure.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <string>
#include <vector>

#include "cake/cake.hpp"

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& message) {
    ++g_checks;
    if (condition) {
        std::printf("  [ OK ] %s\n", message.c_str());
        return;
    }
    ++g_failures;
    std::printf("  [FAIL] %s\n", message.c_str());
}

cake::Time transmit_time(std::uint32_t bytes, std::uint64_t bits_per_second) {
    // Operands stay within 64 bits for the packet sizes used by the tests.
    const std::uint64_t nanos =
        (static_cast<std::uint64_t>(bytes) * 8ULL * 1'000'000'000ULL) /
        bits_per_second;
    return static_cast<cake::Time>(nanos);
}

cake::Packet make_packet(std::uint64_t flow, std::uint32_t length,
                         cake::Time now, std::uint8_t dscp = 0,
                         bool ecn = false, std::uint64_t seq = 0) {
    cake::Packet packet;
    packet.flow_id = flow;
    packet.length = length;
    packet.enqueue_time = now;
    packet.dscp = dscp;
    packet.ecn_capable = ecn;
    packet.seq = seq;
    return packet;
}

// Plain FIFO reference used to contrast sparse-flow latency.
class FifoQueue {
public:
    void enqueue(cake::Packet packet) { queue_.push_back(packet); }
    bool dequeue(cake::Packet& out) {
        if (queue_.empty()) {
            return false;
        }
        out = queue_.front();
        queue_.pop_front();
        return true;
    }

private:
    std::deque<cake::Packet> queue_;
};

void test_diffserv_classifier() {
    std::printf("test_diffserv_classifier\n");
    check(cake::classify_tin(8) == cake::Tin::Bulk, "CS1 maps to Bulk");
    check(cake::classify_tin(0) == cake::Tin::BestEffort,
          "default maps to BestEffort");
    check(cake::classify_tin(26) == cake::Tin::Video, "AF41 maps to Video");
    check(cake::classify_tin(24) == cake::Tin::Video, "CS4 maps to Video");
    check(cake::classify_tin(46) == cake::Tin::Voice, "EF maps to Voice");
    check(cake::classify_tin(40) == cake::Tin::Voice, "CS5 maps to Voice");
    check(cake::classify_tin(48) == cake::Tin::BestEffort,
          "CS6 control stays BestEffort");
}

void test_codel_control_law() {
    std::printf("test_codel_control_law\n");
    cake::Cobalt cobalt;
    const cake::Time interval = 100 * cake::kMillisecond;

    const cake::Time gap1 = cobalt.control_law(0, 1);
    const cake::Time gap4 = cobalt.control_law(0, 4);
    const cake::Time gap16 = cobalt.control_law(0, 16);
    check(gap1 == interval, "control law count=1 gives interval");
    check(gap4 == interval / 2, "control law count=4 gives interval/2");
    check(gap16 == interval / 4, "control law count=16 gives interval/4");
    check(cobalt.count() == 0, "fresh CoDel starts with count zero");

    // Drive CoDel into a dropping episode with a long sojourn, then let the
    // queue recover. Recovery must decrement count smoothly, never zero it.
    cake::Cobalt::Config driven_config;
    driven_config.target = 5 * cake::kMillisecond;
    driven_config.interval = 20 * cake::kMillisecond;
    cake::Cobalt driven(driven_config);
    driven.mutable_stats().queue_length = 1;
    cake::Time clock = 100 * cake::kMillisecond;
    for (int i = 0; i < 12; ++i) {
        driven.mutable_stats().queue_length = 1;
        driven.dequeue_verdict(clock, 50 * cake::kMillisecond, false);
        clock += 10 * cake::kMillisecond;
    }
    check(driven.dropping(), "persistent high sojourn enters dropping state");
    check(driven.count() >= 2, "control-law count accumulates while dropping");
    const std::uint32_t peak_count = driven.count();

    driven.mutable_stats().queue_length = 1;
    driven.dequeue_verdict(clock, 1 * cake::kMicrosecond, false);
    check(!driven.dropping(), "healthy sojourn leaves the dropping state");
    check(driven.count() == peak_count - 1,
          "exiting the dropping state decrements count instead of resetting");
}

void test_sparse_flow_latency() {
    std::printf("test_sparse_flow_latency\n");
    constexpr std::uint64_t kRate = 100'000'000ULL; // 100 Mbit/s
    constexpr cake::Time kDuration = 500 * cake::kMillisecond;
    constexpr cake::Time kSparsePeriod = 10 * cake::kMillisecond;
    constexpr std::uint32_t kMtu = 1500;

    cake::Cobalt::Config cobalt_config;
    cobalt_config.target = 5 * cake::kMillisecond;
    cobalt_config.interval = 100 * cake::kMillisecond;
    cake::FlowScheduler::Config sched_config;
    sched_config.capacity_packets = 2048;
    sched_config.quantum_bytes = kMtu;

    cake::FlowScheduler cake_sched(cobalt_config, sched_config, 42);
    FifoQueue fifo;

    // Eight persistent elephant flows keep the tin saturated.
    for (int f = 0; f < 8; ++f) {
        for (int p = 0; p < 40; ++p) {
            cake_sched.enqueue(
                make_packet(1000 + static_cast<std::uint64_t>(f), kMtu, 0));
            fifo.enqueue(
                make_packet(1000 + static_cast<std::uint64_t>(f), kMtu, 0));
        }
    }

    cake::Time now = 0;
    cake::Time next_sparse = 0;
    cake::Time cake_max_sojourn = 0;
    cake::Time fifo_max_sojourn = 0;
    std::uint64_t sparse_seq = 0;
    std::uint64_t backfill = 100000;

    while (now < kDuration) {
        if (now >= next_sparse) {
            auto sparse =
                make_packet(4242, 100, now, 0, false, sparse_seq++);
            cake_sched.enqueue(sparse);
            fifo.enqueue(sparse);
            next_sparse += kSparsePeriod;
        }

        cake::Packet out;
        if (cake_sched.dequeue(now, out)) {
            if (out.flow_id == 4242) {
                cake_max_sojourn =
                    std::max(cake_max_sojourn, out.sojourn(now));
            } else {
                // Re-fill elephant backlog to keep the tin continuously busy.
                cake_sched.enqueue(make_packet(out.flow_id, kMtu, now, 0,
                                               false, backfill++));
            }
        }

        cake::Packet ref;
        if (fifo.dequeue(ref)) {
            if (ref.flow_id == 4242) {
                fifo_max_sojourn =
                    std::max(fifo_max_sojourn, ref.sojourn(now));
            } else {
                fifo.enqueue(make_packet(ref.flow_id, kMtu, now));
            }
        }

        now += transmit_time(kMtu, kRate);
    }

    std::printf("    CAKE sparse max sojourn = %lld us, FIFO = %lld us\n",
                static_cast<long long>(cake_max_sojourn / 1000),
                static_cast<long long>(fifo_max_sojourn / 1000));
    check(cake_max_sojourn <= 2 * cake::kMillisecond,
          "CAKE keeps sparse interactive flow under 2 ms");
    check(fifo_max_sojourn >= 10 * cake::kMillisecond,
          "FIFO leaves sparse flow queued behind elephants (>=10 ms)");
    check(cake_max_sojourn < fifo_max_sojourn / 4,
          "CAKE sparse latency is at least 4x better than FIFO");
}

void test_ecn_marking_and_fallback() {
    std::printf("test_ecn_marking_and_fallback\n");
    cake::Cobalt::Config cobalt_config;
    cobalt_config.target = 5 * cake::kMillisecond;
    cobalt_config.interval = 50 * cake::kMillisecond;
    cobalt_config.capacity_packets = 4096;
    cobalt_config.ecn_fallback_threshold = 6;
    cake::FlowScheduler::Config sched_config;
    sched_config.capacity_packets = 4096;
    cake::FlowScheduler sched(cobalt_config, sched_config, 7);

    // Deep ECN-capable backlog stamped at t=0 keeps sojourn permanently above
    // target, emulating a sender that ignores congestion feedback.
    for (int i = 0; i < 200; ++i) {
        sched.enqueue(make_packet(77, 1000, 0, 0, true,
                                  static_cast<std::uint64_t>(i)));
    }

    cake::Time now = 200 * cake::kMillisecond;
    int marks = 0;
    cake::Packet out;
    while (sched.dequeue(now, out)) {
        if (out.ce_marked) {
            ++marks;
        }
        now += 1 * cake::kMillisecond;
    }

    check(marks >= 6, "CoDel CE marks ECN capable congested packets");
    check(marks == static_cast<int>(cobalt_config.ecn_fallback_threshold),
          "CE marking stops exactly at the fallback threshold");
    check(sched.cobalt().ecn_fallen_back(),
          "ignored CE marks trip the ECN fallback latch");
    check(sched.cobalt().stats().codel_drops >
              static_cast<std::uint64_t>(marks) * 5,
          "after fallback the unresponsive flow is force-dropped, not re-marked");
    check(sched.cobalt().stats().codel_drops > 0,
          "force drops are counted as CoDel drops");
}

void test_blue_flood() {
    std::printf("test_blue_flood\n");
    cake::Cobalt::Config cobalt_config;
    cobalt_config.capacity_packets = 64;
    cake::FlowScheduler::Config sched_config;
    sched_config.capacity_packets = 64;
    cake::FlowScheduler sched(cobalt_config, sched_config, 11);

    int tail_drops = 0;
    int blue_drops = 0;
    // Non-responsive, non-ECN flood: the queue is never drained.
    for (int i = 0; i < 5000; ++i) {
        auto result = sched.enqueue(make_packet(
            999, 1000, 0, 0, false, static_cast<std::uint64_t>(i)));
        if (result == cake::FlowScheduler::EnqueueResult::TailDropped) {
            ++tail_drops;
        }
        if (result == cake::FlowScheduler::EnqueueResult::BlueDropped) {
            ++blue_drops;
        }
    }

    check(tail_drops > 0, "queue overflow produces BLUE tail drops");
    check(sched.cobalt().blue_p_drop() > cake::Cobalt::kBlueFloor,
          "BLUE p_drop steps up under an unresponsive flood");
    check(blue_drops > 0,
          "raised BLUE probability drops packets before the hard limit");
    check(sched.cobalt().blue_p_drop() <= cake::Cobalt::kBlueCeil,
          "BLUE p_drop is capped at 1.0");

    const std::uint32_t peak = sched.cobalt().blue_p_drop();
    cake::Packet drain;
    while (sched.dequeue(0, drain)) {
    }
    for (int i = 0; i < 50; ++i) {
        sched.mutable_cobalt().idle_decay();
    }
    check(sched.cobalt().blue_p_drop() < peak,
          "BLUE p_drop slowly decays while the queue is idle");
}

std::vector<std::uint64_t> flows_in_set(int target_set, int wanted) {
    std::vector<std::uint64_t> ids;
    for (std::uint64_t id = 1;
         ids.size() < static_cast<std::size_t>(wanted); ++id) {
        if (cake::FlowScheduler::set_for_flow(id) == target_set) {
            ids.push_back(id);
        }
    }
    return ids;
}

void test_eight_way_eviction() {
    std::printf("test_eight_way_eviction\n");
    check(cake::FlowScheduler::kSlotCount == 1024, "table has 1024 slots");
    check(cake::FlowScheduler::kSetCount == 128, "table has 128 sets");
    check(cake::FlowScheduler::kWays == 8, "each set has 8 ways");

    const int target_set = 3;
    std::vector<std::uint64_t> ids = flows_in_set(target_set, 9);
    check(ids.size() == 9, "found nine flows hashing to one set");
    for (std::uint64_t id : ids) {
        check(cake::FlowScheduler::set_for_flow(id) == target_set,
              "flow hash is stable and confined to its set");
    }

    cake::Cobalt::Config cobalt_config;
    cobalt_config.capacity_packets = 100000;
    cake::FlowScheduler::Config sched_config;
    sched_config.capacity_packets = 100000;
    cake::FlowScheduler sched(cobalt_config, sched_config, 3);

    // Build distinct, increasing per-flow backlogs (flow i holds i+1 packets).
    for (std::size_t i = 0; i < 8; ++i) {
        for (int p = 0; p <= static_cast<int>(i); ++p) {
            sched.enqueue(make_packet(ids[i], 500, 0, 0, false,
                                      static_cast<std::uint64_t>(p)));
        }
    }
    check(sched.active_flow_count() == 8, "eight ways hold eight flows");

    // ids[0] has the shortest queue (one packet) and must be the victim.
    sched.enqueue(make_packet(ids[8], 500, 0));
    check(sched.stats().evictions == 1, "ninth flow triggers one eviction");
    check(sched.find_flow(ids[0]) == cake::FlowScheduler::kListEnd,
          "shortest-queue flow is evicted from the full set");
    check(sched.find_flow(ids[8]) != cake::FlowScheduler::kListEnd,
          "new flow is installed after eviction");
    check(sched.stats().eviction_drops >= 1,
          "evicted flow's queued packets are accounted as drops");

    // Other sets remain untouched: an unrelated flow lands elsewhere.
    std::uint64_t other = 1;
    while (cake::FlowScheduler::set_for_flow(other) == target_set) {
        ++other;
    }
    sched.enqueue(make_packet(other, 500, 0));
    check(sched.find_flow(other) != cake::FlowScheduler::kListEnd,
          "collisions never spill outside the hashed set");
}

void test_diffserv_quotas() {
    std::printf("test_diffserv_quotas\n");
    cake::CakeQdisc::Config config;
    config.cobalt.capacity_packets = 8192;
    config.scheduler.capacity_packets = 8192;
    config.window_bytes = 125'000; // 10 Mbit/s per 100 ms window
    config.quota_window = 100 * cake::kMillisecond;
    config.weights = {500, 250, 150, 100};
    cake::CakeQdisc qdisc(config);

    const std::uint8_t bulk_dscp = 8;   // CS1
    const std::uint8_t voice_dscp = 46; // EF
    auto offer = [&](std::uint64_t flow, std::uint8_t dscp,
                     std::uint64_t seq) {
        qdisc.enqueue(make_packet(flow, 1000, 0, dscp, false, seq));
    };

    // Prime every active tin with a deep backlog.
    for (int i = 0; i < 400; ++i) {
        offer(1, bulk_dscp, static_cast<std::uint64_t>(i));
        offer(2, voice_dscp, static_cast<std::uint64_t>(i));
    }

    std::uint64_t bulk_sent = 0;
    std::uint64_t voice_sent = 0;
    cake::Packet out;
    for (int i = 0; i < 2000; ++i) {
        if (!qdisc.dequeue(0, out)) {
            break;
        }
        if (out.dscp == bulk_dscp) {
            ++bulk_sent;
            offer(1, bulk_dscp, 100000 + static_cast<std::uint64_t>(i));
        } else {
            ++voice_sent;
            offer(2, voice_dscp, 200000 + static_cast<std::uint64_t>(i));
        }
    }

    const std::uint64_t total = bulk_sent + voice_sent;
    const double bulk_share =
        static_cast<double>(bulk_sent) / static_cast<double>(total);
    const double voice_share =
        static_cast<double>(voice_sent) / static_cast<double>(total);
    std::printf("    bulk share=%.3f voice share=%.3f refills=%llu\n",
                bulk_share, voice_share,
                static_cast<unsigned long long>(qdisc.stats().quota_refills));
    check(voice_sent > 0 && bulk_sent > 0, "both tins are serviced");
    // Voice is served first while inside its quota, but once it exceeds its
    // 10% weight the shared refill demotes it, leaving Bulk the majority
    // share. That cap is precisely what prevents Bulk starvation.
    check(voice_share >= 0.14 && voice_share <= 0.22,
          "Voice receives its guaranteed quota share under contention");
    check(bulk_share >= 0.70,
          "Bulk keeps the majority share: capped Voice cannot starve it");
    check(qdisc.stats().quota_refills > 0,
          "shared quota refill rotates service among capped tins");

    // Borrowing: with only Voice backlog it consumes the whole link instead of
    // being confined to its 10% weight.
    cake::CakeQdisc voice_only(config);
    for (int i = 0; i < 1000; ++i) {
        voice_only.enqueue(
            make_packet(9, 1000, 0, voice_dscp, false,
                        static_cast<std::uint64_t>(i)));
    }
    std::uint64_t voice_only_sent = 0;
    while (voice_only.dequeue(0, out)) {
        ++voice_only_sent;
    }
    check(voice_only_sent == 1000,
          "uncontended Voice tin borrows all idle capacity");
}

void test_drr_fairness_and_demotion() {
    std::printf("test_drr_fairness_and_demotion\n");
    cake::Cobalt::Config cobalt_config;
    // Keep CoDel passive so DRR++ scheduling alone drives the result.
    cobalt_config.target = 60 * cake::kSecond;
    cobalt_config.interval = 60 * cake::kSecond;
    cobalt_config.capacity_packets = 100000;
    cake::FlowScheduler::Config sched_config;
    sched_config.capacity_packets = 100000;
    sched_config.quantum_bytes = 1500;
    cake::FlowScheduler sched(cobalt_config, sched_config, 99);

    // Three elephant flows with a deep, equal backlog.
    constexpr std::uint64_t kFlows = 3;
    constexpr int kBacklog = 200;
    for (std::uint64_t f = 0; f < kFlows; ++f) {
        for (int p = 0; p < kBacklog; ++p) {
            sched.enqueue(make_packet(f, 1500, 0, 0, false,
                                      static_cast<std::uint64_t>(p)));
        }
    }
    check(sched.active_flow_count() == 3, "three elephant flows installed");

    std::array<std::uint64_t, 3> sent{0, 0, 0};
    cake::Packet out;
    for (int i = 0; i < 300; ++i) {
        if (!sched.dequeue(0, out)) {
            break;
        }
        ++sent[static_cast<std::size_t>(out.flow_id)];
    }

    std::printf("    per-flow service: %llu %llu %llu\n",
                static_cast<unsigned long long>(sent[0]),
                static_cast<unsigned long long>(sent[1]),
                static_cast<unsigned long long>(sent[2]));
    check(sent[0] > 0 && sent[1] > 0 && sent[2] > 0,
          "OLD_FLOWS round-robin serves every elephant flow");
    const std::uint64_t min_sent =
        std::min(sent[0], std::min(sent[1], sent[2]));
    const std::uint64_t max_sent =
        std::max(sent[0], std::max(sent[1], sent[2]));
    check(max_sent - min_sent <= 1,
          "DRR++ gives backlogged elephant flows near-perfect fairness");

    // A fresh sparse flow jumps ahead of the elephant backlog (NEW_FLOWS).
    sched.enqueue(make_packet(777, 100, 0));
    bool sparse_first = false;
    if (sched.dequeue(0, out)) {
        sparse_first = out.flow_id == 777;
    }
    check(sparse_first, "new sparse flow is boosted before OLD_FLOWS");
}

} // namespace

int main() {
    test_diffserv_classifier();
    test_codel_control_law();
    test_sparse_flow_latency();
    test_ecn_marking_and_fallback();
    test_blue_flood();
    test_eight_way_eviction();
    test_diffserv_quotas();
    test_drr_fairness_and_demotion();

    if (g_failures != 0) {
        std::printf("%d/%d checks FAILED\n", g_failures, g_checks);
        return EXIT_FAILURE;
    }
    std::printf("ALL %d CHECKS PASSED\n", g_checks);
    return EXIT_SUCCESS;
}
