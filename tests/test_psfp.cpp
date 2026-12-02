#include "tsn/psfp.hpp"

#include <cstdint>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace
{

int failures = 0;

void check(bool condition, const char* expression, int line)
{
    if (!condition)
    {
        ++failures;
        std::cerr << "FAIL line " << line << ": " << expression << '\n';
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

void check_reason(const tsn::psfp::Verdict& verdict,
                  tsn::psfp::DropReason expected,
                  int line)
{
    if (verdict.reason != expected)
    {
        ++failures;
        std::cerr << "FAIL line " << line << ": expected reason "
                  << tsn::psfp::to_string(expected) << ", got "
                  << tsn::psfp::to_string(verdict.reason) << '\n';
    }
}

#define CHECK_REASON(verdict, expected) \
    check_reason((verdict), (expected), __LINE__)

using tsn::psfp::Color;
using tsn::psfp::ColorMode;
using tsn::psfp::DropReason;
using tsn::psfp::Engine;
using tsn::psfp::FlowMeterConfig;
using tsn::psfp::FrameMetadata;
using tsn::psfp::GateControlEntry;
using tsn::psfp::GateState;
using tsn::psfp::LockReason;
using tsn::psfp::StreamFilterConfig;
using tsn::psfp::StreamGateConfig;
using tsn::psfp::Verdict;

GateControlEntry open_entry(std::uint64_t interval_ns,
                            std::uint8_t ipv = 0,
                            std::uint64_t octet_max = 0)
{
    GateControlEntry entry;
    entry.gate_state = GateState::Open;
    entry.ipv = ipv;
    entry.interval_ns = interval_ns;
    entry.interval_octet_max = octet_max;
    return entry;
}

GateControlEntry closed_entry(std::uint64_t interval_ns)
{
    GateControlEntry entry;
    entry.gate_state = GateState::Closed;
    entry.interval_ns = interval_ns;
    return entry;
}

StreamFilterConfig make_filter(std::optional<std::uint32_t> stream_handle,
                               std::optional<std::uint8_t> priority,
                               std::uint64_t max_sdu,
                               bool oversize_lock = false,
                               std::optional<std::uint32_t> gate_id =
                                   std::nullopt,
                               std::optional<std::uint32_t> meter_id =
                                   std::nullopt)
{
    StreamFilterConfig config;
    config.stream_handle = stream_handle;
    config.priority = priority;
    config.max_sdu = max_sdu;
    config.stream_blocked_due_to_oversize_frame_enable = oversize_lock;
    config.stream_gate_id = gate_id;
    config.flow_meter_id = meter_id;
    return config;
}

StreamGateConfig make_gate(std::uint32_t id,
                           std::uint64_t base_time,
                           std::uint64_t cycle_time,
                           std::vector<GateControlEntry> entries,
                           std::uint64_t extension = 0)
{
    StreamGateConfig config;
    config.id = id;
    config.admin_base_time_ns = base_time;
    config.admin_cycle_time_ns = cycle_time;
    config.admin_cycle_time_extension_ns = extension;
    config.admin_gcl = std::move(entries);
    return config;
}

FlowMeterConfig make_meter(std::uint32_t id,
                           std::uint64_t cir_bps,
                           std::uint64_t cbs_bytes,
                           std::uint64_t eir_bps,
                           std::uint64_t ebs_bytes,
                           bool coupling = false,
                           ColorMode mode = ColorMode::Blind,
                           bool mark_all_red = false)
{
    FlowMeterConfig config;
    config.id = id;
    config.cir_bps = cir_bps;
    config.cbs_bytes = cbs_bytes;
    config.eir_bps = eir_bps;
    config.ebs_bytes = ebs_bytes;
    config.coupling_flag = coupling;
    config.color_mode = mode;
    config.mark_all_frames_red_enable = mark_all_red;
    return config;
}

FrameMetadata make_frame(std::uint32_t stream_handle,
                         std::uint8_t priority,
                         std::uint64_t length,
                         std::uint64_t time_ns,
                         Color ingress_color = Color::Green)
{
    FrameMetadata frame;
    frame.stream_handle = stream_handle;
    frame.priority = priority;
    frame.frame_length_octets = length;
    frame.arrival_time_ns = time_ns;
    frame.ingress_color = ingress_color;
    return frame;
}

void test_priority_matching()
{
    Engine engine;
    CHECK(engine.set_stream_filter(make_filter(1, std::nullopt, 200)));
    CHECK(engine.set_stream_filter(make_filter(1, 5, 100)));
    CHECK(engine.set_stream_filter(
        make_filter(std::nullopt, 5, 300)));

    const Verdict exact =
        engine.process(make_frame(1, 5, 150, 0));
    CHECK(!exact.forwarded);
    CHECK_REASON(exact, DropReason::OversizeFrame);

    const Verdict wildcard =
        engine.process(make_frame(1, 3, 150, 0));
    CHECK(wildcard.forwarded);
    CHECK_REASON(wildcard, DropReason::None);

    const Verdict wildcard_handle =
        engine.process(make_frame(2, 5, 250, 0));
    CHECK(wildcard_handle.forwarded);

    const Verdict missing =
        engine.process(make_frame(3, 3, 100, 0));
    CHECK(!missing.forwarded);
    CHECK_REASON(missing, DropReason::NoMatchingFilter);

    const Verdict invalid_priority =
        engine.process(make_frame(1, 8, 100, 0));
    CHECK(!invalid_priority.forwarded);
    CHECK_REASON(invalid_priority, DropReason::InvalidFrame);

    CHECK(engine.set_stream_filter(
        make_filter(std::nullopt, std::nullopt, 400)));
    CHECK(engine.process(make_frame(3, 3, 350, 0)).forwarded);

    // Exact Stream Handle outranks the global wildcard even when the latter
    // would admit a larger frame.
    CHECK_REASON(engine.process(make_frame(1, 3, 250, 0)),
                 DropReason::OversizeFrame);

    CHECK(engine.remove_stream_filter(std::nullopt, 5));
    CHECK(!engine.remove_stream_filter(std::nullopt, 5));
}

void test_oversize_permanent_lock()
{
    Engine engine;
    CHECK(engine.set_stream_filter(make_filter(1, std::nullopt, 100, true)));

    const Verdict oversize =
        engine.process(make_frame(1, 0, 101, 10));
    CHECK(!oversize.forwarded);
    CHECK_REASON(oversize, DropReason::OversizeFrame);
    CHECK(oversize.lock_reason == LockReason::OversizeFrame);
    CHECK(engine.is_stream_locked(1));

    const Verdict locked =
        engine.process(make_frame(1, 0, 50, 20));
    CHECK(!locked.forwarded);
    CHECK_REASON(locked, DropReason::StreamLocked);

    CHECK(engine.reset_stream(1));
    CHECK(!engine.is_stream_locked(1));

    const Verdict after_reset =
        engine.process(make_frame(1, 0, 50, 30));
    CHECK(after_reset.forwarded);

    Engine non_locking;
    CHECK(non_locking.set_stream_filter(
        make_filter(2, std::nullopt, 100, false)));
    CHECK_REASON(non_locking.process(make_frame(2, 0, 101, 0)),
                 DropReason::OversizeFrame);
    CHECK(!non_locking.is_stream_locked(2));
    CHECK(non_locking.process(make_frame(2, 0, 100, 1)).forwarded);
}

void test_gate_config_switch()
{
    Engine engine;
    StreamGateConfig initial =
        make_gate(1, 0, 100, {open_entry(100, 3)});
    CHECK(engine.set_stream_gate(initial));
    CHECK(engine.set_stream_filter(
        make_filter(1, std::nullopt, 2000, false, 1)));

    const Verdict before_change = engine.process(make_frame(1, 0, 100, 50));
    CHECK(before_change.forwarded);
    CHECK(before_change.internal_priority == 3);

    StreamGateConfig replacement =
        make_gate(1, 200, 100, {closed_entry(100)});
    CHECK(engine.set_stream_gate(replacement));

    const Verdict stale_oper = engine.process(make_frame(1, 0, 100, 199));
    CHECK(stale_oper.forwarded);
    CHECK(engine.oper_base_time(1) == std::optional<std::uint64_t>(0));

    const Verdict new_oper = engine.process(make_frame(1, 0, 100, 200));
    CHECK(!new_oper.forwarded);
    CHECK_REASON(new_oper, DropReason::GateClosed);
    CHECK(engine.oper_base_time(1) == std::optional<std::uint64_t>(200));
    CHECK(engine.oper_cycle_time(1) == std::optional<std::uint64_t>(100));
}

void test_gate_cycle_extension_and_wrap()
{
    Engine engine;
    StreamGateConfig gate =
        make_gate(1, 100, 100, {open_entry(40, 6), closed_entry(60)});
    CHECK(engine.set_stream_gate(gate));
    CHECK(engine.set_stream_filter(
        make_filter(1, std::nullopt, 2000, false, 1)));

    CHECK(engine.process(make_frame(1, 0, 10, 100)).forwarded);
    CHECK(engine.process(make_frame(1, 0, 10, 139)).forwarded);
    CHECK_REASON(engine.process(make_frame(1, 0, 10, 140)),
                 DropReason::GateClosed);
    CHECK(engine.process(make_frame(1, 0, 10, 200)).forwarded);
    CHECK(engine.process(make_frame(1, 0, 10, 230)).forwarded);
    CHECK_REASON(engine.process(make_frame(1, 0, 10, 240)),
                 DropReason::GateClosed);
    CHECK(engine.process(make_frame(1, 0, 10, 300)).forwarded);

    Engine switching;
    StreamGateConfig old_gate =
        make_gate(1, 100, 100, {closed_entry(40), open_entry(60, 5)}, 50);
    CHECK(switching.set_stream_gate(old_gate));
    CHECK(switching.set_stream_filter(
        make_filter(3, std::nullopt, 1000, false, 1)));
    CHECK(switching.process(make_frame(3, 0, 10, 140)).forwarded);

    StreamGateConfig new_gate =
        make_gate(1, 240, 100, {closed_entry(100)});
    CHECK(switching.set_stream_gate(new_gate));

    // Normally 220 ns is in the closed first entry of the next old cycle.
    // The 50 ns extension holds the last entry of the prior cycle open until
    // the new AdminBaseTime at 240 ns.
    const Verdict extended = switching.process(make_frame(3, 0, 10, 220));
    CHECK(extended.forwarded);
    CHECK(extended.internal_priority == 5);
    CHECK(switching.process(make_frame(3, 0, 10, 239)).forwarded);
    CHECK_REASON(switching.process(make_frame(3, 0, 10, 240)),
                 DropReason::GateClosed);

    Engine no_extension;
    StreamGateConfig short_extension =
        make_gate(1, 100, 100, {closed_entry(40), open_entry(60, 5)}, 40);
    CHECK(no_extension.set_stream_gate(short_extension));
    CHECK(no_extension.set_stream_filter(
        make_filter(3, std::nullopt, 1000, false, 1)));
    CHECK(no_extension.process(make_frame(3, 0, 10, 140)).forwarded);
    CHECK(no_extension.set_stream_gate(new_gate));
    // The gap is exactly 40 ns, so the standard "less than extension" rule
    // does not extend the old cycle.
    CHECK_REASON(no_extension.process(make_frame(3, 0, 10, 220)),
                 DropReason::GateClosed);

    Engine wrapped;
    const std::uint64_t base =
        std::numeric_limits<std::uint64_t>::max() - 99;
    StreamGateConfig wrap_gate =
        make_gate(7, base, 100, {open_entry(50, 4), closed_entry(50)});
    CHECK(wrapped.set_stream_gate(wrap_gate));
    CHECK(wrapped.set_stream_filter(
        make_filter(9, std::nullopt, 1000, false, 7)));

    CHECK(wrapped.process(make_frame(9, 0, 10, base)).forwarded);
    CHECK_REASON(
        wrapped.process(make_frame(
            9, 0, 10, std::numeric_limits<std::uint64_t>::max())),
        DropReason::GateClosed);
    const Verdict after_wrap = wrapped.process(make_frame(9, 0, 10, 20));
    CHECK(after_wrap.forwarded);
    CHECK(after_wrap.internal_priority == 4);
}

void test_gate_closed_invalid_rx_lock()
{
    Engine engine;
    StreamGateConfig gate =
        make_gate(1, 0, 100, {closed_entry(50), open_entry(50, 2)});
    gate.gate_closed_due_to_invalid_rx_enable = true;
    CHECK(engine.set_stream_gate(gate));
    CHECK(engine.set_stream_filter(
        make_filter(1, std::nullopt, 1000, false, 1)));

    const Verdict violation = engine.process(make_frame(1, 0, 10, 0));
    CHECK_REASON(violation, DropReason::GateClosed);
    CHECK(violation.lock_reason == LockReason::GateClosedInvalidRx);
    CHECK(engine.is_gate_forced_closed(1));
    CHECK(!engine.is_stream_locked(1));

    const Verdict forced = engine.process(make_frame(1, 0, 10, 10));
    CHECK_REASON(forced, DropReason::GateClosed);

    CHECK(engine.reset_gate(1));
    CHECK(!engine.is_gate_forced_closed(1));
    const Verdict reopened = engine.process(make_frame(1, 0, 10, 60));
    CHECK(reopened.forwarded);
    CHECK(reopened.internal_priority == 2);
}

void test_gate_octet_quota()
{
    Engine engine;
    CHECK(engine.set_stream_gate(make_gate(
        1, 0, 200, {open_entry(100, 4, 100), closed_entry(100)})));
    CHECK(engine.set_stream_filter(
        make_filter(1, std::nullopt, 1000, false, 1)));

    CHECK(engine.process(make_frame(1, 0, 60, 0)).forwarded);
    CHECK_REASON(engine.process(make_frame(1, 0, 60, 10)),
                 DropReason::GateOctetLimitExceeded);
    CHECK(!engine.is_gate_forced_closed(1));
    CHECK(engine.process(make_frame(1, 0, 40, 20)).forwarded);
    CHECK_REASON(engine.process(make_frame(1, 0, 1, 30)),
                 DropReason::GateOctetLimitExceeded);
    CHECK_REASON(engine.process(make_frame(1, 0, 1, 100)),
                 DropReason::GateClosed);
    CHECK(engine.process(make_frame(1, 0, 60, 200)).forwarded);

    Engine protecting;
    StreamGateConfig gate = make_gate(
        2, 0, 200, {open_entry(100, 4, 100), closed_entry(100)});
    gate.gate_closed_due_to_octets_exceeded_enable = true;
    CHECK(protecting.set_stream_gate(gate));
    CHECK(protecting.set_stream_filter(
        make_filter(2, std::nullopt, 1000, false, 2)));

    CHECK(protecting.process(make_frame(2, 0, 60, 0)).forwarded);
    const Verdict exceeded =
        protecting.process(make_frame(2, 0, 60, 10));
    CHECK_REASON(exceeded, DropReason::GateOctetLimitExceeded);
    CHECK(exceeded.lock_reason == LockReason::GateOctetsExceeded);
    CHECK(protecting.is_gate_forced_closed(2));
    CHECK_REASON(protecting.process(make_frame(2, 0, 10, 20)),
                 DropReason::GateClosed);

    CHECK(protecting.reset_gate(2));
    CHECK(protecting.process(make_frame(2, 0, 40, 30)).forwarded);
}

void test_meter_colors_and_mark_all_red()
{
    Engine engine;
    CHECK(engine.set_flow_meter(
        make_meter(1, 0, 1000, 0, 1000, false, ColorMode::Blind, true)));
    CHECK(engine.set_stream_filter(
        make_filter(1, std::nullopt, 2000, false, std::nullopt, 1)));

    const Verdict green = engine.process(make_frame(1, 0, 1000, 0));
    CHECK(green.forwarded);
    CHECK(green.color == Color::Green);

    const Verdict yellow = engine.process(make_frame(1, 0, 1000, 0));
    CHECK(yellow.forwarded);
    CHECK(yellow.color == Color::Yellow);

    const Verdict red = engine.process(make_frame(1, 0, 1, 0));
    CHECK(!red.forwarded);
    CHECK_REASON(red, DropReason::MeterRed);
    CHECK(red.lock_reason == LockReason::MeterRed);
    CHECK(engine.is_stream_locked(1));

    const Verdict locked = engine.process(make_frame(1, 0, 1, 0));
    CHECK_REASON(locked, DropReason::StreamLocked);

    Engine non_locking;
    CHECK(non_locking.set_flow_meter(
        make_meter(1, 0, 1000, 0, 1000)));
    CHECK(non_locking.set_stream_filter(
        make_filter(2, std::nullopt, 2000, false, std::nullopt, 1)));
    CHECK(non_locking.process(make_frame(2, 0, 1000, 0)).color ==
          Color::Green);
    CHECK(non_locking.process(make_frame(2, 0, 1000, 0)).color ==
          Color::Yellow);
    CHECK_REASON(non_locking.process(make_frame(2, 0, 1, 0)),
                 DropReason::MeterRed);
    CHECK(!non_locking.is_stream_locked(2));
}

void test_meter_color_aware()
{
    Engine engine;
    CHECK(engine.set_flow_meter(
        make_meter(1, 0, 1000, 0, 1000, false, ColorMode::Aware)));
    CHECK(engine.set_stream_filter(
        make_filter(1, std::nullopt, 2000, false, std::nullopt, 1)));

    const Verdict precolored_yellow =
        engine.process(make_frame(1, 0, 1000, 0, Color::Yellow));
    CHECK(precolored_yellow.forwarded);
    CHECK(precolored_yellow.color == Color::Yellow);

    const Verdict green =
        engine.process(make_frame(1, 0, 1000, 0, Color::Green));
    CHECK(green.forwarded);
    CHECK(green.color == Color::Green);

    const Verdict excess_yellow =
        engine.process(make_frame(1, 0, 1, 0, Color::Yellow));
    CHECK_REASON(excess_yellow, DropReason::MeterRed);

    const Verdict precolored_red =
        engine.process(make_frame(1, 0, 1, 0, Color::Red));
    CHECK_REASON(precolored_red, DropReason::MeterRed);
}

void test_meter_refill_and_coupling()
{
    Engine uncoupled;
    CHECK(uncoupled.set_flow_meter(
        make_meter(1, 8000, 100, 0, 1000, false)));
    CHECK(uncoupled.set_stream_filter(
        make_filter(1, std::nullopt, 2000, false, std::nullopt, 1)));

    const Verdict first_yellow =
        uncoupled.process(make_frame(1, 0, 1000, 0));
    CHECK(first_yellow.forwarded);
    CHECK(first_yellow.color == Color::Yellow);
    CHECK_REASON(uncoupled.process(make_frame(1, 0, 500, 1000000000ULL)),
                 DropReason::MeterRed);

    Engine coupled;
    CHECK(coupled.set_flow_meter(
        make_meter(1, 8000, 100, 0, 1000, true)));
    CHECK(coupled.set_stream_filter(
        make_filter(2, std::nullopt, 2000, false, std::nullopt, 1)));

    const Verdict coupled_first =
        coupled.process(make_frame(2, 0, 1000, 0));
    CHECK(coupled_first.color == Color::Yellow);
    const Verdict coupled_second =
        coupled.process(make_frame(2, 0, 500, 1000000000ULL));
    CHECK(coupled_second.forwarded);
    CHECK(coupled_second.color == Color::Yellow);

    Engine precision;
    CHECK(precision.set_flow_meter(
        make_meter(1, 8000, 2000, 0, 0, false)));
    CHECK(precision.set_stream_filter(
        make_filter(3, std::nullopt, 3000, false, std::nullopt, 1)));

    CHECK(precision.process(make_frame(3, 0, 2000, 0)).color ==
          Color::Green);
    const Verdict refilled =
        precision.process(make_frame(3, 0, 1499, 1500000000ULL));
    CHECK(refilled.forwarded);
    CHECK(refilled.color == Color::Green);
    CHECK(precision.process(make_frame(3, 0, 1, 1500000000ULL)).color ==
          Color::Green);
    CHECK_REASON(precision.process(make_frame(3, 0, 1, 1500000000ULL)),
                 DropReason::MeterRed);

    Engine high_rate;
    CHECK(high_rate.set_flow_meter(
        make_meter(2, 1000000000ULL, 200000000ULL, 0, 0)));
    CHECK(high_rate.set_stream_filter(
        make_filter(4, std::nullopt, 300000000ULL, false, std::nullopt, 2)));
    CHECK(high_rate.process(make_frame(4, 0, 200000000ULL, 0)).color ==
          Color::Green);
    const Verdict high_rate_refill =
        high_rate.process(make_frame(4, 0, 125000000ULL, 1000000000ULL));
    CHECK(high_rate_refill.forwarded);
    CHECK(high_rate_refill.color == Color::Green);
}

void test_meter_timestamp_wrap()
{
    Engine engine;
    CHECK(engine.set_flow_meter(
        make_meter(1, 8000, 2000, 0, 0)));
    CHECK(engine.set_stream_filter(
        make_filter(1, std::nullopt, 3000, false, std::nullopt, 1)));

    const std::uint64_t last =
        std::numeric_limits<std::uint64_t>::max() - 499999999ULL;
    CHECK(engine.process(make_frame(1, 0, 2000, last)).color ==
          Color::Green);

    const Verdict after_wrap =
        engine.process(make_frame(1, 0, 1000, 500000000ULL));
    CHECK(after_wrap.forwarded);
    CHECK(after_wrap.color == Color::Green);
}

void test_configuration_validation()
{
    Engine engine;
    std::string error;

    StreamFilterConfig bad_filter =
        make_filter(1, static_cast<std::uint8_t>(8), 100);
    CHECK(!engine.set_stream_filter(bad_filter, &error));
    CHECK(!error.empty());

    error.clear();
    StreamGateConfig bad_sum =
        make_gate(1, 0, 100, {open_entry(60)});
    CHECK(!engine.set_stream_gate(bad_sum, &error));
    CHECK(!error.empty());

    error.clear();
    StreamGateConfig bad_cycle =
        make_gate(1, 0, 0, {open_entry(10)});
    CHECK(!engine.set_stream_gate(bad_cycle, &error));
    CHECK(!error.empty());

    error.clear();
    StreamGateConfig bad_ipv =
        make_gate(1, 0, 100, {open_entry(100, 9)});
    CHECK(!engine.set_stream_gate(bad_ipv, &error));
    CHECK(!error.empty());

    error.clear();
    GateControlEntry bad_state_entry = open_entry(100);
    bad_state_entry.gate_state = static_cast<GateState>(2);
    CHECK(!engine.set_stream_gate(
        make_gate(2, 0, 100, {bad_state_entry}), &error));
    CHECK(!error.empty());

    error.clear();
    FlowMeterConfig bad_mode;
    bad_mode.id = 1;
    bad_mode.color_mode = static_cast<ColorMode>(9);
    CHECK(!engine.set_flow_meter(bad_mode, &error));
    CHECK(!error.empty());
}

struct TestCase
{
    const char* name;
    void (*function)();
};

} // namespace

int main()
{
    const TestCase tests[] = {
        {"priority_matching", test_priority_matching},
        {"oversize_permanent_lock", test_oversize_permanent_lock},
        {"gate_config_switch", test_gate_config_switch},
        {"gate_cycle_extension_and_wrap", test_gate_cycle_extension_and_wrap},
        {"gate_closed_invalid_rx_lock", test_gate_closed_invalid_rx_lock},
        {"gate_octet_quota", test_gate_octet_quota},
        {"meter_colors_and_mark_all_red", test_meter_colors_and_mark_all_red},
        {"meter_color_aware", test_meter_color_aware},
        {"meter_refill_and_coupling", test_meter_refill_and_coupling},
        {"meter_timestamp_wrap", test_meter_timestamp_wrap},
        {"configuration_validation", test_configuration_validation},
    };

    for (const TestCase& test : tests)
    {
        const int before = failures;
        test.function();
        if (failures == before)
        {
            std::cout << "PASS " << test.name << '\n';
        }
        else
        {
            std::cerr << "FAILED " << test.name << '\n';
        }
    }

    if (failures != 0)
    {
        std::cerr << failures << " assertion(s) failed\n";
        return 1;
    }

    std::cout << "All PSFP tests passed\n";
    return 0;
}
