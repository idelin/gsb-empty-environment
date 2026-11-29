#include "rfc_cubic_hystart/cubic_hystart.hpp"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>

namespace {

using namespace std::chrono_literals;
using rfc_cubic_hystart::AckEvent;
using rfc_cubic_hystart::AckOutcome;
using rfc_cubic_hystart::Config;
using rfc_cubic_hystart::CongestionEvent;
using rfc_cubic_hystart::CongestionOutcome;
using rfc_cubic_hystart::CongestionTrigger;
using rfc_cubic_hystart::CubicHyStart;
using rfc_cubic_hystart::Nanoseconds;
using rfc_cubic_hystart::Phase;
using rfc_cubic_hystart::WindowRegion;

int failures = 0;

void check(bool condition, const char* label) {
  if (!condition) {
    std::cerr << "FAIL: " << label << '\n';
    ++failures;
  }
}

void check_near(double actual, double expected, double tolerance,
                const char* label) {
  if (std::fabs(actual - expected) > tolerance) {
    std::cerr << "FAIL: " << label << " expected " << expected
              << " got " << actual << '\n';
    ++failures;
  }
}

Config basic_config(double cwnd) {
  Config config;
  config.initial_cwnd_segments = cwnd;
  config.initial_ssthresh_segments =
      std::numeric_limits<double>::infinity();
  config.minimum_cwnd_segments = 2.0;
  config.enable_fast_convergence = true;
  config.enable_hystart_plus_plus = false;
  return config;
}

CongestionEvent congestion(Nanoseconds now, CongestionTrigger trigger,
                           std::uint64_t recover_sequence) {
  CongestionEvent event;
  event.now = now;
  event.trigger = trigger;
  event.recover_sequence = recover_sequence;
  return event;
}

AckEvent ack(Nanoseconds now, Nanoseconds rtt, double acked_segments,
             std::uint64_t ack_sequence) {
  AckEvent event;
  event.now = now;
  event.rtt = rtt;
  event.acked_segments = acked_segments;
  event.ack_sequence = ack_sequence;
  return event;
}

AckOutcome feed_round(CubicHyStart& controller, Nanoseconds& now,
                      Nanoseconds round_rtt, int samples = 8) {
  AckOutcome outcome;
  for (int sample = 0; sample < samples; ++sample) {
    outcome = controller.on_ack(ack(now, round_rtt, 1.0, 0));
    now += 1ms;
  }
  return outcome;
}

void test_fast_convergence() {
  CubicHyStart controller(basic_config(100.0));

  const CongestionEvent first = congestion(0ms, CongestionTrigger::Loss, 100);
  const CongestionOutcome first_result = controller.on_congestion(first);
  check(first_result.reduced, "first loss reduces cwnd");
  check(!first_result.fast_convergence, "first loss is not fast convergence");
  check_near(controller.cwnd_segments(), 70.0, 1e-12, "first cwnd");
  check_near(controller.w_max_segments(), 100.0, 1e-12, "first W_max");
  check_near(controller.ssthresh_segments(), 70.0, 1e-12,
             "first ssthresh");

  const CongestionEvent second = congestion(1ms, CongestionTrigger::Loss, 200);
  const CongestionOutcome second_result = controller.on_congestion(second);
  check(second_result.reduced, "second loss reduces cwnd");
  check(second_result.fast_convergence, "second loss enables fast convergence");
  check_near(controller.w_max_segments(), 59.5, 1e-12,
             "fast-convergence W_max");
  check_near(controller.cwnd_segments(), 49.0, 1e-12,
             "fast-convergence cwnd");
  check_near(controller.ssthresh_segments(), 49.0, 1e-12,
             "fast-convergence ssthresh");
  const auto epoch = controller.targets(1ms, 100ms);
  check_near(epoch.w_estimate_segments, 49.0, 1e-12,
             "W_est starts from cwnd_epoch");
}

void test_tcp_friendly_region() {
  CubicHyStart controller(basic_config(4.0));
  const CongestionOutcome loss =
      controller.on_congestion(congestion(0ms, CongestionTrigger::Loss, 10));
  check(loss.reduced, "friendly setup loss");
  check_near(controller.cwnd_segments(), 2.8, 1e-12,
             "friendly post-loss cwnd");

  const auto view = controller.targets(500ms, 50ms);
  check(view.region == WindowRegion::TcpFriendly,
        "W_est takes over in TCP-friendly region");
  check(view.w_cubic_segments < view.w_estimate_segments,
        "cubic window below Reno estimate");
  check_near(view.selected_segments, view.w_estimate_segments, 1e-12,
             "friendly selected target");
  check_near(view.w_estimate_segments,
             2.8 + 3.0 * (1.0 - 0.7) / (1.0 + 0.7) * 10.0, 1e-9,
             "Reno-friendly estimate");

  const double before = controller.cwnd_segments();
  const AckOutcome outcome =
      controller.on_ack(ack(500ms, 50ms, 1.0, 10));
  check(outcome.recovery_exited, "recovery exits on full ACK");
  check(outcome.cwnd_after_segments > before,
        "ACK grows cwnd through friendly target");
  const auto state = controller.snapshot(500ms);
  check(state.last_region == WindowRegion::TcpFriendly,
        "friendly region is recorded");
}

void test_cubic_concave_and_convex_regions() {
  CubicHyStart controller(basic_config(100.0));
  controller.on_congestion(congestion(0ms, CongestionTrigger::Loss, 100));

  const auto concave = controller.targets(2s, 1s);
  check(concave.region == WindowRegion::Concave,
        "pre-K cubic target is concave");
  check(concave.w_cubic_segments > concave.w_estimate_segments,
        "concave target exceeds early Reno estimate");
  check(concave.w_cubic_segments < controller.w_max_segments(),
        "concave target remains below W_max");
  check_near(concave.selected_segments, concave.w_cubic_segments, 1e-12,
             "concave selected target");

  const auto convex = controller.targets(5s, 100ms);
  check(convex.region == WindowRegion::Convex,
        "post-K cubic target is convex");
  check(convex.w_cubic_segments > controller.w_max_segments(),
        "convex target exceeds W_max");
  check_near(convex.selected_segments, convex.w_cubic_segments, 1e-12,
             "convex selected target");

  const auto bounded = controller.targets(0ms, 100s);
  check_near(bounded.bounded_cubic_target_segments,
             1.5 * controller.cwnd_segments(), 1e-9,
             "cubic target upper bound is 1.5 * cwnd");
}

void test_hystart_css_revert_and_exit() {
  Config config = basic_config(10.0);
  config.enable_hystart_plus_plus = true;
  CubicHyStart controller(config);
  Nanoseconds now = 0ms;

  feed_round(controller, now, 10ms);
  check(controller.phase() == Phase::SlowStart,
        "first RTT round stays in slow start");
  const auto first_round = controller.snapshot(now);
  check(first_round.has_last_round_min_rtt,
        "first RTT round becomes baseline");

  const AckOutcome css_entry = feed_round(controller, now, 15ms);
  check(css_entry.round_completed, "CSS entry round is complete");
  check(css_entry.phase_changed, "CSS entry changes phase");
  check(controller.phase() == Phase::ConservativeSlowStart,
        "RTT spike enters conservative slow start");
  const auto css_state = controller.snapshot(now);
  check(css_state.css_rounds == 1, "CSS entry round counts toward limit");
  check(css_state.has_css_baseline,
        "CSS records baseline minimum RTT");

  feed_round(controller, now, 9ms);
  check(controller.phase() == Phase::SlowStart,
        "RTT recovery leaves CSS for standard slow start");
  const auto reverted = controller.snapshot(now);
  check(reverted.css_rounds == 0, "CSS counter resets after revert");
  check(!reverted.has_css_baseline, "CSS baseline clears after revert");

  feed_round(controller, now, 15ms);
  check(controller.phase() == Phase::ConservativeSlowStart,
        "second RTT spike re-enters CSS");
  feed_round(controller, now, 15ms);
  feed_round(controller, now, 15ms);
  feed_round(controller, now, 15ms);
  check(controller.phase() == Phase::ConservativeSlowStart,
        "CSS remains active before five complete rounds");

  const AckOutcome exit_round = feed_round(controller, now, 15ms);
  check(exit_round.phase_changed, "fifth CSS round changes phase");
  check(controller.phase() == Phase::CongestionAvoidance,
        "five CSS rounds enter congestion avoidance");
  check_near(controller.ssthresh_segments(), controller.cwnd_segments(),
             1e-12, "CSS exit sets ssthresh to cwnd");
}

void test_idle_and_app_limited_offset() {
  CubicHyStart controller(basic_config(100.0));
  controller.on_congestion(congestion(0ms, CongestionTrigger::Loss, 100));

  controller.set_app_limited(0ms, true);
  const auto frozen = controller.targets(50s, 100ms);
  check_near(frozen.elapsed_seconds, 0.0, 1e-12,
             "app-limited time does not advance cubic clock");

  controller.set_app_limited(100s, false);
  const auto resumed = controller.snapshot(100s);
  check_near(resumed.elapsed_seconds, 0.0, 1e-12,
             "long idle time is excluded after resume");

  const double before = controller.cwnd_segments();
  const AckOutcome outcome =
      controller.on_ack(ack(100s, 100ms, 1.0, 100));
  check(outcome.recovery_exited, "idle ACK exits recovery");
  check(outcome.cwnd_after_segments > before,
        "resume ACK still grows cwnd");
  check(outcome.cwnd_after_segments < before + 0.1,
        "resume ACK avoids cubic burst");
  const auto after = controller.snapshot(100s);
  check_near(after.elapsed_seconds, 0.0, 1e-12,
             "cubic epoch remains frozen through first ACK");
}

void test_single_reduction_per_recovery() {
  CubicHyStart controller(basic_config(100.0));
  const CongestionOutcome first =
      controller.on_congestion(congestion(0ms, CongestionTrigger::Loss, 500));
  check(first.reduced, "initial loss starts recovery");
  check_near(controller.cwnd_segments(), 70.0, 1e-12,
             "initial recovery cwnd");

  const CongestionOutcome duplicate_loss =
      controller.on_congestion(congestion(1ms, CongestionTrigger::Loss, 500));
  check(duplicate_loss.duplicate_in_recovery,
        "same-recovery loss is suppressed");
  check(!duplicate_loss.reduced, "same-recovery loss does not reduce");
  check_near(controller.cwnd_segments(), 70.0, 1e-12,
             "same-recovery cwnd unchanged");

  const CongestionOutcome duplicate_ecn =
      controller.on_congestion(congestion(2ms, CongestionTrigger::Ecn, 499));
  check(duplicate_ecn.duplicate_in_recovery,
        "ECN shares recovery suppression");
  check_near(controller.cwnd_segments(), 70.0, 1e-12,
             "ECN duplicate leaves cwnd unchanged");

  const AckOutcome released = controller.on_ack(ack(3ms, 100ms, 0.0, 500));
  check(released.recovery_exited, "recover sequence exits recovery");
  check(!controller.in_recovery(), "controller leaves recovery");

  const CongestionOutcome next =
      controller.on_congestion(congestion(4ms, CongestionTrigger::Ecn, 600));
  check(next.reduced, "post-recovery ECN reduces cwnd");
  check(next.fast_convergence, "post-recovery event uses fast convergence");
  check_near(controller.cwnd_segments(), 49.0, 1e-12,
             "post-recovery cwnd");

  CubicHyStart ecn_first(basic_config(100.0));
  const CongestionOutcome ecn_recovery =
      ecn_first.on_congestion(congestion(0ms, CongestionTrigger::Ecn, 42));
  check(ecn_recovery.reduced, "ECN can start recovery");
  const CongestionOutcome loss_in_ecn_recovery =
      ecn_first.on_congestion(congestion(1ms, CongestionTrigger::Loss, 42));
  check(loss_in_ecn_recovery.duplicate_in_recovery,
        "loss is suppressed during ECN recovery round");
  check_near(ecn_first.cwnd_segments(), 70.0, 1e-12,
             "ECN recovery reduces exactly once");
}

}  // namespace

int main() {
  test_fast_convergence();
  test_tcp_friendly_region();
  test_cubic_concave_and_convex_regions();
  test_hystart_css_revert_and_exit();
  test_idle_and_app_limited_offset();
  test_single_reduction_per_recovery();

  if (failures != 0) {
    std::cerr << failures << " test(s) failed\n";
    return 1;
  }
  std::cout << "all cubic/HyStart++ tests passed\n";
  return 0;
}
