// Acceptance test suite for the HTB scheduler. No external test framework
// is used: a tiny check macro records failures and the process exits with
// a non-zero status if any expectation fails.

#include "htb/htb.hpp"

#include <cstdint>
#include <cstdio>
#include <string>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& message) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::printf("FAIL: %s\n", message.c_str());
    }
}

htb::ClassConfig make_config(uint64_t rate, uint64_t ceil,
                             uint64_t burst, uint64_t cburst,
                             uint64_t quantum, uint8_t prio = 0) {
    htb::ClassConfig cfg;
    cfg.rate = rate;
    cfg.ceil = ceil;
    cfg.burst = burst;
    cfg.cburst = cburst;
    cfg.quantum = quantum;
    cfg.prio = prio;
    return cfg;
}

void refill_sender(htb::Scheduler& scheduler, uint32_t leaf,
                   uint64_t packet_size, uint32_t packets) {
    for (uint32_t i = 0; i < packets; ++i) {
        scheduler.enqueue(leaf, htb::Packet{packet_size, i}, 0);
    }
}

// 1. Guaranteed rate isolation: two saturated leaves each converge on
// their own `rate`, regardless of quantum.
void test_rate_isolation() {
    htb::Scheduler scheduler;
    // Root guarantees 2000 B/s but the link allows 4000 B/s, leaving head
    // room for borrowing while each leaf keeps its own guaranteed rate.
    scheduler.add_root(1, make_config(2000, 4000, 2000, 4000, 1000));
    scheduler.add_class(2, 1, make_config(600, 4000, 600, 4000, 1000));
    scheduler.add_class(3, 1, make_config(1400, 4000, 1400, 4000, 1000));

    const uint64_t packet_size = 100;
    refill_sender(scheduler, 2, packet_size, 100000);
    refill_sender(scheduler, 3, packet_size, 100000);

    const uint64_t duration_ns = 10 * htb::kNanosecondsPerSecond;
    const uint64_t step_ns = 1'000'000;
    for (uint64_t t = 0; t < duration_ns; t += step_ns) {
        while (scheduler.dequeue(t).has_value()) {
        }
    }

    uint64_t bytes_a = scheduler.stats(2).bytes_sent;
    uint64_t bytes_b = scheduler.stats(3).bytes_sent;
    double ratio = static_cast<double>(bytes_a) /
                   static_cast<double>(bytes_b);
    check(ratio > 0.35 && ratio < 0.52,
          "rate isolation: leaf share ratio within [0.35, 0.52]");
    check(bytes_a > 4500 && bytes_a < 7500,
          "rate isolation: leaf A near 600 B/s over 10 s");
    check(bytes_b > 11500 && bytes_b < 16500,
          "rate isolation: leaf B near 1400 B/s over 10 s");
}

// 2. Idle sibling bandwidth is borrowed up to the class/root `ceil`.
void test_borrow_and_ceil() {
    htb::Scheduler scheduler;
    // The root's guaranteed rate covers the whole link so it stays green and
    // keeps lending; the borrowing leaf is still capped by its own ceil.
    scheduler.add_root(1, make_config(3000, 3000, 3000, 3000, 1000));
    scheduler.add_class(2, 1, make_config(1000, 3000, 1000, 3000, 1000));
    scheduler.add_class(3, 1, make_config(1000, 3000, 1000, 3000, 1000));

    const uint64_t packet_size = 100;
    refill_sender(scheduler, 2, packet_size, 100000);

    const uint64_t duration_ns = 10 * htb::kNanosecondsPerSecond;
    const uint64_t step_ns = 1'000'000;
    for (uint64_t t = 0; t < duration_ns; t += step_ns) {
        while (scheduler.dequeue(t).has_value()) {
        }
    }

    uint64_t bytes = scheduler.stats(2).bytes_sent;
    check(bytes > 27000, "borrow: leaf exceeds its guaranteed rate");
    // Steady-state is bounded by ceil; only the one-time initial burst
    // (at most burst + cburst bytes) may appear above it.
    check(bytes <= 30000 + 1000 + 3000,
          "borrow: leaf stays within ceil plus initial burst allowance");

    // After the burst drains, a second window must obey ceil strictly.
    htb::Scheduler steady;
    steady.add_root(1, make_config(3000, 3000, 3000, 3000, 1000));
    steady.add_class(2, 1, make_config(1000, 3000, 1000, 3000, 1000));
    steady.add_class(3, 1, make_config(1000, 3000, 1000, 3000, 1000));
    refill_sender(steady, 2, 100, 100000);
    const uint64_t warmup_ns = 2 * htb::kNanosecondsPerSecond;
    for (uint64_t t = 0; t < warmup_ns; t += step_ns) {
        while (steady.dequeue(t).has_value()) {
        }
    }
    uint64_t baseline = steady.stats(2).bytes_sent;
    for (uint64_t t = warmup_ns; t < duration_ns; t += step_ns) {
        while (steady.dequeue(t).has_value()) {
        }
    }
    uint64_t window = steady.stats(2).bytes_sent - baseline;
    check(window <= 8 * 3000 + 200,
          "borrow: steady-state window respects the 3000 B/s ceil");
}

// 3. A green CAN_SEND leaf outranks a yellow MAY_BORROW leaf.
void test_priority_color_ordering() {
    htb::Scheduler scheduler;
    // Root always stays green and keeps lending.
    scheduler.add_root(1, make_config(4000, 4000, 4000, 4000, 1000));
    scheduler.add_class(2, 1,
                        make_config(1500, 4000, 1500, 4000, 1000, 0));
    scheduler.add_class(3, 1,
                        make_config(500, 4000, 500, 4000, 1000, 7));

    const uint64_t packet_size = 1000;
    refill_sender(scheduler, 2, packet_size, 100);
    refill_sender(scheduler, 3, packet_size, 100);

    uint64_t t = 0;
    // H sits at prio 0, L at prio 7. While H's guaranteed bucket still has
    // tokens it occupies the prio-0 row which is always scanned before the
    // prio-7 row, so H is served exclusively even though L is also ready.
    std::size_t initial_l = scheduler.queue_depth(3);
    for (int i = 0; i < 2; ++i) {
        check(scheduler.dequeue(t).has_value(),
              "priority: high-priority packet dequeued");
    }
    check(scheduler.queue_depth(3) == initial_l,
          "priority: low-priority L starved while H is green");

    // Exhaust H's guaranteed bucket so H becomes a yellow borrower, then let
    // time advance: H refills faster (1500 vs 500 B/s) and reaches green
    // again while L is still waiting for guaranteed tokens.
    while (scheduler.color(2, t) == htb::Color::kCanSend) {
        if (!scheduler.dequeue(t).has_value()) {
            break;
        }
    }
    check(scheduler.color(2, t) == htb::Color::kMayBorrow,
          "priority: H becomes yellow after exhausting its burst");

    t = 700'000'000;
    check(scheduler.color(2, t) == htb::Color::kCanSend,
          "priority: H refills to green first");
    // L has never been served, so its guaranteed bucket is still full; the
    // point is that its prio-7 row is scanned after H's prio-0 row.
    check(scheduler.color(3, t) == htb::Color::kCanSend,
          "priority: L is ready but confined to the low-priority row");

    std::size_t queue_h = scheduler.queue_depth(2);
    std::size_t queue_l = scheduler.queue_depth(3);
    auto packet = scheduler.dequeue(t);
    check(packet.has_value(), "priority: a packet is dequeued");
    check(scheduler.queue_depth(2) == queue_h - 1 &&
              scheduler.queue_depth(3) == queue_l,
          "priority: exactly one H packet dequeued");
    check(scheduler.queue_depth(3) == queue_l,
          "priority: high-prio CAN_SEND H is served before prio-7 L");
}

// 3b. At the same priority, a green CAN_SEND leaf is served before a yellow
// MAY_BORROW leaf (colour takes precedence within the level).
void test_green_before_yellow_same_prio() {
    htb::Scheduler scheduler;
    scheduler.add_root(1, make_config(100000, 100000, 100000, 100000, 1000));
    // Leaf 2 keeps a large guaranteed bucket and stays green; leaf 3 has a
    // one-packet burst and turns yellow after its first transmission.
    scheduler.add_class(2, 1,
                        make_config(50000, 100000, 50000, 100000, 1000, 0));
    scheduler.add_class(3, 1,
                        make_config(1000, 100000, 100, 100000, 1000, 0));

    refill_sender(scheduler, 2, 100, 100);
    refill_sender(scheduler, 3, 100, 100);

    while (scheduler.color(3, 0) != htb::Color::kMayBorrow) {
        check(scheduler.dequeue(0).has_value(),
              "colour ordering: burst packet dequeued");
    }
    check(scheduler.color(2, 0) == htb::Color::kCanSend,
          "colour ordering: leaf 2 is green");
    check(scheduler.color(3, 0) == htb::Color::kMayBorrow,
          "colour ordering: leaf 3 is yellow");

    std::size_t queue_green = scheduler.queue_depth(2);
    std::size_t queue_yellow = scheduler.queue_depth(3);
    auto packet = scheduler.dequeue(0);
    check(packet.has_value(), "colour ordering: a packet is dequeued");
    check(scheduler.queue_depth(2) == queue_green - 1 &&
              scheduler.queue_depth(3) == queue_yellow,
          "colour ordering: green leaf served before yellow leaf");
}

// 4. Same-level DRR distributes spare bandwidth in proportion to quantum.
void test_drr_quantum_ratio() {
    htb::Scheduler scheduler;
    scheduler.add_root(1, make_config(3000, 3000, 3000, 3000, 1000));
    scheduler.add_class(2, 1, make_config(500, 3000, 500, 3000, 100, 0));
    scheduler.add_class(3, 1, make_config(500, 3000, 500, 3000, 300, 0));

    const uint64_t packet_size = 100;
    refill_sender(scheduler, 2, packet_size, 100000);
    refill_sender(scheduler, 3, packet_size, 100000);

    const uint64_t duration_ns = 10 * htb::kNanosecondsPerSecond;
    const uint64_t step_ns = 1'000'000;
    for (uint64_t t = 0; t < duration_ns; t += step_ns) {
        while (scheduler.dequeue(t).has_value()) {
        }
    }

    uint64_t small = scheduler.stats(2).bytes_sent;
    uint64_t large = scheduler.stats(3).bytes_sent;
    double ratio = static_cast<double>(large) /
                   static_cast<double>(small);
    check(ratio > 2.4 && ratio < 3.6,
          "DRR: 300/100 quantum yields ~3:1 bandwidth ratio");
}

// 5. An over-sized packet overdrafts both buckets to negative debt and the
// computed wake-up is the exact debt repayment instant.
void test_overdraft_and_wakeup() {
    htb::Scheduler scheduler;
    scheduler.add_root(1, make_config(1000, 10000, 1000, 1000, 1500));
    scheduler.add_class(2, 1, make_config(1000, 10000, 1000, 1000, 1500));

    scheduler.enqueue(2, htb::Packet{1500, 42}, 0);
    auto packet = scheduler.dequeue(0);
    check(packet.has_value() && packet->cookie == 42,
          "overdraft: 1500 B packet sent against 1000 B burst");
    check(scheduler.tokens(2) == -500, "overdraft: leaf tokens = -500");
    check(scheduler.ctokens(2) == -500, "overdraft: leaf ctokens = -500");
    check(scheduler.tokens(1) == -500,
          "overdraft: root tokens charged as well");
    check(scheduler.color(2, 0) == htb::Color::kCantSend,
          "overdraft: leaf is red");
    check(!scheduler.dequeue(0).has_value(),
          "overdraft: no further send while red");

    scheduler.enqueue(2, htb::Packet{100, 1}, 0);
    auto wake = scheduler.next_wakeup_ns(0);
    check(wake.has_value(), "overdraft: wake-up timestamp present");
    check(wake.value() == 500'000'000,
          "overdraft: exact 500 ms repayment wake-up");

    // Reaching the wake-up instant in a single clock jump repays the debt.
    auto later = scheduler.dequeue(500'000'000);
    check(later.has_value() && later->size == 100,
          "overdraft: queued packet preserved and sent at repayment");
}

// 6. Charges propagate through every ancestor of a deep tree.
void test_hierarchical_charge() {
    htb::Scheduler scheduler;
    scheduler.add_root(1, make_config(10000, 10000, 10000, 10000, 1000));
    scheduler.add_class(2, 1, make_config(5000, 10000, 5000, 10000, 1000));
    scheduler.add_class(3, 2, make_config(2000, 10000, 2000, 10000, 1000));

    scheduler.enqueue(3, htb::Packet{800, 7}, 0);
    auto packet = scheduler.dequeue(0);
    check(packet.has_value(), "hierarchy: leaf packet sent");
    check(scheduler.tokens(3) == 1200,
          "hierarchy: leaf tokens 2000-800");
    check(scheduler.tokens(2) == 4200,
          "hierarchy: inner tokens 5000-800");
    check(scheduler.tokens(1) == 9200,
          "hierarchy: root tokens 10000-800");
    check(scheduler.ctokens(3) == 9200,
          "hierarchy: leaf ctokens 10000-800");
}

// 7. Online rate/ceil/prio changes keep every queued packet.
void test_dynamic_reconfigure() {
    htb::Scheduler scheduler;
    scheduler.add_root(1, make_config(1000, 1000, 1000, 1000, 1000));
    scheduler.add_class(2, 1, make_config(500, 1000, 500, 1000, 1000));

    refill_sender(scheduler, 2, 100, 50);
    check(scheduler.queue_depth(2) == 50,
          "reconfigure: packets queued");

    auto new_cfg = make_config(800, 1000, 800, 1000, 1000);
    scheduler.update_config(2, new_cfg);
    scheduler.set_prio(2, 3);
    check(scheduler.queue_depth(2) == 50,
          "reconfigure: queue untouched after config change");

    const uint64_t duration_ns = 5 * htb::kNanosecondsPerSecond;
    const uint64_t step_ns = 1'000'000;
    for (uint64_t t = 0; t < duration_ns; t += step_ns) {
        while (scheduler.dequeue(t).has_value()) {
        }
    }
    check(scheduler.stats(2).packets_sent == 50,
          "reconfigure: all queued packets eventually sent");
}

// 8. Configuration validation rejects illegal trees and reconfigurations.
void test_validation() {
    htb::Scheduler scheduler;
    bool threw = false;
    try {
        scheduler.add_root(1, make_config(2000, 1000, 1000, 1000, 1000));
    } catch (const htb::HtbError&) {
        threw = true;
    }
    check(threw, "validation: rate > ceil rejected");

    scheduler.add_root(1, make_config(1000, 1000, 1000, 1000, 1000));
    threw = false;
    try {
        scheduler.add_class(2, 1,
                            make_config(800, 2000, 800, 2000, 1000));
    } catch (const htb::HtbError&) {
        threw = true;
    }
    check(threw, "validation: child ceil > parent ceil rejected");

    scheduler.add_class(2, 1, make_config(600, 1000, 600, 1000, 1000));
    threw = false;
    try {
        scheduler.add_class(3, 1,
                            make_config(600, 1000, 600, 1000, 1000));
    } catch (const htb::HtbError&) {
        threw = true;
    }
    check(threw,
          "validation: sum of child rates > parent ceil rejected");

    threw = false;
    try {
        scheduler.set_prio(2, 8);
    } catch (const htb::HtbError&) {
        threw = true;
    }
    check(threw, "validation: prio outside [0,7] rejected");

    threw = false;
    try {
        scheduler.enqueue(1, htb::Packet{10, 0}, 0);
    } catch (const htb::HtbError&) {
        threw = true;
    }
    check(threw, "validation: enqueue on inner class rejected");
}

// 9. A red ancestor blocks yellow descendants until it recovers.
void test_red_ancestor_blocks() {
    htb::Scheduler scheduler;
    scheduler.add_root(1, make_config(1000, 1000, 1000, 1000, 1000));
    scheduler.add_class(2, 1, make_config(500, 1000, 500, 1000, 1000));
    scheduler.add_class(3, 1, make_config(500, 1000, 500, 1000, 1000));

    refill_sender(scheduler, 2, 600, 10);
    refill_sender(scheduler, 3, 600, 10);

    // Drain the whole tree into red debt.
    while (scheduler.dequeue(0).has_value()) {
    }
    check(scheduler.color(1, 0) == htb::Color::kCantSend,
          "red ancestor: root becomes red");
    check(!scheduler.dequeue(1000).has_value(),
          "red ancestor: descendants blocked");

    auto wake = scheduler.next_wakeup_ns(1000);
    check(wake.has_value() && wake.value() > 1000,
          "red ancestor: wake-up strictly after current time");
}

// 10. Arbitrary-depth tree: charges propagate through every level and
// borrowing registers against the nearest green ancestor.
void test_deep_tree() {
    htb::Scheduler scheduler;
    scheduler.add_root(1, make_config(100000, 100000, 100000, 100000, 1000));
    scheduler.add_class(2, 1,
                        make_config(50000, 100000, 50000, 100000, 1000));
    scheduler.add_class(3, 2,
                        make_config(20000, 100000, 20000, 100000, 1000));
    scheduler.add_class(4, 3,
                        make_config(10000, 100000, 10000, 100000, 1000));
    scheduler.add_class(5, 4,
                        make_config(8000, 100000, 8000, 100000, 1000));

    scheduler.enqueue(5, htb::Packet{1234, 99}, 0);
    auto packet = scheduler.dequeue(0);
    check(packet.has_value() && packet->size == 1234,
          "deep tree: leaf four levels down sends");
    check(scheduler.tokens(5) == 8000 - 1234,
          "deep tree: level-4 leaf charged");
    check(scheduler.tokens(4) == 10000 - 1234,
          "deep tree: level-3 ancestor charged");
    check(scheduler.tokens(3) == 20000 - 1234,
          "deep tree: level-2 ancestor charged");
    check(scheduler.tokens(2) == 50000 - 1234,
          "deep tree: level-1 ancestor charged");
    check(scheduler.tokens(1) == 100000 - 1234,
          "deep tree: root charged");
}

// 11. Leaf FIFO preserves enqueue order even across throttling gaps.
void test_fifo_ordering() {
    htb::Scheduler scheduler;
    scheduler.add_root(1, make_config(1000, 1000, 1000, 1000, 1000));
    scheduler.add_class(2, 1, make_config(500, 1000, 500, 1000, 1000));

    for (uint64_t cookie = 1; cookie <= 20; ++cookie) {
        scheduler.enqueue(2, htb::Packet{100, cookie}, 0);
    }
    uint64_t expected = 1;
    uint64_t t = 0;
    while (scheduler.has_pending()) {
        if (auto packet = scheduler.dequeue(t)) {
            check(packet->cookie == expected,
                  "FIFO: packets dequeued in enqueue order");
            ++expected;
        }
        t += 10'000'000;
    }
    check(expected == 21, "FIFO: all 20 packets delivered in order");
}

// 12. next_wakeup returns nullopt once the tree is fully drained.
void test_empty_wakeup() {
    htb::Scheduler scheduler;
    scheduler.add_root(1, make_config(1000, 1000, 1000, 1000, 1000));
    scheduler.add_class(2, 1, make_config(500, 1000, 500, 1000, 1000));

    check(!scheduler.next_wakeup_ns(0).has_value(),
          "empty tree: no wake-up when nothing is queued");
    scheduler.enqueue(2, htb::Packet{100, 1}, 0);
    check(scheduler.next_wakeup_ns(0).has_value(),
          "empty tree: wake-up appears after enqueue");
    (void)scheduler.dequeue(0);
    check(!scheduler.next_wakeup_ns(1).has_value(),
          "empty tree: wake-up cleared after drain");
}

// 13. The virtual clock is monotonic; backwards time and zero-length packets
// are rejected, and unknown class ids report errors.
void test_input_rejection() {
    htb::Scheduler scheduler;
    scheduler.add_root(1, make_config(1000, 1000, 1000, 1000, 1000));
    scheduler.add_class(2, 1, make_config(500, 1000, 500, 1000, 1000));

    bool threw = false;
    try {
        scheduler.enqueue(2, htb::Packet{0, 0}, 0);
    } catch (const htb::HtbError&) {
        threw = true;
    }
    check(threw, "reject: zero-length packet");

    scheduler.enqueue(2, htb::Packet{100, 1}, 0);
    check(scheduler.dequeue(999).has_value(),
          "reject: valid forward clock accepted");

    threw = false;
    try {
        scheduler.enqueue(2, htb::Packet{100, 2}, 1000);
        scheduler.dequeue(500);
    } catch (const htb::HtbError&) {
        threw = true;
    }
    check(threw, "reject: backwards virtual clock");

    threw = false;
    try {
        (void)scheduler.tokens(4242);
    } catch (const htb::HtbError&) {
        threw = true;
    }
    check(threw, "reject: unknown class id access");
}

// 14. Lowering a leaf rate online tightens its long-run throughput without
// dropping any queued packet.
void test_online_rate_change() {
    htb::Scheduler scheduler;
    scheduler.add_root(1, make_config(10000, 10000, 10000, 10000, 1000));
    scheduler.add_class(2, 1, make_config(2000, 2000, 2000, 2000, 1000));

    refill_sender(scheduler, 2, 100, 5000);
    const uint64_t step_ns = 100'000;
    for (uint64_t t = 0; t < 2 * htb::kNanosecondsPerSecond; t += step_ns) {
        while (scheduler.dequeue(t).has_value()) {
        }
    }
    check(scheduler.queue_depth(2) > 0,
          "online rate: packets remain queued before reconfigure");

    scheduler.update_config(
        2, make_config(500, 2000, 500, 2000, 1000));
    uint64_t queued = scheduler.queue_depth(2);
    for (uint64_t t = 2 * htb::kNanosecondsPerSecond;
         t < 6 * htb::kNanosecondsPerSecond; t += step_ns) {
        while (scheduler.dequeue(t).has_value()) {
        }
    }
    check(scheduler.queue_depth(2) < queued,
          "online rate: queue keeps draining after rate reduction");
    check(scheduler.queue_depth(2) > 0 ||
              scheduler.stats(2).packets_sent == 5000,
          "online rate: no packets are dropped");
}

// 15. With a rate that does not divide the nanosecond cleanly, the reported
// wake-up is rounded up conservatively and a packet is genuinely sendable
// exactly at that timestamp (no spurious early wake-up).
void test_wakeup_rounding_precision() {
    htb::Scheduler scheduler;
    scheduler.add_root(1, make_config(333, 333, 333, 333, 1000));
    scheduler.add_class(2, 1, make_config(333, 333, 333, 333, 1000));

    scheduler.enqueue(2, htb::Packet{1000, 0}, 0);
    check(scheduler.dequeue(0).has_value(),
          "wakeup precision: overdraft packet sent");
    check(scheduler.tokens(2) == 333 - 1000,
          "wakeup precision: leaf overdrafts to -667");

    scheduler.enqueue(2, htb::Packet{50, 0}, 0);
    auto wake = scheduler.next_wakeup_ns(0);
    check(wake.has_value(), "wakeup precision: wake-up reported");
    // ceil(667 * 1e9 / 333) = 2003003004 ns.
    check(wake.value() == 2003003004ULL,
          "wakeup precision: rounded-up exact repayment timestamp");
    check(scheduler.dequeue(wake.value()).has_value(),
          "wakeup precision: packet sendable at the reported instant");
}

} // namespace

int main() {
    test_rate_isolation();
    test_borrow_and_ceil();
    test_priority_color_ordering();
    test_green_before_yellow_same_prio();
    test_drr_quantum_ratio();
    test_overdraft_and_wakeup();
    test_hierarchical_charge();
    test_dynamic_reconfigure();
    test_validation();
    test_red_ancestor_blocks();
    test_deep_tree();
    test_fifo_ordering();
    test_empty_wakeup();
    test_input_rejection();
    test_online_rate_change();
    test_wakeup_rounding_precision();

    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
