// Unit tests for afdx_guard. Uses a tiny self-contained harness so the test
// binary has no third-party dependencies (matching the library requirement).

#include "afdx_guard/afdx_guard.hpp"
#include "afdx_guard/clock.hpp"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

using namespace afdx_guard;

namespace agtest {

struct TestCase {
    const char* name;
    void (*fn)();
};

std::vector<TestCase>& cases() {
    static std::vector<TestCase> registry;
    return registry;
}

struct Registrar {
    Registrar(const char* name, void (*fn)()) {
        cases().push_back(TestCase{name, fn});
    }
};

int checks_total = 0;
int failures_total = 0;
int case_failures = 0;

Frame makeFrame(uint16_t vl_id, uint16_t dst_port, Network network,
                uint8_t sequence, int64_t timestamp_ns) {
    Frame frame{};
    frame.vl_id = vl_id;
    frame.dst_port = dst_port;
    frame.network = network;
    frame.sequence = sequence;
    frame.timestamp_ns = timestamp_ns;
    frame.length = 128;
    return frame;
}

constexpr int64_t msToNs(int64_t ms) { return ms * 1'000'000LL; }

} // namespace agtest

#define AG_CHECK(condition)                                                    \
    do {                                                                       \
        ++agtest::checks_total;                                                \
        if (!(condition)) {                                                    \
            ++agtest::failures_total;                                          \
            ++agtest::case_failures;                                           \
            std::printf("    CHECK FAILED %s:%d: %s\n", __FILE__, __LINE__,    \
                        #condition);                                           \
        }                                                                      \
    } while (0)

#define AG_CHECK_EQ(lhs, rhs)                                                  \
    do {                                                                       \
        ++agtest::checks_total;                                                \
        if (!((lhs) == (rhs))) {                                               \
            ++agtest::failures_total;                                          \
            ++agtest::case_failures;                                           \
            std::printf("    CHECK EQ FAILED %s:%d: %s != %s\n", __FILE__,     \
                        __LINE__, #lhs, #rhs);                                 \
        }                                                                      \
    } while (0)

#define AG_TEST(name)                                                          \
    static void name();                                                        \
    static agtest::Registrar ag_registrar_##name(#name, name);                  \
    static void name()

// ---------------------------------------------------------------------------
// MAC / VL addressing
// ---------------------------------------------------------------------------

AG_TEST(mac_vl_encoding_roundtrip) {
    uint8_t mac[6] = {0};
    buildDestinationMac(0x07D0U, mac); // VL 2000
    AG_CHECK_EQ(static_cast<int>(mac[0]), 0x03);
    AG_CHECK_EQ(static_cast<int>(mac[1]), 0x00);
    AG_CHECK_EQ(static_cast<int>(mac[2]), 0x00);
    AG_CHECK_EQ(static_cast<int>(mac[3]), 0x00);
    AG_CHECK_EQ(static_cast<int>(mac[4]), 0x07);
    AG_CHECK_EQ(static_cast<int>(mac[5]), 0xD0);
    AG_CHECK(isValidAfdxDestinationMac(mac));

    uint16_t vl_id = 0;
    AG_CHECK(extractVlIdFromDestinationMac(mac, vl_id));
    AG_CHECK_EQ(static_cast<int>(vl_id), 2000);

    uint8_t not_afdx[6] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x01};
    AG_CHECK(!isValidAfdxDestinationMac(not_afdx));
    AG_CHECK(!extractVlIdFromDestinationMac(not_afdx, vl_id));
    AG_CHECK(!extractVlIdFromDestinationMac(nullptr, vl_id));

    MacAddressLayout custom;
    custom.constant_prefix = {0x03U, 0xAAU, 0xBBU, 0xCCU};
    uint8_t custom_mac[6] = {0};
    buildDestinationMac(0x1234U, custom_mac, custom);
    AG_CHECK_EQ(static_cast<int>(custom_mac[1]), 0xAA);
    AG_CHECK_EQ(static_cast<int>(custom_mac[3]), 0xCC);
    AG_CHECK(extractVlIdFromDestinationMac(custom_mac, vl_id, custom));
    AG_CHECK_EQ(static_cast<int>(vl_id), 0x1234);
}

// ---------------------------------------------------------------------------
// Whitelist
// ---------------------------------------------------------------------------

AG_TEST(whitelist_vl_port_mapping) {
    Whitelist whitelist;
    AG_CHECK(whitelist.addBinding(100, 5000));
    AG_CHECK(!whitelist.addBinding(100, 6000)); // conflicting port rejected
    AG_CHECK(whitelist.addBinding(100, 5000));  // idempotent
    AG_CHECK_EQ(whitelist.size(), static_cast<std::size_t>(1));

    whitelist.setBinding(200, 7000);
    AG_CHECK_EQ(static_cast<int>(whitelist.check(100, 5000)),
                static_cast<int>(Reason::Ok));
    AG_CHECK_EQ(static_cast<int>(whitelist.check(100, 6000)),
                static_cast<int>(Reason::PortMismatch));
    AG_CHECK_EQ(static_cast<int>(whitelist.check(200, 7000)),
                static_cast<int>(Reason::Ok));
    AG_CHECK_EQ(static_cast<int>(whitelist.check(999, 1)),
                static_cast<int>(Reason::VlNotConfigured));

    uint16_t port = 0;
    AG_CHECK(whitelist.portForVl(200, port));
    AG_CHECK_EQ(static_cast<int>(port), 7000);
    AG_CHECK(!whitelist.portForVl(999, port));

    AG_CHECK(whitelist.removeVl(200));
    AG_CHECK(!whitelist.removeVl(200));
    AG_CHECK_EQ(static_cast<int>(whitelist.check(200, 7000)),
                static_cast<int>(Reason::VlNotConfigured));

    Whitelist from_vector(std::vector<PortBinding>{{1, 10}, {2, 20}});
    AG_CHECK_EQ(from_vector.size(), static_cast<std::size_t>(2));
    AG_CHECK_EQ(static_cast<int>(from_vector.check(2, 20)),
                static_cast<int>(Reason::Ok));
}

// ---------------------------------------------------------------------------
// BAG policer
// ---------------------------------------------------------------------------

AG_TEST(bag_policer_strict_interval) {
    BagPolicer policer(BagPolicy{10, 1}); // 10 ms BAG, burst depth 1
    AG_CHECK(policer.allow(0));
    AG_CHECK(!policer.allow(agtest::msToNs(5)));
    AG_CHECK(policer.allow(agtest::msToNs(10)));
    AG_CHECK(!policer.allow(agtest::msToNs(10))); // bucket drained at once
    AG_CHECK(policer.allow(agtest::msToNs(20)));
    AG_CHECK(!policer.allow(-1));
}

AG_TEST(bag_policer_limits_burst) {
    BagPolicer policer(BagPolicy{10, 2}); // allows two back-to-back frames
    const int64_t now = agtest::msToNs(1000);
    AG_CHECK(policer.allow(now));
    AG_CHECK(policer.allow(now));
    AG_CHECK(!policer.allow(now)); // third burst frame is out of profile
    AG_CHECK(policer.allow(now + agtest::msToNs(10))); // credit refilled
    policer.reset();
    AG_CHECK(policer.allow(now)); // cold start restored
}

AG_TEST(bag_registry_isolates_network_and_vl) {
    BagRegistry registry(BagPolicy{10, 1});
    const Frame a_first = agtest::makeFrame(1, 5000, Network::A, 1, 0);
    const Frame b_first = agtest::makeFrame(1, 5000, Network::B, 1, 0);
    const Frame a_early =
        agtest::makeFrame(1, 5000, Network::A, 2, agtest::msToNs(1));
    const Frame other_vl = agtest::makeFrame(2, 5001, Network::A, 1, 0);

    AG_CHECK(registry.allow(a_first));
    AG_CHECK(registry.allow(b_first)); // independent B channel bucket
    AG_CHECK(!registry.allow(a_early)); // A channel too early
    AG_CHECK(registry.allow(other_vl));  // per-VL bucket

    registry.resetAll();
    AG_CHECK(registry.allow(a_first));
}

// ---------------------------------------------------------------------------
// Sequence / redundancy tracker
// ---------------------------------------------------------------------------

AG_TEST(sequence_dual_redundancy_dedup) {
    VlSequenceTracker tracker(SequenceConfig{2});

    AG_CHECK_EQ(static_cast<int>(tracker.observe(Network::A, 1).outcome),
                static_cast<int>(SequenceOutcome::FirstSeen));
    AG_CHECK_EQ(static_cast<int>(tracker.observe(Network::B, 1).outcome),
                static_cast<int>(SequenceOutcome::DuplicateRedundant));
    AG_CHECK_EQ(static_cast<int>(tracker.observe(Network::A, 2).outcome),
                static_cast<int>(SequenceOutcome::InOrder));
    AG_CHECK_EQ(static_cast<int>(tracker.observe(Network::B, 2).outcome),
                static_cast<int>(SequenceOutcome::DuplicateRedundant));
    AG_CHECK_EQ(static_cast<int>(tracker.observe(Network::A, 2).outcome),
                static_cast<int>(SequenceOutcome::DuplicateRetransmit));
    AG_CHECK_EQ(static_cast<int>(tracker.observe(Network::A, 3).outcome),
                static_cast<int>(SequenceOutcome::InOrder));
    AG_CHECK_EQ(static_cast<int>(tracker.observe(Network::B, 3).outcome),
                static_cast<int>(SequenceOutcome::DuplicateRedundant));

    AG_CHECK(tracker.started());
    AG_CHECK_EQ(static_cast<int>(tracker.highest()), 3);
    tracker.reset();
    AG_CHECK(!tracker.started());
}

AG_TEST(sequence_reorder_window_wrap_and_reset) {
    VlSequenceTracker tracker(SequenceConfig{2});
    AG_CHECK_EQ(static_cast<int>(tracker.observe(Network::A, 1).outcome),
                static_cast<int>(SequenceOutcome::FirstSeen));
    AG_CHECK_EQ(static_cast<int>(tracker.observe(Network::A, 3).outcome),
                static_cast<int>(SequenceOutcome::Reordered)); // +2 jump
    AG_CHECK_EQ(static_cast<int>(tracker.observe(Network::A, 2).outcome),
                static_cast<int>(SequenceOutcome::Reordered)); // late fill
    AG_CHECK_EQ(static_cast<int>(tracker.observe(Network::B, 2).outcome),
                static_cast<int>(SequenceOutcome::DuplicateRedundant));
    AG_CHECK_EQ(static_cast<int>(tracker.observe(Network::A, 6).outcome),
                static_cast<int>(SequenceOutcome::WindowViolation)); // +3
    AG_CHECK_EQ(static_cast<int>(tracker.observe(Network::A, 250).outcome),
                static_cast<int>(SequenceOutcome::WindowViolation)); // stale

    VlSequenceTracker wrap(SequenceConfig{2});
    AG_CHECK_EQ(static_cast<int>(wrap.observe(Network::A, 255).outcome),
                static_cast<int>(SequenceOutcome::FirstSeen));
    AG_CHECK_EQ(static_cast<int>(wrap.observe(Network::A, 1).outcome),
                static_cast<int>(SequenceOutcome::Reordered)); // 255 -> 1
    AG_CHECK_EQ(static_cast<int>(wrap.observe(Network::A, 2).outcome),
                static_cast<int>(SequenceOutcome::InOrder));

    VlSequenceTracker reset_tracker(SequenceConfig{2});
    reset_tracker.observe(Network::A, 5);
    const SequenceResult reset_result = reset_tracker.observe(Network::B, 0);
    AG_CHECK_EQ(static_cast<int>(reset_result.outcome),
                static_cast<int>(SequenceOutcome::Reset));
    AG_CHECK(reset_result.reset_epoch);
    AG_CHECK_EQ(static_cast<int>(reset_tracker.observe(Network::A, 0).outcome),
                static_cast<int>(SequenceOutcome::DuplicateRedundant));

    VlSequenceTracker strict(SequenceConfig{1});
    strict.observe(Network::A, 1);
    AG_CHECK_EQ(static_cast<int>(strict.observe(Network::A, 3).outcome),
                static_cast<int>(SequenceOutcome::WindowViolation));
    AG_CHECK_EQ(static_cast<int>(strict.observe(Network::A, 2).outcome),
                static_cast<int>(SequenceOutcome::InOrder));
}

AG_TEST(sequence_registry_isolates_vls) {
    SequenceRegistry registry(SequenceConfig{2});
    AG_CHECK_EQ(static_cast<int>(
                    registry.observe(agtest::makeFrame(10, 1, Network::A, 1, 0))
                        .outcome),
                static_cast<int>(SequenceOutcome::FirstSeen));
    AG_CHECK_EQ(static_cast<int>(
                    registry.observe(agtest::makeFrame(11, 1, Network::A, 1, 0))
                        .outcome),
                static_cast<int>(SequenceOutcome::FirstSeen));
    AG_CHECK_EQ(static_cast<int>(
                    registry.observe(agtest::makeFrame(10, 1, Network::B, 1, 0))
                        .outcome),
                static_cast<int>(SequenceOutcome::DuplicateRedundant));
    AG_CHECK_EQ(static_cast<int>(
                    registry.observe(agtest::makeFrame(11, 1, Network::B, 1, 0))
                        .outcome),
                static_cast<int>(SequenceOutcome::DuplicateRedundant));
    AG_CHECK_EQ(registry.vlCount(), static_cast<std::size_t>(2));
}

// ---------------------------------------------------------------------------
// Full gate: legal dual-redundant traffic
// ---------------------------------------------------------------------------

AG_TEST(gate_accepts_legal_dual_redundant_flow) {
    GateConfig config;
    config.sequence.reorder_window = 2;
    config.default_bag = BagPolicy{8, 2};

    VlSecurityGate gate(config);
    gate.addBinding(1001, 4000);

    const int64_t t_base = agtest::msToNs(1000);
    for (uint8_t sn = 1; sn <= 5; ++sn) {
        const int64_t t_a =
            t_base + static_cast<int64_t>(sn) * agtest::msToNs(10);
        const Verdict verdict_a =
            gate.inspect(agtest::makeFrame(1001, 4000, Network::A, sn, t_a));
        AG_CHECK(verdict_a.accepted());
        AG_CHECK_EQ(static_cast<int>(verdict_a.reason),
                    static_cast<int>(Reason::Ok));

        const int64_t t_b = t_a + agtest::msToNs(1);
        const Verdict verdict_b =
            gate.inspect(agtest::makeFrame(1001, 4000, Network::B, sn, t_b));
        AG_CHECK(verdict_b.duplicate());
        AG_CHECK_EQ(static_cast<int>(verdict_b.reason),
                    static_cast<int>(Reason::DuplicateRedundant));
    }

    const Statistics& stats = gate.statistics();
    AG_CHECK_EQ(stats.total, 10ULL);
    AG_CHECK_EQ(stats.delivered, 5ULL);
    AG_CHECK_EQ(stats.duplicate_redundant, 5ULL);
    AG_CHECK_EQ(stats.rejected_whitelist + stats.rejected_bag +
                    stats.rejected_sequence + stats.rejected_invalid,
                0ULL);
}

// ---------------------------------------------------------------------------
// Full gate: injection interception
// ---------------------------------------------------------------------------

AG_TEST(gate_blocks_cross_network_injection) {
    VlSecurityGate gate;
    gate.setBinding(1001, 4000);

    // Unconfigured VL id on the receive port.
    const Verdict rogue_vl = gate.inspect(
        agtest::makeFrame(7777, 4000, Network::A, 1, agtest::msToNs(1000)));
    AG_CHECK(rogue_vl.dropped());
    AG_CHECK_EQ(static_cast<int>(rogue_vl.reason),
                static_cast<int>(Reason::VlNotConfigured));

    // Whitelisted VL id but destination port does not match the mapping.
    const Verdict wrong_port = gate.inspect(
        agtest::makeFrame(1001, 9999, Network::A, 1, agtest::msToNs(1001)));
    AG_CHECK(wrong_port.dropped());
    AG_CHECK_EQ(static_cast<int>(wrong_port.reason),
                static_cast<int>(Reason::PortMismatch));

    // Forged AFDX destination MAC carrying a rogue VL id.
    uint8_t mac[6] = {0};
    buildDestinationMac(777U, mac);
    uint16_t mac_vl = 0;
    AG_CHECK(extractVlIdFromDestinationMac(mac, mac_vl));
    const Verdict mac_injection = gate.inspect(
        agtest::makeFrame(mac_vl, 4000, Network::B, 1,
                          agtest::msToNs(1002)));
    AG_CHECK(mac_injection.dropped());
    AG_CHECK_EQ(static_cast<int>(mac_injection.reason),
                static_cast<int>(Reason::VlNotConfigured));

    // Rejected injections must not poison sequence state: legal frame passes.
    const Verdict legal = gate.inspect(
        agtest::makeFrame(1001, 4000, Network::A, 1,
                          agtest::msToNs(1010)));
    AG_CHECK(legal.accepted());

    const Statistics& stats = gate.statistics();
    AG_CHECK_EQ(stats.rejected_whitelist, 3ULL);
    AG_CHECK_EQ(stats.delivered, 1ULL);
}

// ---------------------------------------------------------------------------
// Full gate: BAG burst enforcement and recovery
// ---------------------------------------------------------------------------

AG_TEST(gate_bag_burst_enforcement_and_recovery) {
    GateConfig config;
    config.default_bag = BagPolicy{10, 1};
    config.sequence.reorder_window = 4;

    VlSecurityGate gate(config);
    gate.setBinding(200, 6000);

    const int64_t t = agtest::msToNs(5000);
    AG_CHECK(gate.inspect(agtest::makeFrame(200, 6000, Network::A, 1, t))
                 .accepted());
    const Verdict burst_2 =
        gate.inspect(agtest::makeFrame(200, 6000, Network::A, 2, t));
    AG_CHECK(burst_2.dropped());
    AG_CHECK_EQ(static_cast<int>(burst_2.reason),
                static_cast<int>(Reason::BagExceeded));
    const Verdict burst_3 =
        gate.inspect(agtest::makeFrame(200, 6000, Network::A, 3, t));
    AG_CHECK(burst_3.dropped());
    AG_CHECK_EQ(static_cast<int>(burst_3.reason),
                static_cast<int>(Reason::BagExceeded));

    const Verdict recovered = gate.inspect(
        agtest::makeFrame(200, 6000, Network::A, 4,
                          t + agtest::msToNs(10)));
    AG_CHECK(recovered.accepted());

    AG_CHECK_EQ(gate.statistics().rejected_bag, 2ULL);
    AG_CHECK_EQ(gate.statistics().delivered, 2ULL);
}

AG_TEST(gate_bag_allows_configured_burst_depth) {
    GateConfig config;
    config.default_bag = BagPolicy{10, 2};
    config.sequence.reorder_window = 4;

    VlSecurityGate gate(config);
    gate.setBinding(201, 6001);
    const int64_t t = agtest::msToNs(7000);

    AG_CHECK(gate.inspect(agtest::makeFrame(201, 6001, Network::A, 1, t))
                 .accepted());
    AG_CHECK(gate.inspect(agtest::makeFrame(201, 6001, Network::A, 2, t))
                 .accepted());
    AG_CHECK(gate.inspect(agtest::makeFrame(201, 6001, Network::A, 3, t))
                 .dropped());
    AG_CHECK_EQ(static_cast<int>(gate.statistics().rejected_bag), 1ULL);
}

// ---------------------------------------------------------------------------
// Full gate: sequence window rejection does not poison state
// ---------------------------------------------------------------------------

AG_TEST(gate_sequence_window_rejection) {
    GateConfig config;
    config.default_bag = BagPolicy{1, 8};
    config.sequence.reorder_window = 2;

    VlSecurityGate gate(config);
    gate.setBinding(300, 8000);
    const int64_t t = agtest::msToNs(100);

    AG_CHECK(gate.inspect(agtest::makeFrame(300, 8000, Network::A, 1, t))
                 .accepted());

    const Verdict outside = gate.inspect(agtest::makeFrame(
        300, 8000, Network::A, 10, t + agtest::msToNs(2)));
    AG_CHECK(outside.dropped());
    AG_CHECK_EQ(static_cast<int>(outside.reason),
                static_cast<int>(Reason::SequenceWindow));

    const Verdict in_order = gate.inspect(agtest::makeFrame(
        300, 8000, Network::A, 2, t + agtest::msToNs(4)));
    AG_CHECK(in_order.accepted());
    AG_CHECK(!in_order.reordered);
    AG_CHECK_EQ(gate.statistics().rejected_sequence, 1ULL);
}

// ---------------------------------------------------------------------------
// Statistics, reset and descriptor validation
// ---------------------------------------------------------------------------

AG_TEST(gate_statistics_and_runtime_reset) {
    VlSecurityGate gate;
    gate.setBinding(1, 1);

    AG_CHECK(gate.inspect(agtest::makeFrame(1, 1, Network::A, 1, 0))
                 .accepted());
    AG_CHECK(gate.inspect(agtest::makeFrame(1, 1, Network::B, 1, 0))
                 .duplicate());
    AG_CHECK_EQ(gate.statistics().duplicate_redundant, 1ULL);

    gate.resetStatistics();
    AG_CHECK_EQ(gate.statistics().total, 0ULL);

    gate.resetRuntime();
    const Verdict after_reset =
        gate.inspect(agtest::makeFrame(1, 1, Network::A, 1, 0));
    AG_CHECK(after_reset.accepted());
    AG_CHECK_EQ(static_cast<int>(after_reset.reason),
                static_cast<int>(Reason::Ok));
    AG_CHECK_EQ(gate.whitelist().size(), static_cast<std::size_t>(1));
}

AG_TEST(gate_rejects_invalid_descriptor) {
    VlSecurityGate gate;
    Frame bad_network = agtest::makeFrame(1, 1, Network::A, 1, 0);
    bad_network.network = static_cast<Network>(9);
    const Verdict v1 = gate.inspect(bad_network);
    AG_CHECK(v1.dropped());
    AG_CHECK_EQ(static_cast<int>(v1.reason),
                static_cast<int>(Reason::InvalidFrame));

    Frame bad_timestamp = agtest::makeFrame(1, 1, Network::A, 1, -1);
    const Verdict v2 = gate.inspect(bad_timestamp);
    AG_CHECK(v2.dropped());
    AG_CHECK_EQ(static_cast<int>(v2.reason),
                static_cast<int>(Reason::InvalidFrame));
    AG_CHECK_EQ(gate.statistics().rejected_invalid, 2ULL);
}

AG_TEST(string_names_and_clock_helper) {
    AG_CHECK(std::string(toString(Reason::BagExceeded)) == "BagExceeded");
    AG_CHECK(std::string(toString(Network::B)) == "B");
    AG_CHECK(std::string(toString(Disposition::SuppressDuplicate)) ==
             "SuppressDuplicate");
    AG_CHECK(std::string(toString(SequenceOutcome::Reordered)) == "Reordered");

    const int64_t t1 = monotonicNowNs();
    const int64_t t2 = monotonicNowNs();
    AG_CHECK(t1 > 0);
    AG_CHECK(t2 >= t1);
}

int main() {
    int passed = 0;
    for (const agtest::TestCase& test_case : agtest::cases()) {
        agtest::case_failures = 0;
        std::printf("[ RUN  ] %s\n", test_case.name);
        test_case.fn();
        if (agtest::case_failures == 0) {
            ++passed;
            std::printf("[  OK  ] %s\n", test_case.name);
        } else {
            std::printf("[ FAIL ] %s (%d failed checks)\n", test_case.name,
                        agtest::case_failures);
        }
    }

    std::printf("\n%d/%d test cases passed; %d checks; %d check failures\n",
                passed, static_cast<int>(agtest::cases().size()),
                agtest::checks_total, agtest::failures_total);
    return agtest::failures_total == 0 ? 0 : 1;
}
